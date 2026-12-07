# ChatterCrypt — Secure LoRa Messenger for Chatter 2.0

A dual-core, end-to-end encrypted (E2EE) 868 MHz LoRa messenger firmware for the **CircuitMess Chatter 2.0** (ESP32-WROOM-32 + Semtech SX1262 / LLCC68), built with **PlatformIO** (hybrid `arduino, espidf` framework), **LittleFS**, Dynamic Frequency Scaling (40–240 MHz), and tickless light sleep.

---

## 1. Key Features

- **End-to-End Encrypted Chat:** ChaCha20-Poly1305 AEAD per frame with full header AAD, directional chain keys, 32-packet epoch symmetric ratcheting (`64`-epoch skip window), and monotonic NVS TX/RX replay counters.
- **MITM-Resistant Committed SAS Pairing:** 4-message Ed25519-signed X25519 handshake (`PAIR_HELLO` commitment → `PAIR_ACK` → `PAIR_REVEAL` → `PAIR_CONFIRM`) with 6-digit visual SAS verification (`Chatter2-SAS-v2`) and pinned identity-key protection.
- **Reliable 4-Chunk Delivery:** Splits messages up to **796 bytes** into 1–4 chunks with Stop-and-Wait ARQ, encrypted per-chunk ACKs, and live delivery status dots (`pending` → emerald `delivered` / coral `failed`).
- **Vault Lock & PIN Back-Off:** 6+ digit PIN derives a RAM-only `PBKDF2-HMAC-SHA256` KEK (`20,000` iterations) with persistent NVS exponential back-off (`5s`–`300s`), configurable **Auto-Lock**, **Settings → Lock Now**, and **Hold `R` (1.5 s)** quick lock with `mbedtls_platform_zeroize()` RAM wipe.
- **Link Quality, Unread Badges & Audio:** Passive RSSI/SNR indicators on Home, Messages, and Chat (4-bar meter), unread message badges on the Main Menu and peer list, and clock-locked piezo chimes (`AudioClockGuard`).
- **Hardware Rev 0 & Rev 1 Support:** Auto-detects `HWRevision` eFuse (`0` / `1`) for ST7735S display offsets/RGB order, ADC1 battery calibration, and `SX1262`/`LLCC68` (`XTAL` / `TCXO`) radio probing.

---

## 2. System Architecture

Both ESP32 cores are decoupled through fixed-size FreeRTOS queues (`gRadioQueue` and `gUiQueue`), allowing FreeRTOS to enter automatic light sleep whenever both cores block.

```text
+-----------------------------------------------------------------------------+
|                        ESP32-WROOM-32 (40 <-> 240 MHz DFS)                  |
|                                                                             |
|  +-----------------------------------+   +-------------------------------+  |
|  | CORE 0: RadioCryptoTask (Prio 2)  |   | CORE 1: UiPowerTask (Prio 1)  |  |
|  |                                   |   |                               |  |
|  |  - SX1262/LLCC68 DIO1 RX IRQ      |   |  - Event-driven LVGL v8.4     |  |
|  |  - CAD Listen-Before-Talk (868MHz)|   |    (160x128 ST7735, 72KB heap)|  |
|  |  - ChaCha20-Poly1305 AEAD         |   |  - 74HC165 16-button keypad   |  |
|  |  - Committed Ed25519+X25519 SAS   |   |  - T9 Multi-Tap (abc/ABC/123) |  |
|  |  - Signed Discovery Beacons (0xA0)|   |  - Hold-R Quick Lock (1.5 s)  |  |
|  |  - 4-Chunk Stop-and-Wait ARQ+ACKs |   |  - Settings & Auto-Lock Timer |  |
|  |  - NVS Keys & Replay Counters     |   |  - Screen Sleep & Battery ADC1|  |
|  |  - Encrypted LittleFS Chat Logs   |   |  - Debug Serial CLI (opt-in)  |  |
|  +-----------------+-----------------+   +---------------+---------------+  |
|                    |                                     |                  |
|                    |   gUiQueue (fixed-size events)      |                  |
|                    +------------------------------------>|                  |
|                    |<------------------------------------+                  |
|                        gRadioQueue (fixed-size commands)                    |
|                                                                             |
|  Shared Guards (include/PowerCryptoGuards.h):                               |
|   * _rngMutex       -> Thread-safe boot-seeded mbedtls_ctr_drbg (64B TRNG)  |
|   * CryptoBoostGuard-> ESP_PM_CPU_FREQ_MAX (240 MHz race-to-sleep for ECC)  |
|   * AudioClockGuard -> ESP_PM_APB_FREQ_MAX + NO_LIGHT_SLEEP for piezo chime |
+-----------------------------------------------------------------------------+
         |                                                 |
    [HSPI + DIO1]                                  [VSPI + 74HC165 + ADC1]
  SX1262 / LLCC68                                 ST7735 TFT + Keypad + Batt
```

---

## 3. Cryptography & Protocol Summary

See [SECURITY.md](SECURITY.md) for the full threat model, limitations, and optional production eFuse hardening guide.

| Layer | Primitive / Mechanism | Details |
| :--- | :--- | :--- |
| **Entropy (DRBG)** | Boot-seeded `mbedtls_ctr_drbg` | 64-byte SAR ADC seed once at boot (`bootloader_random` disabled afterward) |
| **At-Rest Key Wrap** | `PBKDF2-HMAC-SHA256` + `ChaCha20-Poly1305` DEK | 20,000 iterations, atomic `dek_wrap` PIN change, persistent NVS `pin_fails` back-off |
| **Device Identity** | **Ed25519** (`rweather/Crypto`) | Generated on first boot, sealed in NVS under PIN-derived RAM KEK |
| **Key Agreement** | Committed **Ed25519 + X25519** + 6-digit SAS | `0xA1` `HELLO` (commit) → `0xA2` `ACK` → `0xA5` `REVEAL` → `0xA3` `CONFIRM` |
| **Packet AEAD** | **ChaCha20-Poly1305** (`0xB1`) | Full `PacketHeader` as AAD, 32-bit monotonic `msgCounter`, 32-pkt epoch ratchet |
| **At-Rest Chat Logs** | **LittleFS** (`/chats/<uid>.bin`) | ChaCha20-Poly1305 encrypted with `HMAC-SHA256(myIdPriv, "Chatter2-LittleFS-v2")` |

---

## 4. Build Variants: Release vs. Debug

`platformio.ini` provides two main firmware environments (`chatter2` and `chatter2_debug`) plus two standalone hardware/RF bench utilities (`pin_test` and `range_test`).

### Release (`chatter2`) vs. Debug (`chatter2_debug`)

| Feature | `chatter2` (**Release**, default) | `chatter2_debug` (**Debug**) |
| :--- | :--- | :--- |
| **Compile Flag** | `CHATTER_DEBUG_CLI=0` | `-DCHATTER_DEBUG_CLI=1` |
| **USB Serial CLI** | **Compiled out** (cannot `pin`, `send`, `sas`, or `pair` over USB) | **Enabled** (`115200` baud interactive CLI; gated behind PIN unlock) |
| **Plaintext Message Echo** | **Disabled** (decrypted messages never printed to Serial) | Printed (`[CLI] RX from <UID>: <text>`) |
| **SAS Code & RF Logs** | **Disabled** (`[Pair]` and `[Radio]` TX/RX logs compiled out) | Printed (`[CLI] SAS ...`, `[Radio] RX/TX ...`) |
| **Power / Sleep** | Full DFS + Tickless Light Sleep | Full DFS + Light Sleep (UART wakeup holds no-sleep for 180s on CLI input) |
| **Recommended Use** | **Daily-carry handheld units** | **Bench testing, headless/broken-screen base units, automated QA** |

### Build Commands

```powershell
git clone https://github.com/LethalFrog69/chattercrypt.git
cd chattercrypt

# Release firmware (default)
pio run -e chatter2

# Debug firmware (Serial CLI + diagnostics)
pio run -e chatter2_debug

# Standalone hardware pin / 74HC165 / piezo / LoRa SPI tester
pio run -e pin_test

# Standalone 868 MHz encrypted Ping-Pong range tester
pio run -e range_test

# Host unit tests (Linux/macOS/CI via PlatformIO native, or WSL via tools/run_host_tests.sh)
pio test -e native
```

*(Note: The first build of `chatter2` or `chatter2_debug` compiles ESP-IDF components from source and takes 2–3 minutes; incremental builds afterward take ~10–15 seconds.)*

---

## 5. Flashing Instructions

### Prerequisites

1. Install **PlatformIO Core CLI** (or the PlatformIO IDE extension in VS Code).
2. Connect your Chatter 2.0 via a **USB data cable** and power the device switch **ON** (or keep USB connected).
3. Find the serial port:
   ```powershell
   pio device list
   ```
   - Windows: `COMx` (e.g. `COM17`)
   - macOS: `/dev/cu.usbserial-*`
   - Linux: `/dev/ttyUSB0`

### Flash Firmware (Preserves PIN & Paired Keys)

Normal uploads only overwrite the bootloader, partition table, and app firmware—your **NVS partition** (PIN, identity key, paired peers) and **LittleFS** chat logs remain intact:

```powershell
# Flash Release firmware (recommended for handheld carry)
pio run -e chatter2 -t upload --upload-port COM17

# Flash Debug firmware (for bench testing or headless units)
pio run -e chatter2_debug -t upload --upload-port COM16
```

If you only have one board connected, you can omit `--upload-port COMx`.

### Factory Reset (Optional — Erases PIN, Keys & Chat History)

To wipe all NVS keys, settings, and LittleFS chat history before flashing fresh:

```powershell
pio run -e chatter2 -t erase --upload-port COM17
pio run -e chatter2 -t upload --upload-port COM17
```

### First-Boot & Controls

1. **Create PIN:** On first boot (or after `-t erase`), enter a **6–15 digit PIN** using the numeric keypad (`L` = Backspace, `OK` = Unlock Vault). On first boot this generates your Ed25519 identity key; on subsequent boots the same PIN unlocks it.
2. **Pair Two Units:**
   - On both units, open **Messages → Scan & Pair** (opens the discovery window and broadcasts a signed `0xA0` beacon).
   - Select the discovered peer on one unit to start the committed handshake, verify the identical **6-digit SAS** on both screens, and press **Match**.
3. **Typing (T9 Multi-Tap):**
   - Keys `0`–`9` cycle letters/punctuation; `L` is Backspace; **`R` short-press** cycles **`abc` → `ABC` → `123`** (shown in the top-right pill in Chat and Settings).
4. **Changing PIN & Locking the Device:**
   - **Change PIN:** **Settings → Change PIN** (verifies current PIN, then new PIN twice; preserves all pairings and chat history).
   - **Quick Lock:** Press and **hold `R` for 1.5 s** from any unlocked screen (`HOLD TO LOCK` progress bar).
   - **Menu / Auto-Lock:** **Settings → Lock Now**, or configure **Settings → Auto-Lock** (`5m` / `10m` / `15m` / `30m` / `Never`).

### Debug Serial CLI Reference (`chatter2_debug` only)

Connect at **`115200` baud** (`pio device monitor -b 115200 -p COM16`):
- **While locked:** `help`, `pin <digits>`
- **While unlocked:** `lock`, `changepin <old> <new>`, `settings`, `name <text>`, `beep on|off`, `beacon`, `peers`, `pair [4hex]`, `sas yes|no`, `send <text>`

---

## 6. Bench & Field Testing Utilities

- **`pin_test` (`tools/pin_test/main.cpp`):** Verifies ST7735 display rotation/RGB order, piezo chirp, `SX1262`/`LLCC68` SPI + CAD, battery ADC1, and live `74HC165` button bit indices.
- **`range_test` (`tools/range_test/main.cpp`):** Standalone 868 MHz ChaCha20-Poly1305 Ping-Pong range tester with `tools/log_range_walk.py` CSV logger. See [RANGE_TEST_GUIDE.md](RANGE_TEST_GUIDE.md).

---

## 7. Project Structure

```text
chattercrypt/
├── .github/workflows/build.yml      # CI build for all 4 PlatformIO environments
├── LICENSE                          # MIT License
├── platformio.ini                   # Pinned platform/library versions & build envs
├── partitions.csv                   # 4MB flash layout (nvs, otadata, app0, LittleFS)
├── sdkconfig.defaults               # DFS, tickless light sleep, HW SHA/AES, BT off
├── README.md                        # Architecture, build variants & flashing guide
├── SECURITY.md                      # Threat model, controls & eFuse hardening guide
├── RANGE_TEST_GUIDE.md              # Standalone 868 MHz field range-test walkthrough
├── REFERENCES.md                    # Upstream repos, datasheets & protocol RFCs
├── include/
│   ├── AppEvents.h                  # Inter-core FreeRTOS queue structs & build flags
│   ├── AppSettings.h                # NVS settings declarations (implemented in src/)
│   ├── BoardPins.h                  # HWRev 0/1 pinout & 74HC165 keypad bit map
│   ├── PowerCryptoGuards.h          # Boot-seeded CTR-DRBG, CryptoBoost & AudioClock guards
│   └── lv_conf.h                    # LVGL v8.4 config (72 KB heap, dark theme)
├── src/
│   ├── main.cpp                     # Power/DFS init, DIO1 wakeup, dual-core tasks
│   ├── AppSettings.cpp              # NVS settings load/save & sanitization
│   ├── PowerCryptoGuards.cpp        # Boot-seeded CTR-DRBG & PM lock implementations
│   ├── Elements/SasDialog.{h,cpp}   # 6-digit SAS confirmation modal on lv_layer_top
│   ├── Hardware/
│   │   ├── DisplayAndKeypad.{h,cpp} # LovyanGFX ST7735S, 74HC165, clock-pinned piezo
│   │   └── T9Keypad.{h,cpp}         # Multi-tap abc/ABC/123 & punctuation handler
│   ├── Security/
│   │   ├── ChatterCrypto.{h,cpp}    # ChaCha20-Poly1305 AEAD + 32-pkt epoch ratchet
│   │   ├── DiscoveryBeacon.{h,cpp}  # Signed 0xA0 beacon + UID/nickname sanitisation
│   │   ├── PairingManager.{h,cpp}   # Committed Ed25519+X25519 SAS & signed PAIR_ABORT
│   │   ├── PeerKeyStore.{h,cpp}     # PIN KEK, persistent backoff, sealed NVS peers
│   │   └── ReliableTransport.{h,cpp}# 4-chunk Stop-and-Wait ARQ + encrypted ACKs
│   ├── Storage/
│   │   └── EncryptedChatStore.{h,cpp}# Encrypted LittleFS chat logs (/chats/<uid>.bin)
│   ├── Tasks/
│   │   ├── RadioCryptoTask.{h,cpp}  # Core 0: DIO1 IRQ, CAD LBT, crypto, vault lock
│   │   └── UiPowerTask.{h,cpp}      # Core 1: LVGL, T9, hold-R lock, auto-lock, debug CLI
│   └── UI/
│       └── ChatterAppUI.{h,cpp}     # PIN, Home, Messages, Chat, Settings & overlays
├── test/
│   ├── mocks/                       # Host stubs (Arduino, Preferences, LittleFS, mbedtls)
│   ├── test_crypto/                 # AEAD, ratcheting, beacons & RFC HMAC/PBKDF2 vectors
│   ├── test_keystore/               # PIN policy, persistent backoff, NVS key sealing
│   ├── test_pairing/                # Committed SAS handshake, MITM & key-conflict tests
│   ├── test_transport/              # 4-chunk ARQ, retries, dedup & slot expiry
│   └── test_storage_ui/             # LittleFS compaction, AppSettings & T9Keypad tests
└── tools/
    ├── log_range_walk.py            # Timestamped CSV serial logger for range_test
    ├── run_host_tests.sh            # Host unit test runner (clang++/g++)
    ├── pin_test/main.cpp            # Standalone hardware pin & peripheral tester
    └── range_test/main.cpp          # Standalone 868 MHz encrypted Ping-Pong tester
```

See [REFERENCES.md](REFERENCES.md) for upstream libraries, datasheets, and protocol RFCs.

---

## 8. License

Released under the [MIT License](LICENSE).
