#include "xprinter_365b.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_http_server.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "hardware.h"

#define XPRINTER_HTTP_RECV_RETRIES 2
#define XPRINTER_HTTP_RECV_WAIT_SECONDS 1

static const char *TAG = "xprinter_365b";

struct xprinter_365b {
    usb_host_client_handle_t client;
    usb_device_handle_t device;
    uint8_t interface_num;
    bool interface_claimed;
    uint8_t ep_out;
    uint8_t ep_in;
    usb_transfer_t *out_transfer;
    usb_transfer_t *in_transfer;
    SemaphoreHandle_t out_done;
    SemaphoreHandle_t in_done;
    SemaphoreHandle_t lock;
    bool out_in_flight;
    bool in_in_flight;
    httpd_handle_t server;
};

static void out_transfer_cb(usb_transfer_t *transfer)
{
    xprinter_365b_t *ctx = transfer->context;
    if (ctx != NULL && ctx->out_done != NULL) {
        xSemaphoreGive(ctx->out_done);
    }
}

static void in_transfer_cb(usb_transfer_t *transfer)
{
    xprinter_365b_t *ctx = transfer->context;
    if (ctx != NULL && ctx->in_done != NULL) {
        xSemaphoreGive(ctx->in_done);
    }
}

static void recover_endpoint(xprinter_365b_t *ctx, uint8_t endpoint)
{
    esp_err_t err = usb_host_endpoint_halt(ctx->device, endpoint);
    if (err == ESP_OK) {
        err = usb_host_endpoint_flush(ctx->device, endpoint);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "endpoint 0x%02x flush failed: %s", endpoint, esp_err_to_name(err));
        }
    }

    err = usb_host_endpoint_reset_data_toggle(ctx->device, endpoint);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "endpoint 0x%02x toggle reset failed: %s", endpoint, esp_err_to_name(err));
    }

    err = usb_host_endpoint_clear(ctx->device, endpoint);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "endpoint 0x%02x clear failed: %s", endpoint, esp_err_to_name(err));
    }
}

static bool cancel_transfer(
    xprinter_365b_t *ctx,
    uint8_t endpoint,
    SemaphoreHandle_t done,
    bool *in_flight)
{
    if (!*in_flight) {
        return true;
    }

    esp_err_t halt_err = usb_host_endpoint_halt(ctx->device, endpoint);
    if (halt_err == ESP_OK) {
        esp_err_t flush_err = usb_host_endpoint_flush(ctx->device, endpoint);
        if (flush_err != ESP_OK) {
            ESP_LOGW(TAG, "endpoint 0x%02x flush failed: %s", endpoint, esp_err_to_name(flush_err));
        }
    } else if (halt_err != ESP_ERR_NOT_FOUND && halt_err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "endpoint 0x%02x halt failed: %s", endpoint, esp_err_to_name(halt_err));
    }

    if (xSemaphoreTake(done, pdMS_TO_TICKS(USB_TIMEOUT_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "endpoint 0x%02x transfer cancel timed out", endpoint);
        return false;
    }

    if (halt_err == ESP_OK || halt_err == ESP_ERR_INVALID_STATE) {
        esp_err_t toggle_err = usb_host_endpoint_reset_data_toggle(ctx->device, endpoint);
        if (toggle_err != ESP_OK) {
            ESP_LOGW(TAG, "endpoint 0x%02x toggle reset failed: %s", endpoint, esp_err_to_name(toggle_err));
        }
        esp_err_t clear_err = usb_host_endpoint_clear(ctx->device, endpoint);
        if (clear_err != ESP_OK) {
            ESP_LOGW(TAG, "endpoint 0x%02x clear failed: %s", endpoint, esp_err_to_name(clear_err));
        }
    }

    *in_flight = false;
    return true;
}

static esp_err_t bulk_write(xprinter_365b_t *ctx, size_t length)
{
    if (length == 0 || length > USB_CHUNK_SIZE) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (ctx->out_in_flight) {
        return ESP_ERR_INVALID_STATE;
    }

    usb_transfer_t *transfer = ctx->out_transfer;
    transfer->device_handle = ctx->device;
    transfer->bEndpointAddress = ctx->ep_out;
    transfer->num_bytes = (int)length;
    transfer->flags = 0;
    transfer->callback = out_transfer_cb;
    transfer->context = ctx;

    xSemaphoreTake(ctx->out_done, 0);
    ctx->out_in_flight = true;
    esp_err_t err = usb_host_transfer_submit(transfer);
    if (err != ESP_OK) {
        ctx->out_in_flight = false;
        ESP_LOGE(TAG, "OUT submit failed: %s", esp_err_to_name(err));
        return err;
    }

    if (xSemaphoreTake(ctx->out_done, pdMS_TO_TICKS(USB_TIMEOUT_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "OUT transfer timed out");
        if (!cancel_transfer(ctx, ctx->ep_out, ctx->out_done, &ctx->out_in_flight)) {
            return ESP_ERR_TIMEOUT;
        }
        return ESP_ERR_TIMEOUT;
    }
    ctx->out_in_flight = false;

    if (transfer->status != USB_TRANSFER_STATUS_COMPLETED ||
        transfer->actual_num_bytes != (int)length) {
        ESP_LOGE(
            TAG,
            "OUT transfer failed: status=%d actual=%d expected=%u",
            transfer->status,
            transfer->actual_num_bytes,
            (unsigned)length);
        if (transfer->status == USB_TRANSFER_STATUS_STALL) {
            recover_endpoint(ctx, ctx->ep_out);
        }
        return ESP_FAIL;
    }

    return ESP_OK;
}

static esp_err_t bulk_read(xprinter_365b_t *ctx, uint32_t timeout_ms, size_t *length)
{
    *length = 0;

    if (ctx->ep_in == 0 || ctx->in_transfer == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (ctx->in_in_flight) {
        return ESP_ERR_INVALID_STATE;
    }

    usb_transfer_t *transfer = ctx->in_transfer;
    transfer->device_handle = ctx->device;
    transfer->bEndpointAddress = ctx->ep_in;
    transfer->num_bytes = USB_CHUNK_SIZE;
    transfer->flags = 0;
    transfer->callback = in_transfer_cb;
    transfer->context = ctx;

    xSemaphoreTake(ctx->in_done, 0);
    ctx->in_in_flight = true;
    esp_err_t err = usb_host_transfer_submit(transfer);
    if (err != ESP_OK) {
        ctx->in_in_flight = false;
        ESP_LOGE(TAG, "IN submit failed: %s", esp_err_to_name(err));
        return err;
    }

    if (xSemaphoreTake(ctx->in_done, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        if (!cancel_transfer(ctx, ctx->ep_in, ctx->in_done, &ctx->in_in_flight)) {
            return ESP_ERR_TIMEOUT;
        }
        return ESP_ERR_TIMEOUT;
    }
    ctx->in_in_flight = false;

    if (transfer->status != USB_TRANSFER_STATUS_COMPLETED) {
        ESP_LOGW(TAG, "IN transfer failed: status=%d", transfer->status);
        if (transfer->status == USB_TRANSFER_STATUS_STALL) {
            recover_endpoint(ctx, ctx->ep_in);
        }
        return ESP_FAIL;
    }

    if (transfer->actual_num_bytes > 0) {
        *length = (size_t)transfer->actual_num_bytes;
    }
    return ESP_OK;
}

static bool content_type_is_tspl(const char *value)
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
    static const char expected[] = "application/tspl";
    return length == sizeof(expected) - 1 && strncasecmp(value, expected, length) == 0;
}

static esp_err_t send_text(httpd_req_t *req, const char *status, const char *body)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, body, body != NULL ? HTTPD_RESP_USE_STRLEN : 0);
}

static esp_err_t write_request_to_printer(httpd_req_t *req, xprinter_365b_t *ctx)
{
    size_t remaining = req->content_len;

    while (remaining > 0) {
        size_t chunk = remaining < USB_CHUNK_SIZE ? remaining : USB_CHUNK_SIZE;
        size_t received = 0;
        int timeouts = 0;

        while (received < chunk) {
            int received_now = httpd_req_recv(
                req,
                (char *)ctx->out_transfer->data_buffer + received,
                chunk - received);
            if (received_now == HTTPD_SOCK_ERR_TIMEOUT) {
                if (++timeouts >= XPRINTER_HTTP_RECV_RETRIES) {
                    return ESP_ERR_TIMEOUT;
                }
                continue;
            }
            if (received_now <= 0) {
                return ESP_FAIL;
            }
            received += (size_t)received_now;
        }

        esp_err_t err = bulk_write(ctx, received);
        if (err != ESP_OK) {
            return err;
        }
        remaining -= received;
    }

    return ESP_OK;
}

static esp_err_t tspl_handler(httpd_req_t *req)
{
    xprinter_365b_t *ctx = req->user_ctx;
    if (ctx == NULL) {
        return send_text(req, "500 Internal Server Error", NULL);
    }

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

    if (!content_type_is_tspl(content_type)) {
        ESP_LOGW(TAG, "unsupported content-type, expected application/tspl");
        return send_text(req, "415 Unsupported Media Type", NULL);
    }

    if (xSemaphoreTake(ctx->lock, pdMS_TO_TICKS(USB_TIMEOUT_MS * 2)) != pdTRUE) {
        return send_text(req, "503 Service Unavailable", NULL);
    }

    esp_err_t result = write_request_to_printer(req, ctx);
    if (result != ESP_OK) {
        xSemaphoreGive(ctx->lock);
        ESP_LOGE(TAG, "TSPL transfer failed: %s", esp_err_to_name(result));
        return send_text(req, "502 Bad Gateway", NULL);
    }

    size_t response_len = 0;
    esp_err_t read_err = bulk_read(ctx, XPRINTER_365B_RESPONSE_TIMEOUT_MS, &response_len);
    if (read_err != ESP_OK && read_err != ESP_ERR_TIMEOUT && read_err != ESP_ERR_NOT_SUPPORTED) {
        xSemaphoreGive(ctx->lock);
        ESP_LOGE(TAG, "IN transfer failed: %s", esp_err_to_name(read_err));
        return send_text(req, "502 Bad Gateway", NULL);
    }

    if (read_err != ESP_OK || response_len == 0) {
        ESP_LOGI(TAG, "forwarded %u bytes, no response", (unsigned)req->content_len);
        xSemaphoreGive(ctx->lock);
        return send_text(req, HTTPD_200, NULL);
    }

    ESP_LOGI(
        TAG,
        "forwarded %u bytes, first response %u bytes",
        (unsigned)req->content_len,
        (unsigned)response_len);

    httpd_resp_set_status(req, HTTPD_200);
    httpd_resp_set_type(req, "text/plain");
    result = httpd_resp_send_chunk(
        req,
        (const char *)ctx->in_transfer->data_buffer,
        (ssize_t)response_len);

    while (result == ESP_OK && response_len == USB_CHUNK_SIZE) {
        read_err = bulk_read(ctx, XPRINTER_365B_RESPONSE_CONTINUE_TIMEOUT_MS, &response_len);
        if (read_err == ESP_ERR_TIMEOUT) {
            break;
        }
        if (read_err != ESP_OK) {
            result = ESP_FAIL;
            break;
        }
        if (response_len == 0) {
            break;
        }
        result = httpd_resp_send_chunk(
            req,
            (const char *)ctx->in_transfer->data_buffer,
            (ssize_t)response_len);
    }

    if (result == ESP_OK) {
        result = httpd_resp_send_chunk(req, NULL, 0);
    }

    xSemaphoreGive(ctx->lock);
    return result;
}

static bool cleanup_context(xprinter_365b_t *ctx, bool release_interface)
{
    if (ctx->server != NULL) {
        esp_err_t err = httpd_stop(ctx->server);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "httpd_stop failed: %s", esp_err_to_name(err));
            return false;
        }
        ctx->server = NULL;
    }

    if (!cancel_transfer(ctx, ctx->ep_out, ctx->out_done, &ctx->out_in_flight) ||
        !cancel_transfer(ctx, ctx->ep_in, ctx->in_done, &ctx->in_in_flight)) {
        return false;
    }

    if (ctx->out_transfer != NULL) {
        usb_host_transfer_free(ctx->out_transfer);
        ctx->out_transfer = NULL;
    }
    if (ctx->in_transfer != NULL) {
        usb_host_transfer_free(ctx->in_transfer);
        ctx->in_transfer = NULL;
    }

    if (ctx->out_done != NULL) {
        vSemaphoreDelete(ctx->out_done);
        ctx->out_done = NULL;
    }
    if (ctx->in_done != NULL) {
        vSemaphoreDelete(ctx->in_done);
        ctx->in_done = NULL;
    }
    if (ctx->lock != NULL) {
        vSemaphoreDelete(ctx->lock);
        ctx->lock = NULL;
    }

    if (release_interface && ctx->interface_claimed && ctx->client != NULL && ctx->device != NULL) {
        esp_err_t err = usb_host_interface_release(ctx->client, ctx->device, ctx->interface_num);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "interface release failed: %s", esp_err_to_name(err));
        }
    }

    ctx->interface_claimed = false;
    ctx->interface_num = 0;
    ctx->ep_out = 0;
    ctx->ep_in = 0;
    ctx->client = NULL;
    ctx->device = NULL;
    return true;
}

esp_err_t xprinter_365b_start(
    usb_host_client_handle_t client,
    usb_device_handle_t device,
    xprinter_365b_t **out_printer)
{
    if (client == NULL || device == NULL || out_printer == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_printer = NULL;

    xprinter_365b_t *ctx = calloc(1, sizeof(*ctx));
    if (ctx == NULL) {
        return ESP_ERR_NO_MEM;
    }
    ctx->client = client;
    ctx->device = device;

    esp_err_t err = ESP_OK;

    const usb_config_desc_t *config_desc = NULL;
    err = usb_host_get_active_config_descriptor(device, &config_desc);
    if (err != ESP_OK) {
        goto fail;
    }

    int interface_offset = 0;
    const usb_intf_desc_t *interface_desc =
        usb_parse_interface_descriptor(config_desc, PRINTER_INTERFACE, 0, &interface_offset);
    if (interface_desc == NULL) {
        err = ESP_ERR_NOT_FOUND;
        goto fail;
    }

    uint8_t ep_out = 0;
    uint8_t ep_in = 0;
    for (int i = 0; i < interface_desc->bNumEndpoints; i++) {
        int offset = interface_offset;
        const usb_ep_desc_t *ep =
            usb_parse_endpoint_descriptor_by_index(interface_desc, i, config_desc->wTotalLength, &offset);
        if (ep == NULL) {
            err = ESP_ERR_INVALID_RESPONSE;
            goto fail;
        }

        bool is_bulk = (ep->bmAttributes & USB_BM_ATTRIBUTES_XFERTYPE_MASK) == USB_BM_ATTRIBUTES_XFER_BULK;
        if (!is_bulk) {
            continue;
        }

        if (USB_EP_DESC_GET_EP_DIR(ep) == 0 && ep_out == 0) {
            ep_out = ep->bEndpointAddress;
        } else if (USB_EP_DESC_GET_EP_DIR(ep) != 0 && ep_in == 0) {
            ep_in = ep->bEndpointAddress;
        }
    }

    if (ep_out == 0) {
        err = ESP_ERR_NOT_FOUND;
        goto fail;
    }

    err = usb_host_interface_claim(
        client,
        device,
        interface_desc->bInterfaceNumber,
        interface_desc->bAlternateSetting);
    if (err != ESP_OK) {
        goto fail;
    }

    ctx->interface_claimed = true;
    ctx->interface_num = interface_desc->bInterfaceNumber;
    ctx->ep_out = ep_out;
    ctx->ep_in = ep_in;

    ctx->out_done = xSemaphoreCreateBinary();
    ctx->in_done = xSemaphoreCreateBinary();
    ctx->lock = xSemaphoreCreateMutex();
    if (ctx->out_done == NULL || ctx->in_done == NULL || ctx->lock == NULL) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }

    err = usb_host_transfer_alloc(USB_CHUNK_SIZE, 0, &ctx->out_transfer);
    if (err != ESP_OK) {
        goto fail;
    }

    if (ep_in != 0) {
        err = usb_host_transfer_alloc(USB_CHUNK_SIZE, 0, &ctx->in_transfer);
        if (err != ESP_OK) {
            goto fail;
        }
    }

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = XPRINTER_365B_HTTP_PORT;
    config.ctrl_port = XPRINTER_365B_HTTP_CTRL_PORT;
    config.lru_purge_enable = true;
    config.max_open_sockets = 4;
    config.recv_wait_timeout = XPRINTER_HTTP_RECV_WAIT_SECONDS;

    err = httpd_start(&ctx->server, &config);
    if (err != ESP_OK) {
        goto fail;
    }

    const httpd_uri_t tspl_uri = {
        .uri = "/tspl",
        .method = HTTP_POST,
        .handler = tspl_handler,
        .user_ctx = ctx,
    };
    err = httpd_register_uri_handler(ctx->server, &tspl_uri);
    if (err != ESP_OK) {
        goto fail;
    }

    ESP_LOGI(
        TAG,
        "XP-365B ready on port %d (OUT 0x%02x, IN 0x%02x)",
        XPRINTER_365B_HTTP_PORT,
        ctx->ep_out,
        ctx->ep_in);
    *out_printer = ctx;
    return ESP_OK;

fail:
    if (cleanup_context(ctx, true)) {
        free(ctx);
    } else {
        ESP_LOGE(TAG, "failed to cleanup XP-365B context");
    }
    return err;
}

void xprinter_365b_stop(xprinter_365b_t *ctx)
{
    if (ctx == NULL) {
        return;
    }

    ESP_LOGI(TAG, "stopping XP-365B");
    if (cleanup_context(ctx, true)) {
        free(ctx);
    } else {
        ESP_LOGE(TAG, "failed to cleanup XP-365B context");
    }
}
