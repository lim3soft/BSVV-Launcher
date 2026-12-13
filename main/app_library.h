#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "osptek_handoff.h"

typedef enum { APP_STORE_FLASH=0, APP_STORE_TF=1 } app_store_t;
typedef struct {
    char name[56];
    uint32_t size;
    app_store_t store;
} app_record_t;

typedef struct app_library_writer app_library_writer_t;

void app_library_init(void);
/* Call with the storage lock after initialization. */
bool app_library_probe_tf(void);
bool app_library_tf_detected(void);
esp_err_t app_library_format_tf(void);
esp_err_t app_library_get_auto_boot(app_record_t *app);
esp_err_t app_library_set_auto_boot(const app_record_t *app);
esp_err_t app_library_capture_previous_app_data(void);
bool app_library_ready(app_store_t store);
/* Returns a heap-allocated snapshot. Caller releases it with free(). */
size_t app_library_list(app_record_t **out);
esp_err_t app_library_upload_begin(const char *name, app_store_t store, size_t expected_size,
                                   app_library_writer_t **writer);
esp_err_t app_library_update_begin(const char *name, app_store_t store, size_t expected_size,
                                   app_library_writer_t **writer);
esp_err_t app_library_launcher_update_begin(size_t expected_size, app_library_writer_t **writer);
esp_err_t app_library_upload_write(app_library_writer_t *writer,
                                   const void *data, size_t size);
/* Validates the staged ESP image, computes its digest, and atomically installs it. */
esp_err_t app_library_upload_finish(app_library_writer_t *writer,
                                    size_t expected_size, char digest_hex[65]);
void app_library_upload_abort(app_library_writer_t *writer);
bool app_library_launcher_update_pending(void);
esp_err_t app_library_stage_launcher_update(void);
esp_err_t app_library_repair_launcher_factory(void);
void app_library_cleanup_applied_launcher_update(void);
esp_err_t app_library_save(const char *name,app_store_t store,const uint8_t *data,size_t size);
esp_err_t app_library_remove(const app_record_t *app);
typedef enum {
    BOOT_OPENING, BOOT_READING, BOOT_ERASING, BOOT_WRITING, BOOT_VERIFYING,
    BOOT_RESTORING, BOOT_STARTING
} app_boot_phase_t;
typedef void (*app_boot_progress_t)(app_boot_phase_t phase, unsigned percent);
/* Prepare the boot ticket while the storage lock is held. The caller restarts. */
esp_err_t app_library_prepare_boot(const app_record_t *app, app_boot_progress_t progress);
bool app_library_space(app_store_t store, uint64_t *total, uint64_t *free_bytes);
size_t app_library_free_bytes(app_store_t store);
