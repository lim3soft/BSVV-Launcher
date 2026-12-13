#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

enum { PIN_MIN_DIGITS = 6, PIN_MAX_DIGITS = 12, PIN_MAX_ATTEMPTS = 5 };

esp_err_t launcher_pin_init(void);
bool launcher_pin_enabled(void);
bool launcher_pin_valid(const char *pin);
uint8_t launcher_pin_failures(void);
esp_err_t launcher_pin_check(const char *pin, bool *matches);
esp_err_t launcher_pin_set(const char *pin);
esp_err_t launcher_pin_disable(void);
