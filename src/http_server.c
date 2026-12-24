#include "http_server.h"

#include "assets.h"
#include "brother_pt_2430pc.h"
#include "png_decoder.h"
#include "xprinter_365b.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include <esp_attr.h>
#include <esp_http_server.h>
#include <esp_log.h>

#define HTTP_SERVER_PORT 80
#define HTTP_SERVER_RECV_RETRIES 3
#define HTTP_SERVER_RECV_WAIT_SECONDS 1

static const char *TAG = "http_server";
static httpd_handle_t server;
static EXT_RAM_BSS_ATTR uint8_t xprinter_buffer[64 * 1024];
static EXT_RAM_BSS_ATTR uint8_t peetouch_buffer[64 * 1024];

// ----------------------------------------- HTTP Utilities ----------------------------------------

static bool content_type_matches(const char *value, const char *expected)
{
    const char *end = strchr(value, ';');
    if (end == NULL) {
        end = value + strlen(value);
    }

    while (value < end && (*value == ' ' || *value == '\t')) {
        value++;
    }
    while (end > value &&
           (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) {
        end--;
    }

    size_t length = (size_t)(end - value);
    size_t expected_length = strlen(expected);
    return length == expected_length && strncasecmp(value, expected, length) == 0;
}

static void set_cors_headers(httpd_req_t *req)
{
    (void)httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    (void)httpd_resp_set_hdr(req, "Access-Control-Allow-Methods", "GET, POST, OPTIONS");
    (void)httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");
    (void)httpd_resp_set_hdr(req, "Access-Control-Max-Age", "86400");
}

static esp_err_t send_status(httpd_req_t *req, const char *status)
{
    set_cors_headers(req);
    httpd_resp_set_status(req, status);
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t send_driver_error(httpd_req_t *req, esp_err_t err)
{
    if (err == ESP_ERR_INVALID_STATE) {
        return send_status(req, "503 Service Unavailable");
    }
    if (err == ESP_ERR_TIMEOUT) {
        return send_status(req, "504 Gateway Timeout");
    }
    if (err == ESP_ERR_INVALID_ARG || err == ESP_ERR_INVALID_SIZE) {
        return send_status(req, "400 Bad Request");
    }
    return send_status(req, "502 Bad Gateway");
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

typedef enum {
    QUERY_ABSENT,
    QUERY_VALID,
    QUERY_INVALID,
} query_result_t;

static esp_err_t get_query_string(httpd_req_t *req, char *query, size_t capacity)
{
    esp_err_t err = httpd_req_get_url_query_str(req, query, capacity);
    if (err == ESP_ERR_NOT_FOUND) {
        query[0] = '\0';
        return ESP_OK;
    }
    if (err == ESP_ERR_HTTPD_RESULT_TRUNC) {
        return ESP_ERR_INVALID_SIZE;
    }
    return err;
}

static query_result_t query_get(const char *query, const char *key, char *value, size_t capacity)
{
    esp_err_t err = httpd_query_key_value(query, key, value, capacity);
    if (err == ESP_ERR_NOT_FOUND) {
        return QUERY_ABSENT;
    }
    if (err != ESP_OK) {
        return QUERY_INVALID;
    }
    return QUERY_VALID;
}

static query_result_t query_bool(const char *query, const char *key, bool *out)
{
    char value[8];
    query_result_t result = query_get(query, key, value, sizeof(value));
    if (result != QUERY_VALID) {
        return result;
    }
    if (strcasecmp(value, "1") == 0 || strcasecmp(value, "true") == 0) {
        *out = true;
        return QUERY_VALID;
    }
    if (strcasecmp(value, "0") == 0 || strcasecmp(value, "false") == 0) {
        *out = false;
        return QUERY_VALID;
    }
    return QUERY_INVALID;
}

static query_result_t query_uint(const char *query, const char *key, uint32_t max, uint32_t *out)
{
    char value[12];
    query_result_t result = query_get(query, key, value, sizeof(value));
    if (result != QUERY_VALID) {
        return result;
    }
    if (value[0] == '\0') {
        return QUERY_INVALID;
    }

    uint32_t parsed = 0;
    for (const char *p = value; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') {
            return QUERY_INVALID;
        }
        uint32_t digit = (uint32_t)(*p - '0');
        if (parsed > max / 10 || (parsed == max / 10 && digit > max % 10)) {
            return QUERY_INVALID;
        }
        parsed = parsed * 10 + digit;
    }

    *out = parsed;
    return QUERY_VALID;
}

static esp_err_t apply_bool_param(const char *query, const char *key, bool *target, bool *changed)
{
    bool value = false;
    query_result_t result = query_bool(query, key, &value);
    if (result == QUERY_INVALID) {
        return ESP_ERR_INVALID_ARG;
    }
    if (result == QUERY_VALID) {
        *target = value;
        *changed = true;
    }
    return ESP_OK;
}

static esp_err_t apply_uint_param(
    const char *query, const char *key, uint32_t max, uint32_t *target, bool *changed)
{
    uint32_t value = 0;
    query_result_t result = query_uint(query, key, max, &value);
    if (result == QUERY_INVALID) {
        return ESP_ERR_INVALID_ARG;
    }
    if (result == QUERY_VALID) {
        *target = value;
        *changed = true;
    }
    return ESP_OK;
}

// --------------------------------------- Xprinter handlers ---------------------------------------

static esp_err_t xprinter_status_handler(httpd_req_t *req)
{
    bool connected = false;
    esp_err_t err = xp_get_connected(&connected);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "xp_get_connected failed: %s", esp_err_to_name(err));
        return send_driver_error(req, err);
    }

    set_cors_headers(req);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_status(req, connected ? HTTPD_200 : "503 Service Unavailable");
    return httpd_resp_sendstr(req, connected ? "{\"connected\":true}" : "{\"connected\":false}");
}

static esp_err_t xprinter_tspl_handler(httpd_req_t *req)
{
    char content_type[64];

    if (httpd_req_get_hdr_value_str(req, "content-type", content_type, sizeof(content_type)) !=
        ESP_OK) {
        content_type[0] = '\0';
    }

    ESP_LOGI(TAG,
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
        return send_status(req,
                           recv_err == ESP_ERR_TIMEOUT ? "408 Request Timeout" : "400 Bad Request");
    }

    size_t response_length = 0;
    esp_err_t send_err = xp_send(xprinter_buffer,
                                 req->content_len,
                                 xprinter_buffer,
                                 sizeof(xprinter_buffer),
                                 &response_length);

    if (send_err != ESP_OK) {
        ESP_LOGW(TAG, "xp_send failed: %s", esp_err_to_name(send_err));
        return send_driver_error(req, send_err);
    }

    ESP_LOGI(TAG,
             "forwarded %u bytes, response %u bytes",
             (unsigned)req->content_len,
             (unsigned)response_length);

    set_cors_headers(req);
    httpd_resp_set_status(req, HTTPD_200);
    httpd_resp_set_type(req, "application/octet-stream");

    return httpd_resp_send(
        req, response_length > 0 ? (const char *)xprinter_buffer : NULL, (ssize_t)response_length);
}

// --------------------------------------- peetouch handlers ---------------------------------------

static esp_err_t parse_print_query(const char *query, pt_print_options_t *options)
{
    memset(options, 0, sizeof(*options));
    pt_settings_t *settings = &options->settings;
    options->cut = true;
    settings->no_chain = true;

    bool changed = false;
    esp_err_t err = apply_bool_param(query, "cut", &options->cut, &changed);
    if (err != ESP_OK) {
        return err;
    }

    settings->has_mode = changed;
    settings->auto_cut = options->cut;

    changed = false;
    err = apply_bool_param(query, "auto_cut", &settings->auto_cut, &changed);
    if (err != ESP_OK) {
        return err;
    }
    if (changed) {
        settings->has_mode = true;
    }

    changed = false;
    err = apply_bool_param(query, "mirror", &settings->mirror, &changed);
    if (err != ESP_OK) {
        return err;
    }
    if (changed) {
        settings->has_mode = true;
    }

    const char *advanced_names[] = {
        "draft",
        "half_cut",
        "no_chain",
        "special_tape",
        "high_res",
        "no_clearing",
    };
    bool *advanced_values[] = {
        &settings->draft,
        &settings->half_cut,
        &settings->no_chain,
        &settings->special_tape,
        &settings->high_res,
        &settings->no_clearing,
    };
    for (size_t i = 0; i < sizeof(advanced_names) / sizeof(advanced_names[0]); i++) {
        changed = false;
        err = apply_bool_param(query, advanced_names[i], advanced_values[i], &changed);
        if (err != ESP_OK) {
            return err;
        }
        if (changed) {
            settings->has_advanced = true;
        }
    }

    uint32_t value = 0;
    changed = false;
    err = apply_uint_param(query, "density", 5, &value, &changed);
    if (err != ESP_OK) {
        return err;
    }
    if (changed) {
        if (value < 1) {
            return ESP_ERR_INVALID_ARG;
        }
        settings->has_density = true;
        settings->density = (uint8_t)value;
    }

    value = 0;
    changed = false;
    err = apply_uint_param(query, "margin", 65535, &value, &changed);
    if (err != ESP_OK) {
        return err;
    }
    if (changed) {
        settings->has_margin = true;
        settings->margin = (uint16_t)value;
    }

    return ESP_OK;
}

static esp_err_t parse_settings_query(const char *query, pt_settings_t *settings)
{
    memset(settings, 0, sizeof(*settings));

    bool changed = false;
    bool any = false;
    esp_err_t err = apply_bool_param(query, "auto_cut", &settings->auto_cut, &changed);
    if (err != ESP_OK) {
        return err;
    }
    if (changed) {
        any = true;
        settings->has_mode = true;
    }
    changed = false;
    err = apply_bool_param(query, "mirror", &settings->mirror, &changed);
    if (err != ESP_OK) {
        return err;
    }
    if (changed) {
        any = true;
        settings->has_mode = true;
    }

    const char *advanced_names[] = {
        "draft",
        "half_cut",
        "no_chain",
        "special_tape",
        "high_res",
        "no_clearing",
    };
    bool *advanced_values[] = {
        &settings->draft,
        &settings->half_cut,
        &settings->no_chain,
        &settings->special_tape,
        &settings->high_res,
        &settings->no_clearing,
    };
    for (size_t i = 0; i < sizeof(advanced_names) / sizeof(advanced_names[0]); i++) {
        changed = false;
        err = apply_bool_param(query, advanced_names[i], advanced_values[i], &changed);
        if (err != ESP_OK) {
            return err;
        }
        if (changed) {
            any = true;
            settings->has_advanced = true;
        }
    }

    uint32_t value = 0;
    changed = false;
    err = apply_uint_param(query, "density", 5, &value, &changed);
    if (err != ESP_OK) {
        return err;
    }
    if (changed) {
        if (value < 1) {
            return ESP_ERR_INVALID_ARG;
        }
        any = true;
        settings->has_density = true;
        settings->density = (uint8_t)value;
    }

    value = 0;
    changed = false;
    err = apply_uint_param(query, "margin", 65535, &value, &changed);
    if (err != ESP_OK) {
        return err;
    }
    if (changed) {
        any = true;
        settings->has_margin = true;
        settings->margin = (uint16_t)value;
    }

    return any ? ESP_OK : ESP_ERR_INVALID_ARG;
}

static esp_err_t send_peetouch_json(httpd_req_t *req, const char *status)
{
    set_cors_headers(req);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, (const char *)peetouch_buffer);
}

static esp_err_t peetouch_send_disconnected(httpd_req_t *req)
{
    (void)snprintf((char *)peetouch_buffer, sizeof(peetouch_buffer), "{\"connected\":false}");
    return send_peetouch_json(req, "503 Service Unavailable");
}

static esp_err_t peetouch_send_status(httpd_req_t *req, const pt_status_t *status)
{
    (void)snprintf(
        (char *)peetouch_buffer,
        sizeof(peetouch_buffer),
        "{\"connected\":true,\"head_width_px\":%u,\"dpi\":%u,"
        "\"media_width_mm\":%u,\"printable_width_px\":%u,\"media_type\":%u,\"error\":%u,"
        "\"mode\":%u,\"status_type\":%u,\"phase_type\":%u,\"phase_number\":%u,"
        "\"notification_number\":%u,\"tape_color\":%u,\"text_color\":%u,\"hw_setting\":%u}",
        (unsigned)PT_HEAD_WIDTH_PX,
        (unsigned)PT_DPI,
        (unsigned)status->media_width_mm,
        (unsigned)pt_printable_width_px(status->media_width_mm),
        (unsigned)status->media_type,
        (unsigned)status->error,
        (unsigned)status->mode,
        (unsigned)status->status_type,
        (unsigned)status->phase_type,
        (unsigned)status->phase_number,
        (unsigned)status->notification_number,
        (unsigned)status->tape_color,
        (unsigned)status->text_color,
        (unsigned)status->hw_setting);

    return send_peetouch_json(req, HTTPD_200);
}

static esp_err_t peetouch_status_handler(httpd_req_t *req)
{
    pt_status_t status;

    esp_err_t err = pt_get_status(&status);
    if (err == ESP_OK) {
        return peetouch_send_status(req, &status);
    }

    ESP_LOGW(TAG, "pt_get_status failed: %s", esp_err_to_name(err));

    if (err == ESP_ERR_INVALID_STATE) {
        return peetouch_send_disconnected(req);
    } else {
        return send_driver_error(req, err);
    }
}

typedef enum {
    PRINT_FORMAT_BITMAP,
    PRINT_FORMAT_PNG,
} print_format_t;

static esp_err_t parse_print_format(const char *query, print_format_t *format)
{
    char value[16];
    query_result_t result = query_get(query, "format", value, sizeof(value));
    if (result != QUERY_VALID) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strcasecmp(value, "png") == 0) {
        *format = PRINT_FORMAT_PNG;
        return ESP_OK;
    }
    if (strcasecmp(value, "bitmap") == 0) {
        *format = PRINT_FORMAT_BITMAP;
        return ESP_OK;
    }
    return ESP_ERR_INVALID_ARG;
}

static esp_err_t peetouch_print_handler(httpd_req_t *req)
{
    char content_type[64];
    if (httpd_req_get_hdr_value_str(req, "content-type", content_type, sizeof(content_type)) !=
        ESP_OK) {
        content_type[0] = '\0';
    }

    ESP_LOGI(TAG,
             "POST %s len=%u content-type='%s'",
             req->uri,
             (unsigned)req->content_len,
             content_type);

    char query[256];
    esp_err_t err = get_query_string(req, query, sizeof(query));
    if (err != ESP_OK) {
        return send_status(req,
                           err == ESP_ERR_INVALID_SIZE ? "414 URI Too Long" : "400 Bad Request");
    }

    print_format_t format;
    if (parse_print_format(query, &format) != ESP_OK) {
        return send_status(req, "400 Bad Request");
    }

    const char *expected_type =
        format == PRINT_FORMAT_PNG ? "image/png" : "application/octet-stream";
    bool content_type_ok = content_type_matches(content_type, expected_type);
    if (!content_type_ok) {
        ESP_LOGW(TAG, "unsupported content-type, expected %s", expected_type);
        return send_status(req, "415 Unsupported Media Type");
    }

    if (req->content_len == 0) {
        return send_status(req, "400 Bad Request");
    }
    if (req->content_len > sizeof(peetouch_buffer)) {
        return send_status(req, "413 Payload Too Large");
    }

    pt_print_options_t options;
    if (parse_print_query(query, &options) != ESP_OK) {
        return send_status(req, "400 Bad Request");
    }

    esp_err_t recv_err = recv_request_body(req, peetouch_buffer, req->content_len);
    if (recv_err != ESP_OK) {
        return send_status(req,
                           recv_err == ESP_ERR_TIMEOUT ? "408 Request Timeout" : "400 Bad Request");
    }

    size_t width_px = 0;
    size_t length_px = 0;
    if (format == PRINT_FORMAT_PNG) {
        png_print_image_t image;
        err = png_decode_1bpp(peetouch_buffer, req->content_len, &image);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "PNG decode failed: %s", esp_err_to_name(err));
            return send_status(req, "400 Bad Request");
        }

        err = pt_print(image.pixels,
                       0,
                       image.width_px,
                       image.height_px,
                       PT_PIXEL_FORMAT_PIXELS,
                       &options,
                       &width_px,
                       &length_px);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "pt_print failed: %s", esp_err_to_name(err));
            return send_driver_error(req, err);
        }
    } else {
        err = pt_print(peetouch_buffer,
                       req->content_len,
                       0,
                       0,
                       PT_PIXEL_FORMAT_BITMAP,
                       &options,
                       &width_px,
                       &length_px);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "pt_print failed: %s", esp_err_to_name(err));
            return send_driver_error(req, err);
        }
    }

    (void)snprintf((char *)peetouch_buffer,
                   sizeof(peetouch_buffer),
                   "{\"printed\":true,\"width_px\":%u,\"length_px\":%u,\"cut\":%s}",
                   (unsigned)width_px,
                   (unsigned)length_px,
                   options.cut ? "true" : "false");

    set_cors_headers(req);
    httpd_resp_set_status(req, HTTPD_200);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, (const char *)peetouch_buffer);
}

static esp_err_t peetouch_raw_handler(httpd_req_t *req)
{
    char content_type[64];
    if (httpd_req_get_hdr_value_str(req, "content-type", content_type, sizeof(content_type)) !=
        ESP_OK) {
        content_type[0] = '\0';
    }

    ESP_LOGI(TAG,
             "POST %s len=%u content-type='%s'",
             req->uri,
             (unsigned)req->content_len,
             content_type);

    if (!content_type_matches(content_type, "application/octet-stream")) {
        ESP_LOGW(TAG, "unsupported content-type, expected application/octet-stream");
        return send_status(req, "415 Unsupported Media Type");
    }

    if (req->content_len == 0) {
        return send_status(req, "400 Bad Request");
    }
    if (req->content_len > sizeof(peetouch_buffer)) {
        return send_status(req, "413 Payload Too Large");
    }

    esp_err_t recv_err = recv_request_body(req, peetouch_buffer, req->content_len);
    if (recv_err != ESP_OK) {
        return send_status(req,
                           recv_err == ESP_ERR_TIMEOUT ? "408 Request Timeout" : "400 Bad Request");
    }

    size_t response_length = 0;
    esp_err_t send_err = pt_send(peetouch_buffer,
                                 req->content_len,
                                 peetouch_buffer,
                                 sizeof(peetouch_buffer),
                                 &response_length);
    if (send_err != ESP_OK) {
        ESP_LOGW(TAG, "pt_send failed: %s", esp_err_to_name(send_err));
        return send_driver_error(req, send_err);
    }

    ESP_LOGI(TAG,
             "forwarded %u bytes, response %u bytes",
             (unsigned)req->content_len,
             (unsigned)response_length);

    set_cors_headers(req);
    httpd_resp_set_status(req, HTTPD_200);
    httpd_resp_set_type(req, "application/octet-stream");
    return httpd_resp_send(
        req, response_length > 0 ? (const char *)peetouch_buffer : NULL, (ssize_t)response_length);
}

static esp_err_t peetouch_settings_handler(httpd_req_t *req)
{
    char query[256];
    esp_err_t err = get_query_string(req, query, sizeof(query));
    if (err != ESP_OK) {
        return send_status(req,
                           err == ESP_ERR_INVALID_SIZE ? "414 URI Too Long" : "400 Bad Request");
    }

    pt_settings_t settings;
    if (parse_settings_query(query, &settings) != ESP_OK) {
        return send_status(req, "400 Bad Request");
    }

    err = pt_apply_settings(&settings);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "pt_apply_settings failed: %s", esp_err_to_name(err));
        return send_driver_error(req, err);
    }

    set_cors_headers(req);
    httpd_resp_set_status(req, HTTPD_200);
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t peetouch_action_handler(httpd_req_t *req, esp_err_t err)
{
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%s action failed: %s", req->uri, esp_err_to_name(err));
        return send_driver_error(req, err);
    }
    set_cors_headers(req);
    httpd_resp_set_status(req, HTTPD_200);
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t peetouch_init_handler(httpd_req_t *req)
{
    return peetouch_action_handler(req, pt_initialize());
}

static esp_err_t peetouch_feed_handler(httpd_req_t *req)
{
    return peetouch_action_handler(req, pt_feed());
}

static esp_err_t peetouch_cut_handler(httpd_req_t *req)
{
    return peetouch_action_handler(req, pt_cut());
}

static esp_err_t peetouch_lf_handler(httpd_req_t *req)
{
    return peetouch_action_handler(req, pt_lf());
}

// ---------------------------------------- Other handlers -----------------------------------------

static esp_err_t root_get_handler(httpd_req_t *req)
{
    set_cors_headers(req);
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, web_index_html, sizeof(web_index_html));
}

static esp_err_t openapi_get_handler(httpd_req_t *req)
{
    set_cors_headers(req);
    httpd_resp_set_type(req, "application/yaml");
    return httpd_resp_send(req, web_openapi_yaml, sizeof(web_openapi_yaml));
}

static esp_err_t not_found_handler(httpd_req_t *req, httpd_err_code_t error)
{
    (void)error;

    set_cors_headers(req);
    httpd_resp_set_status(req, "404 Not Found");
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, web_404_html, sizeof(web_404_html));
}

static esp_err_t cors_preflight_handler(httpd_req_t *req)
{
    set_cors_headers(req);
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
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
    config.max_uri_handlers = 16;
    config.recv_wait_timeout = HTTP_SERVER_RECV_WAIT_SECONDS;
    config.uri_match_fn = httpd_uri_match_wildcard;

    esp_err_t err = httpd_start(&server, &config);
    if (err != ESP_OK) {
        server = NULL;
        return err;
    }

    const httpd_uri_t routes[] = {
        {
            .uri = "/*",
            .method = HTTP_OPTIONS,
            .handler = cors_preflight_handler,
            .user_ctx = NULL,
        },
        {
            .uri = "/",
            .method = HTTP_GET,
            .handler = root_get_handler,
            .user_ctx = NULL,
        },
        {
            .uri = "/openapi.yaml",
            .method = HTTP_GET,
            .handler = openapi_get_handler,
            .user_ctx = NULL,
        },
        {
            .uri = "/xprinter/status",
            .method = HTTP_GET,
            .handler = xprinter_status_handler,
            .user_ctx = NULL,
        },
        {
            .uri = "/xprinter/print",
            .method = HTTP_POST,
            .handler = xprinter_tspl_handler,
            .user_ctx = NULL,
        },
        {
            .uri = "/peetouch/status",
            .method = HTTP_GET,
            .handler = peetouch_status_handler,
            .user_ctx = NULL,
        },
        {
            .uri = "/peetouch/print",
            .method = HTTP_POST,
            .handler = peetouch_print_handler,
            .user_ctx = NULL,
        },
        {
            .uri = "/peetouch/raw",
            .method = HTTP_POST,
            .handler = peetouch_raw_handler,
            .user_ctx = NULL,
        },
        {
            .uri = "/peetouch/settings",
            .method = HTTP_POST,
            .handler = peetouch_settings_handler,
            .user_ctx = NULL,
        },
        {
            .uri = "/peetouch/init",
            .method = HTTP_POST,
            .handler = peetouch_init_handler,
            .user_ctx = NULL,
        },
        {
            .uri = "/peetouch/feed",
            .method = HTTP_POST,
            .handler = peetouch_feed_handler,
            .user_ctx = NULL,
        },
        {
            .uri = "/peetouch/cut",
            .method = HTTP_POST,
            .handler = peetouch_cut_handler,
            .user_ctx = NULL,
        },
        {
            .uri = "/peetouch/lf",
            .method = HTTP_POST,
            .handler = peetouch_lf_handler,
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
