#include "launcher_pin.h"

#include <string.h>
#include "esp_random.h"
#include "mbedtls/pkcs5.h"
#include "mbedtls/platform_util.h"
#include "nvs.h"
#include "nvs_flash.h"

enum { PIN_RECORD_VERSION = 1, PIN_ITERATIONS = 20000 };

typedef struct {
    uint8_t version;
    uint8_t failures;
    uint8_t salt[16];
    uint8_t digest[32];
} pin_record_t;

static pin_record_t record;

static esp_err_t write_record(const pin_record_t *next)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open_from_partition("osp_meta", "launcher_pin", NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = next->version ? nvs_set_blob(handle, "pin", next, sizeof(*next))
                        : nvs_erase_key(handle, "pin");
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err == ESP_OK) record = *next;
    return err;
}

esp_err_t launcher_pin_init(void)
{
    esp_err_t err = nvs_flash_init_partition("osp_meta");
    if (err != ESP_OK) return err;
    nvs_handle_t handle;
    err = nvs_open_from_partition("osp_meta", "launcher_pin", NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    size_t size = sizeof(record);
    err = nvs_get_blob(handle, "pin", &record, &size);
    nvs_close(handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    if (size != sizeof(record) || record.version != PIN_RECORD_VERSION ||
        record.failures > PIN_MAX_ATTEMPTS) return ESP_ERR_INVALID_STATE;
    return ESP_OK;
}

bool launcher_pin_enabled(void)
{
    return record.version == PIN_RECORD_VERSION;
}

bool launcher_pin_valid(const char *pin)
{
    size_t count = strlen(pin);
    return count >= PIN_MIN_DIGITS && count <= PIN_MAX_DIGITS && strspn(pin, "0123456789") == count;
}

uint8_t launcher_pin_failures(void)
{
    return record.failures;
}

static esp_err_t derive(const char *pin, const pin_record_t *settings, uint8_t digest[32])
{
    return mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, (const uint8_t *)pin, strlen(pin),
                                      settings->salt, sizeof(settings->salt), PIN_ITERATIONS,
                                      sizeof(settings->digest), digest) == 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t launcher_pin_check(const char *pin, bool *matches)
{
    *matches = false;
    if (!launcher_pin_enabled() || !launcher_pin_valid(pin)) return ESP_ERR_INVALID_ARG;
    uint8_t digest[32];
    esp_err_t err = derive(pin, &record, digest);
    volatile uint8_t difference = 0;
    if (err == ESP_OK) {
        for (size_t i = 0; i < sizeof(digest); ++i) difference |= record.digest[i] ^ digest[i];
    }
    mbedtls_platform_zeroize(digest, sizeof(digest));
    if (err != ESP_OK) return err;

    pin_record_t next = record;
    if (!difference) next.failures = 0;
    else if (next.failures < PIN_MAX_ATTEMPTS) ++next.failures;
    if (next.failures != record.failures) err = write_record(&next);
    *matches = err == ESP_OK && !difference;
    return err;
}

esp_err_t launcher_pin_set(const char *pin)
{
    if (!launcher_pin_valid(pin)) return ESP_ERR_INVALID_ARG;
    pin_record_t next = {.version = PIN_RECORD_VERSION};
    esp_fill_random(next.salt, sizeof(next.salt));
    esp_err_t err = derive(pin, &next, next.digest);
    if (err == ESP_OK) err = write_record(&next);
    mbedtls_platform_zeroize(&next, sizeof(next));
    return err;
}

esp_err_t launcher_pin_disable(void)
{
    return write_record(&(pin_record_t){0});
}
