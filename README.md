# B4CKSP4CE Label Station

<img src="docs/meow.jpg" alt="Label Station" width="50%" height="50%">

A network adapter for Xprinter XP-365B and Brother PT-2430PC printers at the B4CKSP4CE hackerspace.

## Hardware

The firmware is designed for the ESP32-S3-DevKitC-1 N16R8, available from [ozon.ru](https://www.ozon.ru/product/esp32-s3-devkitc-1-plata-razrabotki-esp-32-s3-n16r8-16mb-flash-8mb-psram-usb-wi-fi-ble-ai-support-2120698591).

The USB hub was used without external power, so a jumper was placed across the diode to feed 5V from the **COM** connector to the second USB connector on the ESP32 board.

> [!CAUTION]
> With this jumper installed, 5V from the **COM** connector is fed directly to the other USB connector. Do not power the board from two sources at the same time, as this can damage the board or connected devices.

## Clone the project

```bash
git clone --recurse-submodules git@github.com:b4ck5p4c3/label-station.git
cd label-station
```

## Build the station

- The **COM** connector is the USB-UART port, used for power, flashing, and logs.
- The **USB** connector is the native USB-OTG port; connect the hub with the printers to it.
- Copy `src/wifi_credentials.example.h` to `src/wifi_credentials.h` and fill in `WIFI_SSID` and `WIFI_PASSWORD`. If needed, set `WIFI_BSSID` (`AA:BB:CC:DD:EE:FF`) to pin the device to a specific access point in a mesh network. The file `wifi_credentials.h` is ignored by Git.

Build requirements:

- PlatformIO.
- Internet access on the first build: PlatformIO downloads ESP-IDF and the required components.
- Python 3.12 or newer.

Build the firmware:

```bash
make build
```

Flash the firmware:

```bash
make flash
```

## Debugging

The on-board LED indicates the device status:

- Green: Wi-Fi is connected.
- Pulsing blue: Wi-Fi is not connected.
- Blinking red: a fatal firmware error has occurred; check the logs.

Logs are output over the USB connector labeled **COM** (UART, 115200 baud):

```bash
make monitor
```

## API

The Swagger UI is served directly by the ESP:

```text
http://<esp-ip>/
```

or at <http://labelstation.local> if mDNS works.

The Swagger UI page is served by the ESP, but its JavaScript and CSS are loaded from `unpkg.com`, so the UI will not load without internet access. The OpenAPI specification is embedded in the firmware and is available locally at `http://<esp-ip>/openapi.yaml`.

The OpenAPI specification is also stored in `assets/openapi.yaml`. You can view it, for example, through [editor.swagger.io](https://editor.swagger.io/).

The HTTP server runs on port `80` regardless of the connected printer. It sends CORS headers (`Access-Control-Allow-Origin: *`) and answers `OPTIONS` preflight requests, so a frontend on another domain can call the API.

## Windows

If you use Windows and want to use the official P-touch Editor with the PT-2430PC driver, install the Windows port monitor described in [windows/README.md](windows/README.md).

## Testing

### Xprinter XP-365B

Request the connection status (returns `200` with `{"connected":true}` or `503` with `{"connected":false}`):

```bash
curl -i http://<esp-ip>/xprinter/status
```

Send the `SELFTEST\r\n` command to the printer — it should print information about itself on a label:

```bash
printf 'SELFTEST\r\n' | curl -i -X POST --data-binary @- \
  -H 'Content-Type: application/tspl' \
  http://<esp-ip>/xprinter/print
```

### Brother PT-2430PC

Request the printer status — it will return information about the printer (tape width, media type, errors, mode, colors, and status/phase fields):

```bash
curl -i http://<esp-ip>/peetouch/status
```

If the printer is not connected, the endpoint returns `503` with `{"connected":false}`. The printer must be in USB mode `E`, not `EL` (Editor Lite).

Print a 1-bit PNG (the `format` query parameter is required, and `Content-Type` must be `image/png`):

```bash
curl -i -X POST --data-binary @label.png \
  -H 'Content-Type: image/png' \
  'http://<esp-ip>/peetouch/print?format=png'
```

Print a raw 1-bit bitmap stream (`format=bitmap`, `Content-Type: application/octet-stream`):

```bash
curl -i -X POST --data-binary @label.bin \
  -H 'Content-Type: application/octet-stream' \
  'http://<esp-ip>/peetouch/print?format=bitmap'
```
