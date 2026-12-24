#include "png_decoder.h"

#include <stdbool.h>
#include <string.h>

#include <esp_attr.h>
#include <esp_log.h>

#define PNG_MAX_BUFFERED_PIXELS 512
#define PNG_MAX_PIXELS (512u * 1024u)
#undef ARDUINO_ESP32S3_DEV
#include "PNGdec.h"
#include "png.inl"

static const char *TAG = "png_decoder";

static EXT_RAM_BSS_ATTR PNGIMAGE png_image;
static EXT_RAM_BSS_ATTR uint16_t png_rgb_pixels[PNG_MAX_PIXELS];
static EXT_RAM_BSS_ATTR uint8_t png_ink_pixels[PNG_MAX_PIXELS];

static size_t png_rows_decoded;

static int png_draw_callback(PNGDRAW *draw)
{
    bool invalid_row = draw->y < 0 || draw->iWidth <= 0;
    if (invalid_row) {
        return 0;
    }

    size_t width = (size_t)draw->iWidth;
    size_t offset = (size_t)draw->y * width;
    bool out_of_bounds = offset > PNG_MAX_PIXELS - width;
    if (out_of_bounds) {
        return 0;
    }

    PNGRGB565(draw, png_rgb_pixels + offset, PNG_RGB565_LITTLE_ENDIAN, 0x00FFFFFF, draw->iHasAlpha);
    png_rows_decoded++;
    return 1;
}

esp_err_t png_decode_1bpp(const uint8_t *data, size_t length, png_print_image_t *image)
{
    bool invalid_args = data == NULL || image == NULL || length == 0 || length > (size_t)INT32_MAX;
    if (invalid_args) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(&png_image, 0, sizeof(png_image));
    int rc = PNG_openRAM(&png_image, (uint8_t *)data, (int)length, png_draw_callback);
    bool open_failed = rc != PNG_SUCCESS;
    if (open_failed) {
        ESP_LOGW(TAG, "PNG open failed: %d", rc);
        return ESP_ERR_INVALID_ARG;
    }

    bool unsupported_format = png_image.ucBpp != 1 ||
        (png_image.ucPixelType != PNG_PIXEL_GRAYSCALE &&
         png_image.ucPixelType != PNG_PIXEL_INDEXED);
    if (unsupported_format) {
        ESP_LOGW(TAG, "unsupported PNG format");
        return ESP_ERR_INVALID_ARG;
    }

    bool invalid_dimensions = png_image.iWidth <= 0 || png_image.iHeight <= 0;
    if (invalid_dimensions) {
        return ESP_ERR_INVALID_SIZE;
    }

    size_t width = (size_t)png_image.iWidth;
    size_t height = (size_t)png_image.iHeight;
    bool image_too_large = width > PNG_MAX_BUFFERED_PIXELS / 4 || height > PNG_MAX_PIXELS / width;
    if (image_too_large) {
        ESP_LOGW(TAG, "PNG image too large");
        return ESP_ERR_INVALID_SIZE;
    }

    png_rows_decoded = 0;
    rc = DecodePNG(&png_image, NULL, 0);
    bool decode_failed = rc != PNG_SUCCESS || png_image.iError != PNG_SUCCESS ||
        png_rows_decoded != height;
    if (decode_failed) {
        ESP_LOGW(TAG, "PNG decode failed: rc=%d error=%d", rc, png_image.iError);
        return ESP_ERR_INVALID_ARG;
    }

    size_t pixel_count = width * height;
    for (size_t i = 0; i < pixel_count; i++) {
        png_ink_pixels[i] = png_rgb_pixels[i] != 0xFFFF ? 1 : 0;
    }

    image->width_px = width;
    image->height_px = height;
    image->pixels = png_ink_pixels;
    return ESP_OK;
}
