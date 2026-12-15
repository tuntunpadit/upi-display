# Smart UPI QR Display – Setup Guide

## 1. Arduino IDE setup

| Item | Value |
|---|---|
| Board package | **esp32 by Espressif Systems**, version **3.x** (tested 3.3.3) – Boards Manager |
| Board | **ESP32 Dev Module** |
| Partition scheme | Default 4MB with spiffs |
| Upload speed | 921600 (use 115200 if upload fails) |
| Serial Monitor | **115200 baud**, line ending **Newline** |

## 2. Libraries (Sketch → Include Library → Manage Libraries)

| Library | Author | Tested version |
|---|---|---|
| **Adafruit ILI9341** | Adafruit | 1.7.0 |
| **Adafruit GFX Library** | Adafruit | 1.13.0 |
| **Adafruit BusIO** | Adafruit | 1.17.4 (asked automatically, click "Install all") |
| **NimBLE-Arduino** | h2zero | 2.5.1 (must be 2.x) |

Already built into the ESP32 core (do **not** install anything for these):
`Preferences`, `qrcode.h` (Espressif QR encoder), `mbedtls/sha256.h`, `SPI`.

Do **not** install the "QRCode by Richard Moore" library. It also has a file named `qrcode.h` and would clash.

## 3. Wiring (ESP32 DevKit V1 ↔ 2.4" ILI9341 SPI)

| TFT pin | ESP32 pin |
|---|---|
| VCC | 3V3 |
| GND | GND |
| CS | GPIO 15 |
| RESET | GPIO 4 |
| DC / RS | GPIO 2 |
| SDI / MOSI | GPIO 23 |
| SCK | GPIO 18 |
| SDO / MISO | GPIO 19 (optional) |
| LED | 3V3 |

Button: the **BOOT** button on the ESP32 board (GPIO 0). Don't hold it while plugging in USB.

## 4. Test with Serial Monitor (before the web page is ready)

Type these lines one by one:

```
HELP
SETPIN=1234
AMT=150
NOTE=Bill101
GET
CLR
LOGIN=1234
UPI=shop@ybl
TOP1=MY SHOP
TOP2=Pune
BOT=9876543210
```

## 5. Wokwi

Set `#define ENABLE_BLE 0` at the top (Wokwi cannot simulate Bluetooth), then test with the Serial Monitor commands above.

## 6. Pairing a phone (real hardware)

1. Hold BOOT for 3 s → screen shows **PAIRING MODE**.
2. Connect from the phone (web page, coming next; for now the free app **nRF Connect** works).
3. Type the 6-digit code shown on the TFT into the phone's pairing popup.
4. Green dot at top-right = owner's phone connected securely.

Hold BOOT for 10 s = factory reset. After a reset, open the phone's Bluetooth settings and **Forget** the device before pairing again.
