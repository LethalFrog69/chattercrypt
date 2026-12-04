# Chatter 2.0 Field Range Test Guide

This guide uses the standalone **`range_test`** environment on both units:
- **Unit 2 (`COM16`)** as a stationary **RX-PONG** base station plugged into your PC.
- **Unit 1 (`COM17`)** on battery as the **TX-PING** handheld (hold **any key** during boot to start in `TX-PING` mode).

> **Note:** Flashing `range_test` leaves the flash NVS partition untouched on both boards—your PINs and E2EE pairing keys stay intact when you flash `chatter2` back afterward.

---

## 1. Flash Both Units with `range_test`

Open PowerShell in `c:\Local\Development\PlatformIO\Chatter` and run:

```powershell
C:\Users\letha\.platformio\penv\Scripts\pio.exe run -e range_test -t upload --upload-port COM16
C:\Users\letha\.platformio\penv\Scripts\pio.exe run -e range_test -t upload --upload-port COM17
```

Wait until both finish with `[SUCCESS]`.

---

## 2. Position Unit 2 & Start the Timestamped CSV Logger

1. Place **Unit 2 (`COM16`)** connected via USB as high and close to an exterior window facing your walking route as convenient. It boots directly into **`RANGE RX-PONG SF9 14dBm`** (`868.0 MHz`).
2. Start the logger in PowerShell:

```powershell
C:\Users\letha\.platformio\penv\Scripts\python.exe tools\log_range_walk.py COM16
```

It creates a timestamped file `range_walk_<YYYYMMDD_HHMMSS>.csv` in the repo root and prints every packet with wall-clock timestamps.

---

## 3. Boot Unit 1 into `TX-PING` & Verify Before Leaving

1. Unplug **Unit 1** from USB and hold **any physical key** while switching power **ON**.
2. Confirm Unit 1's screen shows **`RANGE TX-PING SF9 14dBm`**.
3. Wait a few seconds before walking out and confirm you see **`RX,<seq>,9,14,...`** lines appearing in your PC PowerShell window (and RTT/RSSI/SNR updating on Unit 1's screen).
4. Take **Unit 1** out on your walk (optionally recording a GPX track on your phone at the same time).

---

## 4. Stop Logging & Analyse Results

1. When you get back, press **`Ctrl+C`** in the PowerShell logger window.
2. Share the generated `range_walk_<YYYYMMDD_HHMMSS>.csv` file (and optional `.gpx` file) to plot packet loss, RSSI/SNR vs. distance, and a route map.

---

## 5. Restore Both Units Back to `chatter2` Firmware

When you're ready to go back to E2EE messaging, re-flash **`chatter2`** (NVS/keys remain preserved):

```powershell
C:\Users\letha\.platformio\penv\Scripts\pio.exe run -e chatter2 -t upload --upload-port COM17
C:\Users\letha\.platformio\penv\Scripts\pio.exe run -e chatter2_debug -t upload --upload-port COM16
```
