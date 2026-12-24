#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <esp_err.h>

esp_err_t xp_register(void);

esp_err_t xp_get_connected(bool *connected);

esp_err_t xp_send(const uint8_t *command,
                  size_t command_length,
                  uint8_t *response,
                  size_t response_capacity,
                  size_t *response_length);
