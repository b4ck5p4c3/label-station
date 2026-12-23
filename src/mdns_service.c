#include "mdns_service.h"

#include <esp_log.h>
#include <mdns.h>
#include <sdkconfig.h>

#define MDNS_INSTANCE_NAME "LabelStation"
#define MDNS_HTTP_PORT 80

static const char *TAG = "mdns";

esp_err_t mdns_start(void)
{
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = mdns_hostname_set(CONFIG_LWIP_LOCAL_HOSTNAME);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "hostname set failed: %s", esp_err_to_name(err));
        return err;
    }

    err = mdns_instance_name_set(MDNS_INSTANCE_NAME);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "instance name set failed: %s", esp_err_to_name(err));
        return err;
    }

    err = mdns_service_add(NULL, "_http", "_tcp", MDNS_HTTP_PORT, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "service add failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "started as %s.local", CONFIG_LWIP_LOCAL_HOSTNAME);
    return ESP_OK;
}
