#include "usb.h"

#include <stdbool.h>
#include <string.h>

#include "error.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "usb/usb_host.h"

#define USB_CLIENT_EVENT_QUEUE_LEN 32
#define USB_LIB_TASK_STACK 4096
#define USB_LIB_TASK_PRIORITY 2
#define USB_PUMP_TASK_STACK 4096
#define USB_PUMP_TASK_PRIORITY 5
#define USB_MONITOR_TASK_STACK 4096
#define USB_MONITOR_TASK_PRIORITY 4
#define USB_DRIVER_MAX 4
#define USB_ACTIVE_DEVICE_MAX 8

static const char *TAG = "usb";

struct usb_driver {
    bool used;
    usb_driver_config_t config;
};

typedef struct {
    bool used;
    usb_device_handle_t device;
    usb_driver_t *driver;
} usb_active_device_t;

static usb_host_client_handle_t client;
static QueueHandle_t client_events;
static usb_driver_t drivers[USB_DRIVER_MAX];
static usb_active_device_t active_devices[USB_ACTIVE_DEVICE_MAX];
static portMUX_TYPE driver_mux = portMUX_INITIALIZER_UNLOCKED;
static bool monitor_started;

static void client_event_cb(const usb_host_client_event_msg_t *event, void *arg)
{
    (void)arg;
    if (xQueueSend(client_events, event, 0) != pdTRUE) {
        ESP_LOGE(TAG, "event queue full, dropping event %d", event->event);
    }
}

static void pump_task(void *arg)
{
    (void)arg;

    for (;;) {
        esp_err_t err = usb_host_client_handle_events(client, pdMS_TO_TICKS(10));
        if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
            FATAL("usb_host_client_handle_events failed: %s", esp_err_to_name(err));
        }
    }
}

static void lib_task(void *arg)
{
    (void)arg;

    for (;;) {
        uint32_t flags = 0;
        esp_err_t err = usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
            FATAL("usb_host_lib_handle_events failed: %s", esp_err_to_name(err));
        }
    }
}

static void monitor_task(void *arg);

esp_err_t usb_init(void)
{
    if (client != NULL) {
        return ESP_OK;
    }

    memset(drivers, 0, sizeof(drivers));
    memset(active_devices, 0, sizeof(active_devices));

    client_events = xQueueCreate(USB_CLIENT_EVENT_QUEUE_LEN, sizeof(usb_host_client_event_msg_t));
    if (client_events == NULL) {
        return ESP_ERR_NO_MEM;
    }

    usb_host_config_t host_config = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LEVEL1,
    };
    esp_err_t err = usb_host_install(&host_config);
    if (err != ESP_OK) {
        vQueueDelete(client_events);
        client_events = NULL;
        return err;
    }

    usb_host_client_config_t client_config = {
        .is_synchronous = false,
        .max_num_event_msg = USB_CLIENT_EVENT_QUEUE_LEN,
        .async = {
            .client_event_callback = client_event_cb,
            .callback_arg = NULL,
        },
    };
    err = usb_host_client_register(&client_config, &client);
    if (err != ESP_OK) {
        usb_host_uninstall();
        vQueueDelete(client_events);
        client_events = NULL;
        return err;
    }

    TaskHandle_t lib_task_handle = NULL;
    if (xTaskCreate(lib_task, "usb_lib", USB_LIB_TASK_STACK, NULL, USB_LIB_TASK_PRIORITY, &lib_task_handle) != pdPASS) {
        err = ESP_ERR_NO_MEM;
        goto fail_client;
    }

    if (xTaskCreate(pump_task, "usb_pump", USB_PUMP_TASK_STACK, NULL, USB_PUMP_TASK_PRIORITY, NULL) != pdPASS) {
        vTaskDelete(lib_task_handle);
        err = ESP_ERR_NO_MEM;
        goto fail_client;
    }

    return ESP_OK;

fail_client:
    usb_host_client_deregister(client);
    client = NULL;
    usb_host_uninstall();
    vQueueDelete(client_events);
    client_events = NULL;
    return err;
}

esp_err_t usb_driver_register(const usb_driver_config_t *config, usb_driver_t **out_driver)
{
    if (config == NULL || config->on_new_dev == NULL || config->name == NULL || out_driver == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_driver = NULL;

    esp_err_t result = ESP_ERR_NO_MEM;

    taskENTER_CRITICAL(&driver_mux);

    for (size_t i = 0; i < USB_DRIVER_MAX; i++) {
        if (drivers[i].used &&
            drivers[i].config.vid == config->vid &&
            drivers[i].config.pid == config->pid) {
            result = ESP_ERR_INVALID_STATE;
            goto out;
        }
    }

    for (size_t i = 0; i < USB_DRIVER_MAX; i++) {
        if (!drivers[i].used) {
            drivers[i].used = true;
            drivers[i].config = *config;
            *out_driver = &drivers[i];
            result = ESP_OK;
            break;
        }
    }

out:
    taskEXIT_CRITICAL(&driver_mux);
    return result;
}

esp_err_t usb_start_monitor(void)
{
    if (monitor_started) {
        return ESP_OK;
    }
    if (client == NULL || client_events == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    if (xTaskCreate(
            monitor_task,
            "usb_monitor",
            USB_MONITOR_TASK_STACK,
            NULL,
            USB_MONITOR_TASK_PRIORITY,
            NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    monitor_started = true;
    return ESP_OK;
}

static usb_driver_t *find_driver(const usb_device_desc_t *desc)
{
    usb_driver_t *driver = NULL;

    taskENTER_CRITICAL(&driver_mux);

    for (size_t i = 0; i < USB_DRIVER_MAX; i++) {
        if (drivers[i].used &&
            drivers[i].config.vid == desc->idVendor &&
            drivers[i].config.pid == desc->idProduct) {
            driver = &drivers[i];
            break;
        }
    }

    taskEXIT_CRITICAL(&driver_mux);
    return driver;
}

static usb_active_device_t *find_free_active_device(void)
{
    for (size_t i = 0; i < USB_ACTIVE_DEVICE_MAX; i++) {
        if (!active_devices[i].used) {
            return &active_devices[i];
        }
    }
    return NULL;
}

static usb_active_device_t *find_active_device(usb_device_handle_t device)
{
    for (size_t i = 0; i < USB_ACTIVE_DEVICE_MAX; i++) {
        if (active_devices[i].used && active_devices[i].device == device) {
            return &active_devices[i];
        }
    }
    return NULL;
}

static void handle_new_device(uint8_t address)
{
    usb_device_handle_t device = NULL;
    esp_err_t err = usb_host_device_open(client, address, &device);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "open device %u failed: %s", address, esp_err_to_name(err));
        return;
    }

    const usb_device_desc_t *desc = NULL;
    err = usb_host_get_device_descriptor(device, &desc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "get device descriptor failed: %s", esp_err_to_name(err));
        usb_host_device_close(client, device);
        return;
    }

    ESP_LOGI(TAG, "device connected: addr=%u vid=0x%04x pid=0x%04x", address, desc->idVendor, desc->idProduct);

    usb_driver_t *driver = find_driver(desc);
    if (driver == NULL) {
        ESP_LOGI(TAG, "no driver for vid=0x%04x pid=0x%04x", desc->idVendor, desc->idProduct);
        usb_host_device_close(client, device);
        return;
    }

    usb_active_device_t *slot = find_free_active_device();
    if (slot == NULL) {
        ESP_LOGE(TAG, "active device table full");
        usb_host_device_close(client, device);
        return;
    }

    slot->used = true;
    slot->device = device;
    slot->driver = driver;

    err = driver->config.on_new_dev(driver, client, device);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s attach failed: %s", driver->config.name, esp_err_to_name(err));
        slot->used = false;
        slot->device = NULL;
        slot->driver = NULL;
        usb_host_device_close(client, device);
        return;
    }

    ESP_LOGI(TAG, "%s attached", driver->config.name);
}

static void handle_device_gone(usb_device_handle_t device)
{
    usb_active_device_t *slot = find_active_device(device);
    if (slot == NULL) {
        ESP_LOGW(TAG, "device gone event for unknown device");
        return;
    }

    usb_driver_t *driver = slot->driver;

    slot->used = false;
    slot->device = NULL;
    slot->driver = NULL;

    if (driver->config.on_dev_gone != NULL) {
        driver->config.on_dev_gone(driver, device);
    }

    esp_err_t err = usb_host_device_close(client, device);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "close device failed: %s", esp_err_to_name(err));
    }
    ESP_LOGI(TAG, "%s disconnected", driver->config.name);
}

static void handle_usb_event(const usb_host_client_event_msg_t *event)
{
    switch (event->event) {
    case USB_HOST_CLIENT_EVENT_NEW_DEV:
        handle_new_device(event->new_dev.address);
        break;
    case USB_HOST_CLIENT_EVENT_DEV_GONE:
        handle_device_gone(event->dev_gone.dev_hdl);
        break;
    case USB_HOST_CLIENT_EVENT_DEV_SUSPENDED:
        ESP_LOGI(TAG, "device suspended");
        break;
    case USB_HOST_CLIENT_EVENT_DEV_RESUMED:
        ESP_LOGI(TAG, "device resumed");
        break;
    default:
        ESP_LOGW(TAG, "unhandled usb event %d", event->event);
        break;
    }
}

static void monitor_task(void *arg)
{
    (void)arg;

    for (;;) {
        usb_host_client_event_msg_t event;
        if (xQueueReceive(client_events, &event, portMAX_DELAY) == pdTRUE) {
            handle_usb_event(&event);
        }
    }
}
