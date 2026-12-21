#include "led.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "hardware.h"
#include "led_strip.h"

static const char *TAG = "led";

static led_strip_handle_t strip;
static SemaphoreHandle_t mutex;
static uint8_t rgb[3];
static uint8_t brightness = 255;

static void led_apply_locked(void)
{
    if (strip == NULL) {
        return;
    }

    uint32_t red = (uint32_t)rgb[0] * brightness / 255U;
    uint32_t green = (uint32_t)rgb[1] * brightness / 255U;
    uint32_t blue = (uint32_t)rgb[2] * brightness / 255U;

    esp_err_t err = led_strip_set_pixel(strip, 0, red, green, blue);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "LED pixel update failed: %s", esp_err_to_name(err));
        return;
    }

    err = led_strip_refresh(strip);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "LED refresh failed: %s", esp_err_to_name(err));
    }
}

esp_err_t led_init(void)
{
    if (strip != NULL) {
        return ESP_OK;
    }

    mutex = xSemaphoreCreateMutex();
    if (mutex == NULL) {
        return ESP_ERR_NO_MEM;
    }

    led_strip_config_t strip_config = {
        .strip_gpio_num = RGB_LED_GPIO,
        .max_leds = 1,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
    };
    led_strip_rmt_config_t rmt_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = RGB_LED_RESOLUTION_HZ,
    };

    esp_err_t err = led_strip_new_rmt_device(&strip_config, &rmt_config, &strip);
    if (err != ESP_OK) {
        vSemaphoreDelete(mutex);
        mutex = NULL;
        return err;
    }

    led_apply_locked();

    return ESP_OK;
}

void led_set_color(uint8_t red, uint8_t green, uint8_t blue)
{
    if (strip == NULL) {
        return;
    }

    xSemaphoreTake(mutex, portMAX_DELAY);

    rgb[0] = red;
    rgb[1] = green;
    rgb[2] = blue;
    led_apply_locked();

    xSemaphoreGive(mutex);
}

void led_set_brightness(uint8_t level)
{
    if (strip == NULL) {
        return;
    }

    xSemaphoreTake(mutex, portMAX_DELAY);

    brightness = level;
    led_apply_locked();

    xSemaphoreGive(mutex);
}
