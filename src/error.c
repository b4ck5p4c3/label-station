#include "error.h"

#include "led.h"

#include <stdarg.h>
#include <stdio.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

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

    led_set_status(LED_STATUS_FATAL_ERROR);

    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}
