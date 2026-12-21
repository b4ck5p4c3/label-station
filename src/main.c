#include "error.h"
#include "esp_log.h"
#include "hardware.h"
#include "led.h"
#include "usb.h"
#include "wifi.h"

static const char *TAG = "labelstation";

void app_main(void)
{
    ESP_LOGI(TAG, "starting");

    ERROR_CHECK(led_init());

    ERROR_CHECK(wifi_init());
    ERROR_CHECK(wifi_connect(WIFI_SSID, WIFI_PASSWORD));

    ERROR_CHECK(usb_init());
    ERROR_CHECK(usb_start_monitor());

    ESP_LOGI(TAG, "ready");
}
