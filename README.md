# Bleuets bus countdown: tiny entrance display

A matchbox-sized colour screen by the door. It shows how many minutes until the next line 12 bus at Bleuets quai 1, whether that bus is late or early, and when to leave (based on a 2-minute walk).

## What to buy (about €25 to €35 in total)

| Item | Notes |
|---|---|
| **LilyGO T-Display S3**, version *without* touch, *with* the plastic case if offered (ESP32-S3, 1.9" 170×320 colour screen, 16 MB flash / 8 MB PSRAM) | AliExpress (official LilyGO store), Amazon, or lilygo.cc |
| USB-C **data** cable | Some cheap cables only charge. Those can't install the firmware |
| Any USB phone charger (5 V, 1 A is plenty) | This powers the display permanently |
| Optional: double-sided mounting tape or a small stand | |

## What the screen shows

```
(12) Kirchberg                     ● 17:42
 ┌─────┐
 │  7  │ min        Leave in
 └─────┘            5 min
                    2 min late
 Then:  27'  47'+1  67'
```

- **Big number**: minutes until the bus she can still catch, using live times when available.
- Its **colour** shows how soon she needs to leave: green means there's time, amber means leave within 3 minutes, red means leave now.
- **Punctuality**: "on time", "2 min late" (amber), "1 min early" (blue), or "timetable" when there's no live data for that bus yet.
- If a bus is coming too soon to catch, the footer says "Too late for 1 min" and the big number moves on to the next bus.
- **Dot by the clock**: green means the data is fresh, red means no update for 2 minutes (for example, Wi-Fi is down).

## Setting it up

1. **Install the firmware.** Open the install page in Chrome or Edge on a computer, plug the board in by USB, and press *Install*. Nothing needs to be installed on the computer.
2. **Connect it to Wi-Fi.** The screen will say *Wi-Fi setup*. On a phone, join the Wi-Fi network **BusDisplay-Setup** and a page opens. Pick your home Wi-Fi, enter its password, paste the **mobiliteit.lu API key**, and check that the walk time is 2. Then press Save.
3. Plug it into a charger by the door. It boots straight into the countdown.

To change any setting later, hold the **right-hand button for 3 seconds** and the setup Wi-Fi opens again.

## Technical notes

- Data: mobiliteit.lu OpenData HAFAS `departureBoard`, stop `300082001` (Weimershof, Bleuets), filtered to quai 1. It refreshes every 30 s, and the screen redraws every second.
- Times are in Luxembourg time from NTP, with summer time handled automatically.
- The API key is stored only in the board's flash memory, not in the code or the repository.
- Build: `pio run` (PlatformIO). The GitHub Actions workflow builds `firmware.bin` and publishes it with the install page and the web display to GitHub Pages.
- The screen is upside down? Change `tft.setRotation(1)` to `3` in `src/main.cpp`.
