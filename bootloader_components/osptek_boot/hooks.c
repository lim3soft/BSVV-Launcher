#include <string.h>
#include "bootloader_common.h"
#include "bootloader_utility.h"
#include "bootloader_flash_priv.h"
#include "esp_app_desc.h"
#include "esp_image_format.h"
#include "esp_flash_partitions.h"
#include "esp_rom_md5.h"
#include "sdkconfig.h"
#include "direct_layout.h"
#include "esp_rom_gpio.h"
#include "esp_rom_sys.h"
#include "hal/gpio_ll.h"
#include "soc/gpio_sig_map.h"
#include "soc/reset_reasons.h"
#include "osptek_handoff.h"

#define BACKLIGHT_GPIO 6

void bootloader_hooks_include(void) {}

void bootloader_before_init(void)
{
    /* The KSDIY backlight is active high. Hold it off through panel startup. */
    gpio_ll_set_level(&GPIO, BACKLIGHT_GPIO, 0);
    esp_rom_gpio_pad_select_gpio(BACKLIGHT_GPIO);
    esp_rom_gpio_connect_out_signal(BACKLIGHT_GPIO, SIG_GPIO_OUT_IDX, false, false);
    gpio_ll_output_enable(&GPIO, BACKLIGHT_GPIO);
}

static bool is_launcher(const esp_partition_pos_t *part)
{
    if (!part->size) return false;
    _Alignas(4) esp_image_header_t header;
    _Alignas(4) esp_image_segment_header_t segment;
    _Alignas(4) esp_app_desc_t desc;
    uint32_t offset = part->offset;
    if (bootloader_flash_read(offset, &header, sizeof(header), true) != ESP_OK ||
        header.magic != ESP_IMAGE_HEADER_MAGIC) return false;
    offset += sizeof(header);
    if (bootloader_flash_read(offset, &segment, sizeof(segment), true) != ESP_OK ||
        segment.data_len < sizeof(desc)) return false;
    offset += sizeof(segment);
    return bootloader_flash_read(offset, &desc, sizeof(desc), true) == ESP_OK &&
           desc.magic_word == ESP_APP_DESC_MAGIC_WORD &&
           strncmp(desc.project_name, DIRECT_LAUNCHER_PROJECT, sizeof(desc.project_name)) == 0;
}

_Alignas(4) static uint8_t desired[ESP_PARTITION_TABLE_MAX_LEN], current[ESP_PARTITION_TABLE_MAX_LEN];
static unsigned count;

static void entry(uint8_t type, uint8_t subtype, uint32_t offset, uint32_t size, const char *label)
{
    esp_partition_info_t *item = (esp_partition_info_t *)desired + count++;
    memset(item, 0, sizeof(*item));
    item->magic = ESP_PARTITION_MAGIC;
    item->type = type;
    item->subtype = subtype;
    item->pos.offset = offset;
    item->pos.size = size;
    strncpy((char *)item->label, label, sizeof(item->label) - 1);
}

static bool prepare_table(esp_partition_pos_t active)
{
    memset(desired, 0xff, sizeof(desired));
    count = 0;
    entry(1, 2, 0x11000, 0x4000, "nvs");
    entry(1, 0, 0x15000, 0x2000, "otadata");
    entry(1, 1, 0x17000, 0x1000, "phy_init");
    entry(1, 0x40, DIRECT_INDEX_ADDRESS, 0x2000, "app_index");
    entry(1, 0x41, DIRECT_RECOVERY_ADDRESS, 0x1000, "app_repair");
    entry(0, 0, DIRECT_FACTORY_ADDRESS, DIRECT_FACTORY_SIZE, "factory");
    if (active.size) entry(0, 0x10, active.offset, active.size, "ota_0");
    else entry(1, 0x42, DIRECT_POOL_START, DIRECT_POOL_END - DIRECT_POOL_START, "app_pool");
    entry(1, 0x81, DIRECT_POOL_END, 0x80000, "appvault");
    entry(1, 2, 0xff0000, 0x10000, "osp_meta");

    size_t length = count * sizeof(esp_partition_info_t);
    uint8_t *marker = desired + length;
    marker[0] = marker[1] = 0xeb;
    md5_context_t md5;
    esp_rom_md5_init(&md5);
    esp_rom_md5_update(&md5, desired, length);
    esp_rom_md5_final(marker + 16, &md5);

    const uint32_t table = CONFIG_PARTITION_TABLE_OFFSET;
    if (bootloader_flash_read(table, current, sizeof(current), false) != ESP_OK) return false;
    if (!memcmp(current, desired, sizeof(current))) return true;
    return bootloader_flash_unlock() == ESP_OK &&
           bootloader_flash_erase_sector(table / DIRECT_SECTOR) == ESP_OK &&
           bootloader_flash_write(table, desired, sizeof(desired), false) == ESP_OK &&
           bootloader_flash_read(table, current, sizeof(current), false) == ESP_OK &&
           !memcmp(current, desired, sizeof(current));
}

static esp_partition_pos_t recovery_image(void)
{
    _Alignas(4) direct_recovery_t marker;
    if (bootloader_flash_read(DIRECT_RECOVERY_ADDRESS, &marker, sizeof(marker), false) == ESP_OK &&
        marker.magic == DIRECT_RECOVERY_MAGIC && direct_range(marker.address, marker.size) &&
        marker.checksum == direct_checksum(&marker, offsetof(direct_recovery_t, checksum))) {
        esp_partition_pos_t part = {.offset = marker.address, .size = direct_extent(marker.size)};
        if (is_launcher(&part)) return part;
    }
    return (esp_partition_pos_t){0};
}

void bootloader_after_init(void)
{
    rtc_retain_mem_t *retained = bootloader_common_get_rtc_retain_mem();
    osptek_handoff_t ticket;
    memcpy(&ticket, retained->custom, sizeof(ticket));
    int reason = esp_rom_get_reset_reason(0);
    bool software_reset = reason == RESET_REASON_CORE_SW ||
                          reason == RESET_REASON_CPU_SW || reason == RESET_REASON_CPU0_SW;
    uint32_t address = ticket.generation;
    uint32_t size = ticket.image_size;
    int selection = osptek_handoff_consume(&ticket, software_reset);
    memcpy(retained->custom, &ticket, sizeof(ticket));

    bool launch = selection == 0 && direct_range(address, size);
    esp_partition_pos_t active = {0};
    if (launch) {
        active = (esp_partition_pos_t){.offset = address, .size = direct_extent(size)};
    } else {
        /* Keep the repair image visible only while the factory needs recovery.
         * The factory launcher requires the complete app pool partition. */
        esp_partition_pos_t repair = recovery_image();
        if (repair.size) {
            esp_partition_pos_t factory = {.offset = DIRECT_FACTORY_ADDRESS, .size = DIRECT_FACTORY_SIZE};
            esp_image_metadata_t verified = {0};
            if (esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &factory, &verified) != ESP_OK) active = repair;
        }
    }
    if (!prepare_table(active)) bootloader_reset();
    bootloader_state_t state = {0};
    if (!bootloader_utility_load_partition_table(&state)) bootloader_reset();
    if (launch && state.app_count != 1) bootloader_reset();
    /* A failed launch must restore the factory table before running factory. */
    if (launch) {
        esp_image_metadata_t verified = {0};
        if (esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &active, &verified) != ESP_OK) bootloader_reset();
    }
    bootloader_utility_load_boot_image(&state, active.size ? 0 : FACTORY_INDEX);
}
