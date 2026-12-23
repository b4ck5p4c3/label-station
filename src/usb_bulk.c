#include "usb_bulk.h"

#include <string.h>

#include "esp_log.h"
#include "hardware.h"
#include "usb/usb_host.h"

static const char *TAG = "usb_bulk";

static void out_transfer_cb(usb_transfer_t *transfer)
{
    usb_bulk_device_t *dev = transfer->context;
    if (dev != NULL && dev->out_done != NULL) {
        xSemaphoreGive(dev->out_done);
    }
}

static void in_transfer_cb(usb_transfer_t *transfer)
{
    usb_bulk_device_t *dev = transfer->context;
    if (dev != NULL && dev->in_done != NULL) {
        xSemaphoreGive(dev->in_done);
    }
}

static void ctrl_transfer_cb(usb_transfer_t *transfer)
{
    usb_bulk_device_t *dev = transfer->context;
    if (dev != NULL && dev->ctrl_done != NULL) {
        xSemaphoreGive(dev->ctrl_done);
    }
}

static bool clear_endpoint_halt(usb_bulk_device_t *dev, uint8_t endpoint)
{
    if (dev->client == NULL || dev->ctrl_transfer == NULL || dev->ctrl_done == NULL) {
        return false;
    }

    usb_transfer_t *transfer = dev->ctrl_transfer;
    usb_setup_packet_t *setup = (usb_setup_packet_t *)transfer->data_buffer;
    USB_SETUP_PACKET_INIT_CLEAR_EP_FEATURE(setup, endpoint, ENDPOINT_HALT);
    transfer->device_handle = dev->device;
    transfer->bEndpointAddress = 0;
    transfer->num_bytes = sizeof(usb_setup_packet_t);
    transfer->flags = 0;
    transfer->callback = ctrl_transfer_cb;
    transfer->context = dev;

    xSemaphoreTake(dev->ctrl_done, 0);
    esp_err_t err = usb_host_transfer_submit_control(dev->client, transfer);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "endpoint 0x%02x clear halt submit failed: %s", endpoint, esp_err_to_name(err));
        return false;
    }

    if (xSemaphoreTake(dev->ctrl_done, portMAX_DELAY) != pdTRUE) {
        ESP_LOGW(TAG, "endpoint 0x%02x clear halt wait failed", endpoint);
        dev->open = false;
        return false;
    }

    if (transfer->status != USB_TRANSFER_STATUS_COMPLETED) {
        ESP_LOGW(TAG, "endpoint 0x%02x clear halt failed: status=%d", endpoint, transfer->status);
        return false;
    }

    return true;
}

static void recover_endpoint(usb_bulk_device_t *dev, uint8_t endpoint)
{
    esp_err_t err = usb_host_endpoint_halt(dev->device, endpoint);
    if (err == ESP_OK) {
        err = usb_host_endpoint_flush(dev->device, endpoint);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "endpoint 0x%02x flush failed: %s", endpoint, esp_err_to_name(err));
        }
    }

    if (clear_endpoint_halt(dev, endpoint)) {
        err = usb_host_endpoint_reset_data_toggle(dev->device, endpoint);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "endpoint 0x%02x toggle reset failed: %s", endpoint, esp_err_to_name(err));
        }
    }

    err = usb_host_endpoint_clear(dev->device, endpoint);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "endpoint 0x%02x clear failed: %s", endpoint, esp_err_to_name(err));
    }
}

static bool cancel_transfer(
    usb_bulk_device_t *dev,
    uint8_t endpoint,
    SemaphoreHandle_t done,
    bool *in_flight)
{
    if (!*in_flight) {
        return true;
    }

    esp_err_t halt_err = usb_host_endpoint_halt(dev->device, endpoint);
    if (halt_err == ESP_OK) {
        esp_err_t flush_err = usb_host_endpoint_flush(dev->device, endpoint);
        if (flush_err != ESP_OK) {
            ESP_LOGW(TAG, "endpoint 0x%02x flush failed: %s", endpoint, esp_err_to_name(flush_err));
        }
    } else if (halt_err != ESP_ERR_NOT_FOUND && halt_err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "endpoint 0x%02x halt failed: %s", endpoint, esp_err_to_name(halt_err));
    }

    if (xSemaphoreTake(done, pdMS_TO_TICKS(USB_TIMEOUT_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "endpoint 0x%02x transfer cancel timed out", endpoint);
        return false;
    }

    if (halt_err == ESP_OK || halt_err == ESP_ERR_INVALID_STATE) {
        if (clear_endpoint_halt(dev, endpoint)) {
            esp_err_t toggle_err = usb_host_endpoint_reset_data_toggle(dev->device, endpoint);
            if (toggle_err != ESP_OK) {
                ESP_LOGW(TAG, "endpoint 0x%02x toggle reset failed: %s", endpoint, esp_err_to_name(toggle_err));
            }
        }
        esp_err_t clear_err = usb_host_endpoint_clear(dev->device, endpoint);
        if (clear_err != ESP_OK) {
            ESP_LOGW(TAG, "endpoint 0x%02x clear failed: %s", endpoint, esp_err_to_name(clear_err));
        }
    }

    *in_flight = false;
    return true;
}

static esp_err_t bulk_write_chunk(usb_bulk_device_t *dev, const void *data, size_t length)
{
    if (length == 0 || length > USB_CHUNK_SIZE) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (data == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (dev->out_in_flight) {
        return ESP_ERR_INVALID_STATE;
    }

    usb_transfer_t *transfer = dev->out_transfer;
    memcpy(transfer->data_buffer, data, length);
    transfer->device_handle = dev->device;
    transfer->bEndpointAddress = dev->ep_out;
    transfer->num_bytes = (int)length;
    transfer->flags = 0;
    transfer->callback = out_transfer_cb;
    transfer->context = dev;

    xSemaphoreTake(dev->out_done, 0);
    dev->out_in_flight = true;
    esp_err_t err = usb_host_transfer_submit(transfer);
    if (err != ESP_OK) {
        dev->out_in_flight = false;
        ESP_LOGE(TAG, "OUT submit failed: %s", esp_err_to_name(err));
        return err;
    }

    if (xSemaphoreTake(dev->out_done, pdMS_TO_TICKS(USB_TIMEOUT_MS)) != pdTRUE) {
        if (!cancel_transfer(dev, dev->ep_out, dev->out_done, &dev->out_in_flight)) {
            dev->open = false;
        }
        ESP_LOGE(TAG, "OUT transfer timed out");
        return ESP_ERR_TIMEOUT;
    }
    dev->out_in_flight = false;

    if (transfer->status != USB_TRANSFER_STATUS_COMPLETED ||
        transfer->actual_num_bytes != (int)length) {
        ESP_LOGE(
            TAG,
            "OUT transfer failed: status=%d actual=%d expected=%u",
            transfer->status,
            transfer->actual_num_bytes,
            (unsigned)length);
        if (transfer->status == USB_TRANSFER_STATUS_STALL) {
            recover_endpoint(dev, dev->ep_out);
        }
        return ESP_FAIL;
    }

    return ESP_OK;
}

esp_err_t usb_bulk_open(
    usb_bulk_device_t *dev,
    usb_host_client_handle_t client,
    usb_device_handle_t device,
    uint8_t interface_num)
{
    if (dev == NULL || client == NULL || device == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(dev, 0, sizeof(*dev));

    const usb_config_desc_t *config_desc = NULL;
    const usb_intf_desc_t *interface_desc = NULL;
    int interface_offset = 0;
    uint8_t ep_out = 0;
    uint8_t ep_in = 0;
    uint16_t ep_in_max_packet = 0;
    bool interface_claimed = false;
    usb_transfer_t *out_transfer = NULL;
    usb_transfer_t *in_transfer = NULL;
    usb_transfer_t *ctrl_transfer = NULL;
    SemaphoreHandle_t out_done = NULL;
    SemaphoreHandle_t in_done = NULL;
    SemaphoreHandle_t ctrl_done = NULL;

    esp_err_t err = usb_host_get_active_config_descriptor(device, &config_desc);
    if (err != ESP_OK) {
        goto fail;
    }

    interface_desc = usb_parse_interface_descriptor(config_desc, interface_num, 0, &interface_offset);
    if (interface_desc == NULL) {
        err = ESP_ERR_NOT_FOUND;
        goto fail;
    }

    for (int i = 0; i < interface_desc->bNumEndpoints; i++) {
        int offset = interface_offset;
        const usb_ep_desc_t *ep =
            usb_parse_endpoint_descriptor_by_index(interface_desc, i, config_desc->wTotalLength, &offset);
        if (ep == NULL) {
            err = ESP_ERR_INVALID_RESPONSE;
            goto fail;
        }

        bool is_bulk = (ep->bmAttributes & USB_BM_ATTRIBUTES_XFERTYPE_MASK) == USB_BM_ATTRIBUTES_XFER_BULK;
        if (!is_bulk) {
            continue;
        }

        if (USB_EP_DESC_GET_EP_DIR(ep) == 0 && ep_out == 0) {
            ep_out = ep->bEndpointAddress;
        } else if (USB_EP_DESC_GET_EP_DIR(ep) != 0 && ep_in == 0) {
            ep_in = ep->bEndpointAddress;
            ep_in_max_packet = ep->wMaxPacketSize;
        }
    }

    if (ep_out == 0) {
        err = ESP_ERR_NOT_FOUND;
        goto fail;
    }

    err = usb_host_interface_claim(
        client,
        device,
        interface_desc->bInterfaceNumber,
        interface_desc->bAlternateSetting);
    if (err != ESP_OK) {
        goto fail;
    }
    interface_claimed = true;

    out_done = xSemaphoreCreateBinary();
    in_done = xSemaphoreCreateBinary();
    ctrl_done = xSemaphoreCreateBinary();
    if (out_done == NULL || in_done == NULL || ctrl_done == NULL) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }

    err = usb_host_transfer_alloc(USB_CHUNK_SIZE, 0, &out_transfer);
    if (err != ESP_OK) {
        goto fail;
    }

    if (ep_in != 0) {
        err = usb_host_transfer_alloc(USB_CHUNK_SIZE, 0, &in_transfer);
        if (err != ESP_OK) {
            goto fail;
        }
    }

    err = usb_host_transfer_alloc(sizeof(usb_setup_packet_t), 0, &ctrl_transfer);
    if (err != ESP_OK) {
        goto fail;
    }

    dev->client = client;
    dev->device = device;
    dev->interface_num = interface_desc->bInterfaceNumber;
    dev->interface_claimed = true;
    dev->ep_out = ep_out;
    dev->ep_in = ep_in;
    dev->ep_in_max_packet = ep_in_max_packet;
    dev->out_transfer = out_transfer;
    dev->in_transfer = in_transfer;
    dev->ctrl_transfer = ctrl_transfer;
    dev->out_done = out_done;
    dev->in_done = in_done;
    dev->ctrl_done = ctrl_done;
    dev->open = true;
    dev->out_in_flight = false;
    dev->in_in_flight = false;
    return ESP_OK;

fail:
    if (out_transfer != NULL) {
        usb_host_transfer_free(out_transfer);
    }
    if (in_transfer != NULL) {
        usb_host_transfer_free(in_transfer);
    }
    if (ctrl_transfer != NULL) {
        usb_host_transfer_free(ctrl_transfer);
    }
    if (out_done != NULL) {
        vSemaphoreDelete(out_done);
    }
    if (in_done != NULL) {
        vSemaphoreDelete(in_done);
    }
    if (ctrl_done != NULL) {
        vSemaphoreDelete(ctrl_done);
    }
    if (interface_claimed) {
        usb_host_interface_release(client, device, interface_desc->bInterfaceNumber);
    }
    return err;
}

bool usb_bulk_close(usb_bulk_device_t *dev, bool release_interface)
{
    if (dev == NULL) {
        return true;
    }
    if (dev->client == NULL && dev->device == NULL) {
        return true;
    }

    if (!cancel_transfer(dev, dev->ep_out, dev->out_done, &dev->out_in_flight) ||
        !cancel_transfer(dev, dev->ep_in, dev->in_done, &dev->in_in_flight)) {
        dev->open = false;
        return false;
    }

    if (dev->out_transfer != NULL) {
        usb_host_transfer_free(dev->out_transfer);
    }
    if (dev->in_transfer != NULL) {
        usb_host_transfer_free(dev->in_transfer);
    }
    if (dev->ctrl_transfer != NULL) {
        usb_host_transfer_free(dev->ctrl_transfer);
    }
    if (dev->out_done != NULL) {
        vSemaphoreDelete(dev->out_done);
    }
    if (dev->in_done != NULL) {
        vSemaphoreDelete(dev->in_done);
    }
    if (dev->ctrl_done != NULL) {
        vSemaphoreDelete(dev->ctrl_done);
    }

    if (release_interface && dev->interface_claimed && dev->client != NULL && dev->device != NULL) {
        esp_err_t err = usb_host_interface_release(dev->client, dev->device, dev->interface_num);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "interface release failed: %s", esp_err_to_name(err));
        }
    }

    memset(dev, 0, sizeof(*dev));
    return true;
}

bool usb_bulk_is_open(const usb_bulk_device_t *dev)
{
    return dev != NULL &&
        dev->open &&
        dev->device != NULL &&
        dev->out_transfer != NULL &&
        dev->out_done != NULL &&
        dev->ep_out != 0;
}

esp_err_t usb_bulk_write(usb_bulk_device_t *dev, const void *data, size_t length)
{
    if (dev == NULL || (data == NULL && length > 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (length == 0) {
        return ESP_OK;
    }
    if (!usb_bulk_is_open(dev)) {
        return ESP_ERR_INVALID_STATE;
    }

    const uint8_t *bytes = (const uint8_t *)data;
    size_t offset = 0;
    while (offset < length) {
        size_t chunk = length - offset;
        if (chunk > USB_CHUNK_SIZE) {
            chunk = USB_CHUNK_SIZE;
        }
        esp_err_t err = bulk_write_chunk(dev, bytes + offset, chunk);
        if (err != ESP_OK) {
            return err;
        }
        offset += chunk;
    }
    return ESP_OK;
}

esp_err_t usb_bulk_read(
    usb_bulk_device_t *dev,
    void *buffer,
    size_t capacity,
    uint32_t timeout_ms,
    size_t *length)
{
    if (length == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *length = 0;
    if (dev == NULL || buffer == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!usb_bulk_is_open(dev)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (dev->ep_in == 0 || dev->in_transfer == NULL || dev->in_done == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (capacity == 0 ||
        (dev->ep_in_max_packet > 0 && capacity < dev->ep_in_max_packet)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (dev->in_in_flight) {
        return ESP_ERR_INVALID_STATE;
    }

    size_t request_size = capacity < USB_CHUNK_SIZE ? capacity : USB_CHUNK_SIZE;
    usb_transfer_t *transfer = dev->in_transfer;
    transfer->device_handle = dev->device;
    transfer->bEndpointAddress = dev->ep_in;
    transfer->num_bytes = (int)request_size;
    transfer->flags = 0;
    transfer->callback = in_transfer_cb;
    transfer->context = dev;

    xSemaphoreTake(dev->in_done, 0);
    dev->in_in_flight = true;
    esp_err_t err = usb_host_transfer_submit(transfer);
    if (err != ESP_OK) {
        dev->in_in_flight = false;
        ESP_LOGE(TAG, "IN submit failed: %s", esp_err_to_name(err));
        return err;
    }

    if (xSemaphoreTake(dev->in_done, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        if (!cancel_transfer(dev, dev->ep_in, dev->in_done, &dev->in_in_flight)) {
            dev->open = false;
            return ESP_ERR_TIMEOUT;
        }
        return ESP_ERR_TIMEOUT;
    }
    dev->in_in_flight = false;

    if (transfer->status != USB_TRANSFER_STATUS_COMPLETED) {
        ESP_LOGW(TAG, "IN transfer failed: status=%d", transfer->status);
        if (transfer->status == USB_TRANSFER_STATUS_STALL) {
            recover_endpoint(dev, dev->ep_in);
        }
        return ESP_FAIL;
    }

    if (transfer->actual_num_bytes > 0) {
        size_t actual = (size_t)transfer->actual_num_bytes;
        if (actual > capacity) {
            actual = capacity;
        }
        memcpy(buffer, transfer->data_buffer, actual);
        *length = actual;
    }
    return ESP_OK;
}

esp_err_t usb_bulk_read_start(usb_bulk_device_t *dev)
{
    if (dev == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!usb_bulk_is_open(dev)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (dev->ep_in == 0 || dev->in_transfer == NULL || dev->in_done == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (dev->in_in_flight) {
        return ESP_OK;
    }

    usb_transfer_t *transfer = dev->in_transfer;
    transfer->device_handle = dev->device;
    transfer->bEndpointAddress = dev->ep_in;
    transfer->num_bytes =
        dev->ep_in_max_packet > 0 ? dev->ep_in_max_packet : USB_CHUNK_SIZE;
    transfer->flags = 0;
    transfer->callback = in_transfer_cb;
    transfer->context = dev;

    xSemaphoreTake(dev->in_done, 0);

    dev->in_in_flight = true;

    esp_err_t err = usb_host_transfer_submit(transfer);
    if (err != ESP_OK) {
        dev->in_in_flight = false;
        ESP_LOGE(TAG, "IN submit failed: %s", esp_err_to_name(err));
        return err;
    }

    return ESP_OK;
}

esp_err_t usb_bulk_read_poll(
    usb_bulk_device_t *dev,
    void *buffer,
    size_t capacity,
    uint32_t timeout_ms,
    size_t *length)
{
    if (length == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *length = 0;
    if (dev == NULL || buffer == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!usb_bulk_is_open(dev)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (capacity == 0 ||
        (dev->ep_in_max_packet > 0 && capacity < dev->ep_in_max_packet)) {
        return ESP_ERR_INVALID_SIZE;
    }

    esp_err_t err = usb_bulk_read_start(dev);
    if (err != ESP_OK) {
        return err;
    }

    if (xSemaphoreTake(dev->in_done, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    dev->in_in_flight = false;

    usb_transfer_t *transfer = dev->in_transfer;
    if (transfer->status != USB_TRANSFER_STATUS_COMPLETED) {
        ESP_LOGW(TAG, "IN transfer failed: status=%d", transfer->status);
        if (transfer->status == USB_TRANSFER_STATUS_STALL) {
            recover_endpoint(dev, dev->ep_in);
        }
        return ESP_FAIL;
    }

    if (transfer->actual_num_bytes > 0) {
        size_t actual = (size_t)transfer->actual_num_bytes;
        if (actual > capacity) {
            actual = capacity;
        }
        memcpy(buffer, transfer->data_buffer, actual);
        *length = actual;
    }

    return ESP_OK;
}

void usb_bulk_read_cancel(usb_bulk_device_t *dev)
{
    if (dev == NULL || !dev->in_in_flight) {
        return;
    }

    if (xSemaphoreTake(dev->in_done, 0) == pdTRUE) {
        dev->in_in_flight = false;
        return;
    }

    if (!cancel_transfer(dev, dev->ep_in, dev->in_done, &dev->in_in_flight)) {
        dev->open = false;
    }
}
