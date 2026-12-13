#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "app_library.h"

typedef enum {
    PORTAL_OFFLINE, PORTAL_STARTING, PORTAL_ONLINE, PORTAL_STOPPING, PORTAL_FAILED
} portal_state_t;

bool portal_init(void);
void portal_enable(void);
void portal_disable(void);
portal_state_t portal_state(void);
bool portal_take_storage(void);
void portal_release_storage(void);
const char *portal_ssid(void);
const char *portal_password(void);
const char *portal_ip(void);
uint32_t portal_catalog_generation(void);
void portal_catalog_changed(void);
