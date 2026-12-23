#include "led.h"

#include "hardware.h"

#include <stdint.h>

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <led_strip.h>

static const char *TAG = "led";

static led_strip_handle_t strip;
static TaskHandle_t task_handle;

// ------------------------------------------ LED Output -------------------------------------------

#define LED_BRIGHTNESS_PCT 50

static void led_show(uint8_t red, uint8_t green, uint8_t blue)
{
    uint32_t r = (uint32_t)red * LED_BRIGHTNESS_PCT / 100U;
    uint32_t g = (uint32_t)green * LED_BRIGHTNESS_PCT / 100U;
    uint32_t b = (uint32_t)blue * LED_BRIGHTNESS_PCT / 100U;

    esp_err_t err = led_strip_set_pixel(strip, 0, r, g, b);
    if (err == ESP_OK) {
        err = led_strip_refresh(strip);
    } else {
        ESP_LOGW(TAG, "LED update failed: %s", esp_err_to_name(err));
    }
}

// ---------------------------------------- Wi-Fi Indicator ----------------------------------------

#define LED_BREATH_PERIOD_MS 2400
#define LED_BREATH_STEP_MS 20

static uint8_t led_breath_level(uint32_t elapsed_ms)
{
    uint32_t period = LED_BREATH_PERIOD_MS;
    uint32_t half = period / 2;
    uint32_t phase = elapsed_ms % period;
    float t = (phase < half) ? (float)phase / (float)half : (float)(period - phase) / (float)half;
    float eased = t * t * (3.0f - 2.0f * t);
    return (uint8_t)(255.0f * eased);
}

static void blink_no_wifi(void *arg)
{
    (void)arg;

    TickType_t started = xTaskGetTickCount();
    for (;;) {
        uint32_t elapsed = (xTaskGetTickCount() - started) * portTICK_PERIOD_MS;
        led_show(0, 0, led_breath_level(elapsed));
        vTaskDelay(pdMS_TO_TICKS(LED_BREATH_STEP_MS));
    }
}

static void solid_green(void *arg)
{
    (void)arg;

    led_show(0, 255, 0);
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

// ----------------------------------------- SOS Indicator -----------------------------------------

#define SOS_DOT_MS 150
#define SOS_DASH_MS 450
#define SOS_SYMBOL_GAP_MS 150
#define SOS_LETTER_GAP_MS 450
#define SOS_REPEAT_GAP_MS 1000

static void sos_mark(uint32_t duration_ms)
{
    led_show(255, 0, 0);
    vTaskDelay(pdMS_TO_TICKS(duration_ms));
    led_show(0, 0, 0);
    vTaskDelay(pdMS_TO_TICKS(SOS_SYMBOL_GAP_MS));
}

static void blink_sos(void *arg)
{
    (void)arg;

    for (;;) {
        for (int i = 0; i < 3; i++) {
            sos_mark(SOS_DOT_MS);
        }
        vTaskDelay(pdMS_TO_TICKS(SOS_LETTER_GAP_MS));

        for (int i = 0; i < 3; i++) {
            sos_mark(SOS_DASH_MS);
        }
        vTaskDelay(pdMS_TO_TICKS(SOS_LETTER_GAP_MS));

        for (int i = 0; i < 3; i++) {
            sos_mark(SOS_DOT_MS);
        }
        vTaskDelay(pdMS_TO_TICKS(SOS_REPEAT_GAP_MS));
    }
}

// ----------------------------------------- Task Control ------------------------------------------

#define LED_TASK_STACK_SIZE 2048
#define LED_TASK_PRIORITY 3

static void start_task(TaskFunction_t task, const char *name)
{
    if (xTaskCreate(task, name, LED_TASK_STACK_SIZE, NULL, LED_TASK_PRIORITY, &task_handle) !=
        pdPASS) {
        ESP_LOGW(TAG, "failed to start LED task %s", name);
    }
}

// ------------------------------------------ Public API -------------------------------------------

esp_err_t led_init(void)
{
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
        return err;
    }

    led_show(0, 0, 0);

    led_set_status(LED_STATUS_NO_WIFI);

    return ESP_OK;
}

void led_set_status(led_status_t status)
{
    if (task_handle != NULL) {
        vTaskDelete(task_handle);
        task_handle = NULL;
    }

    switch (status) {
    case LED_STATUS_NO_WIFI:
        start_task(blink_no_wifi, "led_no_wifi");
        break;
    case LED_STATUS_WIFI_CONNECTED:
        start_task(solid_green, "led_connected");
        break;
    case LED_STATUS_FATAL_ERROR:
        start_task(blink_sos, "led_sos");
        break;
    }
}
