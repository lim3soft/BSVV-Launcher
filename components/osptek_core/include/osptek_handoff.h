#pragma once
#include <stdbool.h>
#include <stdint.h>

#define OSPTEK_HANDOFF_MAGIC 0x4F535031u
typedef struct {
    uint32_t magic;
    uint32_t app_index;
    uint32_t inverse_index;
    uint32_t image_size;
    uint32_t generation;
    uint32_t checksum;
    uint32_t reserved[2];
} osptek_handoff_t;
_Static_assert(sizeof(osptek_handoff_t) == 32, "RTC handoff ABI");

osptek_handoff_t osptek_handoff_make(uint32_t app_index, uint32_t image_size, uint32_t generation);
int osptek_handoff_consume(osptek_handoff_t *ticket, bool software_reset);
