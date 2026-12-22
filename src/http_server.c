#include "http_server.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>

#include "esp_http_server.h"
#include "esp_log.h"
#include "xprinter_365b.h"

#define HTTP_SERVER_PORT 8080
#define HTTP_SERVER_RECV_RETRIES 3
#define HTTP_SERVER_RECV_WAIT_SECONDS 1

static const char *TAG = "http_server";

static httpd_handle_t server;
static uint8_t xprinter_buffer[64 * 1024];

// -------------------------------------------- Helpers --------------------------------------------

static bool content_type_matches(const char *value, const char *expected)
{
    const char *end = strchr(value, ';');
    if (end == NULL) {
        end = value + strlen(value);
    }

    while (value < end && (*value == ' ' || *value == '\t')) {
        value++;
    }
    while (end > value && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) {
        end--;
    }

    size_t length = (size_t)(end - value);
    size_t expected_length = strlen(expected);
    return length == expected_length && strncasecmp(value, expected, length) == 0;
}

static esp_err_t send_status(httpd_req_t *req, const char *status)
{
    httpd_resp_set_status(req, status);
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t recv_request_body(httpd_req_t *req, uint8_t *buffer, size_t length)
{
    size_t received = 0;
    int timeouts = 0;

    while (received < length) {
        int recv_result = httpd_req_recv(req, (char *)(buffer + received), length - received);

        if (recv_result == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts >= HTTP_SERVER_RECV_RETRIES) {
                return ESP_ERR_TIMEOUT;
            } else {
                continue;
            }
        }

        if (recv_result <= 0) {
            return ESP_FAIL;
        }

        received += (size_t)recv_result;
        timeouts = 0;
    }

    return ESP_OK;
}

// --------------------------------------- Xprinter handlers ---------------------------------------

static esp_err_t xprinter_tspl_handler(httpd_req_t *req)
{
    char content_type[64];

    if (httpd_req_get_hdr_value_str(req, "content-type", content_type, sizeof(content_type)) != ESP_OK) {
        content_type[0] = '\0';
    }

    ESP_LOGI(
        TAG,
        "POST %s len=%u content-type='%s'",
        req->uri,
        (unsigned)req->content_len,
        content_type);

    if (!content_type_matches(content_type, "application/tspl")) {
        ESP_LOGW(TAG, "unsupported content-type, expected application/tspl");
        return send_status(req, "415 Unsupported Media Type");
    }

    if (req->content_len == 0) {
        return send_status(req, "400 Bad Request");
    }

    if (req->content_len > sizeof(xprinter_buffer)) {
        return send_status(req, "413 Payload Too Large");
    }

    esp_err_t recv_err = recv_request_body(req, xprinter_buffer, req->content_len);
    if (recv_err != ESP_OK) {
        return send_status(
            req,
            recv_err == ESP_ERR_TIMEOUT ? "408 Request Timeout" : "400 Bad Request");
    }

    size_t response_length = 0;
    esp_err_t send_err = xp_send(
        xprinter_buffer,
        req->content_len,
        xprinter_buffer,
        sizeof(xprinter_buffer),
        &response_length);

    if (send_err != ESP_OK) {
        ESP_LOGW(TAG, "xp_send failed: %s", esp_err_to_name(send_err));

        if (send_err == ESP_ERR_INVALID_STATE) {
            return send_status(req, "503 Service Unavailable");
        }
        else if (send_err == ESP_ERR_TIMEOUT) {
            return send_status(req, "504 Gateway Timeout");
        }
        else {
            return send_status(req, "502 Bad Gateway");
        }
    }

    ESP_LOGI(
        TAG,
        "forwarded %u bytes, response %u bytes",
        (unsigned)req->content_len,
        (unsigned)response_length);

    httpd_resp_set_status(req, HTTPD_200);
    httpd_resp_set_type(req, "application/octet-stream");

    return httpd_resp_send(
        req,
        response_length > 0 ? (const char *)xprinter_buffer : NULL,
        (ssize_t)response_length);
}

// ---------------------------------------- Other handlers -----------------------------------------

static esp_err_t not_found_handler(httpd_req_t *req, httpd_err_code_t error)
{
    (void)error;

    const char *body =
        "<!DOCTYPE html>"
        "<html>"
        "<head>"
        "<meta charset=\"utf-8\">"
        "<meta name=\"color-scheme\" content=\"light dark\">"
        "<title>404 Not Found</title>"
        "<style>"
        "body{font-family:sans-serif;margin:2rem;background:#fff;color:#000}"
        "a{color:inherit}"
        "@media (prefers-color-scheme:dark){"
        "body{background:#000;color:#fff}"
        "}"
        "</style>"
        "</head>"
        "<body>"
        "<h1>🖨️</h1>"
        "<p>Oops, there is nothing here.</p>"
        "<p><a href=\"https://github.com/b4ck5p4c3/label-station\">GitHub</a></p>"
        "<p><a href=\"/\">Swagger</a></p>"
        "</body>"
        "</html>";

    httpd_resp_set_status(req, "404 Not Found");
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
    return ESP_FAIL;
}

// ----------------------------------------- Server setup ------------------------------------------

esp_err_t http_server_start(void)
{
    if (server != NULL) {
        return ESP_OK;
    }

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = HTTP_SERVER_PORT;
    config.lru_purge_enable = true;
    config.max_open_sockets = 4;
    config.recv_wait_timeout = HTTP_SERVER_RECV_WAIT_SECONDS;

    esp_err_t err = httpd_start(&server, &config);
    if (err != ESP_OK) {
        server = NULL;
        return err;
    }

    const httpd_uri_t routes[] = {
        {
            .uri = "/xprinter/print",
            .method = HTTP_POST,
            .handler = xprinter_tspl_handler,
            .user_ctx = NULL,
        },
    };

    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        err = httpd_register_uri_handler(server, &routes[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "register uri handler failed: %s", esp_err_to_name(err));
            httpd_stop(server);
            server = NULL;
            return err;
        }
    }

    err = httpd_register_err_handler(server, HTTPD_404_NOT_FOUND, not_found_handler);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "register 404 handler failed: %s", esp_err_to_name(err));
        httpd_stop(server);
        server = NULL;
        return err;
    }

    ESP_LOGI(TAG, "HTTP server ready on port %d", HTTP_SERVER_PORT);
    return ESP_OK;
}
