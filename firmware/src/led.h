#pragma once

#include <esp_err.h>

typedef enum {
    LED_STATUS_NO_WIFI,
    LED_STATUS_WIFI_CONNECTED,
    LED_STATUS_FATAL_ERROR,
} led_status_t;

esp_err_t led_init(void);
void led_set_status(led_status_t status);
