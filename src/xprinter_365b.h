#pragma once

#include "esp_err.h"
#include "usb/usb_host.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XPRINTER_365B_HTTP_PORT 8080
#define XPRINTER_365B_HTTP_CTRL_PORT 32769
#define XPRINTER_365B_RESPONSE_TIMEOUT_MS 250
#define XPRINTER_365B_RESPONSE_CONTINUE_TIMEOUT_MS 100

typedef struct xprinter_365b xprinter_365b_t;

esp_err_t xprinter_365b_start(
    usb_host_client_handle_t client,
    usb_device_handle_t device,
    xprinter_365b_t **out_printer);
void xprinter_365b_stop(xprinter_365b_t *printer);

#ifdef __cplusplus
}
#endif
