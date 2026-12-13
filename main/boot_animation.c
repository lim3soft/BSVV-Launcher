#include "boot_animation.h"
#include "esp_random.h"

enum {
    NIGHT = 0x101B2B, MINT = 0x72EDC4, JADE = 0x328C81, AQUA = 0x6EDFFC,
    BLUE = 0x3177AA, GOLD = 0xFFC476, AMBER = 0xCB7140, CREAM = 0xFFF0CE,
    WHITE = 0xEEF5FF, STEEL = 0x9DB1CC, SLATE = 0x3B5471, WOOD = 0x945836,
};

typedef struct {
    lv_layer_t *layer;
    int x, y;
    uint32_t time;
} scene_t;

static int sine(int amplitude, int angle)
{
    return amplitude * lv_trigo_sin(angle % 360) / LV_TRIGO_SIN_MAX;
}

static int cosine(int amplitude, int angle)
{
    return sine(amplitude, angle + 90);
}

static void rect(const scene_t *s, int x, int y, int w, int h, int radius, uint32_t color)
{
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.bg_color = lv_color_hex(color);
    dsc.radius = radius;
    lv_area_t area = {s->x + x, s->y + y, s->x + x + w - 1, s->y + y + h - 1};
    lv_draw_rect(s->layer, &dsc, &area);
}

static void dot(const scene_t *s, int x, int y, int radius, uint32_t color)
{
    rect(s, x - radius, y - radius, 2 * radius + 1, 2 * radius + 1, radius + 1, color);
}

static void line(const scene_t *s, int x1, int y1, int x2, int y2, int width, uint32_t color)
{
    lv_draw_line_dsc_t dsc;
    lv_draw_line_dsc_init(&dsc);
    dsc.p1 = (lv_point_precise_t){s->x + x1, s->y + y1};
    dsc.p2 = (lv_point_precise_t){s->x + x2, s->y + y2};
    dsc.width = width;
    dsc.round_start = 1;
    dsc.round_end = 1;
    dsc.color = lv_color_hex(color);
    lv_draw_line(s->layer, &dsc);
}

static void gear(const scene_t *s, int x, int y, int radius, int teeth, int angle, uint32_t color)
{
    for (int i = 0; i < teeth; ++i) {
        int direction = angle + i * 360 / teeth;
        line(s, x + cosine(radius - 4, direction), y + sine(radius - 4, direction),
             x + cosine(radius + 6, direction), y + sine(radius + 6, direction),
             radius / 3, color);
    }
    dot(s, x, y, radius, color);
    dot(s, x, y, radius / 2, NIGHT);
    dot(s, x, y, radius / 5, color);
}

static void gears(const scene_t *s)
{
    int angle = s->time % 2400 * 360 / 2400;
    gear(s, 119, 72, 35, 10, angle, MINT);
    gear(s, 181, 86, 22, 7, 18 - angle * 10 / 7, AQUA);
    dot(s, 66, 91 + sine(4, angle), 3, JADE);
    dot(s, 204, 46 + sine(5, angle), 3, BLUE);
}

static void running_cat(const scene_t *s)
{
    int phase = s->time % 440 * 360 / 440;
    int y = 66 + cosine(5, phase * 2);
    for (int i = 0; i < 5; ++i) {
        int x = 36 + (i * 47 + 230 - (int)(s->time / 5 % 230)) % 230;
        rect(s, x, 114 + i % 2 * 6, 17, 3, 2, SLATE);
    }
    for (int i = 0; i < 4; ++i) {
        int direction = phase + i * 180 + i / 2 * 65;
        int x = 113 + 20 * i;
        int foot = sine(16, direction);
        line(s, x, y + 15, x + foot, y + 35 - cosine(6, direction), 8, i % 2 ? GOLD : AMBER);
    }
    int tail = sine(8, phase);
    line(s, 111, y + 5, 88, y - 2, 9, AMBER);
    line(s, 88, y - 2, 74, y - 20 + tail, 9, GOLD);
    rect(s, 103, y - 8, 83, 32, 16, GOLD);
    dot(s, 174, y - 7, 23, GOLD);
    line(s, 160, y - 21, 157, y - 36, 12, GOLD);
    line(s, 182, y - 21, 186, y - 35, 10, GOLD);
    dot(s, 184, y - 6, 3, NIGHT);
    dot(s, 193, y + 1, 4, CREAM);
    line(s, 126, y - 4, 128, y + 4, 4, AMBER);
    line(s, 140, y - 5, 142, y + 3, 4, AMBER);
}

static void swimming_fish(const scene_t *s)
{
    int phase = s->time % 2600 * 360 / 2600;
    int x = 137 + sine(52, phase);
    int y = 74 + sine(9, 2 * phase);
    int wag = sine(7, phase * 7);
    line(s, x - 29, y, x - 48, y - 16 + wag, 10, BLUE);
    line(s, x - 29, y, x - 48, y + 16 + wag, 10, BLUE);
    rect(s, x - 33, y - 20, 68, 40, 20, AQUA);
    line(s, x - 6, y + 2, x - 18, y + 11 + wag / 2, 8, BLUE);
    dot(s, x + 20, y - 7, 4, NIGHT);
    dot(s, x + 21, y - 8, 1, WHITE);
    for (int i = 0; i < 4; ++i) {
        int rise = (s->time / 21 + i * 19) % 80;
        int bx = 220 + i * 8 + sine(4, rise * 10);
        dot(s, bx, 109 - rise, 2 + i % 3, SLATE);
    }
    rect(s, 38, 124, 46, 3, 2, BLUE);
    rect(s, 208, 120, 32, 3, 2, BLUE);
}

static void hammering(const scene_t *s)
{
    unsigned cycle = s->time % 850;
    int swing = cycle < 480 ? (int)cycle * 43 / 480 :
                cycle < 650 ? (650 - (int)cycle) * 43 / 170 : 0;
    int angle = -180 + swing;
    int x = 207 + cosine(65, angle);
    int depth = (s->time / 850 % 3) * 5;
    if (cycle >= 650) depth += 5;
    int pivot_y = 60 + depth;
    int y = pivot_y + sine(65, angle);
    rect(s, 68, 112, 151, 16, 5, WOOD);
    rect(s, 81, 116, 39, 2, 1, GOLD);
    line(s, 142, 80 + depth, 142, 112, 4, STEEL);
    line(s, 133, 80 + depth, 151, 80 + depth, 5, WHITE);
    line(s, 207, pivot_y, x, y, 11, AMBER);
    line(s, x - cosine(12, angle + 90), y - sine(12, angle + 90),
         x + cosine(12, angle + 90), y + sine(12, angle + 90), 17, STEEL);
    if (cycle >= 650 && cycle < 730) {
        line(s, 120, 80, 110, 74, 3, GOLD);
        line(s, 158, 77, 166, 69, 3, GOLD);
        line(s, 119, 92, 109, 96, 3, GOLD);
    }
}

static void rocket(const scene_t *s)
{
    int phase = s->time % 1260 * 360 / 1260;
    int x = 144 + sine(7, phase);
    int y = 68 + cosine(9, phase);
    for (int i = 0; i < 5; ++i) {
        int star = 21 + (s->time / 13 + i * 29) % 104;
        dot(s, 65 + (i * 47) % 160, star, 2 + i % 2, i % 2 ? SLATE : STEEL);
    }
    line(s, x - 9, y + 9, x - 20, y + 26, 8, AQUA);
    line(s, x + 9, y + 9, x + 20, y + 26, 8, AQUA);
    line(s, x, y + 22, x, y + 43 + sine(6, phase * 5), 9, AMBER);
    line(s, x, y + 22, x, y + 34 + sine(4, phase * 7), 6, GOLD);
    rect(s, x - 16, y - 24, 32, 48, 16, WHITE);
    dot(s, x, y - 7, 8, BLUE);
    dot(s, x - 2, y - 9, 3, AQUA);
    rect(s, x - 10, y + 16, 20, 7, 3, STEEL);
}

static void (*const themes[])(const scene_t *) = {gears, running_cat, swimming_fish, hammering, rocket};
static const unsigned theme_count = sizeof(themes) / sizeof(*themes);
static int theme = -1;
static uint32_t started;

static void draw_scene(lv_event_t *event)
{
    if (theme < 0) return;
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_target_obj(event), &area);
    const scene_t scene = {
        .layer = lv_event_get_layer(event),
        .x = area.x1,
        .y = area.y1,
        .time = lv_tick_elaps(started),
    };
    themes[theme](&scene);
}

lv_obj_t *boot_animation_create(lv_obj_t *parent)
{
    lv_obj_t *scene = lv_obj_create(parent);
    lv_obj_remove_style_all(scene);
    lv_obj_clear_flag(scene, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(scene, BOOT_ANIMATION_WIDTH, BOOT_ANIMATION_HEIGHT);
    lv_obj_set_style_radius(scene, 18, 0);
    lv_obj_set_style_bg_color(scene, lv_color_hex(NIGHT), 0);
    lv_obj_set_style_bg_opa(scene, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(scene, draw_scene, LV_EVENT_DRAW_MAIN, NULL);
    return scene;
}

void boot_animation_choose(lv_obj_t *scene)
{
    if (theme < 0) theme = esp_random() % theme_count;
    else theme = (theme + 1 + esp_random() % (theme_count - 1)) % theme_count;
    started = lv_tick_get();
    lv_obj_invalidate(scene);
}
