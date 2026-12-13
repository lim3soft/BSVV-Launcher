#pragma once

#include <stddef.h>
#include <stdint.h>

typedef enum {
    EXEC_BLOCK_KEEP,
    EXEC_BLOCK_PROGRAM,
    EXEC_BLOCK_ERASE,
    EXEC_BLOCK_REPLACE,
} execution_block_t;

execution_block_t execution_block_action(const uint8_t *current,
                                         const uint8_t *desired, size_t length);
