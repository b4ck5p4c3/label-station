#include "brother_pt_2430pc.h"

#include "usb.h"
#include "usb_bulk.h"

#include <string.h>

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#define PT_2430PC_VID 0x04f9
#define PT_2430PC_PID 0x202d
#define PT_INTERFACE 0
#define PT_RESPONSE_TIMEOUT_MS 250
#define PT_RESPONSE_CONTINUE_TIMEOUT_MS 100
#define PT_STATUS_TIMEOUT_MS 500
#define PT_STATUS_ATTEMPTS 5
#define PT_STATUS_RETRY_DELAY_MS 50
#define PT_STATUS_LENGTH PT_STATUS_RAW_LENGTH
#define PT_STATUS_BUFFER_LENGTH 64
#define PT_RASTER_LINE_COMMAND 'G'
#define PT_RASTER_BATCH_SIZE 128
#define PT_DEFAULT_MARGIN_DOTS 20

static const char *TAG = "peetouch_2430pc";

typedef struct {
    usb_driver_t *driver;
    usb_bulk_device_t bulk;
    SemaphoreHandle_t lock;
    pt_settings_t settings;
} pt_state_t;

static pt_state_t pt;
static bool registered;

static const uint8_t cmd_init[] = {'\x1b', '@'};
static const uint8_t cmd_status[] = {'\x1b', 'i', 'S'};
static const uint8_t cmd_raster_start[] = {'\x1b', 'i', 'R', 0x01};
static const uint8_t cmd_feed[] = {'\f'};
static const uint8_t cmd_cut[] = {'\x1a'};
static const uint8_t cmd_lf[] = {'Z'};

static esp_err_t pt_lock_wait(TickType_t ticks)
{
    if (pt.lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(pt.lock, ticks) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

static esp_err_t pt_lock(void)
{
    return pt_lock_wait(pdMS_TO_TICKS(USB_TIMEOUT_MS * 2));
}

static void pt_unlock(void)
{
    xSemaphoreGive(pt.lock);
}

static esp_err_t pt_write_locked(const uint8_t *data, size_t length)
{
    if (!usb_bulk_is_open(&pt.bulk)) {
        return ESP_ERR_INVALID_STATE;
    }
    return usb_bulk_write(&pt.bulk, data, length);
}

static esp_err_t pt_read_chunks_locked(uint8_t *buffer,
                                       size_t capacity,
                                       size_t wanted,
                                       uint32_t first_timeout_ms,
                                       uint32_t continue_timeout_ms,
                                       size_t *out_length)
{
    if (!usb_bulk_is_open(&pt.bulk)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (pt.bulk.ep_in == 0) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    size_t chunk = pt.bulk.ep_in_max_packet;
    if (chunk == 0) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (chunk > capacity) {
        return ESP_ERR_INVALID_SIZE;
    }

    *out_length = 0;
    TickType_t phase_start = xTaskGetTickCount();
    uint32_t phase_timeout_ms = first_timeout_ms;

    for (;;) {
        if (wanted > 0 && *out_length >= wanted) {
            break;
        }

        size_t available = capacity - *out_length;
        if (available < chunk) {
            break;
        }

        uint32_t elapsed_ms = (uint32_t)pdTICKS_TO_MS(xTaskGetTickCount() - phase_start);
        if (elapsed_ms >= phase_timeout_ms) {
            return *out_length > 0 ? ESP_OK : ESP_ERR_TIMEOUT;
        }

        size_t length = 0;
        esp_err_t err = usb_bulk_read(
            &pt.bulk, buffer + *out_length, chunk, phase_timeout_ms - elapsed_ms, &length);

        if (err == ESP_ERR_TIMEOUT) {
            return *out_length > 0 ? ESP_OK : ESP_ERR_TIMEOUT;
        }

        if (err != ESP_OK) {
            return err;
        }

        if (length == 0) {
            vTaskDelay(1);
            continue;
        }

        *out_length += length;
        phase_start = xTaskGetTickCount();
        phase_timeout_ms = continue_timeout_ms;
    }

    return ESP_OK;
}

static esp_err_t pt_set_density_locked(uint8_t density)
{
    const uint8_t cmd[] = {'\x1b', 'i', 'D', density};
    return pt_write_locked(cmd, sizeof(cmd));
}

static esp_err_t pt_set_mode_locked(uint8_t mode)
{
    const uint8_t cmd[] = {'\x1b', 'i', 'M', mode};
    return pt_write_locked(cmd, sizeof(cmd));
}

static esp_err_t pt_set_advanced_locked(uint8_t advanced)
{
    const uint8_t cmd[] = {'\x1b', 'i', 'K', advanced};
    return pt_write_locked(cmd, sizeof(cmd));
}

static uint8_t pt_pack_mode(bool auto_cut, bool mirror)
{
    return (auto_cut ? 0x40 : 0) | (mirror ? 0x80 : 0);
}

static uint8_t pt_pack_advanced(
    bool draft, bool half_cut, bool no_chain, bool special_tape, bool high_res, bool no_clearing)
{
    return (draft ? 0x01 : 0) | (half_cut ? 0x04 : 0) | (no_chain ? 0x08 : 0) |
        (special_tape ? 0x10 : 0) | (high_res ? 0x40 : 0) | (no_clearing ? 0x80 : 0);
}

static esp_err_t pt_set_margin_locked(uint16_t dots)
{
    const uint8_t cmd[] = {
        '\x1b',
        'i',
        'd',
        (uint8_t)(dots & 0xff),
        (uint8_t)(dots >> 8),
    };
    return pt_write_locked(cmd, sizeof(cmd));
}

static esp_err_t pt_simple_command(const uint8_t *command, size_t length)
{
    esp_err_t err = pt_lock();
    if (err != ESP_OK) {
        return err;
    }
    err = pt_write_locked(command, length);
    pt_unlock();
    return err;
}

esp_err_t pt_send(const uint8_t *command,
                  size_t command_length,
                  uint8_t *response,
                  size_t response_capacity,
                  size_t *response_length)
{
    if (command == NULL || command_length == 0 || response == NULL || response_capacity == 0 ||
        response_length == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = pt_lock();
    if (err != ESP_OK) {
        return err;
    }

    *response_length = 0;

    if (!usb_bulk_is_open(&pt.bulk)) {
        err = ESP_ERR_INVALID_STATE;
        goto out;
    }

    err = usb_bulk_write(&pt.bulk, command, command_length);
    if (err != ESP_OK) {
        goto out;
    }

    size_t response_bytes = 0;
    esp_err_t read_err = pt_read_chunks_locked(response + *response_length,
                                               response_capacity - *response_length,
                                               0,
                                               PT_RESPONSE_TIMEOUT_MS,
                                               PT_RESPONSE_CONTINUE_TIMEOUT_MS,
                                               &response_bytes);

    *response_length += response_bytes;

    if (read_err == ESP_ERR_TIMEOUT || read_err == ESP_ERR_NOT_SUPPORTED) {
        err = ESP_OK;
    } else if (read_err != ESP_OK) {
        err = read_err;
    }

out:
    pt_unlock();
    return err;
}

static void parse_status(const uint8_t raw[PT_STATUS_LENGTH], pt_status_t *status)
{
    memset(status, 0, sizeof(*status));
    status->error = (uint16_t)raw[8] | ((uint16_t)raw[9] << 8);
    status->media_width_mm = raw[10];
    status->media_type = raw[11];
    status->mode = raw[15];
    status->status_type = raw[18];
    status->phase_type = raw[19];
    status->phase_number = (uint16_t)raw[20] | ((uint16_t)raw[21] << 8);
    status->notification_number = raw[22];
    status->tape_color = raw[24];
    status->text_color = raw[25];
    status->hw_setting = (uint32_t)raw[26] | ((uint32_t)raw[27] << 8) | ((uint32_t)raw[28] << 16) |
        ((uint32_t)raw[29] << 24);
}

static esp_err_t pt_get_status_raw_locked(uint8_t raw[PT_STATUS_RAW_LENGTH])
{
    uint8_t buffer[PT_STATUS_BUFFER_LENGTH];
    esp_err_t err = ESP_ERR_TIMEOUT;

    for (int attempt = 0; attempt < PT_STATUS_ATTEMPTS; attempt++) {
        if (attempt == 1) {
            err = pt_write_locked(cmd_init, sizeof(cmd_init));
            if (err != ESP_OK) {
                return err;
            }
        }

        err = pt_write_locked(cmd_status, sizeof(cmd_status));
        if (err != ESP_OK) {
            return err;
        }

        size_t length = 0;
        esp_err_t read_err = pt_read_chunks_locked(buffer,
                                                   sizeof(buffer),
                                                   PT_STATUS_LENGTH,
                                                   PT_STATUS_TIMEOUT_MS,
                                                   PT_RESPONSE_CONTINUE_TIMEOUT_MS,
                                                   &length);

        if (read_err == ESP_ERR_NOT_SUPPORTED) {
            return read_err;
        }

        if (read_err == ESP_OK && length >= PT_STATUS_LENGTH &&
            buffer[0] == PT_STATUS_HEADER_0 && buffer[1] == PT_STATUS_HEADER_1) {
            memcpy(raw, buffer, PT_STATUS_LENGTH);
            return ESP_OK;
        }

        if (read_err == ESP_OK) {
            err = length == 0 ? ESP_ERR_TIMEOUT : ESP_ERR_INVALID_RESPONSE;
        } else {
            err = read_err;
        }

        if (attempt + 1 < PT_STATUS_ATTEMPTS) {
            vTaskDelay(pdMS_TO_TICKS(PT_STATUS_RETRY_DELAY_MS));
        }
    }

    return err;
}

static esp_err_t pt_get_status_locked(pt_status_t *status)
{
    uint8_t raw[PT_STATUS_RAW_LENGTH];
    esp_err_t err = pt_get_status_raw_locked(raw);
    if (err == ESP_OK) {
        parse_status(raw, status);
    }
    return err;
}

esp_err_t pt_get_status(pt_status_t *status)
{
    if (status == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = pt_lock();
    if (err != ESP_OK) {
        return err;
    }

    if (!usb_bulk_is_open(&pt.bulk)) {
        err = ESP_ERR_INVALID_STATE;
        goto out;
    }

    err = pt_get_status_locked(status);

out:
    pt_unlock();
    return err;
}

esp_err_t pt_initialize(void)
{
    return pt_simple_command(cmd_init, sizeof(cmd_init));
}

esp_err_t pt_feed(void)
{
    return pt_simple_command(cmd_feed, sizeof(cmd_feed));
}

esp_err_t pt_cut(void)
{
    return pt_simple_command(cmd_cut, sizeof(cmd_cut));
}

esp_err_t pt_lf(void)
{
    return pt_simple_command(cmd_lf, sizeof(cmd_lf));
}

esp_err_t pt_apply_settings(const pt_settings_t *settings)
{
    if (settings == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!settings->has_density && !settings->has_mode && !settings->has_advanced &&
        !settings->has_margin) {
        return ESP_ERR_INVALID_ARG;
    }

    if (settings->has_density && (settings->density < 1 || settings->density > 5)) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = pt_lock();
    if (err != ESP_OK) {
        return err;
    }

    if (!usb_bulk_is_open(&pt.bulk)) {
        err = ESP_ERR_INVALID_STATE;
        goto out;
    }

    if (settings->has_density) {
        err = pt_set_density_locked(settings->density);
        if (err != ESP_OK) {
            goto out;
        }
        pt.settings.has_density = true;
        pt.settings.density = settings->density;
    }

    if (settings->has_mode) {
        err = pt_set_mode_locked(pt_pack_mode(settings->auto_cut, settings->mirror));
        if (err != ESP_OK) {
            goto out;
        }
        pt.settings.has_mode = true;
        pt.settings.auto_cut = settings->auto_cut;
        pt.settings.mirror = settings->mirror;
    }

    if (settings->has_advanced) {
        err = pt_set_advanced_locked(pt_pack_advanced(settings->draft,
                                                      settings->half_cut,
                                                      settings->no_chain,
                                                      settings->special_tape,
                                                      settings->high_res,
                                                      settings->no_clearing));
        if (err != ESP_OK) {
            goto out;
        }
        pt.settings.has_advanced = true;
        pt.settings.draft = settings->draft;
        pt.settings.half_cut = settings->half_cut;
        pt.settings.no_chain = settings->no_chain;
        pt.settings.special_tape = settings->special_tape;
        pt.settings.high_res = settings->high_res;
        pt.settings.no_clearing = settings->no_clearing;
    }

    if (settings->has_margin) {
        err = pt_set_margin_locked(settings->margin);
        if (err != ESP_OK) {
            goto out;
        }
        pt.settings.has_margin = true;
        pt.settings.margin = settings->margin;
    }

out:
    pt_unlock();
    return err;
}

size_t pt_printable_width_px(uint8_t media_width_mm)
{
    switch (media_width_mm) {
    case 4:
        return 24;
    case 6:
        return 32;
    case 9:
        return 50;
    case 12:
        return 70;
    case 18:
        return 112;
    case 24:
        return 128;
    default:
        return 0;
    }
}

static esp_err_t pt_configure_print_locked(const pt_print_options_t *options)
{
    esp_err_t err = pt_write_locked(cmd_init, sizeof(cmd_init));
    if (err != ESP_OK) {
        return err;
    }

    err = pt_write_locked(cmd_raster_start, sizeof(cmd_raster_start));
    if (err != ESP_OK) {
        return err;
    }

    if (pt.settings.has_density) {
        err = pt_set_density_locked(pt.settings.density);
        if (err != ESP_OK) {
            return err;
        }
    }
    if (pt.settings.has_mode) {
        err = pt_set_mode_locked(pt_pack_mode(pt.settings.auto_cut, pt.settings.mirror));
        if (err != ESP_OK) {
            return err;
        }
    }
    if (pt.settings.has_advanced) {
        err = pt_set_advanced_locked(pt_pack_advanced(pt.settings.draft,
                                                      pt.settings.half_cut,
                                                      pt.settings.no_chain,
                                                      pt.settings.special_tape,
                                                      pt.settings.high_res,
                                                      pt.settings.no_clearing));
        if (err != ESP_OK) {
            return err;
        }
    }

    bool auto_cut;
    if (options->settings.has_mode || !pt.settings.has_mode) {
        err = pt_set_mode_locked(pt_pack_mode(options->settings.auto_cut, options->settings.mirror));
        if (err != ESP_OK) {
            return err;
        }
        auto_cut = options->settings.auto_cut;
    } else {
        auto_cut = pt.settings.auto_cut;
    }

    if (options->settings.has_advanced || !pt.settings.has_advanced) {
        err = pt_set_advanced_locked(pt_pack_advanced(options->settings.draft,
                                                      options->settings.half_cut,
                                                      options->settings.no_chain,
                                                      options->settings.special_tape,
                                                      options->settings.high_res,
                                                      options->settings.no_clearing));
        if (err != ESP_OK) {
            return err;
        }
    }

    if (options->settings.has_density) {
        err = pt_set_density_locked(options->settings.density);
        if (err != ESP_OK) {
            return err;
        }
    }

    uint16_t margin = 0;
    bool has_margin = false;
    if (options->settings.has_margin) {
        margin = options->settings.margin;
        has_margin = true;
    } else if (pt.settings.has_margin) {
        margin = pt.settings.margin;
        has_margin = true;
    } else if (!auto_cut) {
        margin = PT_DEFAULT_MARGIN_DOTS;
        has_margin = true;
    }
    if (has_margin && !auto_cut && margin < PT_DEFAULT_MARGIN_DOTS) {
        margin = PT_DEFAULT_MARGIN_DOTS;
    }
    if (has_margin) {
        return pt_set_margin_locked(margin);
    }

    return ESP_OK;
}

static esp_err_t pt_write_bitmap_locked(
    const uint8_t *pixels, size_t width_px, size_t length_px, bool unpacked, bool cut)
{
    static uint8_t batch[PT_RASTER_BATCH_SIZE];
    size_t batch_used = 0;

    uint8_t packet[3 + PT_HEAD_WIDTH_BYTES];
    packet[0] = PT_RASTER_LINE_COMMAND;
    packet[1] = PT_HEAD_WIDTH_BYTES;
    packet[2] = 0x00;

    size_t head_offset = (PT_HEAD_WIDTH_PX / 2) - (width_px / 2);

    for (size_t x = 0; x < length_px; x++) {
        memset(packet + 3, 0, PT_HEAD_WIDTH_BYTES);

        for (size_t y = 0; y < width_px; y++) {
            size_t pixel_index = x * width_px + y;
            bool ink = unpacked
                ? pixels[pixel_index] != 0
                : (pixels[pixel_index >> 3] & (uint8_t)(0x80u >> (pixel_index & 7u))) != 0;
            if (!ink) {
                continue;
            }
            size_t dot = head_offset + (width_px - 1 - y);
            size_t byte_index = PT_HEAD_WIDTH_BYTES - 1 - (dot >> 3);
            packet[3 + byte_index] |= (uint8_t)(1u << (dot & 7u));
        }

        if (batch_used + sizeof(packet) > sizeof(batch)) {
            esp_err_t err = pt_write_locked(batch, batch_used);
            if (err != ESP_OK) {
                return err;
            }
            batch_used = 0;
        }

        memcpy(batch + batch_used, packet, sizeof(packet));
        batch_used += sizeof(packet);
    }

    esp_err_t err = pt_write_locked(batch, batch_used);
    if (err != ESP_OK) {
        return err;
    }

    const uint8_t *tail = cut ? cmd_cut : cmd_feed;
    size_t tail_length = cut ? sizeof(cmd_cut) : sizeof(cmd_feed);
    return pt_write_locked(tail, tail_length);
}

static const pt_print_options_t pt_default_print_options = {
    .settings = {
        .auto_cut = true,
        .mirror = false,
        .draft = false,
        .half_cut = false,
        .no_chain = true,
        .special_tape = false,
        .high_res = false,
        .no_clearing = false,
        .has_mode = false,
        .has_advanced = false,
        .has_density = false,
        .density = 0,
        .has_margin = false,
        .margin = 0,
    },
    .cut = true,
};

esp_err_t pt_print(const uint8_t *pixels,
                   size_t pixels_length,
                   size_t width_px,
                   size_t length_px,
                   pt_pixel_format_t format,
                   const pt_print_options_t *options,
                   size_t *out_width_px,
                   size_t *out_length_px)
{
    bool valid_format = format == PT_PIXEL_FORMAT_BITMAP || format == PT_PIXEL_FORMAT_PIXELS;
    if (pixels == NULL || !valid_format) {
        return ESP_ERR_INVALID_ARG;
    }
    if (format == PT_PIXEL_FORMAT_BITMAP && pixels_length == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (format == PT_PIXEL_FORMAT_BITMAP && pixels_length > SIZE_MAX / 8u) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (format == PT_PIXEL_FORMAT_PIXELS &&
        (width_px == 0 || length_px == 0 || width_px > PT_HEAD_WIDTH_PX)) {
        return ESP_ERR_INVALID_ARG;
    }

    if (options == NULL) {
        options = &pt_default_print_options;
    }
    if (options->settings.has_density &&
        (options->settings.density < 1 || options->settings.density > 5)) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = pt_lock();
    if (err != ESP_OK) {
        return err;
    }

    if (!usb_bulk_is_open(&pt.bulk)) {
        err = ESP_ERR_INVALID_STATE;
        goto out;
    }

    pt_status_t status;
    err = pt_get_status_locked(&status);
    if (err != ESP_OK) {
        goto out;
    }

    size_t printable_width = pt_printable_width_px(status.media_width_mm);
    if (printable_width == 0 || printable_width > PT_HEAD_WIDTH_PX) {
        err = ESP_ERR_INVALID_SIZE;
        goto out;
    }

    size_t bitmap_width = printable_width;
    size_t bitmap_length = length_px;
    bool unpacked = format == PT_PIXEL_FORMAT_PIXELS;

    if (format == PT_PIXEL_FORMAT_BITMAP) {
        size_t total_bits = pixels_length * 8u;
        if (total_bits % printable_width != 0) {
            err = ESP_ERR_INVALID_SIZE;
            goto out;
        }
        bitmap_length = total_bits / printable_width;
        if (bitmap_length == 0) {
            err = ESP_ERR_INVALID_SIZE;
            goto out;
        }
    } else if (width_px != printable_width) {
        err = ESP_ERR_INVALID_SIZE;
        goto out;
    }

    err = pt_configure_print_locked(options);
    if (err != ESP_OK) {
        goto out;
    }

    err = pt_write_bitmap_locked(pixels, bitmap_width, bitmap_length, unpacked, options->cut);
    if (err == ESP_OK) {
        if (out_width_px != NULL) {
            *out_width_px = bitmap_width;
        }
        if (out_length_px != NULL) {
            *out_length_px = bitmap_length;
        }
    }

out:
    pt_unlock();
    return err;
}

static esp_err_t pt_new_device(usb_driver_t *driver,
                               usb_host_client_handle_t client,
                               usb_device_handle_t device)
{
    (void)driver;

    esp_err_t err = pt_lock_wait(portMAX_DELAY);
    if (err != ESP_OK) {
        return err;
    }

    if (usb_bulk_is_open(&pt.bulk)) {
        ESP_LOGW(TAG, "PT-2430PC already connected");
        err = ESP_ERR_INVALID_STATE;
        goto done;
    }

    err = usb_bulk_open(&pt.bulk, client, device, PT_INTERFACE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "PT-2430PC start failed: %s", esp_err_to_name(err));
        goto done;
    }

    ESP_LOGI(TAG,
             "PT-2430PC ready (OUT 0x%02x, IN 0x%02x, IN max packet=%u)",
             pt.bulk.ep_out,
             pt.bulk.ep_in,
             (unsigned)pt.bulk.ep_in_max_packet);
    if (pt.bulk.ep_in_max_packet == 0) {
        ESP_LOGW(TAG, "PT-2430PC IN endpoint has zero max packet size");
    }
done:
    pt_unlock();
    return err;
}

static void pt_device_gone(usb_driver_t *driver, usb_device_handle_t device)
{
    (void)driver;

    if (pt_lock_wait(portMAX_DELAY) != ESP_OK) {
        return;
    }

    if (pt.bulk.device == NULL || pt.bulk.device != device) {
        ESP_LOGW(TAG, "device gone event for unknown device");
        goto done;
    }

    if (!usb_bulk_close(&pt.bulk, true)) {
        ESP_LOGE(TAG, "failed to cleanup PT-2430PC connection");
    }
    ESP_LOGI(TAG, "PT-2430PC disconnected");

done:
    pt_unlock();
}

esp_err_t pt_register(void)
{
    if (registered) {
        return ESP_OK;
    }

    pt.lock = xSemaphoreCreateMutex();
    if (pt.lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    const usb_driver_config_t config = {
        .vid = PT_2430PC_VID,
        .pid = PT_2430PC_PID,
        .name = "PT-2430PC",
        .on_new_dev = pt_new_device,
        .on_dev_gone = pt_device_gone,
    };

    esp_err_t err = usb_driver_register(&config, &pt.driver);
    if (err != ESP_OK) {
        vSemaphoreDelete(pt.lock);
        pt.lock = NULL;
        return err;
    }

    registered = true;
    return ESP_OK;
}
