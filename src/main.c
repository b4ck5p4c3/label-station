#include "brother_http_server.h"
#include "brother_pt_2430pc.h"
#include "error.h"
#include "hardware.h"
#include "http_server.h"
#include "led.h"
#include "mdns_service.h"
#include "usb.h"
#include "wifi.h"
#include "xprinter_365b.h"

#include <esp_log.h>

static const char *TAG = "labelstation";

void app_main(void)
{
    ESP_LOGI(TAG, "starting");

    ERROR_CHECK(led_init());

    ERROR_CHECK(wifi_init());
    ERROR_CHECK(wifi_connect());

    ERROR_CHECK(mdns_start());

    ERROR_CHECK(usb_init());
    ERROR_CHECK(xp_register());
    ERROR_CHECK(pt_register());
    ERROR_CHECK(usb_start_monitor());

    ERROR_CHECK(http_server_start());
    ERROR_CHECK(pt_server_start());

    ESP_LOGI(TAG, "ready");
}
