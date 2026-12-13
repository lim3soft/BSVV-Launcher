#include "app_image_storage.h"
#include <string.h>
#include "zlib.h"

static const uint8_t magic[] = {'B', 'S', 'V', 'Z'};

bool bsvv_image_is_packed(const uint8_t *prefix, size_t size)
{
    return size >= sizeof(magic) && memcmp(prefix, magic, sizeof(magic)) == 0;
}

size_t bsvv_image_unpacked_size(const uint8_t *prefix, size_t size)
{
    if (size < BSVV_PACKED_HEADER_SIZE || !bsvv_image_is_packed(prefix, size)) return 0;
    uint32_t bytes = (uint32_t)prefix[4] | (uint32_t)prefix[5] << 8 |
                     (uint32_t)prefix[6] << 16 | (uint32_t)prefix[7] << 24;
    return bytes >= 24 && bytes <= BSVV_IMAGE_LIMIT ? bytes : 0;
}

size_t bsvv_image_pack(const uint8_t *image, size_t size, uint8_t *out, size_t capacity)
{
    if (size < 24 || size > BSVV_IMAGE_LIMIT || capacity <= BSVV_PACKED_HEADER_SIZE) return 0;
    uLongf payload = capacity - BSVV_PACKED_HEADER_SIZE;
    if (compress2(out + BSVV_PACKED_HEADER_SIZE, &payload, image, size, Z_DEFAULT_COMPRESSION) != Z_OK)
        return 0;
    if (payload + BSVV_PACKED_HEADER_SIZE >= size) return 0;
    memcpy(out, magic, sizeof(magic));
    for (unsigned i = 0; i < 4; i++) out[4 + i] = size >> (i * 8);
    return payload + BSVV_PACKED_HEADER_SIZE;
}

bool bsvv_image_unpack(const uint8_t *stored, size_t size, uint8_t *out, size_t capacity)
{
    size_t raw_size = bsvv_image_unpacked_size(stored, size);
    if (!raw_size || raw_size != capacity || size >= raw_size || size <= BSVV_PACKED_HEADER_SIZE)
        return false;
    uLongf output = raw_size;
    uLong payload = size - BSVV_PACKED_HEADER_SIZE;
    return uncompress2(out, &output, stored + BSVV_PACKED_HEADER_SIZE, &payload) == Z_OK &&
           output == raw_size && payload == size - BSVV_PACKED_HEADER_SIZE;
}
