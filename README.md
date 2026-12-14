# Bleuets bus countdown

A small screen by the front door that shows how many minutes until the next bus at Bleuets quai 1. It also shows whether that bus is late or early and when to leave, based on a 2-minute walk.

- **Web version** (any phone or tablet): https://bernardo2546.github.io/bleuets-bus-display/
- **Firmware installer** for the screen: https://bernardo2546.github.io/bleuets-bus-display/flash.html

## Hardware

**Waveshare ESP32-S3-Touch-LCD-3.5**: ESP32-S3R8, 3.5" 320×480 IPS (ST7796). Touch is not used. Also needed:

- a USB-C **data** cable (charge-only cables can't install firmware)
- any USB charger

## What the screen shows

```
 (12) Kirchberg                          17:42

  7 7  min                 Leave in 5 min
                           ( 2 min late )

 Then 27 min  ·  47 min  ·  67 min
```

- **Big number**: minutes until the next bus she can still catch, using live times when available. Its colour shows how soon to leave: green means there's time, amber means within 3 minutes, red means leave now.
- **Status pill**: "on time", "2 min late" (amber), "1 min early" (blue), or "timetable" when that bus has no live data yet.
- A bus that comes too soon to catch shows in the footer as "Too late for the one in 1 min".
- If updates stop for 2 minutes (for example, Wi-Fi is down), the footer turns red and says so.

## Setup

1. Open the installer page in Chrome or Edge on a computer, plug the board in, and press **Install**.
2. The screen says *Wi-Fi setup*. On a phone, join the Wi-Fi network **BusDisplay-Setup**. Choose your home Wi-Fi, then paste the **mobiliteit.lu API key**. The walk time (2), quai (1) and lines (empty means all) are already filled in. Press Save.
3. Plug the board into a charger by the door.

To change settings later, hold **BOOT** for 3 seconds.

## Technical notes

- Data comes from the mobiliteit.lu OpenData HAFAS `departureBoard` for stop `300082001` (Weimershof, Bleuets), filtered to quai 1. It refreshes every 30 s and redraws every second.
- Time comes from NTP in Luxembourg time, with summer time handled automatically.
- The API key is stored only in the board's flash, never in this repository.
- Display setup follows Waveshare's own example: SPI MOSI 1, MISO 2, SCLK 5, DC 3, backlight 6. LCD reset is on TCA9554 (0x20) pin 1 over I2C (SDA 8, SCL 7). Drawing uses Arduino_GFX with u8g2 fonts and a PSRAM framebuffer.
- GitHub Actions builds the firmware (`pio run`), merges it into one `firmware.bin`, and publishes it to GitHub Pages together with the installer and the web display.
- If the screen is upside down, change the rotation `1` to `3` in `src/main.cpp`. If the colours look inverted, flip the `true /* IPS */` argument.
