# Web References & Upstream Documentation

## 1. CircuitMess Hardware & Original Firmware
* **CircuitMess Chatter 2.0 Firmware (Reference Repo):** https://github.com/CircuitMess/Chatter2-Firmware
* **CircuitMess Chatter 2.0 Hardware Library (Pinouts & Revisions):** https://github.com/CircuitMess/Chatter2-Library
* **CircuitOS Core Library:** https://github.com/CircuitMess/CircuitOS

## 2. ESP32 Silicon, Power Management & Hardware Crypto (ESP-IDF v4.4)
* **ESP-IDF Power Management (Automatic DFS & Tickless Light Sleep):** https://docs.espressif.com/projects/esp-idf/en/v4.4/esp32/api-reference/system/power_management.html
* **ESP-IDF Hardware RNG (`esp_fill_random` & `bootloader_random_enable` without Wi-Fi/BT):** https://docs.espressif.com/projects/esp-idf/en/v4.4/esp32/api-reference/system/random.html
* **ESP-IDF Non-Volatile Storage (NVS) API:** https://docs.espressif.com/projects/esp-idf/en/v4.4/esp32/api-reference/storage/nvs_flash.html
* **ESP32 Technical Reference Manual (AES, SHA, RSA, RNG, GPIO Wakeup):** https://www.espressif.com/sites/default/files/documentation/esp32_technical_reference_manual_en.pdf
* **PlatformIO ESP-IDF & Hybrid `arduino, espidf` Documentation:** https://docs.platformio.org/en/latest/frameworks/espidf.html

## 3. LoRa Transceiver (Semtech LLCC68) & RadioLib
* **Semtech LLCC68 Product Page & Datasheet (SF5-SF11, 255-byte FIFO, CAD):** https://www.semtech.com/products/wireless-rf/lora-connect/llcc68
* **RadioLib GitHub Repository:** https://github.com/jgromes/RadioLib
* **RadioLib API Documentation (LLCC68 / SX126x & `scanChannel()` CAD):** https://jgromes.github.io/RadioLib/
* **UK Ofcom IR 2030 Licence-Exempt Short Range Devices (868 MHz ISM Band):** https://www.ofcom.org.uk/spectrum/radio-equipment/uk-interface-requirements

## 4. Cryptography Libraries & Protocol RFCs
* **rweather/Crypto Library (`ChaChaPoly`, `Curve25519`, `Ed25519`):** https://github.com/rweather/arduinolibs
* **rweather/Crypto Documentation:** https://rweather.github.io/arduinolibs/crypto.html
* **RFC 8439 — ChaCha20 and Poly1305 for IETF Protocols:** https://datatracker.ietf.org/doc/html/rfc8439
* **RFC 7748 — Elliptic Curves for Security (X25519):** https://datatracker.ietf.org/doc/html/rfc7748
* **RFC 8032 — Edwards-Curve Digital Signature Algorithm (Ed25519):** https://datatracker.ietf.org/doc/html/rfc8032
* **RFC 5869 — HMAC-based Extract-and-Expand Key Derivation Function (HKDF):** https://datatracker.ietf.org/doc/html/rfc5869

## 5. Display, UI & Filesystem
* **LovyanGFX Display Driver (ST7735S):** https://github.com/lovyan03/LovyanGFX
* **LVGL v8.3 GitHub Repository:** https://github.com/lvgl/lvgl
* **LVGL v8.3 Documentation (Keypad Indev, Groups, Partial Refresh):** https://docs.lvgl.io/8.3/
* **LittleFS Design & Power-Loss Resilience:** https://github.com/littlefs-project/littlefs
