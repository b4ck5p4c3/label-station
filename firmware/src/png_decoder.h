#pragma once

#include <stddef.h>
#include <stdint.h>

#include <esp_err.h>

typedef struct {
    size_t width_px;
    size_t height_px;
    const uint8_t *pixels;
} png_print_image_t;

esp_err_t png_decode_1bpp(const uint8_t *data, size_t length, png_print_image_t *image);
