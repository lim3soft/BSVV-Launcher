#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DIRECT_INDEX_ADDRESS 0x18000u
#define DIRECT_RECOVERY_ADDRESS 0x1a000u
/* Distinguish the expanded layout from launcher images for the old factory offset. */
#define DIRECT_LAUNCHER_PROJECT "osptek_launcher_expanded"
#define DIRECT_FACTORY_ADDRESS 0x20000u
#define DIRECT_FACTORY_SIZE 0x200000u
#define DIRECT_POOL_START (DIRECT_FACTORY_ADDRESS + DIRECT_FACTORY_SIZE)
#define DIRECT_POOL_END 0xf70000u
#define DIRECT_SECTOR 0x1000u
#define DIRECT_ALIGNMENT 0x10000u
#define DIRECT_SLOT_COUNT 16u
#define DIRECT_CACHE_SLOT 16u
#define DIRECT_UPDATE_SLOT 17u
#define DIRECT_RECORD_COUNT 18u
#define DIRECT_INDEX_MAGIC 0x42534931u
#define DIRECT_RECOVERY_MAGIC 0x42535231u

typedef struct {
    char name[56];
    uint32_t address;
    uint32_t size;
    uint8_t digest[32];
} direct_record_t;

typedef struct {
    uint32_t magic;
    uint32_t sequence;
    direct_record_t records[DIRECT_RECORD_COUNT];
    uint32_t checksum;
} direct_index_t;

typedef struct {
    uint32_t magic;
    uint32_t address;
    uint32_t size;
    uint32_t checksum;
} direct_recovery_t;

_Static_assert(sizeof(direct_record_t) == 96, "direct record ABI");
_Static_assert(sizeof(direct_index_t) == 1740, "direct index ABI");
_Static_assert(sizeof(direct_recovery_t) == 16, "direct recovery ABI");

static inline uint32_t direct_checksum(const void *data, size_t size)
{
    const uint8_t *bytes = data;
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < size; i++) hash = (hash ^ bytes[i]) * 16777619u;
    return hash;
}

static inline uint32_t direct_extent(uint32_t size)
{
    return (size + DIRECT_SECTOR - 1) & ~(DIRECT_SECTOR - 1);
}

static inline bool direct_range(uint32_t address, uint32_t size)
{
    return address >= DIRECT_POOL_START && address < DIRECT_POOL_END &&
           !(address % DIRECT_ALIGNMENT) && size >= 288 && size <= DIRECT_POOL_END - address &&
           direct_extent(size) <= DIRECT_POOL_END - address;
}
