# Chatter 2.0 Secure LoRa Messenger (`chatter2-secure`)

A ground-up, dual-core, end-to-end encrypted (E2EE) LoRa messenger firmware for the **CircuitMess Chatter 2.0** (ESP32-WROOM-32 + Semtech LLCC68), built for **PlatformIO** (hybrid `arduino, espidf` framework) with **LittleFS**, automatic Dynamic Frequency Scaling (40–240 MHz), and tickless light sleep.

---

## 1. System Architecture

Both ESP32 cores are decoupled through fixed-size FreeRTOS queues (`gRadioQueue` and `gUiQueue`). Neither core touches the other's peripherals directly, allowing FreeRTOS to enter automatic light sleep (~0.8 mA ESP32 draw) whenever both cores block.

```text
+-----------------------------------------------------------------------------+
|                        ESP32-WROOM-32 (40 <-> 240 MHz DFS)                  |
|                                                                             |
|  +-----------------------------------+   +-------------------------------+  |
|  | CORE 0: RadioCryptoTask (Prio 2)  |   | CORE 1: UiPowerTask (Prio 1)  |  |
|  |                                   |   |                               |  |
|  |  - LLCC68 DIO1 RX Interrupt       |   |  - Event-driven LVGL v8.3     |  |
|  |  - CAD Listen-Before-Talk (868MHz)|   |    (160x128 ST7735, 160x20    |  |
|  |  - ChaCha20-Poly1305 AEAD         |   |     partial strip, no anims)  |  |
|  |  - Ed25519 + X25519 Pairing + SAS |   |  - 74HC165 16-button keypad   |  |
|  |  - Signed Discovery Beacons (0xA0)|   |  - T9 Multi-Tap (abc/ABC/123) |  |
|  |  - 4-Chunk Stop-and-Wait ARQ+ACKs |   |  - 6-Digit SAS Modal Dialog   |  |
|  |  - NVS Keys & Replay Counters     |   |  - 15 s Auto-Sleep (SLPIN)    |  |
|  |  - Encrypted LittleFS Chat Logs   |   |  - Mutex-safe Battery ADC1    |  |
|  +-----------------+-----------------+   +---------------+---------------+  |
|                    |                                     |                  |
|                    |   gUiQueue (depth 4, 796 B max)     |                  |
|                    +------------------------------------>|                  |
|                    |<------------------------------------+                  |
|                        gRadioQueue (depth 4, 796 B max)                     |
|                                                                             |
|  Shared Guards (include/PowerCryptoGuards.h):                               |
|   * _adcMutex     -> Serialises bootloader_random_enable() & Battery ADC1   |
|   * _cpuBoostLock -> ESP_PM_CPU_FREQ_MAX (240 MHz race-to-sleep for ECC)    |
+-----------------------------------------------------------------------------+
         |                                                 |
    [VSPI + DIO1]                                  [VSPI + 74HC165 + ADC1]
  Semtech LLCC68                                  ST7735 TFT + Keypad + Batt
```

---

## 2. Cryptography & Protocol Design

> **Security Hardening Applied (v3):**
> 1. **Boot-Seeded CTR-DRBG:** `PowerCryptoGuards::initEarlyBoot()` enables internal SAR ADC noise *once* at early boot (before ADC1/display init) to seed an `mbedtls_ctr_drbg` context with 64 bytes of true entropy, then permanently disables `bootloader_random`.
> 2. **PBKDF2 Boot PIN & Encrypted At-Rest Keys:** On boot, the user enters a PIN (`ChatterAppUI` lock screen) to derive a RAM-only 256-bit Key-Encryption Key (`PBKDF2-HMAC-SHA256`, 20,000 iterations) that unwraps the `Ed25519` identity key, per-peer NVS records, and LittleFS storage key.
> 3. **Forward-Secret Symmetric Ratchet & 60s Pair Gate:** Paired sessions maintain independent directional `TX` and `RX` chain keys (`Chatter2-L2H` / `Chatter2-H2L`) that advance every 32 packets via hardware `HMAC-SHA256`, with monotonic `txPersistedLimit` NVS stride tracking and a user-triggered 60-second window for `0xA0` beacons and `0xA1` pairing requests.

| Layer | Primitive / Mechanism | Library / Hardware |
| :--- | :--- | :--- |
| **Entropy (TRNG)** | `bootloader_random_enable()` + `esp_fill_random()` under `ADC1` mutex | ESP32 Hardware RNG (safe with Wi-Fi/BT off) |
| **Device Identity** | Long-term **Ed25519** keypair generated on first boot, stored in NVS | `rweather/Crypto` (`Ed25519`) + ESP-IDF NVS |
| **Key Agreement** | 3-step **Ed25519-signed X25519** ECDH + **6-digit SAS** visual check | `rweather/Crypto` (`Curve25519`) + `SasDialog` |
| **Key Derivation** | **HMAC-SHA256** (HKDF) over ECDH secret, sorted UIDs, and both nonces | ESP32 Hardware SHA-256 (`mbedtls`) |
| **Packet AEAD** | **ChaCha20-Poly1305** (256-bit key, 96-bit hybrid nonce, 128-bit tag) | `rweather/Crypto` (`ChaChaPoly`) |
| **Replay Defence** | Monotonic 32-bit `msgCounter` bound in `AAD`, persisted in NVS (32-step stride) | `PeerKeyStore` + `ChatterCrypto` |
| **At-Rest Storage** | Per-peer **LittleFS** logs (`/chats/<uid>.bin`) encrypted with derived key | `EncryptedChatStore` + `LittleFS` |

### On-Air LoRa Frame Demultiplexing (Byte `0`)

| Byte `0` | Packet Type | Size | Handler |
| :---: | :--- | :---: | :--- |
| `0xA0` | Signed Discovery Beacon | 125 B | `DiscoveryBeacon` (on-demand scan/broadcast) |
| `0xA1`–`0xA4` | Pairing Handshake (`HELLO`, `ACK`, `CONFIRM`, `ABORT`) | 161 B | `PairingManager` |
| `0xB1` | Encrypted Chat Frame (`0x01` `DATA_CHUNK`, `0x02` `CHUNK_ACK`) | 56–255 B | `ChatterCrypto` -> `ReliableTransport` |

* **Chunking & ACKs:** Messages up to **796 bytes** are split into 1–4 chunks (199 bytes plaintext each). Every chunk and ACK is independently sealed with a fresh `msgCounter` and hardware-TRNG nonce so retries never collide with replay protection.
* **CAD Listen-Before-Talk:** Before transmitting on **868 MHz**, `transmitRaw()` executes LLCC68 hardware Channel Activity Detection (`scanChannel()`) with up to 5 jittered `vTaskDelay()` backoffs so Core 0 remains sleep-friendly while avoiding RF collisions.

---

## 3. Power Management & Battery Optimisations

1. **Automatic DFS + Tickless Light Sleep (`sdkconfig.defaults`):** Scales between **40 MHz** and **240 MHz** automatically and enters light sleep when both cores block on queues, waking on LLCC68 `DIO1` (`GPIO_INTR_HIGH_LEVEL`). Bluetooth is compiled out (`CONFIG_BT_ENABLED=n`).
2. **Race-to-Sleep Crypto Boost:** `CryptoBoostGuard` acquires `ESP_PM_CPU_FREQ_MAX` for `Ed25519` and `X25519` operations (~15 ms at 240 MHz vs ~45 ms at 80 MHz, cutting energy per handshake by ~40%), then immediately drops back down.
3. **Minimal UI Refresh:** LVGL runs with `LV_USE_ANIMATION 0`, a **160x20** partial draw buffer, and dynamic sleep timeouts computed from `lv_timer_handler()` and `T9Keypad::msUntilCommit()`. After **15 seconds** of inactivity, the active-LOW backlight turns off and the ST7735 enters `SLPIN`.

---

## 4. PlatformIO Environments

| Environment | Command | Purpose |
| :--- | :--- | :--- |
| **`pin_test`** | `pio run -e pin_test -t upload` | Bench verification of ST7735 TFT, active-LOW backlight, LLCC68 SPI + CAD, live 16-bit `74HC165` button bit positions, Battery ADC1, and Piezo chirp |
| **`range_test`** | `pio run -e range_test -t upload` | 868 MHz encrypted `ChaCha20-Poly1305` Ping-Pong field tester with CAD LBT, live bidirectional RSSI/SNR/RTT/Loss % on TFT, Serial SF7–SF11 & TX-power controls, and CSV telemetry logging |
| **`chatter2`** (default) | `pio run -e chatter2 -t upload` | Full dual-core E2EE firmware (hybrid `arduino, espidf`, LittleFS, DFS + light sleep) |

---

## 5. Project Structure

```text
chatter2-secure/
├── platformio.ini                   # Environments: chatter2 (hybrid) & pin_test (Arduino)
├── CMakeLists.txt                   # Root ESP-IDF project definition
├── sdkconfig.defaults               # DFS, tickless light sleep, HW SHA/AES, BT disabled
├── README.md                        # This architecture & implementation guide
├── REFERENCES.md                    # Upstream repos, datasheets, and protocol RFCs
├── include/
│   ├── AppEvents.h                  # Inter-core FreeRTOS queue structs (796 B max msg)
│   ├── BoardPins.h                  # ST7735, LLCC68, 74HC165, Battery ADC, Piezo pins
│   ├── PowerCryptoGuards.h          # 240 MHz PM lock RAII + ADC1-safe hardware TRNG
│   └── lv_conf.h                    # Partial refresh, animations disabled, dark theme
├── src/
│   ├── CMakeLists.txt               # ESP-IDF component source registration
│   ├── main.cpp                     # Power/DFS init, DIO1 wakeup, dual-core task pinning
│   ├── Hardware/
│   │   ├── DisplayAndKeypad.h       # LovyanGFX ST7735, SLPIN, 74HC165 shift-register
│   │   └── T9Keypad.h               # Multi-tap abc/ABC/123/punctuation handler
│   ├── Security/
│   │   ├── ChatterCrypto.h          # ChaCha20-Poly1305 AEAD + X25519 + HKDF-SHA256
│   │   ├── PeerKeyStore.h           # NVS identity & per-peer keys/counters
│   │   ├── PairingManager.h         # 3-step Ed25519 + X25519 handshake + 6-digit SAS
│   │   ├── DiscoveryBeacon.h        # Signed on-demand LoRa discovery beacon (0xA0)
│   │   └── ReliableTransport.h      # 4-chunk Stop-and-Wait ARQ + encrypted ACKs
│   ├── Storage/
│   │   └── EncryptedChatStore.h     # Mutex-guarded, ChaCha20-encrypted LittleFS logs
│   ├── Elements/
│   │   └── SasDialog.h              # Keypad-navigable 6-digit SAS modal on lv_layer_top
│   ├── UI/
│   │   └── ChatterAppUI.h           # Home (status bar, scan, peers) & Chat screens
│   └── Tasks/
│       ├── RadioCryptoTask.h        # Core 0: DIO1 ISR, CAD LBT, crypto, transport
│       └── UiPowerTask.h            # Core 1: Event-driven LVGL, T9, display sleep
└── tools/
    ├── pin_test/
    │   └── main.cpp                 # Standalone hardware pin & 74HC165 bit-map tester
    └── range_test/
        └── main.cpp                 # Encrypted 868 MHz Ping-Pong RSSI/SNR/PER field tester
```

---

## 6. Antigravity Implementation Workflow

1. **Step 1 — Verify Hardware Pins (`pin_test`):**
   * Flash `pio run -e pin_test -t upload && pio device monitor`.
   * Confirm RGB colour cycle on the ST7735, audible piezo chirp, and `LLCC68: OK (0)` + CAD scan output.
   * Press each of the 16 physical buttons and record the printed bit index (`0..15`).
   * Update `include/BoardPins.h` (if your Chatter 2.0 PCB revision differs) and map the recorded bit indices in `src/Hardware/DisplayAndKeypad.h` and `src/Hardware/T9Keypad.h`.
2. **Step 2 — Field-Test RF Link & Crypto (`range_test`):**
   * Flash `pio run -e range_test -t upload` onto two Chatter 2.0 boards.
   * Leave Device B in default **RX-Pong** mode; hold the wake button during boot on Device A (or send `t` over 115200 Serial) for **TX-Ping** mode.
   * Monitor bidirectional Local/Peer RSSI (dBm), SNR (dB), RTT (ms), and Packet Loss % on the TFT, or capture the Serial CSV (`mode,seq,sf,tx_dbm,local_rssi,local_snr,peer_rssi,peer_snr,rtt_ms`) while walking out in metres.
   * Tune live over Serial: `7`/`8`/`9`/`0`(SF10)/`1`(SF11) for Spreading Factor, `+`/`-` for TX power (+2 to +14 dBm), and `t`/`r` to swap modes.
3. **Step 3 — Build & Flash Main Firmware (`chatter2`):**
   * Run `pio run -e chatter2 -t upload`. *(Note: the first hybrid `arduino, espidf` build compiles ESP-IDF components from source and takes 2–4 minutes; incremental builds afterward are fast.)*
   * Verify both devices boot, generate their `Ed25519` keys via hardware TRNG, and show `ID:<4-hex>` in the top-left status bar.
4. **Step 4 — Pair & Test End-to-End Messaging:**
   * Press **Scan / Beacon** on Device A to broadcast a signed `0xA0` beacon; select the discovered peer on Device B to trigger the `Ed25519` + `X25519` handshake.
   * Confirm the identical **6-digit SAS** on both screens and select **Match**.
   * Send both short (<199 B) and multi-chunk (>200 B) messages; confirm `...` updates to `OK` on encrypted ACK receipt and history reloads from LittleFS after a power cycle.
5. **Suggested Next Tasks for Antigravity:**
   * Enumerate saved `p_*` keys in `PeerKeyStore` on boot so previously paired friends populate `ChatterAppUI` automatically without re-scanning.
   * Add a **Settings** screen to edit the device nickname (currently `Chatter-<UID4>`) and tune LoRa Spreading Factor (`SF7`–`SF11`).
   * Trigger a short piezo chirp via `BoardPins::PIEZO_PIN` on incoming encrypted messages and pairing prompts.

See `REFERENCES.md` for all upstream repositories, ESP-IDF documentation, LLCC68 datasheets, and IETF RFCs.
