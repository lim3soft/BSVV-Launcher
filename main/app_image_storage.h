#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { BSVV_IMAGE_LIMIT = 4 * 1024 * 1024, BSVV_PACKED_HEADER_SIZE = 8 };

bool bsvv_image_is_packed(const uint8_t *prefix, size_t size);
size_t bsvv_image_unpacked_size(const uint8_t *prefix, size_t size);
/* Returns zero when compression failed or the image would occupy more space. */
size_t bsvv_image_pack(const uint8_t *image, size_t size, uint8_t *out, size_t capacity);
bool bsvv_image_unpack(const uint8_t *stored, size_t size, uint8_t *out, size_t capacity);
