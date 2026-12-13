#pragma once

#include "direct_layout.h"
#include "esp_err.h"
#include "esp_partition.h"

bool direct_store_init(void);
bool direct_store_ready(void);
const direct_record_t *direct_store_record(unsigned slot);
int direct_store_find(const char *name);
int direct_store_available(void);
uint32_t direct_store_free(void);
bool direct_store_can_fit(uint32_t size);
typedef esp_err_t (*direct_store_reader_t)(void *context, void *buffer, size_t size);
typedef void (*direct_store_progress_t)(void *context, size_t written, size_t total);
esp_err_t direct_store_write_stream(unsigned slot, const char *name, direct_store_reader_t read,
                                    void *context, uint32_t size, const uint8_t digest[32],
                                    direct_store_progress_t progress, void *progress_context);
esp_err_t direct_store_write(unsigned slot, const char *name, const uint8_t *image,
                             uint32_t size, const uint8_t digest[32],
                             direct_store_progress_t progress, void *progress_context);
esp_err_t direct_store_remove(unsigned slot);
esp_err_t direct_store_verify(const direct_record_t *record);
esp_err_t direct_store_read(const direct_record_t *record, size_t offset, void *data, size_t size);
esp_err_t direct_store_arm_recovery(const direct_record_t *record);
esp_err_t direct_store_clear_recovery(void);
