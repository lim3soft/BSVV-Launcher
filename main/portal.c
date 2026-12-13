#include "portal.h"
#include "app_library.h"
#include "direct_layout.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdatomic.h>
#include "esp_event.h"
#include "esp_check.h"
#include "esp_app_desc.h"
#include "esp_https_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_defaults.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "lwip/ip4_addr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#if !defined(CONFIG_ESP_HOSTED_CP_TARGET_ESP32C5) || !defined(CONFIG_SLAVE_IDF_TARGET_ESP32C5)
#error "KSDIY Launcher requires ESP32-C5 in ESP-Hosted and Wi-Fi Remote"
#endif

#if !defined(CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE) || CONFIG_ESP_HOSTED_SDIO_SLOT != 1 || \
    CONFIG_ESP_HOSTED_SDIO_BUS_WIDTH != 4 || CONFIG_ESP_HOSTED_SDIO_GPIO_RESET_SLAVE != 54 || \
    CONFIG_ESP_HOSTED_SDIO_PIN_CLK != 18 || CONFIG_ESP_HOSTED_SDIO_PIN_CMD != 19 || \
    CONFIG_ESP_HOSTED_SDIO_PIN_D0 != 14 || CONFIG_ESP_HOSTED_SDIO_PIN_D1 != 15 || \
    CONFIG_ESP_HOSTED_SDIO_PIN_D2 != 16 || CONFIG_ESP_HOSTED_SDIO_PIN_D3 != 17
#error "KSDIY Launcher requires the board's slot 1 SDIO routing for the ESP32-C5"
#endif

static const char *TAG="portal";
static const char s_ssid[] = "BSVV Launcher";
#include "portal_password.h"
static const char s_password[] = PORTAL_AP_PASSWORD;
static const char s_ip[] = "192.168.168.1";
static char s_filename[56]="app.bin";
static app_store_t s_store=APP_STORE_TF;
static atomic_uint s_catalog_generation;
static atomic_int s_state = PORTAL_OFFLINE;
/* The HTTPS server dispatches one request at a time. Upload handlers also hold s_lock. */
static uint8_t s_upload_chunk[4096];
static SemaphoreHandle_t s_lock;
static httpd_handle_t s_server;
static esp_netif_t *s_ap;
static bool s_wifi_configured;

extern const char portal_html_start[] asm("_binary_portal_html_start");

static esp_err_t root_get(httpd_req_t *r)
{
    static const char marker[] = "{{VERSION}}";
    const char *version_at = strstr(portal_html_start, marker);
    httpd_resp_set_type(r, "text/html; charset=utf-8");
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    if (!version_at) return httpd_resp_sendstr(r, portal_html_start);
    esp_err_t err = httpd_resp_send_chunk(r, portal_html_start, version_at - portal_html_start);
    if (err == ESP_OK) err = httpd_resp_sendstr_chunk(r, esp_app_get_description()->version);
    if (err == ESP_OK) err = httpd_resp_sendstr_chunk(r, version_at + sizeof(marker) - 1);
    if (err == ESP_OK) err = httpd_resp_send_chunk(r, NULL, 0);
    return err;
}
static esp_err_t json_reply(httpd_req_t*r,int code,const char*msg){char b[256];snprintf(b,sizeof(b),"{\"ok\":%s,\"message\":\"%s\"}",code<300?"true":"false",msg);httpd_resp_set_status(r,code==200?"200 OK":code==400?"400 Bad Request":code==413?"413 Payload Too Large":code==404?"404 Not Found":code==409?"409 Conflict":"500 Internal Server Error");httpd_resp_set_type(r,"application/json");return httpd_resp_sendstr(r,b);}
static void parse_upload_headers(httpd_req_t*r){
 char raw[192]={0},storage[8]={0},decoded[64]={0};
 if(httpd_req_get_hdr_value_str(r,"X-Filename",raw,sizeof(raw))==ESP_OK){size_t j=0;for(size_t i=0;raw[i]&&j<sizeof(decoded)-1;i++){if(raw[i]=='%'&&raw[i+1]&&raw[i+2]){char h[3]={raw[i+1],raw[i+2],0};decoded[j++]=(char)strtoul(h,NULL,16);i+=2;}else decoded[j++]=raw[i];}}
 const char*base=strrchr(decoded,'/');base=base?base+1:decoded;if(!*base)base="app.bin";
 size_t n=0;for(;base[n]&&n<55;n++){char c=base[n];s_filename[n]=((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'||c==' ')?c:'_';}s_filename[n]=0;
 if(n<4||strcasecmp(s_filename+n-4,".bin")){if(n>51)n=51;memcpy(s_filename+n,".bin",5);}
 s_store=APP_STORE_TF;if(httpd_req_get_hdr_value_str(r,"X-Storage",storage,sizeof(storage))==ESP_OK&&storage[0]=='0')s_store=APP_STORE_FLASH;
}
static esp_err_t tf_transfer_error(httpd_req_t *request)
{
    return json_reply(request, 500, "SD card I/O timed out. Select Refresh to reconnect it, then retry the upload.");
}

static esp_err_t storage_write_error(httpd_req_t *request, esp_err_t err)
{
    if (err == ESP_ERR_TIMEOUT) return tf_transfer_error(request);
    if (err == ESP_ERR_NOT_FINISHED)
        return json_reply(request, 413, "The selected storage ran out of space");
    if (err == ESP_ERR_INVALID_SIZE)
        return json_reply(request, 413, "Uploaded size does not match the requested size");
    return json_reply(request, 500, "Could not write to the selected storage");
}

static esp_err_t upload_post(httpd_req_t*r){
 if(r->content_len<24) return json_reply(r,400,"Image is too short to be an ESP application");
 if(xSemaphoreTake(s_lock,pdMS_TO_TICKS(100))!=pdTRUE)return json_reply(r,409,"Installer busy");
 parse_upload_headers(r);
 if (s_store == APP_STORE_TF) {
     bool was_ready = app_library_ready(s_store);
     if (app_library_probe_tf() != was_ready) portal_catalog_changed();
 }
 if(!app_library_ready(s_store)){xSemaphoreGive(s_lock);return json_reply(r,409,s_store==APP_STORE_TF?"TF card is unavailable. Select Refresh and check the card status":"Internal flash is unavailable");}
 app_library_writer_t *writer=NULL;esp_err_t err=app_library_upload_begin(s_filename,s_store,r->content_len,&writer);
 if(err==ESP_ERR_NOT_FINISHED){xSemaphoreGive(s_lock);return json_reply(r,413,s_store==APP_STORE_TF?"Not enough space on the TF card":"No free slot or contiguous region large enough in internal flash");}
 if(err==ESP_ERR_TIMEOUT && s_store==APP_STORE_TF){xSemaphoreGive(s_lock);return tf_transfer_error(r);}
 if(err==ESP_ERR_NOT_FOUND && s_store==APP_STORE_TF){xSemaphoreGive(s_lock);return json_reply(r,409,"Could not read TF card free space. Check the card and select Refresh");}
 if(err==ESP_ERR_INVALID_SIZE){xSemaphoreGive(s_lock);return json_reply(r,413,s_store==APP_STORE_TF?"BIN exceeds the supported TF file size":"BIN exceeds the internal app pool capacity");}
 if(err!=ESP_OK){xSemaphoreGive(s_lock);return json_reply(r,err==ESP_ERR_INVALID_STATE?409:500,err==ESP_ERR_INVALID_STATE?"An app with this filename is already installed":s_store==APP_STORE_TF?"Could not create a file on the TF card. Check that it is writable":"Could not prepare internal app storage");}
 size_t got=0;
 while(got<(size_t)r->content_len){size_t want=(size_t)r->content_len-got;if(want>sizeof(s_upload_chunk))want=sizeof(s_upload_chunk);int n=httpd_req_recv(r,(char*)s_upload_chunk,want);if(n<=0){app_library_upload_abort(writer);xSemaphoreGive(s_lock);return ESP_FAIL;}err=app_library_upload_write(writer,s_upload_chunk,(size_t)n);if(err!=ESP_OK){app_library_upload_abort(writer);xSemaphoreGive(s_lock);return storage_write_error(r,err);}got+=(size_t)n;taskYIELD();}
 char digest[65];err=app_library_upload_finish(writer,got,digest);
 if (err != ESP_OK) {
     xSemaphoreGive(s_lock);
     if (err == ESP_ERR_TIMEOUT && s_store == APP_STORE_TF) return tf_transfer_error(r);
     if (err == ESP_ERR_NOT_FINISHED)
         return json_reply(r, 413, "Not enough free space for the stored app");
     if (err == ESP_ERR_INVALID_VERSION)
         return json_reply(r, 400, "This app does not support this board's chip or eFuse revision");
     if (err == ESP_ERR_INVALID_RESPONSE)
         return json_reply(r, 400, "No valid ESP32-P4 app found. Choose an app BIN or a supported merged BIN for TF");
     return json_reply(r, 500, s_store == APP_STORE_TF ? "Could not verify or finalize the file on the TF card" : "Could not verify or install the internal app");
 }
 ESP_LOGI(TAG,"Installed %s to %s (%u stored bytes), app SHA256=%s",s_filename,s_store==APP_STORE_TF?"TF":"FLASH",(unsigned)got,digest);
 portal_catalog_changed();xSemaphoreGive(s_lock);
 esp_err_t reply = json_reply(r, 200, s_store != APP_STORE_TF ? "Verified and installed." :
                               "Original BIN stored on TF. Its executable must fit the temporary flash slot to boot.");
 ESP_LOGI(TAG, "HTTPS task minimum free stack after install: %u bytes",
          (unsigned)uxTaskGetStackHighWaterMark(NULL));
 return reply;
}
static esp_err_t app_update_post(httpd_req_t*r){
 if(r->content_len<24)return json_reply(r,400,"Update image is too short");
 if(xSemaphoreTake(s_lock,pdMS_TO_TICKS(100))!=pdTRUE)return json_reply(r,409,"Installer busy");
 parse_upload_headers(r);
 if (s_store == APP_STORE_TF) {
     bool was_ready = app_library_ready(s_store);
     if (app_library_probe_tf() != was_ready) portal_catalog_changed();
 }
 if(!app_library_ready(s_store)){xSemaphoreGive(s_lock);return json_reply(r,409,s_store==APP_STORE_TF?"TF card is unavailable. Select Refresh and check the card status":"Internal flash is unavailable");}
 app_record_t *rows=NULL;size_t count=app_library_list(&rows);bool found=false;
 for(size_t i=0;i<count;i++)if(rows[i].store==s_store&&!strcasecmp(rows[i].name,s_filename)){strlcpy(s_filename, rows[i].name, sizeof(s_filename));found=true;break;}
 free(rows);if(!found){xSemaphoreGive(s_lock);return json_reply(r,404,"Selected app is no longer installed in that storage");}
 app_library_writer_t *writer=NULL;esp_err_t err=app_library_update_begin(s_filename,s_store,r->content_len,&writer);
 if(err==ESP_ERR_TIMEOUT && s_store==APP_STORE_TF){xSemaphoreGive(s_lock);return tf_transfer_error(r);}
 if(err==ESP_ERR_INVALID_SIZE || err==ESP_ERR_NOT_FINISHED){xSemaphoreGive(s_lock);return json_reply(r,413,"Replacement does not fit the selected storage");}
 if(err!=ESP_OK){xSemaphoreGive(s_lock);return json_reply(r,err==ESP_ERR_INVALID_STATE?409:500,"Could not prepare the selected app for update");}
 size_t got=0;
 while(got<(size_t)r->content_len){size_t want=(size_t)r->content_len-got;if(want>sizeof(s_upload_chunk))want=sizeof(s_upload_chunk);int n=httpd_req_recv(r,(char*)s_upload_chunk,want);if(n<=0){app_library_upload_abort(writer);xSemaphoreGive(s_lock);return ESP_FAIL;}err=app_library_upload_write(writer,s_upload_chunk,(size_t)n);if(err!=ESP_OK){app_library_upload_abort(writer);xSemaphoreGive(s_lock);return storage_write_error(r,err);}got+=(size_t)n;taskYIELD();}
 char digest[65];err=app_library_upload_finish(writer,got,digest);
 if(err==ESP_ERR_TIMEOUT && s_store==APP_STORE_TF){xSemaphoreGive(s_lock);return tf_transfer_error(r);}
 if(err==ESP_ERR_NOT_FINISHED){xSemaphoreGive(s_lock);return json_reply(r,413,"Not enough free space to stage the replacement");}
 if(err==ESP_ERR_INVALID_VERSION){xSemaphoreGive(s_lock);return json_reply(r,400,"Image is incompatible with this board's chip or eFuse revision");}
 if(err!=ESP_OK){xSemaphoreGive(s_lock);return json_reply(r,err==ESP_ERR_INVALID_RESPONSE?400:500,err==ESP_ERR_INVALID_RESPONSE?"Invalid image, or this update belongs to a different app":"Could not safely replace the selected app");}
 portal_catalog_changed();xSemaphoreGive(s_lock);return json_reply(r,200,"Selected app updated. Its saved app data was preserved.");
}
static esp_err_t app_remove_post(httpd_req_t *request)
{
    /* This endpoint requires the portal's explicit selection headers. Normal
     * cross-origin forms cannot supply these headers. */
    char name[56], storage[8];
    if (httpd_req_get_hdr_value_str(request, "X-Filename", name, sizeof(name)) != ESP_OK ||
        httpd_req_get_hdr_value_str(request, "X-Storage", storage, sizeof(storage)) != ESP_OK ||
        (strcmp(storage, "0") && strcmp(storage, "1")) || request->content_len)
        return json_reply(request, 400, "Select an installed app and its storage");
    if (!portal_take_storage()) return json_reply(request, 409, "Storage is busy. Try again.");
    app_store_t selected_store = storage[0] == '0' ? APP_STORE_FLASH : APP_STORE_TF;
    app_record_t *rows = NULL;
    size_t count = app_library_list(&rows);
    esp_err_t err = ESP_ERR_NOT_FOUND;
    for (size_t i = 0; i < count; i++) {
        if (rows[i].store == selected_store && !strcmp(rows[i].name, name)) {
            err = app_library_remove(&rows[i]);
            break;
        }
    }
    free(rows);
    if (err == ESP_OK) portal_catalog_changed();
    portal_release_storage();
    if (err == ESP_ERR_NOT_FOUND) return json_reply(request, 404, "App is no longer installed");
    if (err != ESP_OK) return json_reply(request, 500, "Could not uninstall the app");
    return json_reply(request, 200, "App uninstalled and space released.");
}

static esp_err_t launcher_update_post(httpd_req_t*r){
 if(r->content_len<24)return json_reply(r,400,"Launcher image is too short");
 if(xSemaphoreTake(s_lock,pdMS_TO_TICKS(100))!=pdTRUE)return json_reply(r,409,"Installer busy");
 app_library_writer_t *writer=NULL;esp_err_t err=app_library_launcher_update_begin(r->content_len,&writer);
 if(err==ESP_ERR_INVALID_SIZE){xSemaphoreGive(s_lock);return json_reply(r,413,"Launcher update must fit the 2 MiB factory partition");}
 if(err!=ESP_OK){xSemaphoreGive(s_lock);return json_reply(r,err==ESP_ERR_INVALID_STATE?409:500,"Could not prepare launcher update storage");}
 size_t got=0;
 while(got<(size_t)r->content_len){size_t want=(size_t)r->content_len-got;if(want>sizeof(s_upload_chunk))want=sizeof(s_upload_chunk);int n=httpd_req_recv(r,(char*)s_upload_chunk,want);if(n<=0){app_library_upload_abort(writer);xSemaphoreGive(s_lock);return ESP_FAIL;}err=app_library_upload_write(writer,s_upload_chunk,(size_t)n);if(err!=ESP_OK){app_library_upload_abort(writer);xSemaphoreGive(s_lock);return storage_write_error(r,err);}got+=(size_t)n;taskYIELD();}
 char digest[65];err=app_library_upload_finish(writer,got,digest);
 if(err==ESP_ERR_NOT_FINISHED){xSemaphoreGive(s_lock);return json_reply(r,413,"Not enough free space to stage the launcher update");}
 if(err==ESP_ERR_INVALID_VERSION){xSemaphoreGive(s_lock);return json_reply(r,400,"Image is incompatible with this board's chip or eFuse revision");}
 if(err!=ESP_OK){xSemaphoreGive(s_lock);return json_reply(r,err==ESP_ERR_INVALID_RESPONSE?400:500,err==ESP_ERR_INVALID_RESPONSE?"This is not a valid BSVV Launcher update image":"Could not validate or stage the update file");}
 xSemaphoreGive(s_lock);return json_reply(r,200,"Launcher update image verified and staged. Select APPLY & RESTART when ready.");
}
static esp_err_t launcher_apply_post(httpd_req_t*r){
 if(xSemaphoreTake(s_lock,pdMS_TO_TICKS(100))!=pdTRUE)return json_reply(r,409,"Installer busy");
 esp_err_t err=app_library_stage_launcher_update();
 if(err!=ESP_OK){xSemaphoreGive(s_lock);return json_reply(r,err==ESP_ERR_INVALID_VERSION?409:500,err==ESP_ERR_INVALID_VERSION?"This launcher version is not newer than the installed version":"Could not stage the verified launcher image");}
 json_reply(r,200,"Launcher update staged safely. Restarting now.");vTaskDelay(pdMS_TO_TICKS(500));esp_restart();return ESP_OK;
}
static esp_err_t status_get(httpd_req_t*r){httpd_resp_set_type(r,"application/json");return httpd_resp_sendstr(r,"{\"pending\":false}");}
static size_t query_number(httpd_req_t *r,const char *key,size_t fallback){char q[64];if(httpd_req_get_url_query_str(r,q,sizeof(q))!=ESP_OK)return fallback;char v[24];if(httpd_query_key_value(q,key,v,sizeof(v))!=ESP_OK)return fallback;char *end=NULL;unsigned long n=strtoul(v,&end,10);return end&&*end==0?(size_t)n:fallback;}
static esp_err_t apps_get(httpd_req_t*r){
 if(xSemaphoreTake(s_lock,pdMS_TO_TICKS(100))!=pdTRUE)return json_reply(r,409,"Storage is busy. Try again.");
 if (query_number(r, "probeTf", 0)) {
     app_library_probe_tf();
     portal_catalog_changed();
 }
 app_record_t *rows=NULL;size_t n=app_library_list(&rows),offset=query_number(r,"offset",0),limit=query_number(r,"limit",30);if(limit<1)limit=30;if(limit>50)limit=50;if(offset>n)offset=n;size_t end=offset+limit;if(end>n)end=n;size_t count=end-offset;
 size_t cap=384+count*128;char *b=calloc(1,cap);if(!b){free(rows);portal_release_storage();return json_reply(r,500,"Not enough memory to list apps");}
 uint64_t flash_total = 0, flash_free = 0;
 bool space_known = app_library_space(APP_STORE_FLASH, &flash_total, &flash_free);
 uint64_t tf_total = 0, tf_free = 0;
 bool tf_space_known = app_library_space(APP_STORE_TF, &tf_total, &tf_free);
 int k=snprintf(b,cap,"{\"flash\":%s,\"tf\":%s,\"tfDetected\":%s,\"total\":%u,\"flashSpaceKnown\":%s,\"flashTotal\":%llu,\"flashFree\":%llu,\"tfSpaceKnown\":%s,\"tfTotal\":%llu,\"tfFree\":%llu,\"tfBootMax\":%u,\"apps\":[",
  app_library_ready(APP_STORE_FLASH)?"true":"false",app_library_ready(APP_STORE_TF)?"true":"false",
  app_library_tf_detected()?"true":"false",(unsigned)n,
  space_known?"true":"false",(unsigned long long)flash_total,(unsigned long long)flash_free,
  tf_space_known?"true":"false",(unsigned long long)tf_total,(unsigned long long)tf_free,
  DIRECT_POOL_END - DIRECT_POOL_START);
 size_t p=k>0?(size_t)k:0;
 for(size_t i=offset;i<end&&p<cap;i++){k=snprintf(b+p,cap-p,"%s{\"name\":\"%s\",\"size\":%u,\"store\":\"%s\"}",i>offset?",":"",rows[i].name,(unsigned)rows[i].size,rows[i].store==APP_STORE_TF?"TF":"FLASH");if(k<0||(size_t)k>=cap-p)break;p+=(size_t)k;}
 if(p<cap)snprintf(b+p,cap-p,"]}");
 free(rows);portal_release_storage();httpd_resp_set_type(r,"application/json");esp_err_t e=httpd_resp_sendstr(r,b);free(b);return e;
}
static esp_err_t format_tf_post(httpd_req_t *request)
{
    char confirmation[16];
    if (request->content_len ||
        httpd_req_get_hdr_value_str(request, "X-Confirm-Format", confirmation, sizeof(confirmation)) != ESP_OK ||
        strcmp(confirmation, "ERASE-FAT32") != 0)
        return json_reply(request, 400, "Confirm that you want to erase the SD card");
    if (!portal_take_storage())
        return json_reply(request, 409, "Storage is busy. Try again.");

    esp_err_t err = app_library_format_tf();
    portal_catalog_changed();
    portal_release_storage();
    if (err == ESP_ERR_NOT_FOUND)
        return json_reply(request, 409, "No usable SD card detected. Reinsert it and select Refresh");
    if (err == ESP_ERR_NOT_SUPPORTED)
        return json_reply(request, 400, "This card could not be configured as a single FAT32 volume");
    if (err == ESP_ERR_INVALID_STATE)
        return json_reply(request, 500, "Could not remount the formatted SD card. Select Refresh");
    if (err != ESP_OK)
        return json_reply(request, 500, "Could not format the SD card as FAT32");
    return json_reply(request, 200, "SD card formatted as FAT32 and ready to install apps.");
}

static void start_server(void){httpd_ssl_config_t c=HTTPD_SSL_CONFIG_DEFAULT();c.httpd.max_uri_handlers=9;c.httpd.stack_size=16384;c.httpd.recv_wait_timeout=30;c.httpd.send_wait_timeout=10;extern const uint8_t portal_cert_pem_start[] asm("_binary_portal_cert_pem_start");extern const uint8_t portal_cert_pem_end[] asm("_binary_portal_cert_pem_end");extern const uint8_t portal_key_pem_start[] asm("_binary_portal_key_pem_start");extern const uint8_t portal_key_pem_end[] asm("_binary_portal_key_pem_end");c.servercert=portal_cert_pem_start;c.servercert_len=portal_cert_pem_end-portal_cert_pem_start;c.prvtkey_pem=portal_key_pem_start;c.prvtkey_len=portal_key_pem_end-portal_key_pem_start;if(httpd_ssl_start(&s_server,&c)!=ESP_OK){ESP_LOGE(TAG,"HTTPS server failed to start");return;}httpd_uri_t a={.uri="/",.method=HTTP_GET,.handler=root_get};httpd_uri_t b={.uri="/api/upload",.method=HTTP_POST,.handler=upload_post};httpd_uri_t d={.uri="/api/status",.method=HTTP_GET,.handler=status_get};httpd_uri_t l={.uri="/api/apps",.method=HTTP_GET,.handler=apps_get};httpd_uri_t u={.uri="/api/app-update",.method=HTTP_POST,.handler=app_update_post};httpd_uri_t f={.uri="/api/launcher-update",.method=HTTP_POST,.handler=launcher_update_post};httpd_uri_t g={.uri="/api/launcher-update/apply",.method=HTTP_POST,.handler=launcher_apply_post};httpd_register_uri_handler(s_server,&a);httpd_register_uri_handler(s_server,&b);httpd_register_uri_handler(s_server,&d);httpd_register_uri_handler(s_server,&l);httpd_register_uri_handler(s_server,&u);httpd_register_uri_handler(s_server,&f);httpd_register_uri_handler(s_server,&g);httpd_uri_t remove={.uri="/api/app-remove",.method=HTTP_POST,.handler=app_remove_post};httpd_register_uri_handler(s_server,&remove);
    httpd_uri_t format = {.uri="/api/tf-format", .method=HTTP_POST, .handler=format_tf_post};
    httpd_register_uri_handler(s_server, &format);
}
static esp_err_t wifi_start_ap(void)
{
    if (s_wifi_configured) return esp_wifi_start();
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "Initialize network interfaces");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "Create network event loop");

    esp_netif_ip_info_t ip = {0};
    IP4_ADDR(&ip.ip, 192, 168, 168, 1);
    IP4_ADDR(&ip.gw, 192, 168, 168, 1);
    IP4_ADDR(&ip.netmask, 255, 255, 255, 0);
    esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_WIFI_AP();
    base.ip_info = &ip;
    esp_netif_config_t netif_cfg = {
        .base = &base,
        .stack = ESP_NETIF_NETSTACK_DEFAULT_WIFI_AP,
    };
    s_ap = esp_netif_new(&netif_cfg);
    ESP_RETURN_ON_FALSE(s_ap, ESP_ERR_NO_MEM, TAG, "Create AP interface");

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.nvs_enable = 0;
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "Initialize C5 Wi-Fi");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "Select RAM Wi-Fi storage");
    ESP_RETURN_ON_ERROR(esp_netif_attach_wifi_ap(s_ap), TAG, "Attach AP interface");
    ESP_RETURN_ON_ERROR(esp_wifi_set_default_wifi_ap_handlers(), TAG, "Register AP event handlers");

    wifi_config_t wifi = {0};
    memcpy(wifi.ap.ssid, s_ssid, sizeof(s_ssid));
    memcpy(wifi.ap.password, s_password, sizeof(s_password));
    wifi.ap.ssid_len = sizeof(s_ssid) - 1;
    wifi.ap.channel = 6;
    wifi.ap.max_connection = 4;
    wifi.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_AP), TAG, "Select AP mode");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &wifi), TAG, "Set AP configuration");
    s_wifi_configured = true;
    return esp_wifi_start();
}

static void portal_start_task(void *arg)
{
    (void)arg;
    esp_err_t err = wifi_start_ap();
    if (err == ESP_OK) {
        start_server();
        if (!s_server) { esp_wifi_stop(); err = ESP_FAIL; }
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Portal ready: %s at https://%s", s_ssid, s_ip);
        atomic_store(&s_state, PORTAL_ONLINE);
    } else {
        ESP_LOGE(TAG, "Portal unavailable: %s", esp_err_to_name(err));
        atomic_store(&s_state, PORTAL_FAILED);
    }
    vTaskDelete(NULL);
}

bool portal_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    return s_lock != NULL;
}

void portal_enable(void)
{
    if (!app_library_ready(APP_STORE_FLASH) && !app_library_ready(APP_STORE_TF)) return;
    int expected = PORTAL_OFFLINE;
    if (!atomic_compare_exchange_strong(&s_state, &expected, PORTAL_STARTING)) return;
    if (!s_lock || xTaskCreate(portal_start_task, "portal_start", 6144, NULL, 5, NULL) != pdPASS)
        atomic_store(&s_state, PORTAL_FAILED);
}

static void portal_stop_task(void *arg)
{
    (void)arg;
    esp_err_t server_err = httpd_ssl_stop(s_server);
    if (server_err == ESP_OK) s_server = NULL;
    esp_err_t wifi_err = esp_wifi_stop();
    bool ok = server_err == ESP_OK && wifi_err == ESP_OK;
    if (!ok) ESP_LOGW(TAG, "Portal shutdown: HTTPS=%s, Wi-Fi=%s",
                      esp_err_to_name(server_err), esp_err_to_name(wifi_err));
    atomic_store(&s_state, ok ? PORTAL_OFFLINE : PORTAL_FAILED);
    vTaskDelete(NULL);
}

void portal_disable(void)
{
    int expected = PORTAL_ONLINE;
    if (!atomic_compare_exchange_strong(&s_state, &expected, PORTAL_STOPPING)) return;
    if (xTaskCreate(portal_stop_task, "portal_stop", 4096, NULL, 5, NULL) != pdPASS)
        atomic_store(&s_state, PORTAL_ONLINE);
}

portal_state_t portal_state(void)
{
    return atomic_load(&s_state);
}

bool portal_take_storage(void)
{
    return s_lock && xSemaphoreTake(s_lock, 0) == pdTRUE;
}

void portal_release_storage(void)
{
    xSemaphoreGive(s_lock);
}

const char*portal_ssid(void){return s_ssid;}const char*portal_password(void){return s_password;}const char*portal_ip(void){return s_ip;}
uint32_t portal_catalog_generation(void){return atomic_load(&s_catalog_generation);}
void portal_catalog_changed(void){atomic_fetch_add(&s_catalog_generation, 1);}
