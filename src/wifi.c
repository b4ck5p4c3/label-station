#include "wifi.h"

#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "hardware.h"
#include "nvs_flash.h"

#define WIFI_STARTED_BIT BIT0
#define WIFI_UP_BIT BIT1
#define WIFI_FAIL_BIT BIT2
#define WIFI_DOWN_BIT BIT3

static const char *TAG = "wifi";
static EventGroupHandle_t s_wifi_event_group;
static esp_netif_t *s_wifi_netif;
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
        xEventGroupSetBits(s_wifi_event_group, WIFI_STARTED_BIT | WIFI_DOWN_BIT);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_wifi_event_group, WIFI_UP_BIT);
        xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT | WIFI_DOWN_BIT);
        const wifi_event_sta_disconnected_t *event = data;
        ESP_LOGW(
            TAG,
            "disconnected, reason=%u (%s), rssi=%d",
            event->reason,
            wifi_reason_name(event->reason),
            event->rssi);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupClearBits(s_wifi_event_group, WIFI_FAIL_BIT | WIFI_DOWN_BIT);
        xEventGroupSetBits(s_wifi_event_group, WIFI_UP_BIT);
    }
}

esp_err_t wifi_init(void)
{
    if (s_wifi_started) {
        return ESP_OK;
    }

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
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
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

    EventBits_t bits = xEventGroupWaitBits(
        s_wifi_event_group,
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

esp_err_t wifi_connect(const char *ssid, const char *password)
{
    if (!s_wifi_started) {
        return ESP_ERR_INVALID_STATE;
    }
    if (ssid == NULL || password == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t ssid_len = strlen(ssid);
    size_t password_len = strlen(password);
    if (ssid_len == 0 || ssid_len > sizeof(((wifi_config_t *)0)->sta.ssid) ||
        password_len > sizeof(((wifi_config_t *)0)->sta.password)) {
        return ESP_ERR_INVALID_ARG;
    }

    if ((xEventGroupGetBits(s_wifi_event_group) & WIFI_UP_BIT) != 0) {
        xEventGroupClearBits(s_wifi_event_group, WIFI_DOWN_BIT);
        (void)esp_wifi_disconnect();
        (void)xEventGroupWaitBits(
            s_wifi_event_group,
            WIFI_DOWN_BIT,
            pdFALSE,
            pdTRUE,
            pdMS_TO_TICKS(WIFI_DISCONNECT_TIMEOUT_MS));
    }

    xEventGroupClearBits(s_wifi_event_group, WIFI_UP_BIT | WIFI_FAIL_BIT | WIFI_DOWN_BIT);

    wifi_config_t wifi_config = { 0 };
    memcpy(wifi_config.sta.ssid, ssid, ssid_len);
    memcpy(wifi_config.sta.password, password, password_len);
    wifi_config.sta.threshold.authmode = WIFI_AUTH_OPEN;

    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    if (err != ESP_OK) {
        return err;
    }

    esp_err_t last_err = ESP_FAIL;
    for (int attempt = 1; attempt <= WIFI_CONNECT_ATTEMPTS; attempt++) {
        xEventGroupClearBits(s_wifi_event_group, WIFI_UP_BIT | WIFI_FAIL_BIT);

        err = esp_wifi_connect();
        if (err != ESP_OK) {
            last_err = err;
            ESP_LOGW(TAG, "connect attempt %d/%d failed: %s", attempt, WIFI_CONNECT_ATTEMPTS, esp_err_to_name(err));
        } else {
            EventBits_t bits = xEventGroupWaitBits(
                s_wifi_event_group,
                WIFI_UP_BIT | WIFI_FAIL_BIT,
                pdFALSE,
                pdFALSE,
                pdMS_TO_TICKS(WIFI_CONNECT_ATTEMPT_TIMEOUT_MS));
            if ((bits & WIFI_UP_BIT) != 0) {
                esp_netif_ip_info_t ip;
                err = esp_netif_get_ip_info(s_wifi_netif, &ip);
                if (err != ESP_OK) {
                    return err;
                }
                ESP_LOGI(TAG, "wifi " IPSTR, IP2STR(&ip.ip));
                return ESP_OK;
            }
            if ((bits & WIFI_FAIL_BIT) != 0) {
                last_err = ESP_FAIL;
                ESP_LOGW(TAG, "connect attempt %d/%d failed", attempt, WIFI_CONNECT_ATTEMPTS);
            } else {
                last_err = ESP_ERR_TIMEOUT;
                ESP_LOGW(TAG, "connect attempt %d/%d timed out", attempt, WIFI_CONNECT_ATTEMPTS);
            }
        }

        if (attempt < WIFI_CONNECT_ATTEMPTS) {
            (void)esp_wifi_disconnect();
            vTaskDelay(pdMS_TO_TICKS(WIFI_RETRY_DELAY_MS));
        }
    }

    return last_err;
}
