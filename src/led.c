#include "led.h"

#include "driver/rmt_tx.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "hardware.h"

static const char *TAG = "led";

static rmt_channel_handle_t s_led_channel;
static rmt_encoder_handle_t s_led_encoder;
static SemaphoreHandle_t s_led_mutex;
static bool s_led_ready;
static led_color_t s_led_color = LED_COLOR_OFF;
static uint8_t s_led_brightness;
static uint8_t s_led_grb[3];

static void led_color_to_rgb(led_color_t color, uint8_t *red, uint8_t *green, uint8_t *blue)
{
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;

    switch (color) {
    case LED_COLOR_RED:
        r = 255;
        break;
    case LED_COLOR_GREEN:
        g = 255;
        break;
    case LED_COLOR_BLUE:
        b = 255;
        break;
    case LED_COLOR_YELLOW:
        r = 255;
        g = 255;
        break;
    case LED_COLOR_CYAN:
        g = 255;
        b = 255;
        break;
    case LED_COLOR_MAGENTA:
        r = 255;
        b = 255;
        break;
    case LED_COLOR_WHITE:
        r = 255;
        g = 255;
        b = 255;
        break;
    case LED_COLOR_OFF:
    default:
        break;
    }

    *red = r;
    *green = g;
    *blue = b;
}

static void led_apply_locked(void)
{
    if (!s_led_ready) {
        return;
    }

    uint8_t red;
    uint8_t green;
    uint8_t blue;
    led_color_to_rgb(s_led_color, &red, &green, &blue);

    s_led_grb[0] = (uint8_t)((uint32_t)green * s_led_brightness / 255U);
    s_led_grb[1] = (uint8_t)((uint32_t)red * s_led_brightness / 255U);
    s_led_grb[2] = (uint8_t)((uint32_t)blue * s_led_brightness / 255U);

    rmt_transmit_config_t config = { .loop_count = 0 };
    esp_err_t err = rmt_transmit(s_led_channel, s_led_encoder, s_led_grb, sizeof(s_led_grb), &config);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "RMT transmit failed: %s", esp_err_to_name(err));
        return;
    }

    err = rmt_tx_wait_all_done(s_led_channel, 100);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "RMT wait failed: %s", esp_err_to_name(err));
        rmt_disable(s_led_channel);
        rmt_enable(s_led_channel);
    }
}

esp_err_t led_init(void)
{
    if (s_led_ready) {
        return ESP_OK;
    }

    s_led_mutex = xSemaphoreCreateMutex();
    if (s_led_mutex == NULL) {
        return ESP_ERR_NO_MEM;
    }

    rmt_channel_handle_t channel = NULL;
    rmt_encoder_handle_t encoder = NULL;

    rmt_tx_channel_config_t channel_config = {
        .gpio_num = RGB_LED_GPIO,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = RGB_LED_RESOLUTION_HZ,
        .mem_block_symbols = 48,
        .trans_queue_depth = 1,
    };

    esp_err_t err = rmt_new_tx_channel(&channel_config, &channel);
    if (err != ESP_OK) {
        vSemaphoreDelete(s_led_mutex);
        s_led_mutex = NULL;
        return err;
    }

    rmt_bytes_encoder_config_t encoder_config = {
        .bit0 = { .level0 = 1, .duration0 = 4, .level1 = 0, .duration1 = 9 },
        .bit1 = { .level0 = 1, .duration0 = 8, .level1 = 0, .duration1 = 5 },
        .flags.msb_first = 1,
    };

    err = rmt_new_bytes_encoder(&encoder_config, &encoder);
    if (err != ESP_OK) {
        rmt_del_channel(channel);
        vSemaphoreDelete(s_led_mutex);
        s_led_mutex = NULL;
        return err;
    }

    err = rmt_enable(channel);
    if (err != ESP_OK) {
        rmt_del_encoder(encoder);
        rmt_del_channel(channel);
        vSemaphoreDelete(s_led_mutex);
        s_led_mutex = NULL;
        return err;
    }

    s_led_channel = channel;
    s_led_encoder = encoder;
    s_led_ready = true;

    xSemaphoreTake(s_led_mutex, portMAX_DELAY);
    led_apply_locked();
    xSemaphoreGive(s_led_mutex);
    return ESP_OK;
}

void led_set_color(led_color_t color, uint8_t brightness)
{
    if (!s_led_ready) {
        return;
    }

    xSemaphoreTake(s_led_mutex, portMAX_DELAY);
    s_led_color = color;
    s_led_brightness = brightness;
    led_apply_locked();
    xSemaphoreGive(s_led_mutex);
}

void led_set_brightness(uint8_t brightness)
{
    if (!s_led_ready) {
        return;
    }

    xSemaphoreTake(s_led_mutex, portMAX_DELAY);
    s_led_brightness = brightness;
    led_apply_locked();
    xSemaphoreGive(s_led_mutex);
}
