#include "error.h"

#include <stdarg.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led.h"

#define SOS_DOT_MS 150
#define SOS_DASH_MS 450
#define SOS_SYMBOL_GAP_MS 150
#define SOS_LETTER_GAP_MS 450
#define SOS_REPEAT_GAP_MS 1000
#define SOS_BRIGHTNESS 255

static void sos_mark(uint32_t duration_ms)
{
    led_set_color(LED_COLOR_RED, SOS_BRIGHTNESS);
    vTaskDelay(pdMS_TO_TICKS(duration_ms));
    led_set_color(LED_COLOR_OFF, 0);
    vTaskDelay(pdMS_TO_TICKS(SOS_SYMBOL_GAP_MS));
}

void error_fatal(const char *file, int line, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    printf("FATAL %s:%d: ", file, line);
    vprintf(format, args);
    printf("\n");
    va_end(args);
    fflush(stdout);

    esp_err_t led_err = led_init();
    if (led_err != ESP_OK) {
        printf("FATAL: LED init failed: %s\n", esp_err_to_name(led_err));
        fflush(stdout);
    }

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
