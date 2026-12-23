#include "brother_http_server.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "brother_pt_2430pc.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "sys/time.h"

#define SERVER_TASK_STACK 6144
#define SERVER_TASK_PRIORITY 5
#define SERVER_ACCEPT_POLL_MS 200
#define CLIENT_SESSION_POLL_MS 10
#define CLIENT_SEND_TIMEOUT_MS 2000
#define CLIENT_SESSION_IDLE_MS 3000

#define RELAY_BUFFER_SIZE 4096
#define RELAY_USB_BUFFER_SIZE 1024

static const char *TAG = "brother_9100";

static int server_fd = -1;
static bool started;

static uint8_t tcp_buffer[RELAY_BUFFER_SIZE];
static uint8_t usb_buffer[RELAY_USB_BUFFER_SIZE];

static esp_err_t socket_send_all(int fd, const uint8_t *data, size_t length)
{
    size_t sent = 0;
    TickType_t start = xTaskGetTickCount();

    while (sent < length) {
        uint32_t elapsed_ms =
            (uint32_t)pdTICKS_TO_MS(xTaskGetTickCount() - start);
        if (elapsed_ms >= CLIENT_SEND_TIMEOUT_MS) {
            ESP_LOGW(TAG, "tcp send timed out");
            return ESP_ERR_TIMEOUT;
        }

        uint32_t remaining_ms = CLIENT_SEND_TIMEOUT_MS - elapsed_ms;
        fd_set write_fds;
        FD_ZERO(&write_fds);
        FD_SET(fd, &write_fds);

        struct timeval timeout = {
            .tv_sec = remaining_ms / 1000,
            .tv_usec = (remaining_ms % 1000) * 1000,
        };

        int ready = select(fd + 1, NULL, &write_fds, NULL, &timeout);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            ESP_LOGW(TAG, "send select failed: errno=%d", errno);
            return ESP_FAIL;
        }
        if (ready == 0) {
            ESP_LOGW(TAG, "tcp send timed out");
            return ESP_ERR_TIMEOUT;
        }

        size_t remaining = length - sent;
        size_t chunk = remaining > 1024 ? 1024 : remaining;
        int written = send(fd, data + sent, chunk, 0);
        if (written < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            ESP_LOGW(TAG, "send failed: errno=%d", errno);
            return ESP_FAIL;
        }
        if (written == 0) {
            return ESP_FAIL;
        }
        sent += (size_t)written;
    }

    return ESP_OK;
}

static void handle_client_session(int client_fd, const char *peer)
{
    size_t total_in = 0;
    size_t total_out = 0;
    esp_err_t result = ESP_OK;
    TickType_t last_activity;
    bool tcp_eof = false;

    result = pt_stream_begin();
    if (result != ESP_OK) {
        if (result == ESP_ERR_TIMEOUT) {
            ESP_LOGW(TAG, "printer is busy, stream lock timeout");
        } else {
            ESP_LOGE(TAG, "stream lock failed: %s", esp_err_to_name(result));
        }
        return;
    }

    last_activity = xTaskGetTickCount();

    for (;;) {
        if (!tcp_eof) {
            fd_set read_fds;
            FD_ZERO(&read_fds);
            FD_SET(client_fd, &read_fds);

            struct timeval timeout = {
                .tv_sec = 0,
                .tv_usec = CLIENT_SESSION_POLL_MS * 1000,
            };

            int ready = select(client_fd + 1, &read_fds, NULL, NULL, &timeout);
            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }
                ESP_LOGW(TAG, "recv select failed: errno=%d", errno);
                result = ESP_FAIL;
                break;
            }

            if (ready > 0) {
                int received = recv(client_fd, tcp_buffer, sizeof(tcp_buffer), 0);
                if (received == 0) {
                    ESP_LOGI(TAG, "client %s closed write side", peer);
                    tcp_eof = true;
                } else if (received < 0) {
                    if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                        ESP_LOGW(TAG, "recv failed: errno=%d", errno);
                        result = ESP_FAIL;
                        break;
                    }
                } else {
                    esp_err_t err = pt_stream_write(tcp_buffer, (size_t)received);
                    if (err != ESP_OK) {
                        ESP_LOGE(TAG, "USB write failed: %s", esp_err_to_name(err));
                        result = err;
                        break;
                    }
                    total_in += (size_t)received;
                    last_activity = xTaskGetTickCount();
                }
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(CLIENT_SESSION_POLL_MS));
        }

        size_t usb_length = 0;
        esp_err_t err = pt_stream_read(usb_buffer, sizeof(usb_buffer), 0, &usb_length);
        if (err == ESP_OK && usb_length > 0) {
            esp_err_t send_err = socket_send_all(client_fd, usb_buffer, usb_length);
            if (send_err != ESP_OK) {
                result = send_err;
                break;
            }
            total_out += usb_length;
            last_activity = xTaskGetTickCount();
        }
        else if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
            ESP_LOGE(TAG, "USB read failed: %s", esp_err_to_name(err));
            result = err;
            break;
        }

        if ((xTaskGetTickCount() - last_activity) >=
            pdMS_TO_TICKS(CLIENT_SESSION_IDLE_MS)) {
            ESP_LOGI(TAG, "client %s idle timeout", peer);
            result = ESP_ERR_TIMEOUT;
            break;
        }
    }

    pt_stream_end();
    ESP_LOGI(
        TAG,
        "client %s session ended: rx=%u tx=%u (%s)",
        peer,
        (unsigned)total_in,
        (unsigned)total_out,
        esp_err_to_name(result));
}

static void server_task(void *arg)
{
    (void)arg;

    int listen_fd = server_fd;

    for (;;) {
        fd_set read_fds;
        FD_ZERO(&read_fds);
        FD_SET(listen_fd, &read_fds);
        struct timeval timeout = {
            .tv_sec = SERVER_ACCEPT_POLL_MS / 1000,
            .tv_usec = (SERVER_ACCEPT_POLL_MS % 1000) * 1000,
        };

        int ready = select(listen_fd + 1, &read_fds, NULL, NULL, &timeout);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            ESP_LOGE(TAG, "accept select failed: errno=%d", errno);
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (ready == 0) {
            continue;
        }

        struct sockaddr_in client_addr;
        socklen_t client_addr_len = sizeof(client_addr);
        int client_fd = accept(
            listen_fd,
            (struct sockaddr *)&client_addr,
            &client_addr_len);
        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            ESP_LOGW(TAG, "accept failed: errno=%d", errno);
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        int nodelay = 1;
        setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        int flags = fcntl(client_fd, F_GETFL, 0);
        if (flags >= 0) {
            fcntl(client_fd, F_SETFL, flags | O_NONBLOCK);
        }

        char peer[24];
        snprintf(
            peer,
            sizeof(peer),
            "%s:%u",
            inet_ntoa(client_addr.sin_addr),
            (unsigned)ntohs(client_addr.sin_port));
        ESP_LOGI(TAG, "client %s connected", peer);

        handle_client_session(client_fd, peer);
        close(client_fd);
    }
}

esp_err_t pt_server_start(void)
{
    if (started) {
        return ESP_OK;
    }

    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        ESP_LOGE(TAG, "socket failed: errno=%d", errno);
        return ESP_FAIL;
    }

    int reuse = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(BROTHER_HTTP_SERVER_PORT);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ESP_LOGE(TAG, "bind port %d failed: errno=%d", BROTHER_HTTP_SERVER_PORT, errno);
        close(fd);
        return ESP_FAIL;
    }

    if (listen(fd, 2) < 0) {
        ESP_LOGE(TAG, "listen failed: errno=%d", errno);
        close(fd);
        return ESP_FAIL;
    }

    server_fd = fd;
    if (xTaskCreate(
            server_task,
            "brother_9100",
            SERVER_TASK_STACK,
            NULL,
            SERVER_TASK_PRIORITY,
            NULL) != pdPASS) {
        ESP_LOGE(TAG, "failed to create server task");
        server_fd = -1;
        close(fd);
        return ESP_ERR_NO_MEM;
    }

    started = true;

    ESP_LOGI(TAG, "listening on TCP port %d", BROTHER_HTTP_SERVER_PORT);

    return ESP_OK;
}
