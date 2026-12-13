#include "app_library.h"
#include "app_image_storage.h"
#include "direct_store.h"
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "driver/sdmmc_host.h"
#include "ff.h"
#include "diskio_impl.h"
#include "diskio_sdmmc.h"
#include "esp_app_format.h"
#include "esp_heap_caps.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "bootloader_common.h"
#include "mbedtls/sha256.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "sdmmc_cmd.h"

#define FLASH_PATH "/flash/apps"
#define TF_PATH "/sdcard/apps"
#define FLASH_DATA_PATH "/flash/apps/.userdata"
#define TF_DATA_PATH "/sdcard/apps/.userdata"
#define MIN_APP_IMAGE (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t))
#define TF_FILE_LIMIT LONG_MAX
#define TF_CLOCK_KHZ 10000
#define TF_RECOVERY_CLOCK_KHZ 5000
static const char *TAG="app_library";
static bool s_flash_ready;
static atomic_bool s_tf_ready;
static bool s_tf_detected;
static bool s_tf_needs_remount;
static int s_tf_clock_khz = TF_CLOCK_KHZ;
static sd_pwr_ctrl_handle_t s_tf_power;
static sdmmc_card_t *s_card;
static wl_handle_t s_wl=WL_INVALID_HANDLE;
static bool s_meta_ready;

struct app_library_writer {
    uint8_t *image;
    FILE *file;
    app_store_t store;
    size_t size, capacity;
    bool replace_existing;
    bool tf_io_failed;
    bool launcher_update;
    int direct_slot;
    char name[56];
    char expected_project[32];
    char final_path[112];
    char temp_path[120];
    char backup_path[124];
};

static const char *root(app_store_t s){return s==APP_STORE_TF?TF_PATH:FLASH_PATH;}
static const char *data_root(app_store_t s){return s==APP_STORE_TF?TF_DATA_PATH:FLASH_DATA_PATH;}
bool app_library_ready(app_store_t s){return s==APP_STORE_TF?s_tf_ready:s_flash_ready && direct_store_ready();}
static bool valid_name(const char *s);

static void recover_app_update_backups(app_store_t store)
{
    if(!app_library_ready(store))return;
    DIR *d=opendir(root(store));if(!d)return;struct dirent *ent;
    while((ent=readdir(d))){size_t n=strlen(ent->d_name);if(n<9||strcmp(ent->d_name+n-4,".bak"))continue;
        char backup[320],target[120];if(n>59)continue;snprintf(backup,sizeof(backup),"%s/%s",root(store),ent->d_name);
        size_t target_len=n-4;if(target_len>=sizeof(target))continue;memcpy(target,ent->d_name,target_len);target[target_len]=0;
        if(!valid_name(target))continue;
        char final[320];snprintf(final,sizeof(final),"%s/%s",root(store),target);struct stat st;
        if(stat(final,&st)==0)remove(backup);else rename(backup,final);
    }
    rewinddir(d);
    while ((ent = readdir(d))) {
        size_t length = strlen(ent->d_name);
        if (length < 9 || length > 60 || strcmp(ent->d_name + length - 5, ".part")) continue;
        char name[56];
        size_t name_length = length - 5;
        memcpy(name, ent->d_name, name_length);
        name[name_length] = 0;
        if (!valid_name(name)) continue;
        char path[120];
        snprintf(path, sizeof(path), "%s/%.*s", root(store), (int)length, ent->d_name);
        unlink(path);
    }
    closedir(d);
}

void app_library_init(void)
{
    direct_store_init();
    const esp_partition_t *vp=esp_partition_find_first(ESP_PARTITION_TYPE_DATA,ESP_PARTITION_SUBTYPE_DATA_FAT,"appvault");
    if (vp && (vp->address != DIRECT_POOL_END || vp->size != 0x80000)) vp = NULL;
    uint8_t probe[256];bool blank=false;
    if(vp&&esp_partition_read(vp,0,probe,sizeof(probe))==ESP_OK){blank=true;for(size_t i=0;i<sizeof(probe);i++)if(probe[i]!=0xff){blank=false;break;}}
    esp_vfs_fat_mount_config_t mc={.format_if_mount_failed=blank,.max_files=8,.allocation_unit_size=4096};
    esp_err_t e=vp?esp_vfs_fat_spiflash_mount_rw_wl("/flash","appvault",&mc,&s_wl):ESP_ERR_NOT_FOUND;
    if(e==ESP_OK){mkdir(FLASH_PATH,0777);mkdir(FLASH_DATA_PATH,0777);s_flash_ready=true;}
    else ESP_LOGE(TAG,"Flash vault mount failed: %s",esp_err_to_name(e));
    app_library_probe_tf();
}

static const sdmmc_slot_config_t tf_slot = {
    .clk = 43, .cmd = 44, .d0 = 39, .d1 = 40, .d2 = 41, .d3 = 42,
    .width = 1, .cd = SDMMC_SLOT_NO_CD, .wp = SDMMC_SLOT_NO_WP,
};

static esp_err_t configure_tf_host(sdmmc_host_t *host)
{
    if (!s_tf_power) {
        const sd_pwr_ctrl_ldo_config_t ldo = {.ldo_chan_id = 4};
        esp_err_t err = sd_pwr_ctrl_new_on_chip_ldo(&ldo, &s_tf_power);
        if (err != ESP_OK) return err;
    }
    *host = (sdmmc_host_t)SDMMC_HOST_DEFAULT();
    host->slot = SDMMC_HOST_SLOT_0;
    host->flags &= ~(SDMMC_HOST_FLAG_4BIT | SDMMC_HOST_FLAG_8BIT | SDMMC_HOST_FLAG_DDR);
    host->max_freq_khz = s_tf_clock_khz;
    host->pwr_ctrl_handle = s_tf_power;
    return ESP_OK;
}

static void release_tf_power(void)
{
    if (s_tf_power && sd_pwr_ctrl_del_on_chip_ldo(s_tf_power) == ESP_OK)
        s_tf_power = NULL;
}

static esp_err_t unmount_tf(void)
{
    s_tf_ready = false;
    if (!s_card) return ESP_OK;
    esp_err_t err = esp_vfs_fat_sdcard_unmount("/sdcard", s_card);
    s_card = NULL;
    return err;
}

static esp_err_t open_raw_tf(sdmmc_card_t *card)
{
    sdmmc_host_t host;
    esp_err_t err = configure_tf_host(&host);
    if (err != ESP_OK) return err;
    err = sdmmc_host_init();
    if (err != ESP_OK) return err;
    err = sdmmc_host_init_slot(host.slot, &tf_slot);
    if (err == ESP_OK) err = sdmmc_card_init(&host, card);
    if (err != ESP_OK) sdmmc_host_deinit_slot(host.slot);
    return err;
}

static bool ensure_directory(const char *path)
{
    if (mkdir(path, 0777) == 0) return true;
    struct stat st;
    if (errno == EEXIST && stat(path, &st) == 0 && S_ISDIR(st.st_mode)) return true;
    ESP_LOGW(TAG, "Could not prepare %s (errno=%d)", path, errno);
    return false;
}

bool app_library_probe_tf(void)
{
    if (s_card && !s_tf_needs_remount && sdmmc_get_status(s_card) == ESP_OK) {
        s_tf_detected = true;
        return s_tf_ready;
    }
    s_tf_detected = false;
    bool recovering = s_tf_needs_remount;
    if (unmount_tf() != ESP_OK) {
        release_tf_power();
        return false;
    }

    if (recovering) release_tf_power();
    sdmmc_host_t host;
    esp_err_t err = configure_tf_host(&host);
    const esp_vfs_fat_mount_config_t config = {
        .max_files = 8,
        .disk_status_check_enable = true,
    };
    if (err == ESP_OK)
        err = esp_vfs_fat_sdmmc_mount("/sdcard", &host, &tf_slot, &config, &s_card);
    if (err != ESP_OK) {
        sdmmc_card_t card;
        if (open_raw_tf(&card) == ESP_OK) {
            s_tf_detected = true;
            sdmmc_host_deinit_slot(SDMMC_HOST_SLOT_0);
        }
        release_tf_power();
        ESP_LOGW(TAG, "TF %s: %s", s_tf_detected ? "filesystem unavailable" : "unavailable",
                 esp_err_to_name(err));
        return false;
    }

    s_tf_detected = true;
    s_tf_needs_remount = false;
    s_tf_ready = ensure_directory(TF_PATH) && ensure_directory(TF_DATA_PATH);
    if (s_tf_ready) {
        recover_app_update_backups(APP_STORE_TF);
        ESP_LOGI(TAG, "TF card mounted: SDMMC slot 0, 1-bit, %d kHz", s_card->real_freq_khz);
    }
    return s_tf_ready;
}

bool app_library_tf_detected(void)
{
    return s_tf_detected;
}

esp_err_t app_library_format_tf(void)
{
    esp_err_t err = unmount_tf();
    if (err != ESP_OK) return err;
    s_tf_detected = false;
    sdmmc_card_t card;
    err = open_raw_tf(&card);
    if (err != ESP_OK) {
        release_tf_power();
        ESP_LOGW(TAG, "Could not initialize TF for formatting: %s", esp_err_to_name(err));
        return ESP_ERR_NOT_FOUND;
    }

    s_tf_detected = true;
    const size_t work_size = 4096;
    void *work = heap_caps_malloc(work_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (!work) {
        err = ESP_ERR_NO_MEM;
    } else {
        BYTE drive;
        err = ff_diskio_get_drive(&drive);
        if (err == ESP_OK) {
            ff_diskio_register_sdmmc(drive, &card);
            char volume[] = {(char)('0' + drive), ':', 0};
            /* FatFs creates a single partition when FM_SFD is absent. */
            const MKFS_PARM options = {.fmt = FM_FAT32, .n_fat = 2};
            FRESULT result = f_mkfs(volume, &options, work, work_size);
            if (result != FR_OK) {
                ESP_LOGE(TAG, "FAT32 format failed (FatFs %d)", result);
                err = result == FR_MKFS_ABORTED ? ESP_ERR_NOT_SUPPORTED : ESP_FAIL;
            }
            ff_diskio_unregister(drive);
        }
        free(work);
    }
    sdmmc_host_deinit_slot(SDMMC_HOST_SLOT_0);
    bool ready = app_library_probe_tf();
    if (err == ESP_OK && !ready) return ESP_ERR_INVALID_STATE;
    return err;
}

static esp_err_t tf_file_error(int file_errno)
{
    if (file_errno == ENOSPC) return ESP_ERR_NOT_FINISHED;
    if (file_errno == EIO || file_errno == ENODEV || file_errno == ETIMEDOUT) {
        /* End this upload. Remount at a lower clock on the next request
         * before touching files left by the failed transfer. */
        s_tf_needs_remount = true;
        s_tf_clock_khz = TF_RECOVERY_CLOCK_KHZ;
        return ESP_ERR_TIMEOUT;
    }
    return ESP_FAIL;
}

static bool valid_name(const char *s)
{
    size_t n=s?strlen(s):0;if(n<5||n>55||s[0]==' '||strcasecmp(s+n-4,".bin"))return false;
    for(size_t i=0;i<n;i++)if(!((s[i]>='a'&&s[i]<='z')||(s[i]>='A'&&s[i]<='Z')||
        (s[i]>='0'&&s[i]<='9')||s[i]=='-'||s[i]=='_'||s[i]=='.'||s[i]==' '))return false;
    return true;
}

static esp_err_t ensure_meta_nvs(void)
{
    if(s_meta_ready)return ESP_OK;
    esp_err_t e=nvs_flash_init_partition("osp_meta");
    if(e==ESP_OK||e==ESP_ERR_NVS_INVALID_STATE){s_meta_ready=true;return ESP_OK;}
    return e;
}

static esp_err_t metadata_open(nvs_handle_t *h)
{
    esp_err_t e=ensure_meta_nvs();if(e!=ESP_OK)return e;
    return nvs_open_from_partition("osp_meta","app_owner",NVS_READWRITE,h);
}

typedef struct {
    uint8_t store;
    char name[56];
} auto_boot_record_t;

esp_err_t app_library_get_auto_boot(app_record_t *app)
{
    nvs_handle_t handle;
    esp_err_t err = metadata_open(&handle);
    if (err != ESP_OK) return err;
    auto_boot_record_t record = {0};
    size_t length = sizeof(record);
    err = nvs_get_blob(handle, "auto_boot", &record, &length);
    nvs_close(handle);
    if (err != ESP_OK) return err;
    if (length != sizeof(record) || !memchr(record.name, 0, sizeof(record.name)) ||
        record.store > APP_STORE_TF || !valid_name(record.name)) return ESP_ERR_INVALID_RESPONSE;
    *app = (app_record_t){ .store = record.store };
    strlcpy(app->name, record.name, sizeof(app->name));
    return ESP_OK;
}

esp_err_t app_library_set_auto_boot(const app_record_t *app)
{
    if (app && (app->store > APP_STORE_TF || !valid_name(app->name))) return ESP_ERR_INVALID_ARG;
    nvs_handle_t handle;
    esp_err_t err = metadata_open(&handle);
    if (err != ESP_OK) return err;
    if (app) {
        auto_boot_record_t record = { .store = app->store };
        strlcpy(record.name, app->name, sizeof(record.name));
        err = nvs_set_blob(handle, "auto_boot", &record, sizeof(record));
    } else {
        err = nvs_erase_key(handle, "auto_boot");
        if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    }
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

static void app_data_path(char *path,size_t cap,app_store_t store,const char *name)
{
    snprintf(path,cap,"%s/%s.nvs",data_root(store),name);
}

static esp_err_t clear_pending_owner(void)
{
    nvs_handle_t h;esp_err_t e=metadata_open(&h);if(e!=ESP_OK)return e;
    /* Keep the owner fields valid until the pending marker has been cleared. */
    e = nvs_erase_key(h, "pending");
    if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e;
}

static esp_err_t set_pending_owner(app_store_t store,const char *name)
{
    nvs_handle_t h;esp_err_t e=metadata_open(&h);if(e!=ESP_OK)return e;
    e=nvs_set_u8(h,"store",(uint8_t)store);
    if(e==ESP_OK)e=nvs_set_str(h,"name",name);
    if(e==ESP_OK)e=nvs_set_u8(h,"pending",1);
    if(e==ESP_OK)e=nvs_commit(h);
    nvs_close(h);return e;
}

static esp_err_t publish_snapshot(const char *temp, const char *path, const char *backup)
{
    struct stat st;
    if (stat(path, &st) == 0) {
        /* FatFS cannot rename over an existing file. Keep the old snapshot
           until the new one is in place. */
        if (unlink(backup) != 0 && errno != ENOENT) return ESP_FAIL;
        if (rename(path, backup) != 0) return ESP_FAIL;
    } else if (errno != ENOENT) {
        return ESP_FAIL;
    }

    if (rename(temp, path) != 0) {
        int rename_errno = errno;
        /* Preserve the backup if restoring its original name also fails. */
        if (stat(path, &st) != 0 && errno == ENOENT) (void)rename(backup, path);
        errno = rename_errno;
        return ESP_FAIL;
    }
    if (unlink(backup) != 0 && errno != ENOENT)
        ESP_LOGW(TAG, "Could not remove old app snapshot: %s", backup);
    return ESP_OK;
}

static esp_err_t copy_nvs_partition_to_file(const esp_partition_t *part, const char *path)
{
    char temp[192], backup[192];
    snprintf(temp, sizeof(temp), "%s.part", path);
    snprintf(backup, sizeof(backup), "%s.bak", path);
    FILE *file = fopen(temp, "wb");
    if (!file) return ESP_FAIL;
    uint8_t buffer[1024];
    esp_err_t err = ESP_OK;
    for (size_t offset = 0; offset < part->size;) {
        size_t count = part->size - offset;
        if (count > sizeof(buffer)) count = sizeof(buffer);
        err = esp_partition_read(part, offset, buffer, count);
        if (err != ESP_OK) break;
        if (fwrite(buffer, 1, count, file) != count) {
            err = ESP_FAIL;
            break;
        }
        offset += count;
    }
    if (err == ESP_OK && (fflush(file) != 0 || fsync(fileno(file)) != 0)) err = ESP_FAIL;
    if (fclose(file) != 0 && err == ESP_OK) err = ESP_FAIL;
    if (err == ESP_OK) err = publish_snapshot(temp, path, backup);
    if (err != ESP_OK) unlink(temp);
    return err;
}

static esp_err_t restore_app_nvs(app_store_t store, const char *name, const esp_partition_t *part)
{
    char path[176], backup[192];
    app_data_path(path, sizeof(path), store, name);
    const char *snapshot = path;
    struct stat st;
    if (stat(path, &st) != 0) {
        if (errno != ENOENT) return ESP_FAIL;
        snprintf(backup, sizeof(backup), "%s.bak", path);
        if (stat(backup, &st) != 0) {
            if (errno != ENOENT) return ESP_FAIL;
            /* First launch starts with clean per-app NVS. */
            return esp_partition_erase_range(part, 0, part->size);
        }
        snapshot = backup;
    }
    if (!S_ISREG(st.st_mode) || (size_t)st.st_size != part->size) return ESP_ERR_INVALID_SIZE;
    FILE *file = fopen(snapshot, "rb");
    if (!file) return ESP_FAIL;
    esp_err_t err = esp_partition_erase_range(part, 0, part->size);
    uint8_t buffer[1024];
    for (size_t offset = 0; err == ESP_OK && offset < part->size;) {
        size_t count = part->size - offset;
        if (count > sizeof(buffer)) count = sizeof(buffer);
        if (fread(buffer, 1, count, file) != count) {
            err = ESP_FAIL;
            break;
        }
        err = esp_partition_write(part, offset, buffer, count);
        offset += count;
    }
    fclose(file);
    return err;
}

esp_err_t app_library_capture_previous_app_data(void)
{
    nvs_handle_t h;esp_err_t e=metadata_open(&h);if(e!=ESP_OK)return e;
    uint8_t pending=0,store=0;char name[56]={0};
    e=nvs_get_u8(h,"pending",&pending);
    if (e == ESP_ERR_NVS_NOT_FOUND || (e == ESP_OK && !pending)) {
        nvs_close(h);
        return ESP_OK;
    }
    if (e != ESP_OK) {
        nvs_close(h);
        return e;
    }
    e=nvs_get_u8(h,"store",&store);
    size_t name_len=sizeof(name);if(e==ESP_OK)e=nvs_get_str(h,"name",name,&name_len);
    nvs_close(h);if(e!=ESP_OK||store>APP_STORE_TF||!valid_name(name))return ESP_ERR_INVALID_STATE;
    app_store_t owner=(app_store_t)store;
    if(!app_library_ready(owner))return ESP_ERR_NOT_FOUND;
    const esp_partition_t *part=esp_partition_find_first(ESP_PARTITION_TYPE_DATA,ESP_PARTITION_SUBTYPE_DATA_NVS,"nvs");
    if(!part)return ESP_ERR_NOT_FOUND;
    char path[176];app_data_path(path,sizeof(path),owner,name);
    e = copy_nvs_partition_to_file(part, path);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "Could not save settings for %s on %s: %s",
                 name, owner == APP_STORE_TF ? "SD card" : "internal flash", esp_err_to_name(e));
        return e;
    }
    e = clear_pending_owner();
    if (e == ESP_OK) ESP_LOGI(TAG, "Saved app settings for %s", name);
    return e;
}

size_t app_library_list(app_record_t **out)
{
    if(!out)return 0;
    *out=NULL;
    size_t count = 0, capacity = DIRECT_SLOT_COUNT;
    app_record_t *rows = calloc(capacity, sizeof(*rows));
    if (!rows) return 0;
    if (app_library_ready(APP_STORE_FLASH)) {
        for (unsigned slot = 0; slot < DIRECT_SLOT_COUNT; slot++) {
            const direct_record_t *record = direct_store_record(slot);
            if (!record) continue;
            strlcpy(rows[count].name, record->name, sizeof(rows[count].name));
            rows[count].size = record->size;
            rows[count++].store = APP_STORE_FLASH;
        }
    }
    if (s_tf_ready) {
        DIR *dir = opendir(TF_PATH);
        if (dir) {
            struct dirent *ent;
            while ((ent = readdir(dir))) {
                if (!valid_name(ent->d_name)) continue;
                char path[112];
                snprintf(path, sizeof(path), "%s/%.*s", TF_PATH, 55, ent->d_name);
                struct stat st;
                if (stat(path, &st) || !S_ISREG(st.st_mode) || st.st_size < (off_t)sizeof(esp_image_header_t))
                    continue;
                if (count == capacity) {
                    capacity *= 2;
                    app_record_t *grown = realloc(rows, capacity * sizeof(*rows));
                    if (!grown) {
                        closedir(dir);
                        free(rows);
                        return 0;
                    }
                    rows = grown;
                }
                strlcpy(rows[count].name, ent->d_name, sizeof(rows[count].name));
                rows[count].size = st.st_size;
                rows[count++].store = APP_STORE_TF;
            }
            closedir(dir);
        }
    }
    *out=rows;return count;
}

bool app_library_space(app_store_t store, uint64_t *total, uint64_t *free_bytes)
{
    if (!app_library_ready(store)) return false;
    if (store == APP_STORE_TF) return esp_vfs_fat_info("/sdcard", total, free_bytes) == ESP_OK;
    if (total) *total = DIRECT_POOL_END - DIRECT_POOL_START;
    if (free_bytes) *free_bytes = direct_store_free();
    return true;
}

size_t app_library_free_bytes(app_store_t store)
{
    uint64_t bytes;
    if (!app_library_space(store, NULL, &bytes)) return 0;
    return bytes > SIZE_MAX ? SIZE_MAX : (size_t)bytes;
}

static bool image_valid(const uint8_t *buf,size_t size)
{
    if(size<24||buf[0]!=ESP_IMAGE_HEADER_MAGIC||buf[1]==0||buf[1]>16||buf[12]!=0x12||buf[13]!=0)return false;
    size_t pos=sizeof(esp_image_header_t);uint8_t checksum=0xef;
    for(unsigned i=0;i<buf[1];i++){
        if(pos+sizeof(esp_image_segment_header_t)>size)return false;
        esp_image_segment_header_t sh;memcpy(&sh,buf+pos,sizeof(sh));pos+=sizeof(sh);
        if(!sh.data_len||sh.data_len>size-pos)return false;
        for(size_t j=0;j<sh.data_len;j++)checksum^=buf[pos+j];
        pos+=sh.data_len;
    }
    size_t at=((pos+16u)&~(size_t)15u)-1u;
    if(at>=size||buf[at]!=checksum)return false;
    if(buf[23]&1u){uint8_t hash[32];if(at+33u>size||mbedtls_sha256(buf,at+1,hash,0)!=0||memcmp(hash,buf+at+1,32))return false;}
    return true;
}

static bool image_app_desc(const uint8_t *image,size_t size,esp_app_desc_t *desc)
{
    size_t offset=sizeof(esp_image_header_t)+sizeof(esp_image_segment_header_t);
    if(!image||!desc||size<offset+sizeof(*desc))return false;
    memcpy(desc,image+offset,sizeof(*desc));return desc->magic_word==ESP_APP_DESC_MAGIC_WORD;
}

/* A bootloader also starts with an ESP32-P4 image header. Require a complete
   app descriptor in segment zero before inspecting revision fields. */
static esp_err_t check_app_header(const uint8_t *image, size_t size, esp_app_desc_t *desc)
{
    esp_image_header_t header;
    esp_image_segment_header_t segment;
    if (!image_app_desc(image, size, desc)) return ESP_ERR_INVALID_RESPONSE;
    memcpy(&header, image, sizeof(header));
    memcpy(&segment, image + sizeof(header), sizeof(segment));
    if (header.magic != ESP_IMAGE_HEADER_MAGIC || header.chip_id != ESP_CHIP_ID_ESP32P4 ||
        !header.segment_count || header.segment_count > 16 || segment.data_len < sizeof(*desc) ||
        !memchr(desc->project_name, 0, sizeof(desc->project_name)) ||
        !memchr(desc->version, 0, sizeof(desc->version)))
        return ESP_ERR_INVALID_RESPONSE;
    if (bootloader_common_check_chip_validity(&header, ESP_IMAGE_APPLICATION) != ESP_OK ||
        bootloader_common_check_efuse_blk_validity(desc->min_efuse_blk_rev_full,
                                                  desc->max_efuse_blk_rev_full) != ESP_OK)
        return ESP_ERR_INVALID_VERSION;
    return ESP_OK;
}

static uint8_t *allocate_image(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static esp_err_t read_app_image(const char *path, uint8_t **image, size_t *size, bool *packed)
{
    *image = NULL;
    FILE *file = fopen(path, "rb");
    if (!file) return ESP_ERR_NOT_FOUND;

    uint8_t header[BSVV_PACKED_HEADER_SIZE];
    long length = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    if (length > (long)(DIRECT_POOL_END - DIRECT_POOL_START)) {
        fclose(file);
        return ESP_ERR_INVALID_SIZE;
    }
    if (length < 24 || fseek(file, 0, SEEK_SET) ||
        fread(header, 1, sizeof(header), file) != sizeof(header) || fseek(file, 0, SEEK_SET)) {
        fclose(file);
        return ESP_ERR_INVALID_SIZE;
    }
    *packed = bsvv_image_is_packed(header, sizeof(header));
    uint8_t *stored = allocate_image(length);
    if (!stored) {
        fclose(file);
        return ESP_ERR_NO_MEM;
    }
    bool read_ok = fread(stored, 1, length, file) == (size_t)length;
    fclose(file);

    esp_err_t err = ESP_ERR_INVALID_RESPONSE;
    if (!read_ok) goto free_stored;
    if (!*packed) {
        *image = stored;
        *size = length;
        return ESP_OK;
    }

    size_t raw_size = bsvv_image_unpacked_size(header, sizeof(header));
    if (!raw_size || raw_size <= (size_t)length) goto free_stored;
    uint8_t *raw = allocate_image(raw_size);
    if (!raw) {
        err = ESP_ERR_NO_MEM;
        goto free_stored;
    }
    if (bsvv_image_unpack(stored, length, raw, raw_size)) {
        *image = raw;
        *size = raw_size;
        err = ESP_OK;
    } else {
        free(raw);
    }

free_stored:
    free(stored);
    return err;
}

typedef struct {
    size_t offset;
    size_t size;
} sd_image_t;

static bool read_at(FILE *file, size_t offset, void *buffer, size_t size)
{
    return fseek(file, (long)offset, SEEK_SET) == 0 && fread(buffer, 1, size, file) == size;
}

/* Measure the executable in an app partition. A merged BIN may contain a
 * full partition's padding and unrelated data after the image. */
static size_t measure_sd_image(FILE *file, sd_image_t image, esp_app_desc_t *desc)
{
    uint8_t header[MIN_APP_IMAGE];
    if (image.size < sizeof(header) || !read_at(file, image.offset, header, sizeof(header)))
        return 0;
    esp_err_t err = check_app_header(header, sizeof(header), desc);
    if (err != ESP_OK && err != ESP_ERR_INVALID_VERSION) return 0;
    size_t pos = sizeof(esp_image_header_t);
    for (unsigned i = 0; i < header[1]; ++i) {
        esp_image_segment_header_t segment;
        if (image.size - pos < sizeof(segment) ||
            !read_at(file, image.offset + pos, &segment, sizeof(segment))) return 0;
        pos += sizeof(segment);
        if (!segment.data_len || segment.data_len > image.size - pos) return 0;
        pos += segment.data_len;
    }
    size_t footer = 16 - pos % 16 + ((header[23] & 1u) ? 32 : 0);
    return footer <= image.size - pos ? pos + footer : 0;
}

static esp_err_t locate_sd_image(FILE *file, size_t size, sd_image_t *image, esp_app_desc_t *desc)
{
    sd_image_t raw = {.size = size};
    if (measure_sd_image(file, raw, desc)) {
        *image = raw;
        return ESP_OK;
    }

    /* The offsets match the portal's supported ESP32-P4 merged exports. */
    const uint32_t bases[] = {0, 0x2000};
    const uint32_t tables[] = {0x8000, 0x10000};
    unsigned best_priority = UINT_MAX;
    bool ambiguous = false;
    esp_app_desc_t best_desc;
    for (unsigned b = 0; b < sizeof(bases) / sizeof(*bases); ++b) {
        for (unsigned t = 0; t < sizeof(tables) / sizeof(*tables); ++t) {
            size_t start = tables[t] - bases[b];
            uint8_t table[0xc00];
            if (start > size || size - start < sizeof(table) ||
                !read_at(file, start, table, sizeof(table))) continue;
            size_t end = 0;
            while (end < sizeof(table) && table[end] == 0xaa && table[end + 1] == 0x50)
                end += 32;
            if (end == sizeof(table) ||
                !((table[end] == 0xff && table[end + 1] == 0xff) ||
                  (table[end] == 0xeb && table[end + 1] == 0xeb))) continue;
            for (size_t i = 0; i < end; i += 32) {
                unsigned priority = table[i + 3];
                if (table[i + 2] || (priority && (priority < 0x10 || priority > 0x1f)) ||
                    priority > best_priority) continue;
                uint32_t address, capacity;
                memcpy(&address, table + i + 4, sizeof(address));
                memcpy(&capacity, table + i + 8, sizeof(capacity));
                if (address <= tables[t] || address % DIRECT_ALIGNMENT) continue;
                size_t offset = address - bases[b];
                if (offset >= size) continue;
                sd_image_t candidate = {
                    .offset = offset,
                    .size = capacity < size - offset ? capacity : size - offset,
                };
                esp_app_desc_t candidate_desc;
                candidate.size = measure_sd_image(file, candidate, &candidate_desc);
                if (!candidate.size) continue;
                if (priority == best_priority) {
                    if (candidate.offset != image->offset) ambiguous = true;
                    continue;
                }
                *image = candidate;
                best_desc = candidate_desc;
                best_priority = priority;
                ambiguous = false;
            }
        }
    }
    if (best_priority == UINT_MAX || ambiguous) return ESP_ERR_INVALID_RESPONSE;
    *desc = best_desc;
    return ESP_OK;
}

/* Validate only the bytes selected for execution. For app-only files this
 * also preserves and hashes any signature or padding after the ESP hash. */
static esp_err_t validate_sd_image(FILE *file, sd_image_t image, esp_app_desc_t *desc,
                                   uint8_t digest[32], app_boot_progress_t progress)
{
    uint8_t header[MIN_APP_IMAGE];
    if (!read_at(file, image.offset, header, sizeof(header))) return ESP_FAIL;
    esp_err_t err = check_app_header(header, sizeof(header), desc);
    if (err != ESP_OK) return err;
    if (fseek(file, (long)image.offset, SEEK_SET)) return ESP_FAIL;

    const size_t chunk_size = 4096;
    uint8_t *buffer = malloc(chunk_size);
    if (!buffer) return ESP_ERR_NO_MEM;
    mbedtls_sha256_context image_hash, file_hash;
    mbedtls_sha256_init(&image_hash);
    mbedtls_sha256_init(&file_hash);
    err = ESP_FAIL;
    if (mbedtls_sha256_starts(&image_hash, 0) || mbedtls_sha256_starts(&file_hash, 0))
        goto done;

    size_t pos = sizeof(esp_image_header_t);
    if (fread(buffer, 1, pos, file) != pos ||
        mbedtls_sha256_update(&image_hash, buffer, pos) ||
        mbedtls_sha256_update(&file_hash, buffer, pos)) goto done;

    uint8_t checksum = 0xef;
    for (unsigned i = 0; i < header[1]; ++i) {
        esp_image_segment_header_t segment;
        err = ESP_ERR_INVALID_RESPONSE;
        if (image.size - pos < sizeof(segment) || fread(&segment, 1, sizeof(segment), file) != sizeof(segment))
            goto done;
        pos += sizeof(segment);
        if (!segment.data_len || segment.data_len > image.size - pos) goto done;
        err = ESP_FAIL;
        if (mbedtls_sha256_update(&image_hash, (const uint8_t *)&segment, sizeof(segment)) ||
            mbedtls_sha256_update(&file_hash, (const uint8_t *)&segment, sizeof(segment))) goto done;
        for (size_t remaining = segment.data_len; remaining;) {
            size_t count = remaining < chunk_size ? remaining : chunk_size;
            if (fread(buffer, 1, count, file) != count ||
                mbedtls_sha256_update(&image_hash, buffer, count) ||
                mbedtls_sha256_update(&file_hash, buffer, count)) goto done;
            for (size_t j = 0; j < count; ++j) checksum ^= buffer[j];
            remaining -= count;
            pos += count;
            if (progress) progress(BOOT_READING, 5 + (uint64_t)pos * 33 / image.size);
            taskYIELD();
        }
    }
    size_t footer = 16 - pos % 16;
    bool has_hash = (header[23] & 1u) != 0;
    err = ESP_ERR_INVALID_RESPONSE;
    if (image.size - pos < footer + (has_hash ? 32 : 0) ||
        fread(buffer, 1, footer, file) != footer || buffer[footer - 1] != checksum) goto done;
    err = ESP_FAIL;
    if (mbedtls_sha256_update(&file_hash, buffer, footer)) goto done;
    pos += footer;
    if (has_hash) {
        uint8_t image_digest[32];
        if (mbedtls_sha256_update(&image_hash, buffer, footer) ||
            mbedtls_sha256_finish(&image_hash, image_digest) ||
            fread(buffer, 1, sizeof(image_digest), file) != sizeof(image_digest)) goto done;
        if (memcmp(image_digest, buffer, sizeof(image_digest))) {
            err = ESP_ERR_INVALID_RESPONSE;
            goto done;
        }
        if (mbedtls_sha256_update(&file_hash, buffer, sizeof(image_digest))) goto done;
        pos += sizeof(image_digest);
    }
    while (pos < image.size) {
        size_t count = image.size - pos < chunk_size ? image.size - pos : chunk_size;
        if (fread(buffer, 1, count, file) != count ||
            mbedtls_sha256_update(&file_hash, buffer, count)) goto done;
        pos += count;
        if (progress) progress(BOOT_READING, 5 + (uint64_t)pos * 33 / image.size);
        taskYIELD();
    }
    if (!mbedtls_sha256_finish(&file_hash, digest)) err = ESP_OK;
done:
    mbedtls_sha256_free(&image_hash);
    mbedtls_sha256_free(&file_hash);
    free(buffer);
    return err;
}

static esp_err_t begin_writer(const char *name, app_store_t store, size_t expected,
                               bool replace, bool launcher, app_library_writer_t **out)
{
    if (!out || store > APP_STORE_TF || (!launcher && !valid_name(name)) ||
        (launcher && store != APP_STORE_FLASH)) return ESP_ERR_INVALID_ARG;
    if (!app_library_ready(store)) return ESP_ERR_NOT_FOUND;
    if (expected < MIN_APP_IMAGE) return ESP_ERR_INVALID_SIZE;
    if (store == APP_STORE_TF) {
        if (expected > TF_FILE_LIMIT) return ESP_ERR_INVALID_SIZE;
        uint64_t free_bytes;
        if (!app_library_space(store, NULL, &free_bytes)) {
            esp_err_t err = tf_file_error(errno);
            return err == ESP_ERR_TIMEOUT ? err : ESP_ERR_NOT_FOUND;
        }
        if (expected > free_bytes) return ESP_ERR_NOT_FINISHED;
    } else if (launcher) {
        const esp_partition_t *factory = esp_partition_find_first(
            ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, NULL);
        if (!factory || factory->address != DIRECT_FACTORY_ADDRESS || expected > factory->size)
            return ESP_ERR_INVALID_SIZE;
    } else if (expected > DIRECT_POOL_END - DIRECT_POOL_START) {
        return ESP_ERR_INVALID_SIZE;
    }
    *out = NULL;
    app_library_writer_t *w = calloc(1, sizeof(*w));
    if (!w) return ESP_ERR_NO_MEM;
    w->store = store;
    w->launcher_update = launcher;
    w->replace_existing = replace;
    w->direct_slot = -1;
    if (store == APP_STORE_FLASH) {
        const char *key = launcher ? "launcher-update" : name;
        strlcpy(w->name, key, sizeof(w->name));
        int previous = launcher ? DIRECT_UPDATE_SLOT : direct_store_find(key);
        if (!launcher && (previous >= 0) != replace) {
            free(w);
            return ESP_ERR_INVALID_STATE;
        }
        w->direct_slot = previous >= 0 ? previous : direct_store_available();
        if (w->direct_slot < 0 || (!replace && !launcher && !direct_store_can_fit(expected))) {
            free(w);
            return ESP_ERR_NOT_FINISHED;
        }
    } else {
        snprintf(w->final_path, sizeof(w->final_path), "%s/%s", root(store), name);
        snprintf(w->temp_path, sizeof(w->temp_path), "%s.part", w->final_path);
        snprintf(w->backup_path, sizeof(w->backup_path), "%s.bak", w->final_path);
        struct stat st;
        bool exists = stat(w->final_path, &st) == 0;
        if (!exists && errno != ENOENT) {
            int file_errno = errno;
            ESP_LOGW(TAG, "Could not check TF app %s (errno=%d)", name, file_errno);
            free(w);
            return tf_file_error(file_errno);
        }
        if (exists != replace) {
            free(w);
            return ESP_ERR_INVALID_STATE;
        }
    }
    if (replace) {
        esp_app_desc_t desc;
        esp_err_t err;
        if (w->direct_slot >= 0) {
            uint8_t header[sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) +
                           sizeof(esp_app_desc_t)];
            err = direct_store_read(direct_store_record(w->direct_slot), 0, header, sizeof(header));
            if (err == ESP_OK) err = check_app_header(header, sizeof(header), &desc);
        } else {
            uint8_t header[MIN_APP_IMAGE];
            FILE *old_file = fopen(w->final_path, "rb");
            size_t n = old_file ? fread(header, 1, sizeof(header), old_file) : 0;
            err = ESP_ERR_NOT_FOUND;
            if (old_file) {
                long length = fseek(old_file, 0, SEEK_END) == 0 ? ftell(old_file) : -1;
                sd_image_t image;
                if (length > 0) {
                    err = locate_sd_image(old_file, (size_t)length, &image, &desc);
                    if (err == ESP_OK && !read_at(old_file, image.offset, header, sizeof(header)))
                        err = ESP_FAIL;
                    if (err == ESP_OK) err = check_app_header(header, sizeof(header), &desc);
                }
                fclose(old_file);
            }
            if (bsvv_image_is_packed(header, n)) {
                uint8_t *old;
                size_t size;
                bool packed;
                err = read_app_image(w->final_path, &old, &size, &packed);
                if (err == ESP_OK) err = check_app_header(old, size, &desc);
                free(old);
            }
        }
        if (err != ESP_OK) {
            free(w);
            return err;
        }
        strlcpy(w->expected_project, desc.project_name, sizeof(w->expected_project));
    }
    if (store == APP_STORE_TF) {
        w->file = fopen(w->temp_path, "wb");
        if (!w->file) {
            int file_errno = errno;
            esp_err_t err = tf_file_error(file_errno);
            ESP_LOGW(TAG, "Could not create TF app %s (errno=%d)", name, file_errno);
            free(w);
            return err;
        }
    } else {
        w->image = allocate_image(expected);
        if (!w->image) {
            free(w);
            return ESP_ERR_NO_MEM;
        }
    }
    w->capacity = expected;
    *out = w;
    return ESP_OK;
}

esp_err_t app_library_upload_begin(const char *name, app_store_t store, size_t size, app_library_writer_t **out)
{
    return begin_writer(name, store, size, false, false, out);
}

esp_err_t app_library_update_begin(const char *name, app_store_t store, size_t size, app_library_writer_t **out)
{
    return begin_writer(name, store, size, true, false, out);
}

esp_err_t app_library_launcher_update_begin(size_t size, app_library_writer_t **out)
{
    return begin_writer(NULL, APP_STORE_FLASH, size, false, true, out);
}

esp_err_t app_library_upload_write(app_library_writer_t *w, const void *data, size_t size)
{
    if (!w || !data) return ESP_ERR_INVALID_ARG;
    if (size > w->capacity - w->size) return ESP_ERR_INVALID_SIZE;
    if (w->file) {
        if (fwrite(data, 1, size, w->file) != size) {
            int file_errno = errno;
            ESP_LOGW(TAG, "TF write failed at %u bytes (errno=%d)", (unsigned)w->size, file_errno);
            esp_err_t err = tf_file_error(file_errno);
            w->tf_io_failed = err == ESP_ERR_TIMEOUT;
            return err;
        }
    } else {
        memcpy(w->image + w->size, data, size);
    }
    w->size += size;
    return ESP_OK;
}

void app_library_upload_abort(app_library_writer_t *w)
{
    if (!w) return;
    if (w->file) fclose(w->file);
    if (w->temp_path[0] && !w->tf_io_failed) unlink(w->temp_path);
    free(w->image);
    free(w);
}

esp_err_t app_library_upload_finish(app_library_writer_t *w, size_t expected, char digest_hex[65])
{
    if (!w) return ESP_ERR_INVALID_ARG;
    esp_err_t err = ESP_ERR_INVALID_SIZE;
    if (!digest_hex || w->size != expected || expected != w->capacity) goto done;
    uint8_t digest[32];
    esp_app_desc_t desc;
    if (w->file) {
        bool synced = fflush(w->file) == 0 && fsync(fileno(w->file)) == 0;
        int sync_errno = errno;
        bool closed = fclose(w->file) == 0;
        w->file = NULL;
        if (!synced || !closed) {
            int file_errno = synced ? errno : sync_errno;
            ESP_LOGW(TAG, "Could not flush TF upload (errno=%d)", file_errno);
            err = tf_file_error(file_errno);
            w->tf_io_failed = err == ESP_ERR_TIMEOUT;
            goto done;
        }

        FILE *staged = fopen(w->temp_path, "rb");
        if (!staged) {
            err = tf_file_error(errno);
            w->tf_io_failed = err == ESP_ERR_TIMEOUT;
            goto done;
        }
        sd_image_t image;
        err = locate_sd_image(staged, w->size, &image, &desc);
        if (err == ESP_OK) err = validate_sd_image(staged, image, &desc, digest, NULL);
        if (ferror(staged)) {
            err = tf_file_error(errno);
            w->tf_io_failed = err == ESP_ERR_TIMEOUT;
        }
        fclose(staged);
    } else {
        err = image_valid(w->image, w->size) ? check_app_header(w->image, w->size, &desc)
                                            : ESP_ERR_INVALID_RESPONSE;
        if (err == ESP_OK && mbedtls_sha256(w->image, w->size, digest, 0)) err = ESP_FAIL;
    }
    if (err != ESP_OK) goto done;
    if (w->launcher_update) {
        const esp_partition_t *factory = esp_partition_find_first(
            ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, NULL);
        if (!factory || w->size > factory->size || strcmp(desc.project_name, DIRECT_LAUNCHER_PROJECT) != 0) {
            err = ESP_ERR_INVALID_RESPONSE;
            goto done;
        }
    } else if (w->replace_existing && strcmp(desc.project_name, w->expected_project) != 0) {
        err = ESP_ERR_INVALID_RESPONSE;
        goto done;
    }

    for (unsigned i = 0; i < sizeof(digest); i++) snprintf(digest_hex + 2 * i, 3, "%02x", digest[i]);
    if (w->direct_slot >= 0) {
        if (w->launcher_update) {
            err = direct_store_clear_recovery();
            if (err != ESP_OK) goto done;
        }
        err = direct_store_write(w->direct_slot, w->name, w->image, w->size, digest, NULL, NULL);
    } else {
        err = publish_snapshot(w->temp_path, w->final_path, w->backup_path);
        if (err != ESP_OK) {
            int file_errno = errno;
            ESP_LOGW(TAG, "Could not publish TF upload (errno=%d)", file_errno);
            err = tf_file_error(file_errno);
            w->tf_io_failed = err == ESP_ERR_TIMEOUT;
        }
    }
done:
    app_library_upload_abort(w);
    return err;
}

bool app_library_launcher_update_pending(void)
{
    return direct_store_record(DIRECT_UPDATE_SLOT) != NULL;
}

void app_library_cleanup_applied_launcher_update(void)
{
    const direct_record_t *record = direct_store_record(DIRECT_UPDATE_SLOT);
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!record || !running || running->subtype != ESP_PARTITION_SUBTYPE_APP_FACTORY) return;

    esp_app_desc_t staged;
    size_t desc_offset = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t);
    if (direct_store_read(record, desc_offset, &staged, sizeof(staged)) == ESP_OK &&
        staged.magic_word == ESP_APP_DESC_MAGIC_WORD &&
        strncmp(staged.project_name, DIRECT_LAUNCHER_PROJECT, sizeof(staged.project_name)) != 0) {
        if (direct_store_clear_recovery() == ESP_OK && direct_store_remove(DIRECT_UPDATE_SLOT) == ESP_OK)
            ESP_LOGI(TAG, "Released a staged update from the previous flash layout");
        return;
    }

    esp_partition_pos_t pos = {.offset = running->address, .size = running->size};
    esp_image_metadata_t verified = {0};
    if (esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &pos, &verified) != ESP_OK ||
        verified.image_len != record->size) return;
    const void *image;
    esp_partition_mmap_handle_t map;
    if (esp_partition_mmap(running, 0, record->size, ESP_PARTITION_MMAP_DATA, &image, &map) != ESP_OK)
        return;
    uint8_t digest[32];
    bool matches = mbedtls_sha256(image, record->size, digest, 0) == 0 &&
                   !memcmp(digest, record->digest, sizeof(digest));
    esp_partition_munmap(map);
    if (matches && direct_store_clear_recovery() == ESP_OK &&
        direct_store_remove(DIRECT_UPDATE_SLOT) == ESP_OK)
        ESP_LOGI(TAG, "Released the verified launcher update extent");
}

static int compare_versions(const char *a,const char *b)
{
    for(int i=0;i<4;i++){
        char *ae,*be;unsigned long av=strtoul(a,&ae,10),bv=strtoul(b,&be,10);
        if(av!=bv)return av>bv?1:-1;
        a=*ae=='.'?ae+1:ae;b=*be=='.'?be+1:be;
        if(!*a&&!*b)return 0;
    }
    return 0;
}

static void arm_launch(const direct_record_t *record)
{
    osptek_handoff_t ticket = osptek_handoff_make(0, record->size, record->address);
    rtc_retain_mem_t *retained = bootloader_common_get_rtc_retain_mem();
    memcpy(retained->custom, &ticket, sizeof(ticket));
}

esp_err_t app_library_stage_launcher_update(void)
{
    const direct_record_t *record = direct_store_record(DIRECT_UPDATE_SLOT);
    if (!record) return ESP_ERR_NOT_FOUND;
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!running || running->subtype != ESP_PARTITION_SUBTYPE_APP_FACTORY)
        return ESP_ERR_INVALID_STATE;
    uint8_t header[sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t)];
    esp_app_desc_t desc;
    esp_err_t err = direct_store_read(record, 0, header, sizeof(header));
    if (err == ESP_OK) err = check_app_header(header, sizeof(header), &desc);
    if (err != ESP_OK) return err;
    if (record->size > running->size || strcmp(desc.project_name, DIRECT_LAUNCHER_PROJECT) ||
        compare_versions(desc.version, esp_app_get_description()->version) <= 0)
        return ESP_ERR_INVALID_VERSION;
    err = direct_store_verify(record);
    if (err == ESP_OK) err = direct_store_arm_recovery(record);
    if (err == ESP_OK) arm_launch(record);
    return err;
}

esp_err_t app_library_repair_launcher_factory(void)
{
    const esp_partition_t *running=esp_ota_get_running_partition();
    if(!running||running->subtype!=ESP_PARTITION_SUBTYPE_APP_OTA_0||
       strcmp(esp_app_get_description()->project_name,DIRECT_LAUNCHER_PROJECT)!=0)return ESP_OK;
    const esp_partition_t *factory=esp_partition_find_first(ESP_PARTITION_TYPE_APP,ESP_PARTITION_SUBTYPE_APP_FACTORY,NULL);
    if(!factory)return ESP_ERR_NOT_FOUND;
    const esp_partition_t *repair = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "app_repair");
    direct_recovery_t marker;
    if (!repair || repair->address != DIRECT_RECOVERY_ADDRESS ||
        esp_partition_read(repair, 0, &marker, sizeof(marker)) != ESP_OK ||
        marker.magic != DIRECT_RECOVERY_MAGIC || marker.address != running->address ||
        !direct_range(marker.address, marker.size) || direct_extent(marker.size) != running->size ||
        marker.checksum != direct_checksum(&marker, offsetof(direct_recovery_t, checksum)))
        return ESP_ERR_INVALID_STATE;
    esp_partition_pos_t src={.offset=running->address,.size=running->size};esp_image_metadata_t image={0};
    if(esp_image_verify(ESP_IMAGE_VERIFY,&src,&image)!=ESP_OK||image.image_len>factory->size)return ESP_ERR_INVALID_RESPONSE;
    /* Preserve a verified matching factory copy if recovery was entered anyway. */
    uint8_t factory_digest[32], staged_digest[32];
    if (esp_partition_get_sha256(factory, factory_digest) == ESP_OK &&
        esp_partition_get_sha256(running, staged_digest) == ESP_OK &&
        memcmp(factory_digest, staged_digest, sizeof(staged_digest)) == 0)
        return ESP_OK;
    size_t erase_size = (image.image_len + 4095u) & ~4095u;
    esp_err_t e = esp_partition_erase_range(factory, 0, erase_size);
    if (e != ESP_OK) return e;
    uint8_t chunk[1024];
    for(size_t off=0;off<image.image_len;off+=sizeof(chunk)){
        size_t n=image.image_len-off;if(n>sizeof(chunk))n=sizeof(chunk);
        e=esp_partition_read(running,off,chunk,n);if(e!=ESP_OK)return e;
        e=esp_partition_write(factory,off,chunk,n);if(e!=ESP_OK)return e;
    }
    esp_partition_pos_t dst={.offset=factory->address,.size=factory->size};esp_image_metadata_t check={0};
    return esp_image_verify(ESP_IMAGE_VERIFY,&dst,&check);
}

esp_err_t app_library_save(const char *name,app_store_t store,const uint8_t *data,size_t size)
{
    if(!data)return ESP_ERR_INVALID_ARG;
    app_library_writer_t *w=NULL;esp_err_t e=app_library_upload_begin(name,store,size,&w);if(e!=ESP_OK)return e;
    e=app_library_upload_write(w,data,size);if(e!=ESP_OK){app_library_upload_abort(w);return e;}
    char digest[65];return app_library_upload_finish(w,size,digest);
}

esp_err_t app_library_remove(const app_record_t *app)
{
    if(!app||!valid_name(app->name)||!app_library_ready(app->store))return ESP_ERR_INVALID_ARG;
    if (app->store == APP_STORE_FLASH) {
        int slot = direct_store_find(app->name);
        if (slot < 0) return ESP_ERR_NOT_FOUND;
        esp_err_t err = direct_store_remove(slot);
        if (err != ESP_OK) return err;
    } else {
        char path[112];
        snprintf(path, sizeof(path), "%s/%s", root(app->store), app->name);
        if (remove(path) != 0) return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
        const direct_record_t *cached = direct_store_record(DIRECT_CACHE_SLOT);
        if (cached && !strcasecmp(cached->name, app->name)) direct_store_remove(DIRECT_CACHE_SLOT);
    }
    app_record_t saved = {0};
    if (app_library_get_auto_boot(&saved) == ESP_OK &&
        saved.store == app->store && !strcasecmp(saved.name, app->name)) {
        esp_err_t err = app_library_set_auto_boot(NULL);
        if (err != ESP_OK) ESP_LOGW(TAG, "Could not clear auto boot: %s", esp_err_to_name(err));
    }
    char data_path[176], sidecar[192];
    app_data_path(data_path, sizeof(data_path), app->store, app->name);
    unlink(data_path);
    snprintf(sidecar, sizeof(sidecar), "%s.bak", data_path);
    unlink(sidecar);
    snprintf(sidecar, sizeof(sidecar), "%s.part", data_path);
    unlink(sidecar);
    return ESP_OK;
}

static void report_flash_write(void *context, size_t written, size_t size)
{
    app_boot_progress_t report = *(app_boot_progress_t *)context;
    if (!written) report(BOOT_ERASING, 40);
    else if (written == size) report(BOOT_VERIFYING, 90);
    else report(BOOT_WRITING, 42 + (uint64_t)written * 46 / size);
}

static esp_err_t cache_packed_sd_app(const char *path, const char *name, app_boot_progress_t progress)
{
    uint8_t *image;
    size_t size;
    bool packed;
    if (progress) progress(BOOT_READING, 5);
    esp_err_t err = read_app_image(path, &image, &size, &packed);
    if (err != ESP_OK) return err;
    esp_app_desc_t desc;
    err = image_valid(image, size) ? check_app_header(image, size, &desc) : ESP_ERR_INVALID_RESPONSE;
    uint8_t digest[32];
    if (err == ESP_OK && mbedtls_sha256(image, size, digest, 0) != 0) err = ESP_FAIL;
    if (err == ESP_OK)
        err = direct_store_write(DIRECT_CACHE_SLOT, name, image, size, digest,
                                 progress ? report_flash_write : NULL, &progress);
    free(image);
    return err;
}

static esp_err_t read_sd_stream(void *context, void *buffer, size_t size)
{
    return fread(buffer, 1, size, context) == size ? ESP_OK : ESP_FAIL;
}

static esp_err_t cache_sd_app(const app_record_t *app, app_boot_progress_t progress)
{
    char path[112];
    snprintf(path, sizeof(path), "%s/%s", TF_PATH, app->name);
    FILE *file = fopen(path, "rb");
    if (!file) return ESP_ERR_NOT_FOUND;
    uint8_t header[BSVV_PACKED_HEADER_SIZE];
    if (fread(header, 1, sizeof(header), file) != sizeof(header)) {
        fclose(file);
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (bsvv_image_is_packed(header, sizeof(header))) {
        fclose(file);
        return cache_packed_sd_app(path, app->name, progress);
    }
    long length = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    sd_image_t image;
    esp_app_desc_t desc;
    esp_err_t err = length > 0 ? locate_sd_image(file, (size_t)length, &image, &desc)
                               : ESP_ERR_INVALID_RESPONSE;
    if (err == ESP_OK && image.size > DIRECT_POOL_END - DIRECT_POOL_START) err = ESP_ERR_INVALID_SIZE;
    if (err == ESP_OK && !direct_store_can_fit(image.size)) err = ESP_ERR_NOT_FINISHED;
    uint8_t digest[32];
    if (progress) progress(BOOT_READING, 5);
    if (err == ESP_OK) err = validate_sd_image(file, image, &desc, digest, progress);
    if (err == ESP_OK && fseek(file, (long)image.offset, SEEK_SET)) err = ESP_FAIL;
    if (err == ESP_OK)
        err = direct_store_write_stream(DIRECT_CACHE_SLOT, app->name, read_sd_stream, file,
                                        image.size, digest, progress ? report_flash_write : NULL, &progress);
    fclose(file);
    return err;
}

esp_err_t app_library_prepare_boot(const app_record_t *app, app_boot_progress_t progress)
{
    if (!app || !valid_name(app->name) || !app_library_ready(app->store))
        return ESP_ERR_INVALID_ARG;
    if (!app_library_ready(APP_STORE_FLASH)) return ESP_ERR_INVALID_STATE;
    int64_t started = esp_timer_get_time();
    int slot = direct_store_find(app->name);
    esp_err_t err;
    if (app->store == APP_STORE_TF) {
        err = cache_sd_app(app, progress);
        if (err != ESP_OK) return err;
        slot = DIRECT_CACHE_SLOT;
    }
    if (slot < 0) return ESP_ERR_NOT_FOUND;
    const direct_record_t *record = direct_store_record(slot);
    if (progress) progress(BOOT_VERIFYING, 90);
    err = direct_store_verify(record);
    if (err != ESP_OK) return err;
    int64_t settings = esp_timer_get_time();
    const esp_partition_t *nvs = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, "nvs");
    if (!nvs) return ESP_ERR_NOT_FOUND;
    if (progress) progress(BOOT_RESTORING, 96);
    err = restore_app_nvs(app->store, app->name, nvs);
    if (err == ESP_OK) err = set_pending_owner(app->store, app->name);
    if (err != ESP_OK) return err;
    ESP_LOGI(TAG, "Launch timing: %s flash=0x%lx verify=%lld ms settings=%lld ms",
             record->name, (unsigned long)record->address, (long long)((settings - started) / 1000),
             (long long)((esp_timer_get_time() - settings) / 1000));
    arm_launch(record);
    if (progress) progress(BOOT_STARTING, 100);
    return ESP_OK;
}
