# Chatter 2.0 Dog-Walk Range Test Guide

This guide uses **Unit 2 (`COM16`, `5C66`)** as a stationary **RX-PONG** base station plugged into your PC, while you carry **Unit 1 (`BC66`)** on battery running the integrated `chatter2` **Range Test**.

> **Note:** Flashing `range_test` onto **Unit 2 (`COM16`)** leaves its flash NVS partition untouched—your PIN and E2EE pairing keys with Unit 1 stay intact when you flash `chatter2` back afterward. **Do not flash Unit 1 (`COM17`)** for this test.

---

## 1. Flash Unit 2 (`COM16`) with `range_test`

Open PowerShell in `c:\Local\Development\PlatformIO\Chatter` and run:

```powershell
C:\Users\letha\.platformio\penv\Scripts\pio.exe run -e range_test -t upload --upload-port COM16
```

Wait until it finishes with `[SUCCESS]`. Unit 2 boots directly into **`RANGE RX-PONG SF9 14dBm`** mode (`868.0 MHz`).

---

## 2. Position Unit 2 & Start the Timestamped CSV Logger

1. Place **Unit 2** connected via USB as high and close to an exterior window facing your walking route as convenient.
2. Start the logger in PowerShell:

```powershell
C:\Users\letha\.platformio\penv\Scripts\python.exe tools\log_range_walk.py COM16
```

It creates a timestamped file `range_walk_<YYYYMMDD_HHMMSS>.csv` in the repo root and prints every packet with wall-clock timestamps.

---

## 3. Configure Unit 1 (`BC66`) & Verify Before Leaving

1. Unplug **Unit 1** from USB and turn it **ON** using battery power.
2. Enter your **6+ digit PIN** to unlock the vault.
3. On the **Main Menu**, navigate to **Range Test** and press **`OK`**.
4. Confirm the controls at the top show:
   - Mode: **`TX-PING`** (press **`OK`** on the Mode pill to toggle if it shows `RX-PONG`)
   - Spreading Factor: **`SF9`**
   - TX Power: **`14dBm`**
5. Wait a few seconds before walking out and confirm you see **`RX,<seq>,9,14,...`** lines appearing in your PC PowerShell window (and RTT/RSSI/SNR updating on Unit 1's screen).
6. Take **Unit 1** out on your dog walk! If you can, glance at the clock or phone time at notable landmarks (e.g., end of street, park entrance, farthest turnaround point) so we can correlate them with the CSV timestamps.

---

## 4. Stop Logging & Analyse Results

1. When you get back, press **`Ctrl+C`** in the PowerShell logger window.
2. Share the generated `range_walk_<YYYYMMDD_HHMMSS>.csv` file (and any landmark times/distances) in our next chat to analyse packet loss, RSSI/SNR vs distance, and link margin.

---

## 5. Restore Unit 2 Back to `chatter2` Firmware

When you're ready to go back to E2EE messaging, re-flash **Unit 2 (`COM16`)** with `chatter2` (NVS/keys remain preserved):

```powershell
C:\Users\letha\.platformio\penv\Scripts\pio.exe run -e chatter2 -t upload --upload-port COM16
```
