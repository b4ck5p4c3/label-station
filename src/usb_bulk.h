#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <esp_err.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <usb/usb_host.h>

#define USB_CHUNK_SIZE 4096
#define USB_TIMEOUT_MS 5000

typedef struct {
    usb_host_client_handle_t client;
    usb_device_handle_t device;
    uint8_t interface_num;
    bool interface_claimed;
    uint8_t ep_out;
    uint8_t ep_in;
    uint16_t ep_in_max_packet;
    usb_transfer_t *out_transfer;
    usb_transfer_t *in_transfer;
    usb_transfer_t *ctrl_transfer;
    SemaphoreHandle_t out_done;
    SemaphoreHandle_t in_done;
    SemaphoreHandle_t ctrl_done;
    bool open;
    bool out_in_flight;
    bool in_in_flight;
} usb_bulk_device_t;

esp_err_t usb_bulk_open(usb_bulk_device_t *dev,
                        usb_host_client_handle_t client,
                        usb_device_handle_t device,
                        uint8_t interface_num);

bool usb_bulk_close(usb_bulk_device_t *dev, bool release_interface);

bool usb_bulk_is_open(const usb_bulk_device_t *dev);

esp_err_t usb_bulk_write(usb_bulk_device_t *dev, const void *data, size_t length);

esp_err_t usb_bulk_read(
    usb_bulk_device_t *dev, void *buffer, size_t capacity, uint32_t timeout_ms, size_t *length);

esp_err_t usb_bulk_read_start(usb_bulk_device_t *dev);

esp_err_t usb_bulk_read_poll(
    usb_bulk_device_t *dev, void *buffer, size_t capacity, uint32_t timeout_ms, size_t *length);

void usb_bulk_read_cancel(usb_bulk_device_t *dev);
