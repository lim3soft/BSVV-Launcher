#include "direct_store.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_heap_caps.h"
#include "esp_image_format.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"

static const esp_partition_t *index_partition, *pool, *recovery;
static direct_index_t catalog;
static unsigned bank;
static bool ready;

static bool index_valid(const direct_index_t *index)
{
    if (index->magic != DIRECT_INDEX_MAGIC ||
        index->checksum != direct_checksum(index, offsetof(direct_index_t, checksum))) return false;
    for (unsigned i = 0; i < DIRECT_RECORD_COUNT; i++) {
        const direct_record_t *record = &index->records[i];
        if (!record->size) continue;
        if (!record->name[0] || !memchr(record->name, 0, sizeof(record->name)) ||
            !direct_range(record->address, record->size)) return false;
        for (unsigned j = 0; j < i; j++) {
            const direct_record_t *other = &index->records[j];
            if (!other->size) continue;
            if (record->address < other->address + direct_extent(other->size) &&
                other->address < record->address + direct_extent(record->size)) return false;
            if (i < DIRECT_SLOT_COUNT && !strcasecmp(record->name, other->name)) return false;
        }
    }
    return true;
}

static bool erased(const direct_index_t *index)
{
    const uint8_t *bytes = (const uint8_t *)index;
    for (size_t i = 0; i < sizeof(*index); i++) {
        if (bytes[i] != 0xff) return false;
    }
    return true;
}

bool direct_store_init(void)
{
    ready = false;
    index_partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "app_index");
    pool = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "app_pool");
    recovery = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "app_repair");
    if (!index_partition || index_partition->address != DIRECT_INDEX_ADDRESS ||
        index_partition->size != 2 * DIRECT_SECTOR ||
        !pool || pool->address != DIRECT_POOL_START || pool->size != DIRECT_POOL_END - DIRECT_POOL_START ||
        !recovery || recovery->address != DIRECT_RECOVERY_ADDRESS || recovery->size != DIRECT_SECTOR)
        return false;

    direct_index_t alternate;
    if (esp_partition_read(index_partition, 0, &catalog, sizeof(catalog)) != ESP_OK ||
        esp_partition_read(index_partition, DIRECT_SECTOR, &alternate, sizeof(alternate)) != ESP_OK)
        return false;
    bool first = index_valid(&catalog);
    bool second = index_valid(&alternate);
    bank = 0;
    if (second && (!first || (int32_t)(alternate.sequence - catalog.sequence) > 0)) {
        catalog = alternate;
        bank = 1;
    } else if (!first) {
        if (!erased(&catalog) || !erased(&alternate)) return false;
        memset(&catalog, 0, sizeof(catalog));
        bank = 1;
        /* Seed an empty catalog before the first transactional install. */
        catalog.magic = DIRECT_INDEX_MAGIC;
        catalog.checksum = direct_checksum(&catalog, offsetof(direct_index_t, checksum));
        if (esp_partition_write(index_partition, 0, &catalog, sizeof(catalog)) != ESP_OK) return false;
        bank = 0;
    }
    ready = true;
    return true;
}

bool direct_store_ready(void)
{
    return ready;
}

const direct_record_t *direct_store_record(unsigned slot)
{
    if (!ready || slot >= DIRECT_RECORD_COUNT || !catalog.records[slot].size) return NULL;
    return &catalog.records[slot];
}

int direct_store_find(const char *name)
{
    for (unsigned i = 0; i < DIRECT_SLOT_COUNT; i++) {
        const direct_record_t *record = direct_store_record(i);
        if (record && !strcasecmp(record->name, name)) return i;
    }
    return -1;
}

int direct_store_available(void)
{
    for (unsigned i = 0; ready && i < DIRECT_SLOT_COUNT; i++) {
        if (!catalog.records[i].size) return i;
    }
    return -1;
}

uint32_t direct_store_free(void)
{
    if (!ready) return 0;
    uint32_t bytes = pool->size;
    for (unsigned i = 0; i < DIRECT_RECORD_COUNT; i++) bytes -= direct_extent(catalog.records[i].size);
    return bytes;
}

static esp_err_t publish(unsigned slot, const direct_record_t *record)
{
    direct_index_t next = catalog;
    next.records[slot] = *record;
    next.sequence++;
    next.checksum = direct_checksum(&next, offsetof(direct_index_t, checksum));
    size_t offset = (1 - bank) * DIRECT_SECTOR;
    esp_err_t err = esp_partition_erase_range(index_partition, offset, DIRECT_SECTOR);
    if (err == ESP_OK) err = esp_partition_write(index_partition, offset, &next, sizeof(next));
    if (err != ESP_OK) {
        direct_store_init();
        return err;
    }
    direct_index_t check;
    err = esp_partition_read(index_partition, offset, &check, sizeof(check));
    if (err != ESP_OK || memcmp(&next, &check, sizeof(next))) {
        direct_store_init();
        return err == ESP_OK ? ESP_ERR_INVALID_CRC : err;
    }
    catalog = next;
    bank = 1 - bank;
    return ESP_OK;
}

static uint32_t allocate(uint32_t size, bool ignore_cache)
{
    if (size > pool->size) return 0;
    size = direct_extent(size);
    for (uint32_t start = DIRECT_POOL_START; size <= DIRECT_POOL_END - start;) {
        uint32_t end = start;
        for (unsigned i = 0; i < DIRECT_RECORD_COUNT; i++) {
            if (ignore_cache && i == DIRECT_CACHE_SLOT) continue;
            const direct_record_t *r = &catalog.records[i];
            if (r->size && start < r->address + direct_extent(r->size) && r->address < start + size &&
                end < r->address + direct_extent(r->size)) end = r->address + direct_extent(r->size);
        }
        if (end == start) return start;
        start = (end + DIRECT_ALIGNMENT - 1) & ~(DIRECT_ALIGNMENT - 1);
        if (start >= DIRECT_POOL_END) break;
    }
    return 0;
}

bool direct_store_can_fit(uint32_t size)
{
    return ready && size && allocate(size, true) != 0;
}

esp_err_t direct_store_read(const direct_record_t *record, size_t offset, void *data, size_t size)
{
    if (!ready || !record || offset > record->size || size > record->size - offset)
        return ESP_ERR_INVALID_ARG;
    return esp_partition_read(pool, record->address - DIRECT_POOL_START + offset, data, size);
}

esp_err_t direct_store_verify(const direct_record_t *record)
{
    if (!ready || !record || !direct_range(record->address, record->size)) return ESP_ERR_INVALID_ARG;
    uint8_t digest[32];
    const void *mapping;
    esp_partition_mmap_handle_t handle;
    esp_err_t err = esp_partition_mmap(pool, record->address - DIRECT_POOL_START, record->size,
                                      ESP_PARTITION_MMAP_DATA, &mapping, &handle);
    if (err != ESP_OK) return err;
    int result = mbedtls_sha256(mapping, record->size, digest, 0);
    esp_partition_munmap(handle);
    return result == 0 && !memcmp(digest, record->digest, sizeof(digest)) ? ESP_OK : ESP_ERR_INVALID_CRC;
}

esp_err_t direct_store_write_stream(unsigned slot, const char *name, direct_store_reader_t read,
                                    void *context, uint32_t size, const uint8_t digest[32],
                                    direct_store_progress_t progress, void *progress_context)
{
    if (!ready || slot >= DIRECT_RECORD_COUNT || !name || !read || !digest ||
        size < 288 || strlen(name) >= sizeof(catalog.records[0].name)) return ESP_ERR_INVALID_ARG;
    const direct_record_t *old = direct_store_record(slot);
    if (old && old->size == size && !strcasecmp(name, old->name) &&
        !memcmp(old->digest, digest, sizeof(old->digest)) && direct_store_verify(old) == ESP_OK)
        return ESP_OK;
    uint32_t address = allocate(size, false);
    if (!address && direct_store_record(DIRECT_CACHE_SLOT)) {
        /* The SD copy is disposable. Reclaim it before declining an install. */
        esp_err_t err = direct_store_remove(DIRECT_CACHE_SLOT);
        if (err != ESP_OK) return err;
        address = allocate(size, false);
    }
    if (!address) return ESP_ERR_NOT_FINISHED;
    direct_record_t next = {.address = address, .size = size};
    strcpy(next.name, name);
    memcpy(next.digest, digest, sizeof(next.digest));

    uint8_t *buffer = heap_caps_malloc(8192, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buffer) return ESP_ERR_NO_MEM;
    size_t partition_offset = address - DIRECT_POOL_START;
    if (progress) progress(progress_context, 0, size);
    esp_err_t err = esp_partition_erase_range(pool, partition_offset, direct_extent(size));
    for (size_t written = 0; err == ESP_OK && written < size;) {
        size_t length = size - written;
        if (length > 8192) length = 8192;
        err = read(context, buffer, length);
        if (err == ESP_OK) err = esp_partition_write(pool, partition_offset + written, buffer, length);
        if (err == ESP_OK) {
            written += length;
            if (progress) progress(progress_context, written, size);
        }
        taskYIELD();
    }
    free(buffer);
    if (err != ESP_OK) return err;
    err = direct_store_verify(&next);
    if (err != ESP_OK) return err;
    esp_partition_pos_t pos = {.offset = address, .size = direct_extent(size)};
    esp_image_metadata_t verified = {0};
    err = esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &pos, &verified);
    return err == ESP_OK ? publish(slot, &next) : err;
}

static esp_err_t read_memory(void *context, void *buffer, size_t size)
{
    const uint8_t **cursor = context;
    memcpy(buffer, *cursor, size);
    *cursor += size;
    return ESP_OK;
}

esp_err_t direct_store_write(unsigned slot, const char *name, const uint8_t *image,
                             uint32_t size, const uint8_t digest[32],
                             direct_store_progress_t progress, void *progress_context)
{
    if (!image) return ESP_ERR_INVALID_ARG;
    return direct_store_write_stream(slot, name, read_memory, &image, size, digest, progress, progress_context);
}

esp_err_t direct_store_remove(unsigned slot)
{
    if (!direct_store_record(slot)) return ESP_ERR_NOT_FOUND;
    direct_record_t empty = {0};
    return publish(slot, &empty);
}

esp_err_t direct_store_clear_recovery(void)
{
    if (!ready) return ESP_ERR_INVALID_STATE;
    direct_recovery_t marker;
    esp_err_t err = esp_partition_read(recovery, 0, &marker, sizeof(marker));
    if (err != ESP_OK || marker.magic == UINT32_MAX) return err;
    return esp_partition_erase_range(recovery, 0, recovery->size);
}

esp_err_t direct_store_arm_recovery(const direct_record_t *record)
{
    if (!ready || !record || !direct_range(record->address, record->size)) return ESP_ERR_INVALID_ARG;
    direct_recovery_t marker = {.magic = DIRECT_RECOVERY_MAGIC, .address = record->address, .size = record->size};
    marker.checksum = direct_checksum(&marker, offsetof(direct_recovery_t, checksum));
    esp_err_t err = direct_store_clear_recovery();
    if (err == ESP_OK) err = esp_partition_write(recovery, 0, &marker, sizeof(marker));
    direct_recovery_t check;
    if (err == ESP_OK) err = esp_partition_read(recovery, 0, &check, sizeof(check));
    if (err == ESP_OK && memcmp(&marker, &check, sizeof(check))) err = ESP_ERR_INVALID_CRC;
    return err;
}
