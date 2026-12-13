#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "driver/gpio.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "axp2101.h"
#include "ksdiy_lvgl_port.h"
#include "lvgl.h"
#include "app_library.h"
#include "boot_animation.h"
#include "portal.h"
#include "launcher_pin.h"
#include "mbedtls/platform_util.h"

#if defined(ESP_PLATFORM) && (LV_USE_STDLIB_MALLOC != LV_STDLIB_CLIB || !CONFIG_SPIRAM_USE_MALLOC)
#error "BSVV Launcher requires LVGL to use the PSRAM-capable system heap"
#endif

enum { GRID_COLUMNS = 4, GRID_PAGE_SIZE = 12, MANAGE_PAGE_SIZE = 4, MARGIN = 24, ROW_HEIGHT = 76, ROW_GAP = 10 };
enum { BG = 0x0B1220, CARD = 0x172336, LINE = 0x30425B, TEXT = 0xF4F7FC,
       MUTED = 0xB3C3D8, MINT = 0x72EDC4, INK = 0x102623, RED = 0xFFADB4 };
typedef enum { LIBRARY, PORTAL, ABOUT, MANAGE, SETTINGS, PAGE_COUNT } page_t;
typedef enum { OPEN_PORTAL, OPEN_ABOUT, OPEN_MANAGE, TOGGLE_PORTAL,
               BACK, PREV, NEXT, BOOT, REMOVE, SET_AUTO, OPEN_SETTINGS, PIN_TOGGLE, PIN_CHANGE } action_t;
typedef struct { action_t action; app_record_t app; } app_command_t;

static const char *TAG = "ksdiy_launcher";
static lv_obj_t *home_button;
static lv_indev_read_cb_t board_touch_read;
static bool touch_was_down, consume_back_touch, manage_home_pending;
static lv_obj_t *pages[PAGE_COUNT], *rows, *count_label, *page_label, *message_label;
static lv_obj_t *prev_button, *next_button, *manage_button, *portal_button;
static lv_obj_t *manage_rows, *manage_prev, *manage_next, *manage_page;
static lv_obj_t *manage_note, *default_button, *uninstall_button;
static lv_obj_t *portal_toggle, *countdown_layer, *countdown_name, *countdown_number;
static lv_obj_t *portal_status, *battery_label, *battery_fill, *flash_space_label, *portal_dock_icon;
static lv_obj_t *boot_layer, *boot_name, *boot_scene, *boot_stage, *boot_percent, *boot_bar;
static atomic_uint boot_progress;
static unsigned shown_boot_progress;
static lv_timer_t *boot_timer;
static int width, height, content_width;
static app_record_t *apps;
static size_t app_count, selected, page_index;
static page_t page;
static bool redraw = true, confirm_remove, animate_home;
static lv_point_t swipe_start;
static bool home_input_guard, awaiting_home_frame;
static uint32_t home_returned_at;
enum { HOME_INPUT_SETTLE_MS = 300 };
static atomic_bool countdown_active;
static uint32_t countdown_started;
static app_record_t auto_boot, countdown_app;
static atomic_int flash_free_kib = -1, flash_total_kib = -1;
static uint32_t catalog_generation;
static esp_err_t checkpoint_error;
static QueueHandle_t commands;
static atomic_bool busy;
static atomic_int last_error;
static atomic_int battery_percent = -1;
static atomic_bool charging;

typedef enum { PIN_UNLOCK, PIN_NEW, PIN_CONFIRM, PIN_VERIFY_CHANGE, PIN_VERIFY_DISABLE } pin_mode_t;
enum { PIN_RETRY_MS = 30000 };
static bool pin_locked, pin_waiting;
static esp_err_t pin_storage_status;
static uint32_t pin_retry_started;
static pin_mode_t pin_mode;
static size_t pin_length;
static char pin_digits[PIN_MAX_DIGITS + 1], pin_proposed[PIN_MAX_DIGITS + 1];
static lv_obj_t *pin_layer, *pin_heading, *pin_mask, *pin_message, *pin_cancel, *pin_submit;
static lv_obj_t *settings_pin_state, *settings_pin_toggle, *settings_pin_change, *settings_message;

static void open_pin_prompt(pin_mode_t mode);
static size_t page_size(void)
{
    return page == MANAGE ? MANAGE_PAGE_SIZE : GRID_PAGE_SIZE;
}

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h,
                     uint32_t color, int radius)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    return obj;
}

static lv_obj_t *label(lv_obj_t *parent, int x, int y, int w, const char *text,
                       const lv_font_t *font, uint32_t color)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_width(obj, w);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_style_text_font(obj, font, 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_text_line_space(obj, 4, 0);
    lv_label_set_text(obj, text);
    return obj;
}

static void set_text(lv_obj_t *obj, const char *text)
{
    if (strcmp(lv_label_get_text(obj), text) != 0) lv_label_set_text(obj, text);
}

static void app_title(char out[56], const app_record_t *app)
{
    strlcpy(out, app->name, 56);
    size_t length = strlen(out);
    if (length > 4 && !strcasecmp(out + length - 4, ".bin")) out[length - 4] = 0;
}

static void switch_page(page_t next)
{
    awaiting_home_frame = page == MANAGE && next == LIBRARY;
    page = next;
    page_index = selected / page_size();
    for (int i = 0; i < PAGE_COUNT; ++i)
        lv_obj_set_flag(pages[i], LV_OBJ_FLAG_HIDDEN, i != (int)next);
    confirm_remove = false;
    redraw = true;
    lv_obj_set_flag(home_button, LV_OBJ_FLAG_HIDDEN, next == LIBRARY);
    lv_obj_invalidate(lv_screen_active());
}

static void return_home(void)
{
    if (page == LIBRARY) return;
    home_input_guard = true;
    home_returned_at = lv_tick_get();
    switch_page(LIBRARY);
}

/* Route the board's touch contact before LVGL can retarget it or drop the click.
 * Consume that contact through release so it cannot select anything on Home. */
static void read_launcher_touch(lv_indev_t *pointer, lv_indev_data_t *data)
{
    board_touch_read(pointer, data);
    bool down = data->state == LV_INDEV_STATE_PRESSED;
    if (down && !touch_was_down && page == MANAGE && !pin_locked &&
        lv_obj_has_flag(pin_layer, LV_OBJ_FLAG_HIDDEN) &&
        lv_obj_has_flag(countdown_layer, LV_OBJ_FLAG_HIDDEN) &&
        lv_obj_has_flag(boot_layer, LV_OBJ_FLAG_HIDDEN)) {
        lv_area_t bounds;
        lv_obj_get_coords(home_button, &bounds);
        if (data->point.x >= bounds.x1 && data->point.x <= bounds.x2 &&
            data->point.y >= bounds.y1 && data->point.y <= bounds.y2) {
            manage_home_pending = true;
            consume_back_touch = true;
            ESP_LOGI(TAG, "Manage Apps: bottom Back touch detected (%ld, %ld)",
                     (long)data->point.x, (long)data->point.y);
        }
    }
    touch_was_down = down;
    if (consume_back_touch) {
        data->state = LV_INDEV_STATE_RELEASED;
        if (!down) {
            consume_back_touch = false;
            home_input_guard = true;
            home_returned_at = lv_tick_get();
        }
    }
}

static void bind_launcher_touch(lv_display_t *display)
{
    for (lv_indev_t *pointer = lv_indev_get_next(NULL); pointer; pointer = lv_indev_get_next(pointer)) {
        if (lv_indev_get_display(pointer) != display ||
            lv_indev_get_type(pointer) != LV_INDEV_TYPE_POINTER) continue;
        board_touch_read = lv_indev_get_read_cb(pointer);
        if (!board_touch_read) continue;
        lv_indev_set_read_cb(pointer, read_launcher_touch);
        ESP_LOGI(TAG, "Manage Apps: board touch routing enabled");
        return;
    }
    ESP_LOGW(TAG, "Manage Apps: board touch input not available");
}

static bool home_touch_blocked(void)
{
    return page == LIBRARY && home_input_guard &&
           lv_tick_elaps(home_returned_at) < HOME_INPUT_SETTLE_MS;
}

static void select_app(size_t index)
{
    selected = index;
    page_index = selected / page_size();
    confirm_remove = false;
    atomic_store(&last_error, ESP_OK);
    redraw = true;
}

static bool same_app(const app_record_t *a, const app_record_t *b)
{
    return a->name[0] && b->name[0] && a->store == b->store && !strcasecmp(a->name, b->name);
}

static bool storage_ready(void)
{
    return app_library_ready(APP_STORE_FLASH) || app_library_ready(APP_STORE_TF);
}

static void report_boot_progress(app_boot_phase_t phase, unsigned percent)
{
    atomic_store(&boot_progress, ((unsigned)phase << 8) | percent);
}

static void update_boot_popup(lv_timer_t *timer)
{
    if (!atomic_load(&busy)) {
        lv_obj_add_flag(boot_layer, LV_OBJ_FLAG_HIDDEN);
        lv_timer_pause(timer);
        return;
    }

    static const char *const stages[] = {
        [BOOT_OPENING] = "Opening app…",
        [BOOT_READING] = "Reading from SD card…",
        [BOOT_ERASING] = "Preparing temporary flash…",
        [BOOT_WRITING] = "Copying app to flash…",
        [BOOT_VERIFYING] = "Verifying app…",
        [BOOT_RESTORING] = "Restoring saved settings…",
        [BOOT_STARTING] = "Starting app…",
    };
    unsigned progress = atomic_load(&boot_progress);
    if (progress != shown_boot_progress) {
        shown_boot_progress = progress;
        unsigned percent = progress & 0xff;
        set_text(boot_stage, stages[progress >> 8]);
        lv_label_set_text_fmt(boot_percent, "%u%%", percent);
        lv_bar_set_value(boot_bar, percent, LV_ANIM_OFF);
    }
    lv_obj_invalidate(boot_scene);
}

static void show_boot_popup(const app_record_t *app)
{
    char title[56];
    app_title(title, app);
    set_text(boot_name, title);
    report_boot_progress(BOOT_OPENING, 0);
    shown_boot_progress = UINT32_MAX;
    boot_animation_choose(boot_scene);
    lv_obj_remove_flag(boot_layer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(boot_layer);
    update_boot_popup(boot_timer);
    lv_timer_resume(boot_timer);
    lv_timer_reset(boot_timer);
}

static void queue_action(action_t action, const app_record_t *app)
{
    if (pin_locked || atomic_load(&busy) || (action == BOOT && checkpoint_error != ESP_OK)) return;
    const app_command_t command = { .action = action, .app = *app };
    confirm_remove = false;
    atomic_store(&last_error, ESP_OK);
    atomic_store(&busy, true);
    if (action == BOOT) show_boot_popup(app);
    if (xQueueSend(commands, &command, 0) != pdTRUE) {
        atomic_store(&last_error, ESP_ERR_TIMEOUT);
        atomic_store(&busy, false);
        if (action == BOOT) update_boot_popup(boot_timer);
    }
}

static void stop_countdown(void)
{
    countdown_active = false;
    lv_obj_add_flag(countdown_layer, LV_OBJ_FLAG_HIDDEN);
}

static void cancel_countdown(lv_event_t *event)
{
    (void)event;
    stop_countdown();
}

static void start_countdown(const app_record_t *app)
{
    if (pin_locked || checkpoint_error != ESP_OK) return;
    countdown_app = *app;
    char title[56];
    app_title(title, app);
    set_text(countdown_name, title);
    set_text(countdown_number, "5");
    countdown_started = lv_tick_get();
    countdown_active = true;
    lv_obj_remove_flag(countdown_layer, LV_OBJ_FLAG_HIDDEN);
}

static void click(lv_event_t *event)
{
    action_t action = (action_t)(uintptr_t)lv_event_get_user_data(event);
    if (pin_locked || home_touch_blocked() || (action != BACK && atomic_load(&busy))) return;
    switch (action) {
    case OPEN_SETTINGS: set_text(settings_message, ""); switch_page(SETTINGS); return;
    case PIN_TOGGLE:
        open_pin_prompt(launcher_pin_enabled() ? PIN_VERIFY_DISABLE : PIN_NEW);
        return;
    case PIN_CHANGE:
        if (launcher_pin_enabled()) open_pin_prompt(PIN_VERIFY_CHANGE);
        return;
    case OPEN_PORTAL:
        switch_page(PORTAL);
        if (storage_ready()) portal_enable();
        return;
    case TOGGLE_PORTAL:
        if (portal_state() == PORTAL_ONLINE) portal_disable();
        else portal_enable();
        return;
    case OPEN_ABOUT: switch_page(ABOUT); return;
    case OPEN_MANAGE: if (app_count) switch_page(MANAGE); return;
    case BACK: return_home(); return;
    case PREV: if (page_index) select_app((page_index - 1) * page_size()); return;
    case NEXT:
        if ((page_index + 1) * page_size() < app_count) select_app((page_index + 1) * page_size());
        return;
    case BOOT:
    case REMOVE:
    case SET_AUTO:
        if (!app_count || atomic_load(&busy)) return;
        if (action == REMOVE && !confirm_remove) {
            confirm_remove = true;
            return;
        }
        if (action == SET_AUTO) {
            const app_record_t *app = same_app(&auto_boot, &apps[selected]) ? NULL : &apps[selected];
            esp_err_t err = ESP_ERR_TIMEOUT;
            if (portal_take_storage()) {
                err = app_library_set_auto_boot(app);
                portal_release_storage();
            }
            atomic_store(&last_error, err);
            if (err == ESP_OK) {
                auto_boot = app ? *app : (app_record_t){0};
                confirm_remove = false;
                redraw = true;
            }
            return;
        }
        queue_action(action, &apps[selected]);
        return;
    }
}

static lv_obj_t *button(lv_obj_t *parent, int x, int y, int w, int h,
                        const char *text, action_t action, bool primary)
{
    lv_obj_t *obj = lv_button_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_radius(obj, 14, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(primary ? MINT : CARD), 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(primary ? 0x53CFA7 : LINE), LV_STATE_PRESSED);
    lv_obj_set_style_opa(obj, LV_OPA_50, LV_STATE_DISABLED);
    lv_obj_t *caption = label(obj, 0, 0, w - 12, text, &lv_font_montserrat_20, primary ? INK : TEXT);
    lv_obj_set_style_text_align(caption, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(caption);
    if (action == BACK) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    }
    lv_obj_add_event_cb(obj, click, LV_EVENT_CLICKED, (void *)(uintptr_t)action);
    return obj;
}

static void select_row(lv_event_t *event)
{
    size_t index = (size_t)(uintptr_t)lv_event_get_user_data(event);
    if (pin_locked || home_touch_blocked() || index >= app_count || atomic_load(&busy)) return;
    select_app(index);
    if (page == LIBRARY) queue_action(BOOT, &apps[index]);
}

static void reload_apps(void)
{
    app_record_t *snapshot = NULL;
    size_t count = app_library_list(&snapshot);
    app_record_t previous = {0};
    if (app_count) previous = apps[selected];
    free(apps);
    apps = snapshot;
    app_count = count;
    selected = 0;
    for (size_t i = 0; i < count; i++) {
        if (previous.store == apps[i].store && strcmp(previous.name, apps[i].name) == 0) {
            selected = i;
            break;
        }
    }
    page_index = selected / page_size();
    confirm_remove = false;
    redraw = true;
}

static void enable_button(lv_obj_t *obj, bool enabled)
{
    if (enabled) lv_obj_remove_state(obj, LV_STATE_DISABLED);
    else lv_obj_add_state(obj, LV_STATE_DISABLED);
}

static void start_default_app(void)
{
    for (size_t i = 0; i < app_count; ++i) {
        if (same_app(&auto_boot, &apps[i])) {
            select_app(i);
            start_countdown(&apps[i]);
            return;
        }
    }
}

static void update_pin_mask(void)
{
    char mask[PIN_MAX_DIGITS + 1];
    memset(mask, '*', pin_length);
    mask[pin_length] = 0;
    set_text(pin_mask, pin_length ? mask : "Enter PIN");
    enable_button(pin_submit, pin_storage_status == ESP_OK && !pin_waiting &&
                              pin_length >= PIN_MIN_DIGITS);
}

static void clear_pin_input(void)
{
    mbedtls_platform_zeroize(pin_digits, sizeof(pin_digits));
    pin_length = 0;
    update_pin_mask();
}

static void open_pin_prompt(pin_mode_t mode)
{
    static const char *const headings[] = {
        [PIN_UNLOCK] = "Unlock launcher",
        [PIN_NEW] = "Set a PIN",
        [PIN_CONFIRM] = "Confirm new PIN",
        [PIN_VERIFY_CHANGE] = "Change PIN",
        [PIN_VERIFY_DISABLE] = "Disable PIN",
    };
    pin_mode = mode;
    set_text(pin_heading, headings[mode]);
    set_text(pin_message, pin_storage_status != ESP_OK ? "PIN settings unavailable. Restart to retry." :
                          mode == PIN_NEW ? "Choose 6 to 12 digits." :
                          mode == PIN_CONFIRM ? "Re-enter the new PIN." :
                          mode == PIN_UNLOCK ? "Enter your 6 to 12 digit PIN." : "Enter your current PIN.");
    lv_obj_set_flag(pin_cancel, LV_OBJ_FLAG_HIDDEN, mode == PIN_UNLOCK);
    clear_pin_input();
    lv_obj_remove_flag(pin_layer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(pin_layer);
}

static void close_pin_prompt(void)
{
    mbedtls_platform_zeroize(pin_proposed, sizeof(pin_proposed));
    clear_pin_input();
    lv_obj_add_flag(pin_layer, LV_OBJ_FLAG_HIDDEN);
}

static void pin_key_event(lv_event_t *event)
{
    const intptr_t key = (intptr_t)lv_event_get_user_data(event);
    if (key == 'x') {
        if (!pin_locked) close_pin_prompt();
        return;
    }
    if (pin_waiting || pin_storage_status != ESP_OK) return;
    if (key == '<') {
        if (pin_length) pin_digits[--pin_length] = 0;
        update_pin_mask();
        return;
    }
    if (key >= '0' && key <= '9') {
        if (pin_length < PIN_MAX_DIGITS) pin_digits[pin_length++] = (char)key;
        update_pin_mask();
        return;
    }
    if (!launcher_pin_valid(pin_digits)) return;
    if (pin_mode == PIN_NEW) {
        memcpy(pin_proposed, pin_digits, sizeof(pin_proposed));
        open_pin_prompt(PIN_CONFIRM);
        return;
    }
    if (pin_mode == PIN_CONFIRM) {
        if (strcmp(pin_proposed, pin_digits) != 0) {
            mbedtls_platform_zeroize(pin_proposed, sizeof(pin_proposed));
            open_pin_prompt(PIN_NEW);
            set_text(pin_message, "PINs did not match. Try again.");
            return;
        }
        esp_err_t err = launcher_pin_set(pin_digits);
        close_pin_prompt();
        set_text(settings_message, err == ESP_OK ? "PIN saved." : "Could not save PIN.");
        return;
    }

    bool matches;
    esp_err_t err = launcher_pin_check(pin_digits, &matches);
    clear_pin_input();
    if (err != ESP_OK) {
        set_text(pin_message, "Could not verify PIN. Try again.");
        return;
    }
    if (!matches) {
        if (launcher_pin_failures() >= PIN_MAX_ATTEMPTS) {
            pin_waiting = true;
            pin_retry_started = lv_tick_get();
            enable_button(pin_submit, false);
        }
        set_text(pin_message, "Incorrect PIN.");
        return;
    }
    if (pin_mode == PIN_VERIFY_CHANGE) {
        open_pin_prompt(PIN_NEW);
    } else if (pin_mode == PIN_VERIFY_DISABLE) {
        if (launcher_pin_disable() == ESP_OK) {
            close_pin_prompt();
            set_text(settings_message, "PIN disabled.");
        } else set_text(pin_message, "Could not disable PIN. Try again.");
    } else {
        pin_locked = false;
        close_pin_prompt();
        start_default_app();
    }
}

static lv_obj_t *make_pin_key(lv_obj_t *parent, int x, int y, int w, const char *text, intptr_t key)
{
    lv_obj_t *object = box(parent, x, y, w, 62, key == '>' ? MINT : CARD, 14);
    lv_obj_add_flag(object, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(object, lv_color_hex(key == '>' ? 0x53CFA7 : LINE), LV_STATE_PRESSED);
    lv_obj_set_style_opa(object, LV_OPA_50, LV_STATE_DISABLED);
    lv_obj_t *caption = label(object, 0, 0, w, text, &lv_font_montserrat_24, key == '>' ? INK : TEXT);
    lv_obj_set_style_text_align(caption, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(caption);
    lv_obj_add_event_cb(object, pin_key_event, LV_EVENT_CLICKED, (void *)key);
    return object;
}

static void make_pin_prompt(void)
{
    pin_layer = box(lv_layer_top(), 0, 0, width, height, BG, 0);
    lv_obj_add_flag(pin_layer, LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_CLICKABLE);
    int y = (height - 558) / 2;
    int keypad_width = content_width - 32, key_width = (keypad_width - 20) / 3;
    int x = (width - keypad_width) / 2;
    label(pin_layer, x, y, keypad_width, "BSVV Launcher", &lv_font_montserrat_20, MINT);
    pin_heading = label(pin_layer, x, y + 34, keypad_width, "", &lv_font_montserrat_32, TEXT);
    pin_mask = label(pin_layer, x, y + 101, keypad_width, "", &lv_font_montserrat_32, TEXT);
    lv_obj_set_style_text_align(pin_mask, LV_TEXT_ALIGN_CENTER, 0);
    pin_message = label(pin_layer, x, y + 152, keypad_width, "", &lv_font_montserrat_16, MUTED);
    for (int i = 0; i < 12; ++i) {
        const char key = "123456789<0>"[i];
        const char digit[] = {key, 0};
        lv_obj_t *object = make_pin_key(pin_layer, x + (i % 3) * (key_width + 10),
                                      y + 208 + (i / 3) * 73, key_width,
                                      key == '<' ? "Delete" : key == '>' ? "OK" : digit, key);
        if (key == '>') pin_submit = object;
    }
    pin_cancel = make_pin_key(pin_layer, x, y + 510, keypad_width, "Cancel", 'x');
}

static void home_swipe(lv_event_t *event)
{
    if (page != LIBRARY || pin_locked || atomic_load(&busy)) return;
    lv_indev_t *pointer = lv_indev_active();
    if (!pointer || lv_indev_get_type(pointer) != LV_INDEV_TYPE_POINTER) return;
    if (home_touch_blocked()) {
        lv_indev_wait_release(pointer);
        return;
    }
    lv_point_t point;
    lv_indev_get_point(pointer, &point);
    if (lv_event_get_code(event) == LV_EVENT_PRESSED) {
        swipe_start = point;
        return;
    }
    int dx = point.x - swipe_start.x, dy = point.y - swipe_start.y;
    if (abs(dx) < 56 || abs(dx) < abs(dy) * 2) return;
    lv_indev_wait_release(pointer);
    size_t total = (app_count + GRID_PAGE_SIZE - 1) / GRID_PAGE_SIZE;
    if (dx < 0 && page_index + 1 < total) {
        select_app((page_index + 1) * GRID_PAGE_SIZE);
        animate_home = true;
    } else if (dx > 0 && page_index > 0) {
        select_app((page_index - 1) * GRID_PAGE_SIZE);
        animate_home = true;
    }
}

static void manage_from_home(lv_event_t *event)
{
    size_t index = (size_t)(uintptr_t)lv_event_get_user_data(event);
    if (page != LIBRARY || pin_locked || home_touch_blocked() || index >= app_count || atomic_load(&busy)) return;
    lv_indev_t *pointer = lv_indev_active();
    if (pointer) lv_indev_wait_release(pointer);
    select_app(index);
    switch_page(MANAGE);
}

static void wallpaper(lv_event_t *event)
{
    static const uint32_t colors[] = {0x3D809A, 0x4F99A6, 0x859DDC};
    lv_layer_t *layer = lv_event_get_layer(event);
    for (int i = 0; i < 3; ++i) {
        lv_draw_arc_dsc_t arc;
        lv_draw_arc_dsc_init(&arc);
        arc.center = (lv_point_t){width + 16, height * 3 / 5};
        arc.radius = 180 + i * 44;
        arc.start_angle = 96;
        arc.end_angle = 271;
        arc.width = 18 + i * 4;
        arc.color = lv_color_hex(colors[i]);
        arc.opa = LV_OPA_20;
        arc.rounded = 1;
        lv_draw_arc(layer, &arc);
    }
}

static void dock_press(lv_event_t *event)
{
    (void)event;
    lv_indev_t *pointer = lv_indev_active();
    if (pointer && home_touch_blocked()) lv_indev_wait_release(pointer);
}

static lv_obj_t *dock_shortcut(lv_obj_t *dock, int x, int w, const char *symbol,
                              const char *caption, uint32_t accent, action_t action)
{
    lv_obj_t *tile = box(dock, x, 0, w, 90, CARD, 18);
    lv_obj_set_style_bg_opa(tile, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(tile, LV_OPA_60, LV_STATE_PRESSED);
    lv_obj_set_style_opa(tile, LV_OPA_50, LV_STATE_DISABLED);
    lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(tile, dock_press, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(tile, click, LV_EVENT_CLICKED, (void *)(uintptr_t)action);
    lv_obj_t *icon = box(tile, (w - 52) / 2, 8, 52, 52, accent, 15);
    lv_obj_t *mark = label(icon, 0, 0, 52, symbol, &lv_font_montserrat_24, TEXT);
    lv_obj_set_style_text_align(mark, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(mark);
    lv_obj_t *name = label(tile, 0, 66, w, caption, &lv_font_montserrat_16, TEXT);
    lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
    if (action == OPEN_PORTAL) portal_dock_icon = icon;
    return tile;
}

static void render_app_tile(lv_obj_t *catalog, size_t index, size_t slot)
{
    static const uint32_t colors[] = {0x267A71, 0x2F62A4, 0x9A513D, 0x993D70, 0x684BA4, 0x206B91};
    const int tile_w = content_width / GRID_COLUMNS;
    const int x = (slot % GRID_COLUMNS) * tile_w, y = (slot / GRID_COLUMNS) * 126;
    lv_obj_t *tile = box(catalog, x, y, tile_w, 124, CARD, 18);
    lv_obj_set_style_bg_opa(tile, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(tile, LV_OPA_70, LV_STATE_PRESSED);
    lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK | LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_event_cb(tile, select_row, LV_EVENT_CLICKED, (void *)(uintptr_t)index);
    lv_obj_add_event_cb(tile, manage_from_home, LV_EVENT_LONG_PRESSED, (void *)(uintptr_t)index);

    char title[56], monogram[3] = {0};
    app_title(title, &apps[index]);
    uint32_t hash = 0;
    size_t letters = 0;
    bool word_start = true;
    for (const unsigned char *p = (const unsigned char *)title; *p; ++p) {
        hash = hash * 33u + *p;
        if (!isalnum(*p)) word_start = true;
        else if (word_start) {
            if (letters < 2) monogram[letters++] = (char)toupper(*p);
            word_start = false;
        }
    }
    if (!letters) monogram[0] = '#';
    uint32_t accent = colors[hash % (sizeof(colors) / sizeof(colors[0]))];
    lv_obj_t *icon = box(tile, (tile_w - 66) / 2, 6, 66, 66, accent, 19);
    lv_obj_set_style_bg_grad_dir(icon, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_grad_color(icon, lv_color_mix(lv_color_hex(0x0B1220), lv_color_hex(accent), 85), 0);
    lv_obj_set_style_border_width(icon, 1, 0);
    lv_obj_set_style_border_opa(icon, LV_OPA_30, 0);
    lv_obj_set_style_border_color(icon, lv_color_hex(TEXT), 0);
    lv_obj_t *mark = label(icon, 0, 0, 66, monogram, &lv_font_montserrat_24, TEXT);
    lv_obj_set_style_text_align(mark, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(mark);

    lv_obj_t *name = label(tile, 2, 79, tile_w - 4, title, &lv_font_montserrat_16, TEXT);
    lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_height(name, 44);
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
}

static void render_rows(void)
{
    bool manage = page == MANAGE;
    lv_obj_t *catalog = manage ? manage_rows : rows;
    lv_obj_t *previous = manage ? manage_prev : prev_button;
    lv_obj_t *next = manage ? manage_next : next_button;
    lv_obj_t *number = manage ? manage_page : page_label;
    lv_obj_clean(catalog);
    lv_label_set_text_fmt(count_label, "%u installed", (unsigned)app_count);
    size_t per_page = page_size();
    size_t first = page_index * per_page;
    size_t last = first + per_page < app_count ? first + per_page : app_count;
    for (size_t i = first; i < last; i++) {
        if (!manage) {
            render_app_tile(catalog, i, i - first);
            continue;
        }
        bool active = i == selected;
        lv_obj_t *row = box(catalog, 0, (i - first) * (ROW_HEIGHT + ROW_GAP),
                            content_width, ROW_HEIGHT, active ? 0x223B40 : CARD, 14);
        lv_obj_set_style_border_width(row, active ? 2 : 1, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(active ? MINT : LINE), 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, select_row, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        char title[56];
        app_title(title, &apps[i]);
        lv_obj_t *name = label(row, 14, 9, content_width - 118, title,
                               &lv_font_montserrat_24, TEXT);
        lv_obj_set_height(name, 31);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        char size[48];
        snprintf(size, sizeof(size), "%lu KiB%s", (unsigned long)((apps[i].size + 1023u) / 1024u),
                 same_app(&auto_boot, &apps[i]) ? "  |  Auto boot" : "");
        label(row, 14, 44, content_width - 118, size, &lv_font_montserrat_16, MUTED);
        lv_obj_t *badge = box(row, content_width - 96, 19, 74, 34, active ? 0x294E48 : BG, 10);
        lv_obj_t *storage = label(badge, 0, 0, 74,
                                  apps[i].store == APP_STORE_TF ? "SD card" : "Flash",
                                  &lv_font_montserrat_16, active ? MINT : MUTED);
        lv_obj_set_style_text_align(storage, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(storage);
    }
    if (!app_count) {
        lv_obj_t *empty = box(catalog, 0, 0, content_width, 192, CARD, 18);
        label(empty, 20, 24, content_width - 40, "No apps installed",
              &lv_font_montserrat_24, TEXT);
        label(empty, 20, 72, content_width - 40,
              "Enable the portal to install an ESP32-P4 app from your phone or computer.",
              &lv_font_montserrat_20, MUTED);
    }
    if (!manage && animate_home) {
        lv_obj_fade_in(catalog, 180, 0);
        animate_home = false;
    }
    bool multi_page = app_count > per_page;
    lv_obj_set_flag(previous, LV_OBJ_FLAG_HIDDEN, !multi_page);
    lv_obj_set_flag(next, LV_OBJ_FLAG_HIDDEN, !multi_page);
    lv_obj_set_flag(number, LV_OBJ_FLAG_HIDDEN, !multi_page);
    if (multi_page) {
        size_t total = (app_count + per_page - 1) / per_page;
        if (!manage && total <= 7) {
            char dots[64] = {0};
            for (size_t i = 0; i < total; ++i)
                strcat(dots, i == page_index ? "#79E6CF " LV_SYMBOL_BULLET "#  " : LV_SYMBOL_BULLET "  ");
            set_text(number, dots);
        } else lv_label_set_text_fmt(number, "%u / %u", (unsigned)(page_index + 1), (unsigned)total);
    }
}

static void refresh(lv_timer_t *timer)
{
    (void)timer;
    if (manage_home_pending) {
        manage_home_pending = false;
        if (page == MANAGE && !pin_locked) return_home();
    }
    if (home_input_guard && lv_tick_elaps(home_returned_at) >= HOME_INPUT_SETTLE_MS)
        home_input_guard = false;
    if (pin_waiting) {
        uint32_t elapsed = lv_tick_elaps(pin_retry_started);
        if (elapsed >= PIN_RETRY_MS) {
            pin_waiting = false;
            update_pin_mask();
            set_text(pin_message, "Try your PIN again.");
        } else {
            char message[48];
            snprintf(message, sizeof(message), "Try again in %lu s.", (unsigned long)((PIN_RETRY_MS - elapsed + 999) / 1000));
            set_text(pin_message, message);
        }
    }
    set_text(settings_pin_state, launcher_pin_enabled() ? "PIN lock is on" : "PIN lock is off");
    set_text(lv_obj_get_child(settings_pin_toggle, 0), launcher_pin_enabled() ? "Disable PIN" : "Enable PIN");
    enable_button(settings_pin_change, launcher_pin_enabled());
    uint32_t generation = portal_catalog_generation();
    if (generation != catalog_generation && portal_take_storage()) {
        reload_apps();
        if (app_library_get_auto_boot(&auto_boot) != ESP_OK) auto_boot = (app_record_t){0};
        catalog_generation = generation;
        portal_release_storage();
    }
    if (countdown_active) {
        uint32_t elapsed = lv_tick_elaps(countdown_started);
        if (elapsed >= 5000) {
            stop_countdown();
            queue_action(BOOT, &countdown_app);
        } else {
            const char number[] = { (char)('5' - elapsed / 1000), 0 };
            set_text(countdown_number, number);
        }
    }
    if (redraw && (page == LIBRARY || page == MANAGE)) {
        render_rows();
        redraw = false;
    }
    int free_kib = atomic_load(&flash_free_kib);
    int total_kib = atomic_load(&flash_total_kib);
    char flash_space[56];
    if (free_kib >= 0 && total_kib >= 0)
        snprintf(flash_space, sizeof(flash_space), "Internal flash  %d / %d KiB free", free_kib, total_kib);
    else snprintf(flash_space, sizeof(flash_space), "Internal flash space unavailable");
    set_text(flash_space_label, flash_space);
    int percent = atomic_load(&battery_percent);
    char battery[16] = "--";
    if (percent >= 0)
        snprintf(battery, sizeof(battery), "%d%%%s", percent, atomic_load(&charging) ? "+" : "");
    set_text(battery_label, battery);
    lv_obj_set_width(battery_fill, percent < 0 ? 0 : 21 * percent / 100);
    lv_color_t fill = lv_color_hex(percent >= 0 && percent <= 15 ? RED : MINT);
    if (!lv_color_eq(lv_obj_get_style_bg_color(battery_fill, 0), fill))
        lv_obj_set_style_bg_color(battery_fill, fill, 0);

    portal_state_t state = portal_state();
    lv_color_t portal_color = lv_color_hex(state == PORTAL_ONLINE ? 0x22715E : 0x235779);
    if (!lv_color_eq(lv_obj_get_style_bg_color(portal_dock_icon, 0), portal_color))
        lv_obj_set_style_bg_color(portal_dock_icon, portal_color, 0);
    const char *status = "Portal off";
    switch (state) {
    case PORTAL_STARTING: status = "Starting Wi-Fi..."; break;
    case PORTAL_ONLINE: status = "Ready to connect"; break;
    case PORTAL_STOPPING: status = "Stopping Wi-Fi..."; break;
    case PORTAL_OFFLINE: if (!storage_ready()) status = "App storage unavailable"; break;
    case PORTAL_FAILED: status = "Could not start. Restart to retry."; break;
    default: break;
    }
    set_text(portal_status, status);
    set_text(lv_obj_get_child(portal_toggle, 0), state == PORTAL_ONLINE ? "Disable Portal" : "Enable Portal");
    enable_button(portal_toggle, state == PORTAL_ONLINE || (state == PORTAL_OFFLINE && storage_ready()));

    bool working = atomic_load(&busy);
    esp_err_t error = atomic_load(&last_error);
    const char *message = "";
    if (working) message = "Working with app storage...";
    else if (confirm_remove) message = "Tap Confirm to delete the app and its saved data.";
    else if (error == ESP_ERR_TIMEOUT) message = "The portal is using storage. Try again.";
    else if (error == ESP_ERR_INVALID_SIZE) message = "The executable inside this TF BIN is too large to boot.";
    else if (error == ESP_ERR_NOT_FINISHED) message = "Free contiguous internal flash to boot this TF app.";
    else if (error == ESP_ERR_INVALID_RESPONSE) message = "No valid ESP32-P4 app found in this BIN.";
    else if (error == ESP_ERR_INVALID_VERSION) message = "This app does not support this board revision.";
    else if (error != ESP_OK) message = esp_err_to_name(error);
    else if (checkpoint_error == ESP_ERR_NOT_FOUND) message = "Saved data pending. Reconnect app storage and restart.";
    else if (checkpoint_error != ESP_OK) message = "Could not save app settings. Check storage and restart.";

    set_text(message_label, message);
    if (page == MANAGE) {
        bool is_default = app_count && same_app(&auto_boot, &apps[selected]);
        set_text(lv_obj_get_child(default_button, 0), is_default ? "Clear auto boot" : "Set auto boot");
        set_text(lv_obj_get_child(uninstall_button, 0), confirm_remove ? "Confirm uninstall" : "Uninstall");
        set_text(manage_note, working || confirm_remove || error != ESP_OK ? message :
                 !app_count ? "" : is_default ? "Selected app is set to auto boot." :
                 "Select an app to set auto boot or uninstall.");
        enable_button(default_button, app_count && !working);
        enable_button(uninstall_button, app_count && !working && checkpoint_error == ESP_OK);
        enable_button(manage_prev, !working && page_index > 0);
        enable_button(manage_next, !working && (page_index + 1) * page_size() < app_count);
    }

    enable_button(prev_button, !working && page_index > 0);
    enable_button(next_button, !working && (page_index + 1) * page_size() < app_count);
    enable_button(manage_button, !working && app_count);
}

static void portal_field(lv_obj_t *parent, int y, const char *title, const char *value)
{
    lv_obj_t *field = box(parent, 0, y, content_width, 84, CARD, 14);
    label(field, 16, 10, content_width - 32, title, &lv_font_montserrat_16, MUTED);
    label(field, 16, 37, content_width - 32, value, &lv_font_montserrat_24, TEXT);
}

static atomic_bool first_frame_ready;

static void on_refresh_ready(lv_event_t *event)
{
    (void)event;
    atomic_store(&first_frame_ready, true);
    if (awaiting_home_frame && !redraw && page == LIBRARY) {
        awaiting_home_frame = false;
        ESP_LOGI(TAG, "Manage Apps: Home frame rendered");
    }
}

static void make_boot_popup(void)
{
    boot_layer = box(lv_layer_top(), 0, 0, width, height, 0x040811, 0);
    lv_obj_set_style_bg_opa(boot_layer, LV_OPA_70, 0);
    lv_obj_add_flag(boot_layer, LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_CLICKABLE);

    const int card_width = content_width, card_height = 356;
    lv_obj_t *card = box(boot_layer, (width - card_width) / 2, (height - card_height) / 2,
                         card_width, card_height, CARD, 22);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(LINE), 0);
    const int inset = 22, inner_width = card_width - 2 * inset;
    label(card, inset, 18, inner_width, "Booting", &lv_font_montserrat_20, MINT);
    boot_name = label(card, inset, 46, inner_width, "", &lv_font_montserrat_24, TEXT);
    lv_obj_set_height(boot_name, 68);
    lv_label_set_long_mode(boot_name, LV_LABEL_LONG_DOT);

    boot_scene = boot_animation_create(card);
    lv_obj_set_pos(boot_scene, (card_width - BOOT_ANIMATION_WIDTH) / 2, 120);
    boot_stage = label(card, inset, 285, inner_width - 64, "", &lv_font_montserrat_16, MUTED);
    boot_percent = label(card, card_width - inset - 60, 285, 60, "0%", &lv_font_montserrat_16, MINT);
    lv_obj_set_style_text_align(boot_percent, LV_TEXT_ALIGN_RIGHT, 0);

    boot_bar = lv_bar_create(card);
    lv_obj_remove_style_all(boot_bar);
    lv_obj_set_pos(boot_bar, inset, 313);
    lv_obj_set_size(boot_bar, inner_width, 12);
    lv_obj_set_style_radius(boot_bar, 6, LV_PART_MAIN);
    lv_obj_set_style_radius(boot_bar, 6, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(boot_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(boot_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(boot_bar, lv_color_hex(LINE), LV_PART_MAIN);
    lv_obj_set_style_bg_color(boot_bar, lv_color_hex(MINT), LV_PART_INDICATOR);
    lv_bar_set_range(boot_bar, 0, 100);

    boot_timer = lv_timer_create(update_boot_popup, 50, NULL);
    lv_timer_pause(boot_timer);
}

static void make_ui(void)
{
    if (!ksdiy_lvgl_lock(-1)) return;
    lv_obj_t *screen = lv_screen_active();
    lv_display_t *display = lv_obj_get_display(screen);
    width = lv_display_get_horizontal_resolution(display);
    height = lv_display_get_vertical_resolution(display);
    content_width = width - 2 * MARGIN;
    ESP_LOGI(TAG, "Touch UI viewport: %d x %d", width, height);
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(screen, lv_color_hex(BG), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_grad_color(screen, lv_color_hex(0x1D4867), 0);
    lv_obj_set_style_bg_grad_dir(screen, LV_GRAD_DIR_VER, 0);
    lv_obj_add_event_cb(screen, wallpaper, LV_EVENT_DRAW_MAIN, NULL);

    lv_obj_t *header = box(screen, 0, 0, width, 90, BG, 0);
    lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, 0);
    lv_obj_t *logo = box(header, MARGIN, 24, 44, 44, MINT, 13);
    lv_obj_t *mark = label(logo, 0, 0, 44, "B", &lv_font_montserrat_24, INK);
    lv_obj_set_style_text_align(mark, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(mark);
    label(header, 80, 35, width - 184, "BSVV Launcher", &lv_font_montserrat_20, TEXT);
    lv_obj_t *battery = box(header, width - 109, 38, 27, 15, CARD, 4);
    lv_obj_set_style_border_width(battery, 1, 0);
    lv_obj_set_style_border_color(battery, lv_color_hex(MUTED), 0);
    box(header, width - 82, 42, 3, 7, MUTED, 1);
    battery_fill = box(battery, 2, 2, 0, 9, MINT, 2);
    battery_label = label(header, width - 73, 36, 63, "--", &lv_font_montserrat_16, MUTED);

    const int top = 98;
    int usable_height = height - top - MARGIN;
    for (int i = 0; i < PAGE_COUNT; i++) {
        pages[i] = box(screen, MARGIN, top, content_width, usable_height, BG, 0);
        if (i != LIBRARY) lv_obj_add_flag(pages[i], LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_t *library = pages[LIBRARY];
    lv_obj_set_style_bg_opa(library, LV_OPA_TRANSP, 0);
    label(library, 0, 0, content_width, "Home", &lv_font_montserrat_40, TEXT);
    count_label = label(library, content_width - 140, 16, 140, "", &lv_font_montserrat_16, MUTED);
    lv_obj_set_style_text_align(count_label, LV_TEXT_ALIGN_RIGHT, 0);
    flash_space_label = label(library, 0, 51, content_width, "", &lv_font_montserrat_16, MUTED);
    rows = box(library, 0, 92, content_width, 378, BG, 0);
    lv_obj_set_style_bg_opa(rows, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(rows, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(rows, home_swipe, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(rows, home_swipe, LV_EVENT_PRESSING, NULL);
    int half = (content_width - 12) / 2;
    prev_button = button(library, 60, 473, 44, 42, LV_SYMBOL_LEFT, PREV, false);
    next_button = button(library, content_width - 104, 473, 44, 42, LV_SYMBOL_RIGHT, NEXT, false);
    page_label = label(library, 105, 485, content_width - 210, "", &lv_font_montserrat_16, MUTED);
    lv_label_set_recolor(page_label, true);
    lv_obj_set_style_text_align(page_label, LV_TEXT_ALIGN_CENTER, 0);
    message_label = label(library, 0, usable_height - 153, content_width, "", &lv_font_montserrat_16, TEXT);

    lv_obj_t *dock = box(library, 0, usable_height - 96, content_width, 94, BG, 25);
    lv_obj_set_style_bg_opa(dock, LV_OPA_80, 0);
    lv_obj_set_style_border_width(dock, 1, 0);
    lv_obj_set_style_border_color(dock, lv_color_hex(0x547389), 0);
    int shortcut = (content_width - 8) / 4;
    manage_button = dock_shortcut(dock, 4, shortcut, LV_SYMBOL_LIST, "Manage", 0x33556C, OPEN_MANAGE);
    portal_button = dock_shortcut(dock, 4 + shortcut, shortcut, LV_SYMBOL_WIFI, "Portal", 0x235779, OPEN_PORTAL);
    dock_shortcut(dock, 4 + 2 * shortcut, shortcut, LV_SYMBOL_SETTINGS, "Settings", 0x484D78, OPEN_SETTINGS);
    dock_shortcut(dock, 4 + 3 * shortcut, shortcut, LV_SYMBOL_FILE, "About", 0x68466D, OPEN_ABOUT);

    const char *developer_credit = "Developed by #FF7900 9W2RAR#\nPreviously known as #FF7900 9W3SPY#";
    lv_obj_t *portal = pages[PORTAL];
    label(portal, 0, 0, content_width, "Web Portal", &lv_font_montserrat_40, TEXT);
    portal_status = label(portal, 0, 58, content_width, "", &lv_font_montserrat_20, MINT);
    portal_field(portal, 118, "Wi-Fi network (SSID)", portal_ssid());
    portal_field(portal, 214, "Wi-Fi password", portal_password());
    char url[48];
    snprintf(url, sizeof(url), "https://%s", portal_ip());
    portal_field(portal, 310, "Open in your browser", url);
    label(portal, 0, 420, content_width,
          "Join this Wi-Fi network on your phone or computer, then open the address above.",
          &lv_font_montserrat_20, MUTED);
    lv_obj_t *portal_credit = label(portal, 0, 492, content_width, developer_credit,
                                  &lv_font_montserrat_16, MUTED);
    lv_label_set_recolor(portal_credit, true);
    portal_toggle = button(portal, 0, usable_height - 120, content_width, 52, "Disable Portal", TOGGLE_PORTAL, false);

    lv_obj_t *about = pages[ABOUT];
    label(about, 0, 0, content_width, "About", &lv_font_montserrat_40, TEXT);
    label(about, 0, 65, content_width, "BSVV Launcher", &lv_font_montserrat_32, TEXT);
    lv_obj_t *version = label(about, 0, 108, content_width, "", &lv_font_montserrat_20, MINT);
    lv_label_set_text_fmt(version, "Version %s", esp_app_get_description()->version);
    lv_obj_t *credit = label(about, 0, 168, content_width, developer_credit,
                             &lv_font_montserrat_20, TEXT);
    lv_label_set_recolor(credit, true);
    label(about, 0, 228, content_width, "BSVV Team\nInspired by bmorcelli/Launcher",
          &lv_font_montserrat_20, TEXT);
    lv_obj_t *licenses = box(about, 0, 311, content_width, 202, CARD, 16);
    label(licenses, 16, 14, content_width - 32, "Third-party licenses", &lv_font_montserrat_20, TEXT);
    label(licenses, 16, 52, content_width - 32,
          "ESP-IDF, KSDIY BSP, ST7102, ST7123, ESP-Hosted and Wi-Fi Remote: Apache 2.0\nLVGL: MIT\nSee THIRD_PARTY_NOTICES.md",
          &lv_font_montserrat_16, MUTED);
    lv_obj_t *manage = pages[MANAGE];
    label(manage, 0, 0, content_width, "Manage Apps", &lv_font_montserrat_40, TEXT);
    manage_rows = box(manage, 0, 66, content_width, MANAGE_PAGE_SIZE * (ROW_HEIGHT + ROW_GAP), BG, 0);
    manage_prev = button(manage, 0, 421, 112, 48, "Previous", PREV, false);
    manage_next = button(manage, content_width - 112, 421, 112, 48, "Next", NEXT, false);
    manage_page = label(manage, 112, 433, content_width - 224, "", &lv_font_montserrat_16, MUTED);
    lv_obj_set_style_text_align(manage_page, LV_TEXT_ALIGN_CENTER, 0);
    manage_note = label(manage, 0, usable_height - 177, content_width, "", &lv_font_montserrat_16, MUTED);
    default_button = button(manage, 0, usable_height - 122, half, 54, "Set auto boot", SET_AUTO, true);
    uninstall_button = button(manage, half + 12, usable_height - 122, half, 54, "Uninstall", REMOVE, false);

    lv_obj_t *settings = pages[SETTINGS];
    label(settings, 0, 0, content_width, "Settings", &lv_font_montserrat_40, TEXT);
    settings_pin_state = label(settings, 0, 81, content_width, "", &lv_font_montserrat_24, MINT);
    label(settings, 0, 125, content_width, "Require a 6 to 12 digit PIN when the launcher starts.",
          &lv_font_montserrat_20, MUTED);
    settings_pin_toggle = button(settings, 0, 205, content_width, 58, "Enable PIN", PIN_TOGGLE, true);
    settings_pin_change = button(settings, 0, 279, content_width, 58, "Change PIN", PIN_CHANGE, false);
    settings_message = label(settings, 0, 357, content_width, "", &lv_font_montserrat_16, MUTED);

    home_button = button(screen, MARGIN, height - MARGIN - 56, content_width, 56,
                         "Back to Home", BACK, false);
    lv_obj_add_flag(home_button, LV_OBJ_FLAG_HIDDEN);

    countdown_layer = box(lv_layer_top(), 0, 0, width, height, BG, 0);
    lv_obj_add_flag(countdown_layer, LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(countdown_layer, cancel_countdown, LV_EVENT_PRESSED, NULL);
    label(countdown_layer, MARGIN, 139, content_width, "Auto boot", &lv_font_montserrat_40, TEXT);
    countdown_name = label(countdown_layer, MARGIN, 215, content_width, "", &lv_font_montserrat_24, TEXT);
    lv_obj_set_height(countdown_name, 90);
    lv_label_set_long_mode(countdown_name, LV_LABEL_LONG_DOT);
    countdown_number = label(countdown_layer, MARGIN, 349, content_width, "5", &lv_font_montserrat_40, MINT);
    label(countdown_layer, MARGIN, 420, content_width, "Tap anywhere to cancel and choose another app.",
          &lv_font_montserrat_20, MUTED);
    make_boot_popup();
    make_pin_prompt();
    bind_launcher_touch(display);
    if (pin_locked) {
        pin_waiting = pin_storage_status == ESP_OK && launcher_pin_failures() >= PIN_MAX_ATTEMPTS;
        if (pin_waiting) pin_retry_started = lv_tick_get();
        open_pin_prompt(PIN_UNLOCK);
    }
    else start_default_app();
    refresh(NULL);
    lv_timer_create(refresh, 200, NULL);
    /* Let the adapter render on its own stack before switching on the backlight. */
    lv_display_add_event_cb(display, on_refresh_ready, LV_EVENT_REFR_READY, NULL);
    lv_obj_invalidate(screen);
    ksdiy_lvgl_unlock();
}

static void button_task(void *arg)
{
    (void)arg;
    const gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << GPIO_NUM_35) | (1ULL << GPIO_NUM_0),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    if (gpio_config(&cfg) != ESP_OK) return;
    int last_prev = gpio_get_level(GPIO_NUM_35), last_next = gpio_get_level(GPIO_NUM_0);
    for (;;) {
        int prev = gpio_get_level(GPIO_NUM_35), next = gpio_get_level(GPIO_NUM_0);
        if (((last_prev && !prev) || (last_next && !next)) && ksdiy_lvgl_lock(25)) {
            if (pin_locked || !lv_obj_has_flag(pin_layer, LV_OBJ_FLAG_HIDDEN)) {
                ksdiy_lvgl_unlock();
                last_prev = prev;
                last_next = next;
                vTaskDelay(pdMS_TO_TICKS(45));
                continue;
            }
            if (countdown_active) stop_countdown();
            else if (page != LIBRARY && page != MANAGE) switch_page(LIBRARY);
            else if (app_count && !atomic_load(&busy)) {
                size_t offset = last_prev && !prev ? app_count - 1 : 1;
                select_app((selected + offset) % app_count);
            }
            ksdiy_lvgl_unlock();
        }
        last_prev = prev;
        last_next = next;
        vTaskDelay(pdMS_TO_TICKS(45));
    }
}

static void action_task(void *arg)
{
    (void)arg;
    app_command_t command;
    for (;;) {
        if (xQueueReceive(commands, &command, portMAX_DELAY) != pdTRUE) continue;
        esp_err_t err = ESP_ERR_TIMEOUT;
        if (portal_take_storage()) {
            if (command.action == BOOT) {
                err = app_library_prepare_boot(&command.app, report_boot_progress);
                if (err == ESP_OK) {
                    /* Allow LVGL to show the final progress frame before reboot. */
                    vTaskDelay(pdMS_TO_TICKS(240));
                    esp_restart();
                }
            } else {
                err = app_library_remove(&command.app);
                if (err == ESP_OK) portal_catalog_changed();
            }
            portal_release_storage();
        }
        atomic_store(&last_error, err);
        atomic_store(&busy, false);
    }
}

static void storage_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (portal_take_storage()) {
            uint64_t total, free_bytes;
            bool ready = app_library_space(APP_STORE_FLASH, &total, &free_bytes);
            atomic_store(&flash_total_kib, ready ? (int)(total / 1024) : -1);
            atomic_store(&flash_free_kib, ready ? (int)(free_bytes / 1024) : -1);
            portal_release_storage();
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

static void battery_task(void *arg)
{
    (void)arg;
    if (axp2101_enable_pmu_adc_channels() != ESP_OK) return;
    for (;;) {
        uint8_t percent = 0;
        axp2101_batt_status_t status = AXP2101_BATT_NOT_PRESENT;
        bool present = axp2101_get_battery_status(&status) == ESP_OK && status != AXP2101_BATT_NOT_PRESENT;
        bool valid = present && axp2101_get_battery_percentage(&percent) == ESP_OK && percent <= 100;
        atomic_store(&battery_percent, valid ? percent : -1);
        atomic_store(&charging, status == AXP2101_BATT_CHARGING || status == AXP2101_BATT_CHARGED);
        vTaskDelay(pdMS_TO_TICKS(10000));
    }
}

void app_main(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    bool trial_boot = running && running->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0;
    app_library_init();
    checkpoint_error = app_library_capture_previous_app_data();
    if (checkpoint_error != ESP_OK)
        ESP_LOGW(TAG, "App data checkpoint: %s", esp_err_to_name(checkpoint_error));

    pin_storage_status = launcher_pin_init();
    pin_locked = pin_storage_status != ESP_OK || launcher_pin_enabled();
    if (pin_storage_status != ESP_OK)
        ESP_LOGE(TAG, "Could not read launcher PIN settings: %s", esp_err_to_name(pin_storage_status));
    ESP_ERROR_CHECK(ksdiy_lcd_backlight_init());
    ESP_ERROR_CHECK(ksdiy_lcd_set_brightness(0));
    ksdiy_lvgl_port_init();
    commands = xQueueCreate(1, sizeof(app_command_t));
    if (!commands || !portal_init() || !ksdiy_lvgl_is_ready()) {
        ESP_LOGE(TAG, "Launcher services could not be initialized");
        return;
    }
    if (!trial_boot) app_library_get_auto_boot(&auto_boot);
    reload_apps();
    make_ui();
    TickType_t started = xTaskGetTickCount();
    while (!atomic_load(&first_frame_ready) &&
           xTaskGetTickCount() - started < pdMS_TO_TICKS(2000)) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    bool rendered = atomic_load(&first_frame_ready);
    if (!rendered) ESP_LOGW(TAG, "First launcher frame timed out");
    if (trial_boot && rendered) {
        esp_err_t repair = app_library_repair_launcher_factory();
        if (repair == ESP_OK) esp_restart();
        ESP_LOGE(TAG, "Launcher update could not be promoted: %s", esp_err_to_name(repair));
        atomic_store(&last_error, repair);
    }
    if (!trial_boot && rendered) app_library_cleanup_applied_launcher_update();
    ESP_ERROR_CHECK(ksdiy_lcd_set_brightness(190));
    xTaskCreate(button_task, "keys", 3072, NULL, 5, NULL);
    if (xTaskCreate(action_task, "app_actions", 10240, NULL, 6, NULL) != pdPASS)
        ESP_LOGE(TAG, "Could not start app actions task");
    xTaskCreate(battery_task, "battery", 3072, NULL, 4, NULL);
    xTaskCreate(storage_task, "storage_space", 6144, NULL, 3, NULL);
    ESP_LOGI(TAG, "BSVV Launcher %s ready", esp_app_get_description()->version);
}
