#include "led.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <led_strip.h>

static const char *TAG = "led";

static led_strip_handle_t strip;
static TaskHandle_t task_handle;
static atomic_int current_status = LED_STATUS_NO_WIFI;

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

// ----------------------------------------- SOS Indicator -----------------------------------------

#define SOS_DOT_MS 150
#define SOS_DASH_MS 450
#define SOS_SYMBOL_GAP_MS 150
#define SOS_LETTER_GAP_MS 450
#define SOS_REPEAT_GAP_MS 1000

typedef struct {
    bool on;
    uint32_t duration_ms;
} sos_segment_t;

static const sos_segment_t sos_pattern[] = {
    {true, SOS_DOT_MS},         {false, SOS_SYMBOL_GAP_MS}, {true, SOS_DOT_MS},
    {false, SOS_SYMBOL_GAP_MS}, {true, SOS_DOT_MS},         {false, SOS_SYMBOL_GAP_MS},
    {false, SOS_LETTER_GAP_MS}, {true, SOS_DASH_MS},        {false, SOS_SYMBOL_GAP_MS},
    {true, SOS_DASH_MS},        {false, SOS_SYMBOL_GAP_MS}, {true, SOS_DASH_MS},
    {false, SOS_SYMBOL_GAP_MS}, {false, SOS_LETTER_GAP_MS}, {true, SOS_DOT_MS},
    {false, SOS_SYMBOL_GAP_MS}, {true, SOS_DOT_MS},         {false, SOS_SYMBOL_GAP_MS},
    {true, SOS_DOT_MS},         {false, SOS_SYMBOL_GAP_MS}, {false, SOS_REPEAT_GAP_MS},
};

// ------------------------------------------- Led Task --------------------------------------------

#define LED_DIM_PCT 25

static uint8_t led_dim(uint8_t value)
{
    return (uint8_t)((uint32_t)value * LED_DIM_PCT / 100U);
}

static void led_show(uint8_t red, uint8_t green, uint8_t blue)
{
    esp_err_t err = led_strip_set_pixel(strip, 0, red, green, blue);
    if (err == ESP_OK) {
        err = led_strip_refresh(strip);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "LED update failed: %s", esp_err_to_name(err));
    }
}

static void led_task(void *arg)
{
    (void)arg;

    int active_status = -1;
    TickType_t animation_started = 0;
    size_t sos_index = 0;

    for (;;) {
        led_status_t status = (led_status_t)atomic_load(&current_status);
        if ((int)status != active_status) {
            active_status = (int)status;
            animation_started = xTaskGetTickCount();
            sos_index = 0;
        }

        uint32_t delay_ms = UINT32_MAX;

        switch (status) {
        case LED_STATUS_NO_WIFI: {
            uint32_t elapsed = (xTaskGetTickCount() - animation_started) * portTICK_PERIOD_MS;
            led_show(0, 0, led_dim(led_breath_level(elapsed)));
            delay_ms = LED_BREATH_STEP_MS;
            break;
        }

        case LED_STATUS_WIFI_CONNECTED: {
            led_show(0, led_dim(255), 0);
            delay_ms = UINT32_MAX;
            break;
        }

        case LED_STATUS_FATAL_ERROR: {
            const sos_segment_t *segment = &sos_pattern[sos_index];
            led_show(segment->on ? 255 : 0, 0, 0);
            delay_ms = segment->duration_ms;
            sos_index = (sos_index + 1) % (sizeof(sos_pattern) / sizeof(sos_pattern[0]));
            break;
        }
        }

        TickType_t wait_ticks = (delay_ms == UINT32_MAX) ? portMAX_DELAY : pdMS_TO_TICKS(delay_ms);
        ulTaskNotifyTake(pdTRUE, wait_ticks);
    }
}

static void start_task(void)
{
    if (xTaskCreate(led_task, "led", 4096, NULL, 3, &task_handle) != pdPASS) {
        ESP_LOGW(TAG, "failed to start LED task");
    }
}

// ------------------------------------------ Public API -------------------------------------------

esp_err_t led_init(void)
{
    led_strip_config_t strip_config = {
        .strip_gpio_num = 48,
        .max_leds = 1,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
    };

    led_strip_rmt_config_t rmt_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10000000,
    };

    esp_err_t err = led_strip_new_rmt_device(&strip_config, &rmt_config, &strip);
    if (err != ESP_OK) {
        return err;
    }

    led_show(0, 0, 0);

    atomic_init(&current_status, LED_STATUS_NO_WIFI);
    start_task();

    return ESP_OK;
}

void led_set_status(led_status_t status)
{
    int previous = atomic_exchange(&current_status, (int)status);
    if (previous == (int)status) {
        return;
    }

    TaskHandle_t handle = task_handle;
    if (handle != NULL) {
        xTaskNotifyGive(handle);
    }
}
