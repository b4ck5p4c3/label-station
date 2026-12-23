#pragma once

#include "esp_err.h"

// Raw TCP port used by P-Touch Editor 5.4, the PT-2430PC driver and the
// P-touch Transfer Manager (raw ESC/P raster stream, no HTTP/LPR framing).
#define BROTHER_HTTP_SERVER_PORT 9100

esp_err_t pt_server_start(void);
