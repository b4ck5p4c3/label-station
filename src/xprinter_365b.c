#include "xprinter_365b.h"

#include "usb.h"
#include "usb_bulk.h"

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#define XPRINTER_365B_VID 0x1fc9
#define XPRINTER_365B_PID 0x2016
#define XPRINTER_365B_INTERFACE 0
#define XPRINTER_365B_RESPONSE_TIMEOUT_MS 250
#define XPRINTER_365B_RESPONSE_CONTINUE_TIMEOUT_MS 100

static const char *TAG = "xprinter_365b";

typedef struct {
    usb_driver_t *driver;
    usb_bulk_device_t bulk;
    SemaphoreHandle_t lock;
} xp_state_t;

static xp_state_t xp;
static bool registered;

esp_err_t xp_get_connected(bool *connected)
{
    if (connected == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (xp.lock == NULL) {
        *connected = false;
        return ESP_OK;
    }

    if (xSemaphoreTake(xp.lock, pdMS_TO_TICKS(USB_TIMEOUT_MS * 2)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    *connected = usb_bulk_is_open(&xp.bulk);

    xSemaphoreGive(xp.lock);

    return ESP_OK;
}

esp_err_t xp_send(const uint8_t *command,
                  size_t command_length,
                  uint8_t *response,
                  size_t response_capacity,
                  size_t *response_length)
{
    if (command == NULL || command_length == 0 || response == NULL || response_capacity == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (xSemaphoreTake(xp.lock, pdMS_TO_TICKS(USB_TIMEOUT_MS * 2)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    esp_err_t err = ESP_OK;

    if (!usb_bulk_is_open(&xp.bulk)) {
        err = ESP_ERR_INVALID_STATE;
        goto out;
    }

    err = usb_bulk_write(&xp.bulk, command, command_length);
    if (err != ESP_OK) {
        goto out;
    }

    *response_length = 0;

    uint32_t timeout_ms = XPRINTER_365B_RESPONSE_TIMEOUT_MS;
    for (;;) {
        size_t length = 0;

        esp_err_t read_err = usb_bulk_read(&xp.bulk,
                                           response + *response_length,
                                           response_capacity - *response_length,
                                           timeout_ms,
                                           &length);

        if (read_err == ESP_ERR_NOT_SUPPORTED || read_err == ESP_ERR_TIMEOUT) {
            break;
        }

        if (read_err == ESP_ERR_INVALID_SIZE) {
            err = *response_length > 0 ? ESP_OK : read_err;
            break;
        }

        if (read_err != ESP_OK) {
            err = read_err;
            break;
        }

        if (length == 0) {
            break;
        }

        *response_length += length;

        if (length < USB_CHUNK_SIZE || *response_length == response_capacity) {
            break;
        }

        timeout_ms = XPRINTER_365B_RESPONSE_CONTINUE_TIMEOUT_MS;
    }

out:
    xSemaphoreGive(xp.lock);
    return err;
}

static esp_err_t xp_new_device(usb_driver_t *driver,
                               usb_host_client_handle_t client,
                               usb_device_handle_t device)
{
    (void)driver;

    xSemaphoreTake(xp.lock, portMAX_DELAY);

    esp_err_t err;

    if (usb_bulk_is_open(&xp.bulk)) {
        ESP_LOGW(TAG, "XP-365B already connected");
        err = ESP_ERR_INVALID_STATE;
        goto done;
    }

    err = usb_bulk_open(&xp.bulk, client, device, XPRINTER_365B_INTERFACE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "XP-365B start failed: %s", esp_err_to_name(err));
        goto done;
    }

    ESP_LOGI(TAG, "XP-365B ready (OUT 0x%02x, IN 0x%02x)", xp.bulk.ep_out, xp.bulk.ep_in);

done:
    xSemaphoreGive(xp.lock);
    return err;
}

static void xp_device_gone(usb_driver_t *driver, usb_device_handle_t device)
{
    (void)driver;

    xSemaphoreTake(xp.lock, portMAX_DELAY);

    if (xp.bulk.device == NULL || xp.bulk.device != device) {
        ESP_LOGW(TAG, "device gone event for unknown device");
        goto done;
    }

    if (!usb_bulk_close(&xp.bulk, true)) {
        ESP_LOGE(TAG, "failed to cleanup XP-365B connection");
    }

    ESP_LOGI(TAG, "XP-365B disconnected");

done:
    xSemaphoreGive(xp.lock);
}

esp_err_t xp_register(void)
{
    if (registered) {
        return ESP_OK;
    }

    xp.lock = xSemaphoreCreateMutex();
    if (xp.lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    const usb_driver_config_t config = {
        .vid = XPRINTER_365B_VID,
        .pid = XPRINTER_365B_PID,
        .name = "XP-365B",
        .on_new_dev = xp_new_device,
        .on_dev_gone = xp_device_gone,
    };

    esp_err_t err = usb_driver_register(&config, &xp.driver);
    if (err != ESP_OK) {
        vSemaphoreDelete(xp.lock);
        xp.lock = NULL;
        return err;
    }

    registered = true;
    return ESP_OK;
}
