# LabelStation

ESP32-S3 firmware that connects to a Wi-Fi network and exposes USB label printers over HTTP.

Supported printers:

- Xprinter XP-365B (`1fc9:2016`)
- Brother PT-2430PC (`04f9:202d`, USB mode switch `E`)

## Build and flash

```bash
pio run
pio run -t upload
pio device monitor
```

- PlatformIO: `espressif32@9.0.0`
- ESP-IDF: 6.1.1
- Flash: 16 MB, custom partition table in `partitions.csv`
- Monitor speed: 115200
- Upload speed: 921600

Logs are available over the DevKitC UART USB port at 115200 baud. The native USB OTG port is used as a USB Host for the printer.

Web assets in `assets/` (Swagger UI, OpenAPI spec and 404 page) are embedded into the firmware; `scripts/gen_assets.py` regenerates `src/assets.h` automatically during `pio run`.

## Configuration

Wi-Fi credentials are in `src/wifi_credentials.h`. Copy `src/wifi_credentials.example.h` to `src/wifi_credentials.h`, fill in `WIFI_SSID` and `WIFI_PASSWORD`, and optionally set `WIFI_BSSID` (`AA:BB:CC:DD:EE:FF`) to lock the device to a specific access point for mesh networks.

## API

The HTTP server starts on port `8080` independently of the printer. Swagger UI is available at `http://<esp-ip>:8080/` and the OpenAPI spec at `http://<esp-ip>:8080/openapi.yaml`. The Xprinter endpoint is:

```text
POST /xprinter/print
Content-Type: application/tspl
```

The request body is forwarded to the printer's USB bulk OUT endpoint. Any reply from the printer's bulk IN endpoint is returned in the HTTP response body. If the printer is not connected, the server returns `503 Service Unavailable`.

Example:

```bash
printf 'SIZE 50 mm,30 mm\r\nGAP 2 mm,0\r\nCLS\r\nTEXT 10,10,"3",0,1,1,"HELLO"\r\nPRINT 1,1\r\n' > test.tspl
curl -i -X POST --data-binary @test.tspl \
  -H "Content-Type: application/tspl" \
  http://<esp-ip>:8080/xprinter/print
```

Only `application/tspl` is accepted; this is required and documented intentionally. Requests with other content types receive `415 Unsupported Media Type`.

## Brother PT-2430PC

The printer must be in `E` USB mode, not `EL` (Editor Lite). It is driven directly over USB interface 0, bulk OUT `0x02`, bulk IN `0x81`.

All endpoints return `503 Service Unavailable` when the PT-2430PC is not connected.

### Status

```text
GET /peetouch/status
```

Returns JSON with tape width in millimetres (`media_width_mm`), printable width in pixels (`printable_width_px`), media type, error bits, mode, density, colours and the raw 32-byte status frame as hex. When disconnected it returns `503` with `{"connected":false,"model":"PT-2430PC"}`.

### Print bitmap

```text
POST /peetouch/print?width=200&height=70
Content-Type: application/octet-stream
```

The body is a raw 1-bit bitmap: `height` rows of `ceil(width/8)` bytes, MSB-first, `1` = print/ink, `0` = background. `width` is along the tape and `height` is across the tape. Height must fit the printable area of the loaded tape: 3.5 mm → 24 px, 6 mm → 32 px, 9 mm → 50 px, 12 mm → 70 px, 18 mm → 112 px, 24 mm → 128 px. Both `width` and `height` query parameters are required and the body length must equal `height * ceil(width/8)`.

Optional query parameters:

- `cut=0|1` (default `1`) — final `0x1A` cut/eject, or `0x0C` print and advance without cutting; when auto-cut is effectively disabled the driver uses at least a 20-dot margin to avoid the PT-2430PC lock-up quirk
- `auto_cut=0|1` (default follows `cut`), `mirror=0|1` — `ESC i M` mode bits
- `draft=0|1`, `half_cut=0|1`, `no_chain=0|1` (default `1`), `special_tape=0|1`, `high_res=0|1`, `no_clearing=0|1` — `ESC i K` advanced mode bits
- `density=1..5` — `ESC i D` print density
- `margin=<dots>` — `ESC i d` margin in dots

Groups not specified in the print query keep the values set through `/peetouch/settings`; if no stored value exists, the defaults above are used. A specified mode or advanced group is sent as a complete byte with omitted flags in that group set to 0.

Example:

```bash
python3 -c "open('label.bin','wb').write(bytes([0xff]*25)*70)"
curl -i -X POST --data-binary @label.bin \
  -H "Content-Type: application/octet-stream" \
  'http://<esp-ip>:8080/peetouch/print?width=200&height=70&cut=1&density=3'
```

### Settings

```text
POST /peetouch/settings?density=3&auto_cut=1&mirror=0&half_cut=0&no_chain=1&margin=0
```

Sets mode, advanced mode, density and margin. Omitted groups are not sent and previously stored values are kept. Stored settings are cached in the driver and reapplied after initialization on every `/peetouch/print` unless overridden by print query parameters. When any flag from the mode (`auto_cut`, `mirror`) or advanced mode group is given, the whole command byte is composed from those flags with unspecified flags in that group set to 0.

### Direct actions

- `POST /peetouch/init` — `ESC @` initialize
- `POST /peetouch/feed` — `0x0C` print and advance without cut
- `POST /peetouch/cut` — `0x1A` print and cut/eject
- `POST /peetouch/lf` — `Z` zero/blank raster line
- `POST /peetouch/raw` — send arbitrary P-touch commands (`Content-Type: application/octet-stream` or `application/x-peetouch`), returns any bulk IN reply in the response body; this also covers commands without a dedicated endpoint such as compression mode (`M 00/02`), print information (`ESC i z`) and status notification mode
