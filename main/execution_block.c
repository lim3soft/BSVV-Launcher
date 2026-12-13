#include "execution_block.h"
#include <stdbool.h>
#include <string.h>

execution_block_t execution_block_action(const uint8_t *current,
                                         const uint8_t *desired, size_t length)
{
    if (memcmp(current, desired, length) == 0) return EXEC_BLOCK_KEEP;

    bool current_blank = true, desired_blank = true;
    for (size_t i = 0; i < length; i++) {
        current_blank &= current[i] == 0xff;
        desired_blank &= desired[i] == 0xff;
        if (!current_blank && !desired_blank) return EXEC_BLOCK_REPLACE;
    }
    return desired_blank ? EXEC_BLOCK_ERASE : EXEC_BLOCK_PROGRAM;
}
