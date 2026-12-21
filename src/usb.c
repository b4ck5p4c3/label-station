#include "usb.h"

#include "error.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "hardware.h"
#include "usb/usb_host.h"
#include "xprinter_365b.h"

#define USB_CLIENT_EVENT_QUEUE_LEN 16
#define USB_LIB_TASK_STACK 4096
#define USB_LIB_TASK_PRIORITY 2
#define USB_PUMP_TASK_STACK 4096
#define USB_PUMP_TASK_PRIORITY 5
#define USB_MONITOR_TASK_STACK 4096
#define USB_MONITOR_TASK_PRIORITY 4

static const char *TAG = "usb";

typedef struct {
    uint16_t vid;
    uint16_t pid;
    const char *name;
    esp_err_t (*start)(usb_host_client_handle_t client, usb_device_handle_t device, void **driver_ctx);
    void (*stop)(void *driver_ctx);
} usb_device_driver_t;

static esp_err_t xprinter_start_wrapper(
    usb_host_client_handle_t client,
    usb_device_handle_t device,
    void **driver_ctx)
{
    xprinter_365b_t *printer = NULL;
    esp_err_t err = xprinter_365b_start(client, device, &printer);
    if (err == ESP_OK) {
        *driver_ctx = printer;
    }
    return err;
}

static void xprinter_stop_wrapper(void *driver_ctx)
{
    xprinter_365b_stop((xprinter_365b_t *)driver_ctx);
}

static const usb_device_driver_t s_drivers[] = {
    {
        .vid = PRINTER_VID,
        .pid = PRINTER_PID,
        .name = "XP-365B",
        .start = xprinter_start_wrapper,
        .stop = xprinter_stop_wrapper,
    },
};

static usb_host_client_handle_t s_usb_client;
static QueueHandle_t s_usb_client_events;
static usb_device_handle_t s_active_device;
static const usb_device_driver_t *s_active_driver;
static void *s_active_driver_ctx;
static bool s_usb_monitor_started;

static const usb_device_driver_t *find_driver(const usb_device_desc_t *desc)
{
    for (size_t i = 0; i < sizeof(s_drivers) / sizeof(s_drivers[0]); i++) {
        if (s_drivers[i].vid == desc->idVendor && s_drivers[i].pid == desc->idProduct) {
            return &s_drivers[i];
        }
    }
    return NULL;
}

static void handle_new_device(uint8_t address)
{
    usb_device_handle_t device = NULL;
    esp_err_t err = usb_host_device_open(s_usb_client, address, &device);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "open device %u failed: %s", address, esp_err_to_name(err));
        return;
    }

    const usb_device_desc_t *desc = NULL;
    err = usb_host_get_device_descriptor(device, &desc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "get device descriptor failed: %s", esp_err_to_name(err));
        usb_host_device_close(s_usb_client, device);
        return;
    }

    ESP_LOGI(TAG, "device connected: addr=%u vid=0x%04x pid=0x%04x", address, desc->idVendor, desc->idProduct);

    if (s_active_device != NULL) {
        ESP_LOGW(TAG, "another device is active, closing new device");
        usb_host_device_close(s_usb_client, device);
        return;
    }

    const usb_device_driver_t *driver = find_driver(desc);
    if (driver == NULL) {
        ESP_LOGI(TAG, "no driver for vid=0x%04x pid=0x%04x", desc->idVendor, desc->idProduct);
        usb_host_device_close(s_usb_client, device);
        return;
    }

    void *driver_ctx = NULL;
    err = driver->start(s_usb_client, device, &driver_ctx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s start failed: %s", driver->name, esp_err_to_name(err));
        usb_host_device_close(s_usb_client, device);
        return;
    }

    s_active_device = device;
    s_active_driver = driver;
    s_active_driver_ctx = driver_ctx;
    ESP_LOGI(TAG, "%s driver started", driver->name);
}

static void handle_device_gone(usb_device_handle_t device)
{
    if (s_active_device == NULL || s_active_device != device) {
        ESP_LOGW(TAG, "device gone event for unknown device");
        return;
    }

    const char *driver_name = s_active_driver != NULL ? s_active_driver->name : "device";
    if (s_active_driver != NULL && s_active_driver->stop != NULL) {
        s_active_driver->stop(s_active_driver_ctx);
    }

    esp_err_t err = usb_host_device_close(s_usb_client, device);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "close device failed: %s", esp_err_to_name(err));
    }

    ESP_LOGI(TAG, "%s disconnected", driver_name);
    s_active_device = NULL;
    s_active_driver = NULL;
    s_active_driver_ctx = NULL;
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

static void usb_client_event_cb(const usb_host_client_event_msg_t *event, void *arg)
{
    (void)arg;
    if (xQueueSend(s_usb_client_events, event, 0) != pdTRUE) {
        ESP_LOGE(TAG, "event queue full, dropping event %d", event->event);
    }
}

static void usb_pump_task(void *arg)
{
    (void)arg;

    for (;;) {
        esp_err_t err = usb_host_client_handle_events(s_usb_client, pdMS_TO_TICKS(10));
        if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
            FATAL("usb_host_client_handle_events failed: %s", esp_err_to_name(err));
        }
    }
}

static void usb_monitor_task(void *arg)
{
    (void)arg;

    for (;;) {
        usb_host_client_event_msg_t event;
        if (xQueueReceive(s_usb_client_events, &event, portMAX_DELAY) == pdTRUE) {
            handle_usb_event(&event);
        }
    }
}

static void usb_lib_task(void *arg)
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

esp_err_t usb_init(void)
{
    if (s_usb_client != NULL) {
        return ESP_OK;
    }

    s_usb_client_events = xQueueCreate(USB_CLIENT_EVENT_QUEUE_LEN, sizeof(usb_host_client_event_msg_t));
    if (s_usb_client_events == NULL) {
        return ESP_ERR_NO_MEM;
    }

    usb_host_config_t host_config = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LEVEL1,
    };
    esp_err_t err = usb_host_install(&host_config);
    if (err != ESP_OK) {
        vQueueDelete(s_usb_client_events);
        s_usb_client_events = NULL;
        return err;
    }

    usb_host_client_config_t client_config = {
        .is_synchronous = false,
        .max_num_event_msg = USB_CLIENT_EVENT_QUEUE_LEN,
        .async = {
            .client_event_callback = usb_client_event_cb,
            .callback_arg = NULL,
        },
    };
    err = usb_host_client_register(&client_config, &s_usb_client);
    if (err != ESP_OK) {
        usb_host_uninstall();
        vQueueDelete(s_usb_client_events);
        s_usb_client_events = NULL;
        return err;
    }

    if (xTaskCreate(usb_lib_task, "usb_lib", USB_LIB_TASK_STACK, NULL, USB_LIB_TASK_PRIORITY, NULL) != pdPASS) {
        err = ESP_ERR_NO_MEM;
        goto fail_client;
    }

    if (xTaskCreate(usb_pump_task, "usb_pump", USB_PUMP_TASK_STACK, NULL, USB_PUMP_TASK_PRIORITY, NULL) != pdPASS) {
        err = ESP_ERR_NO_MEM;
        goto fail_client;
    }

    return ESP_OK;

fail_client:
    usb_host_client_deregister(s_usb_client);
    s_usb_client = NULL;
    usb_host_uninstall();
    vQueueDelete(s_usb_client_events);
    s_usb_client_events = NULL;
    return err;
}

esp_err_t usb_start_monitor(void)
{
    if (s_usb_client == NULL || s_usb_client_events == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_usb_monitor_started) {
        return ESP_OK;
    }

    if (xTaskCreate(
            usb_monitor_task,
            "usb_monitor",
            USB_MONITOR_TASK_STACK,
            NULL,
            USB_MONITOR_TASK_PRIORITY,
            NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    s_usb_monitor_started = true;
    return ESP_OK;
}
