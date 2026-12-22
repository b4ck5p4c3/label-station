# LabelStation

ESP32-S3 firmware that connects to a Wi-Fi network and exposes an Xprinter XP-365B USB label printer over HTTP.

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

## Configuration

Hardware settings and Wi-Fi credentials are in `src/hardware.h`.

The HTTP server starts on port `8080` independently of the printer. The endpoint is:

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
