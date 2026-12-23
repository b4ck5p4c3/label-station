#pragma once

#include <stdint.h>

#include <esp_err.h>

esp_err_t led_init(void);
void led_set_color(uint8_t red, uint8_t green, uint8_t blue);
void led_set_brightness(uint8_t level);
