#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

void error_fatal(const char *file, int line, const char *format, ...)
    __attribute__((noreturn, format(printf, 3, 4)));

#define FATAL(...) error_fatal(__FILE__, __LINE__, __VA_ARGS__)

#define ERROR_CHECK(expr)                                                   \
    do {                                                                    \
        esp_err_t error_check_err_ = (expr);                                \
        if (error_check_err_ != ESP_OK) {                                   \
            FATAL("%s failed: %s", #expr, esp_err_to_name(error_check_err_)); \
        }                                                                   \
    } while (0)

#ifdef __cplusplus
}
#endif
