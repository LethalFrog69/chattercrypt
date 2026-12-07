# Security Model & Hardening Guide

**ChatterCrypt (`chattercrypt`)** is a hobbyist end-to-end encrypted (E2EE) LoRa messenger for the CircuitMess Chatter 2.0 (ESP32-WROOM-32 + SX1262/LLCC68). This document describes what the firmware protects against, its known design trade-offs, and how to enable hardware-level Flash Encryption and Secure Boot V2 if you deploy devices outside a hobbyist setting.

---

## 1. Threat Model

| Adversary | Mitigated? | Notes |
|---|---|---|
| **Passive / Active 868 MHz RF Attacker** | **Yes** | Frames are ChaCha20-Poly1305 authenticated with full header AAD, monotonic replay counters, and a committed Ed25519+X25519 SAS pairing handshake. |
| **Brief Physical Access (Locked Device)** | **Yes** | Radio traffic is ignored while locked, RAM keys are zeroised on lock (`mbedtls_platform_zeroize`), and persistent NVS PIN back-off throttles guessing. |
| **Physical Flash Dump / Evil-Maid (`esptool`)** | **Optional** (off by default) | Default hobbyist builds leave ESP32 Flash Encryption and Secure Boot V2 disabled so boards remain freely re-flashable over USB. See Section 4 to enable them. |

---

## 2. Implemented Protections

- **Boot-Seeded Entropy (`PowerCryptoGuards`):** Early at boot (before ADC1 battery polling or display/radio init), `bootloader_random_enable()` seeds an `mbedtls_ctr_drbg` instance with 64 bytes of SAR ADC noise under `_rngMutex`, then permanently disables `bootloader_random`.
- **PIN-Wrapped Master DEK & Persistent Back-off (`PeerKeyStore`):**
  - A 6–15 digit PIN + 16-byte random salt derives a short-lived 256-bit KEK via `PBKDF2-HMAC-SHA256` (`20,000` iterations).
  - The KEK unwraps a random 256-bit Master DEK (`dek_wrap` in NVS `chatter_id`) and is immediately zeroized; the Master DEK seals the Ed25519 identity key (`priv_enc`) and all per-peer `SealedPeerBlob` records (`chatter_peers`) with ChaCha20-Poly1305.
  - **Change PIN:** Verifying the current PIN atomically overwrites the single 76-byte `dek_wrap` NVS entry without touching peer records or chat logs (legacy `v1.0.0` devices auto-migrate to `dek_wrap` on first unlock).
  - Wrong PIN attempts (on unlock or PIN change) increment `pin_fails` in NVS (`chatter_id`), enforcing exponential lockout (`5s`, `15s`, `30s`, `60s`, `120s`, `300s`) that persists across reboots.
- **Committed SAS Pairing (`PairingManager`):**
  - 4-message handshake (`PAIR_HELLO` → `PAIR_ACK` → `PAIR_REVEAL` → `PAIR_CONFIRM`): the initiator commits to `SHA256("Chatter2-Commit" || initiatorUid || responderUid || initiatorIdPub || eA_pub || nonceA)` in `PAIR_HELLO` before seeing the responder's ephemeral key, preventing active MITM SAS grinding.
  - Both sides compute `Chatter2-SAS-v2` over sorted UIDs, both Ed25519 identity keys, both nonces, and the X25519 shared secret (rejecting low-order all-zero secrets).
  - `PAIR_ABORT` frames are Ed25519-signed and verified.
  - Re-pairing silently refuses any UID whose pinned `ed25519Pub` key changed.
- **Authenticated Transport & Replay Defence (`ChatterCrypto`, `ReliableTransport`):**
  - Directional session keys (`Chatter2-L2H` / `Chatter2-H2L`) prevent reflection attacks.
  - Every frame uses ChaCha20-Poly1305 with the packed `PacketHeader` as AAD; failed tag checks zero the plaintext buffer.
  - Monotonic 32-bit `txCounter` values use a 32-packet forward stride (`txPersistedLimit`), while `rxCounter` is persisted immediately on every accepted packet so power loss cannot reopen a replay window.
  - Symmetric chain keys ratchet every 32 packets (`MAX_EPOCH_SKIP = 64` epochs / `2,048` packets).
- **Input & Identity Hardening (`DiscoveryBeacon`, `RadioCryptoTask`):**
  - Discovery and pairing are gated behind a user-triggered time window (`60/120/180 s`) with separate beacon and pairing Ed25519 verification rate limiters.
  - Incoming `senderUid` / `targetUid` values must be non-zero 48-bit values (`(uid >> 48) == 0`), preventing NVS key and LittleFS filename truncation collisions.
  - Beacon nicknames are verified first over raw wire bytes, then safely NUL-terminated and ASCII-sanitised; beacons for already-paired peers must match the pinned Ed25519 public key before updating the stored contact name.
- **Auto-Lock, Quick Lock & Release Hygiene:**
  - The LoRa transceiver remains in low-power `standby()` (with `DIO1` interrupts cleared) while locked, preventing locked-device RF wake battery drain.
  - Configurable inactivity auto-lock (`5m` default) and **Hold `R` (1.5 s)** quick lock zeroise `_ramKek`, identity keys, peer cache, pairing state, transport buffers, LittleFS storage key, and LVGL PIN/composer buffers via `mbedtls_platform_zeroize()`.
  - Release builds (`chatter2`, `CHATTER_DEBUG_CLI=0`) compile out the Serial CLI, boot banners, and all plaintext/SAS/RF logs (silent UART0).
  - Encrypted LittleFS chat logs (`/chats/<uid>.bin`) automatically compact once a peer file exceeds `24 KB`, retaining the latest `40` encrypted records.

---

## 3. Known Design Limitations

- **No DH Ratchet / Post-Compromise Security:** Symmetric chain keys advance every 32 packets (`HMAC-SHA256`), so compromising a current chain key exposes up to 31 prior packets in the current epoch and future packets until re-pairing.
- **Static LittleFS Storage Key:** `/chats/<uid>.bin` logs are encrypted with `HMAC-SHA256(myIdPriv, "Chatter2-LittleFS-v2")`; compromising the unlocked device or identity private key reveals stored chat history.
- **Unencrypted Metadata at Rest:** Peer nicknames (`n<12hex>`) and the paired peer index in NVS, as well as LittleFS filenames/sizes, are stored unencrypted.

---

## 4. Optional Production Hardening (Flash Encryption & Secure Boot V2)

> **Warning — Irreversible Hardware Changes:**  
> Enabling ESP32 **Flash Encryption** and **Secure Boot V2** burns **one-time programmable eFuses**.
> - **Release Flash Encryption** permanently disables USB serial flashing; future updates require OTA or an externally backed-up flash encryption key (in Development mode, UART re-flashing is limited to 3 times).
> - **Secure Boot V2** requires **ESP32 silicon rev3 (`v3.0+`)**; older Chatter 2.0 boards with `rev1.1` silicon only support Secure Boot V1 or Flash Encryption without Secure Boot V2.
> - **Losing your signing key or flash encryption key permanently bricks the device from future updates.**

If you want physical flash-dump resistance on dedicated production units:

1. **Add an `nvs_keys` partition** to `partitions.csv`:
   ```csv
   nvs,      data, nvs,      0x9000,   0x5000,
   nvs_keys, data, nvs_keys, 0xe000,   0x1000, encrypted
   otadata,  data, ota,      0xf000,   0x2000,
   app0,     app,  ota_0,    0x20000,  0x200000,
   spiffs,   data, spiffs,   0x220000, 0x1D0000,
   ```
2. **Enable Flash Encryption & NVS Encryption** in `sdkconfig.defaults` (or a dedicated `sdkconfig.release`):
   ```ini
   CONFIG_FLASH_ENCRYPTION_ENABLED=y
   CONFIG_FLASH_ENCRYPTION_MODE_RELEASE=y
   CONFIG_NVS_ENCRYPTION=y
   ```
   *(If your boards are ESP32 `rev3.0+` and you also want Secure Boot V2, add `CONFIG_ESP32_REV_MIN_3=y`, `CONFIG_SECURE_BOOT=y`, `CONFIG_SECURE_BOOT_V2_ENABLED=y`, and `CONFIG_SECURE_BOOT_SIGNING_KEY="secure_boot_signing_key.pem"`.)*
3. **Generate keys, back them up offline, and flash once** via `esptool.py` / `idf.py` following Espressif's *Flash Encryption* and *NVS Encryption* guides. On first boot, the ESP32 encrypts flash in place and seals NVS under the hardware-protected `nvs_keys` partition.
