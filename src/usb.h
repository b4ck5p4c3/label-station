#pragma once

#include <stdint.h>

#include <esp_err.h>
#include <usb/usb_host.h>

typedef struct usb_driver usb_driver_t;

typedef esp_err_t (*usb_driver_new_dev_cb_t)(usb_driver_t *driver,
                                             usb_host_client_handle_t client,
                                             usb_device_handle_t device);

typedef void (*usb_driver_dev_gone_cb_t)(usb_driver_t *driver, usb_device_handle_t device);

typedef struct {
    uint16_t vid;
    uint16_t pid;
    const char *name;
    usb_driver_new_dev_cb_t on_new_dev;
    usb_driver_dev_gone_cb_t on_dev_gone;
} usb_driver_config_t;

esp_err_t usb_init(void);
esp_err_t usb_start_monitor(void);
esp_err_t usb_driver_register(const usb_driver_config_t *config, usb_driver_t **out_driver);
