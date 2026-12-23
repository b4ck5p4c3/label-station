#include "error.h"

#include "led.h"

#include <stdarg.h>
#include <stdio.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define SOS_DOT_MS 150
#define SOS_DASH_MS 450
#define SOS_SYMBOL_GAP_MS 150
#define SOS_LETTER_GAP_MS 450
#define SOS_REPEAT_GAP_MS 1000

static void sos_blink(void) __attribute__((noreturn));

static void sos_mark(uint32_t duration_ms)
{
    led_set_color(255, 0, 0);
    vTaskDelay(pdMS_TO_TICKS(duration_ms));
    led_set_color(0, 0, 0);
    vTaskDelay(pdMS_TO_TICKS(SOS_SYMBOL_GAP_MS));
}

static void sos_blink(void)
{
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

static void error_print(const char *file, int line, const char *format, va_list args)
{
    printf("FATAL %s:%d: ", file, line);
    vprintf(format, args);
    printf("\n");
    fflush(stdout);
}

void error_fatal(const char *file, int line, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    error_print(file, line, format, args);
    va_end(args);

    sos_blink();
}
