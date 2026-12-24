#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <esp_err.h>

#define PT_STATUS_RAW_LENGTH 32
#define PT_STATUS_HEADER_0 0x80
#define PT_STATUS_HEADER_1 0x20
#define PT_STATUS_HEADER_2 0x42
#define PT_HEAD_WIDTH_PX 128
#define PT_HEAD_WIDTH_BYTES (PT_HEAD_WIDTH_PX / 8)
#define PT_DPI 180

typedef struct {
    uint16_t error;
    uint8_t media_width_mm;
    uint8_t media_type;
    uint8_t mode;
    uint8_t status_type;
    uint8_t phase_type;
    uint16_t phase_number;
    uint8_t notification_number;
    uint8_t tape_color;
    uint8_t text_color;
    uint32_t hw_setting;
} pt_status_t;

typedef enum {
    PT_PIXEL_FORMAT_BITMAP,
    PT_PIXEL_FORMAT_PIXELS,
} pt_pixel_format_t;

typedef struct {
    bool has_density;
    uint8_t density;
    bool has_mode;
    bool auto_cut;
    bool mirror;
    bool has_advanced;
    bool draft;
    bool half_cut;
    bool no_chain;
    bool special_tape;
    bool high_res;
    bool no_clearing;
    bool has_margin;
    uint16_t margin;
} pt_settings_t;

typedef struct {
    bool cut;
    pt_settings_t settings;
} pt_print_options_t;

esp_err_t pt_register(void);

esp_err_t pt_send(const uint8_t *command,
                  size_t command_length,
                  uint8_t *response,
                  size_t response_capacity,
                  size_t *response_length);

esp_err_t pt_get_status(pt_status_t *status);
esp_err_t pt_initialize(void);
esp_err_t pt_feed(void);
esp_err_t pt_cut(void);
esp_err_t pt_lf(void);
esp_err_t pt_apply_settings(const pt_settings_t *settings);

esp_err_t pt_print(const uint8_t *pixels,
                   size_t pixels_length,
                   size_t width_px,
                   size_t length_px,
                   pt_pixel_format_t format,
                   const pt_print_options_t *options,
                   size_t *out_width_px,
                   size_t *out_length_px);

size_t pt_printable_width_px(uint8_t media_width_mm);
