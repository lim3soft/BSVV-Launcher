#include "execution_block.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    const uint8_t empty[] = {0xff, 0xff, 0xff, 0xff};
    const uint8_t one[] = {0x10, 0xff, 0xaa, 0xff};
    const uint8_t two[] = {0xff, 0xff, 0x11, 0xff};

    assert(execution_block_action(empty, empty, sizeof(empty)) == EXEC_BLOCK_KEEP);
    assert(execution_block_action(one, one, sizeof(one)) == EXEC_BLOCK_KEEP);
    assert(execution_block_action(empty, one, sizeof(one)) == EXEC_BLOCK_PROGRAM);
    assert(execution_block_action(one, empty, sizeof(one)) == EXEC_BLOCK_ERASE);
    assert(execution_block_action(one, two, sizeof(one)) == EXEC_BLOCK_REPLACE);
    assert(execution_block_action(one + 1, two + 1, 1) == EXEC_BLOCK_KEEP);
    puts("Execution block classifier PASS (matching, blank, erase-only, changed, partial)");
}
