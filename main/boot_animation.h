#pragma once

#include "lvgl.h"

enum { BOOT_ANIMATION_WIDTH = 288, BOOT_ANIMATION_HEIGHT = 144 };

lv_obj_t *boot_animation_create(lv_obj_t *parent);
void boot_animation_choose(lv_obj_t *scene);
