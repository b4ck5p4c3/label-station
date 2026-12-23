#include "wifi.h"

#include "error.h"
#include "led.h"
#include "wifi_credentials.h"

#include <stdio.h>
#include <string.h>

#include <esp_event.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_wifi.h>
#include <esp_wifi_default.h>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <freertos/task.h>
#include <nvs_flash.h>

#ifndef WIFI_BSSID
#define WIFI_BSSID ""
#endif

#define WIFI_CONNECT_TIMEOUT_MS 5000
#define WIFI_CONNECT_ATTEMPT_TIMEOUT_MS 8000
#define WIFI_RETRY_DELAY_MS 2000

#define WIFI_STARTED_BIT BIT0
#define WIFI_UP_BIT BIT1
#define WIFI_DOWN_BIT BIT2

static const char *TAG = "wifi";
static EventGroupHandle_t s_wifi_event_group;
static esp_netif_t *s_wifi_netif;
static TaskHandle_t s_wifi_reconnect_task;
static bool s_wifi_started;

static const char *wifi_reason_name(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_AUTH_EXPIRE:
        return "AUTH_EXPIRE";
    case WIFI_REASON_MIC_FAILURE:
        return "MIC_FAILURE";
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
        return "4WAY_HANDSHAKE_TIMEOUT";
    case WIFI_REASON_BEACON_TIMEOUT:
        return "BEACON_TIMEOUT";
    case WIFI_REASON_NO_AP_FOUND:
        return "NO_AP_FOUND";
    case WIFI_REASON_AUTH_FAIL:
        return "AUTH_FAIL";
    case WIFI_REASON_ASSOC_FAIL:
        return "ASSOC_FAIL";
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
        return "HANDSHAKE_TIMEOUT";
    case WIFI_REASON_CONNECTION_FAIL:
        return "CONNECTION_FAIL";
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
        return "NO_AP_FOUND_W_COMPATIBLE_SECURITY";
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
        return "NO_AP_FOUND_IN_AUTHMODE_THRESHOLD";
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
        return "NO_AP_FOUND_IN_RSSI_THRESHOLD";
    default:
        return "UNKNOWN";
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_err_t err = esp_wifi_set_ps(WIFI_PS_NONE);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "set power save failed: %s", esp_err_to_name(err));
        }
        xEventGroupSetBits(s_wifi_event_group, WIFI_STARTED_BIT);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_wifi_event_group, WIFI_UP_BIT);
        xEventGroupSetBits(s_wifi_event_group, WIFI_DOWN_BIT);

        led_set_status(LED_STATUS_NO_WIFI);

        const wifi_event_sta_disconnected_t *event = data;
        ESP_LOGW(TAG,
                 "disconnected, reason=%u (%s), rssi=%d",
                 event->reason,
                 wifi_reason_name(event->reason),
                 event->rssi);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupClearBits(s_wifi_event_group, WIFI_DOWN_BIT);
        xEventGroupSetBits(s_wifi_event_group, WIFI_UP_BIT);

        led_set_status(LED_STATUS_WIFI_CONNECTED);
    }
}

esp_err_t wifi_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        err = nvs_flash_erase();
        if (err != ESP_OK) {
            return err;
        }
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        return err;
    }

    err = esp_netif_init();
    if (err != ESP_OK) {
        return err;
    }

    err = esp_event_loop_create_default();
    if (err != ESP_OK) {
        return err;
    }

    bool netif_created = false;
    bool event_group_created = false;
    bool wifi_inited = false;
    bool wifi_started = false;

    s_wifi_netif = esp_netif_create_default_wifi_sta();
    if (s_wifi_netif == NULL) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }
    netif_created = true;

    s_wifi_event_group = xEventGroupCreate();
    if (s_wifi_event_group == NULL) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }
    event_group_created = true;

    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init_config);
    if (err != ESP_OK) {
        goto fail;
    }
    wifi_inited = true;

    err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL);
    if (err != ESP_OK) {
        goto fail;
    }

    err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL);
    if (err != ESP_OK) {
        goto fail;
    }

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        goto fail;
    }

    err = esp_wifi_start();
    if (err != ESP_OK) {
        goto fail;
    }
    wifi_started = true;

    EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group,
                                           WIFI_STARTED_BIT,
                                           pdFALSE,
                                           pdTRUE,
                                           pdMS_TO_TICKS(WIFI_CONNECT_TIMEOUT_MS));
    if ((bits & WIFI_STARTED_BIT) == 0) {
        err = ESP_ERR_TIMEOUT;
        goto fail;
    }

    s_wifi_started = true;
    return ESP_OK;

fail:
    if (wifi_started) {
        esp_wifi_stop();
    }
    if (wifi_inited) {
        esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler);
        esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler);
        esp_wifi_deinit();
    }
    if (event_group_created) {
        vEventGroupDelete(s_wifi_event_group);
        s_wifi_event_group = NULL;
    }
    if (netif_created) {
        esp_netif_destroy_default_wifi(s_wifi_netif);
        s_wifi_netif = NULL;
    }
    return err;
}

static esp_err_t parse_mac(const char *str, uint8_t out[6])
{
    unsigned int bytes[6];
    char trailing;
    if (sscanf(str,
               "%2x:%2x:%2x:%2x:%2x:%2x%c",
               &bytes[0],
               &bytes[1],
               &bytes[2],
               &bytes[3],
               &bytes[4],
               &bytes[5],
               &trailing) != 6) {
        ESP_LOGE(TAG, "invalid bssid: %s", str);
        return ESP_ERR_INVALID_ARG;
    }
    for (int i = 0; i < 6; i++) {
        if (bytes[i] > 0xFF) {
            ESP_LOGE(TAG, "invalid bssid: %s", str);
            return ESP_ERR_INVALID_ARG;
        }
        out[i] = (uint8_t)bytes[i];
    }
    return ESP_OK;
}

static void wifi_reconnect_task(void *arg)
{
    (void)arg;

    for (;;) {
        while ((xEventGroupGetBits(s_wifi_event_group) & WIFI_UP_BIT) == 0) {
            xEventGroupClearBits(s_wifi_event_group, WIFI_UP_BIT | WIFI_DOWN_BIT);

            esp_err_t err = esp_wifi_connect();
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "connect failed: %s", esp_err_to_name(err));
            } else {
                EventBits_t bits =
                    xEventGroupWaitBits(s_wifi_event_group,
                                        WIFI_UP_BIT | WIFI_DOWN_BIT,
                                        pdFALSE,
                                        pdFALSE,
                                        pdMS_TO_TICKS(WIFI_CONNECT_ATTEMPT_TIMEOUT_MS));
                if ((bits & WIFI_UP_BIT) != 0) {
                    esp_netif_ip_info_t ip;
                    if (esp_netif_get_ip_info(s_wifi_netif, &ip) == ESP_OK) {
                        ESP_LOGI(TAG, "wifi " IPSTR, IP2STR(&ip.ip));
                    }
                    break;
                }
                if ((bits & WIFI_DOWN_BIT) != 0) {
                    ESP_LOGW(TAG, "connect attempt failed");
                } else {
                    ESP_LOGW(TAG, "connect attempt timed out");
                }
                (void)esp_wifi_disconnect();
            }

            vTaskDelay(pdMS_TO_TICKS(WIFI_RETRY_DELAY_MS));
        }

        xEventGroupWaitBits(s_wifi_event_group, WIFI_DOWN_BIT, pdFALSE, pdTRUE, portMAX_DELAY);
    }
}

esp_err_t wifi_connect(void)
{
    if (!s_wifi_started) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t bssid_bytes[6] = {0};
    bool bssid_set = false;
    if (WIFI_BSSID[0] != '\0') {
        ERROR_CHECK(parse_mac(WIFI_BSSID, bssid_bytes));
        bssid_set = true;
    }

    wifi_config_t wifi_config = {0};
    memcpy(wifi_config.sta.ssid, WIFI_SSID, strlen(WIFI_SSID));
    memcpy(wifi_config.sta.password, WIFI_PASSWORD, strlen(WIFI_PASSWORD));
    wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    wifi_config.sta.threshold.rssi = -127;
    wifi_config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wifi_config.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    wifi_config.sta.listen_interval = 0;
    wifi_config.sta.pmf_cfg.capable = true;
    wifi_config.sta.pmf_cfg.required = false;
    if (bssid_set) {
        memcpy(wifi_config.sta.bssid, bssid_bytes, sizeof(wifi_config.sta.bssid));
        wifi_config.sta.bssid_set = true;
    } else {
        wifi_config.sta.rm_enabled = 1;
        wifi_config.sta.btm_enabled = 1;
    }

    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    if (err != ESP_OK) {
        return err;
    }

    xEventGroupClearBits(s_wifi_event_group, WIFI_UP_BIT);
    xEventGroupSetBits(s_wifi_event_group, WIFI_DOWN_BIT);

    led_set_status(LED_STATUS_NO_WIFI);

    if (s_wifi_reconnect_task == NULL) {
        if (xTaskCreate(
                wifi_reconnect_task, "wifi_reconnect", 4096, NULL, 5, &s_wifi_reconnect_task) !=
            pdPASS) {
            return ESP_ERR_NO_MEM;
        }
    } else {
        (void)esp_wifi_disconnect();
    }

    return ESP_OK;
}
