#include "app_image_storage.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(const uint8_t *image, size_t size)
{
    uint8_t *packed = malloc(size), *output = malloc(size);
    assert(packed && output);
    size_t packed_size = bsvv_image_pack(image, size, packed, size);
    assert(packed_size > BSVV_PACKED_HEADER_SIZE && packed_size < size);
    assert(bsvv_image_is_packed(packed, packed_size));
    assert(bsvv_image_unpacked_size(packed, packed_size) == size);
    assert(bsvv_image_unpack(packed, packed_size, output, size));
    assert(memcmp(image, output, size) == 0);
    assert(!bsvv_image_unpack(packed, packed_size, output, size - 1));
    assert(!bsvv_image_unpack(packed, packed_size - 1, output, size));
    packed[packed_size] = 0;
    assert(!bsvv_image_unpack(packed, packed_size + 1, output, size));
    packed[packed_size - 1] ^= 1;
    assert(!bsvv_image_unpack(packed, packed_size, output, size));
    packed[7] = 0xff;
    assert(!bsvv_image_unpacked_size(packed, packed_size));
    assert(!bsvv_image_is_packed(image, size));
    assert(bsvv_image_pack(image, size, packed, 9) == 0);
    printf("%zu -> %zu bytes, saved %zu bytes, exact round trip and corruption checks passed\n",
           size, packed_size, size - packed_size);
    free(output);
    free(packed);
}

int main(int argc, char **argv)
{
    uint8_t *image = malloc(BSVV_IMAGE_LIMIT);
    assert(image);
    for (size_t i = 0; i < BSVV_IMAGE_LIMIT; i++) image[i] = i & 127;
    check(image, BSVV_IMAGE_LIMIT);
    for (int i = 1; i < argc; i++) {
        FILE *file = fopen(argv[i], "rb");
        assert(file);
        size_t length = fread(image, 1, BSVV_IMAGE_LIMIT, file);
        assert(fgetc(file) == EOF && !ferror(file));
        assert(fclose(file) == 0);
        puts(argv[i]);
        check(image, length);
    }
    free(image);
}
