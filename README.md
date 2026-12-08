# pocket-grok firmware v1 (ESP32-S3)

PlatformIO / Arduino firmware for the **Waveshare ESP32-S3-Touch-LCD-1.85B** pocket push-to-talk device.
Talks to a Cloudflare Worker you deploy yourself. Put the real origin in gitignored `include/secrets.h` (`WORKER_BASE_URL`). The committed placeholder is `https://YOUR_WORKER.example.workers.dev`.

> **Status (2026-10-14):** v1 compiles (`pio run` OK: RAM 15.3% / 50 KB static, Flash 24.1% / 1.58 MB of 6.25 MB app slot).
> **Nothing has run on the board yet** (it hasn't arrived). Every hardware driver below is written from datasheets,
> the Waveshare GPIO table and the xiaozhi-esp32 board files, and needs a bench test.

## What v1 does
| Area | Feature | Code |
|---|---|---|
| Talk | Hold BOOT → ES7210 mics recorded at 16 kHz mono (max 30 s) → release → WAV `POST /v1/utterance` (`Bearer DEVICE_TOKEN`, `X-Device-Id`, `X-Bot`, optional `?lang=`) | `audio.cpp`, `main.cpp` |
| Replies | Polls `GET /v1/mailbox/:id?tts=1` (2.5 s while waiting, 4 s otherwise), downloads the reply audio, plays it through ES8311 + PA; WAV (22.05 kHz from the Worker) or MP3 (libhelix) | `net.cpp`, `audio.cpp` |
| Screen | LVGL 8.3 on ST77916 QSPI (own `spi_master` driver), CST816S touch. Bot avatar in its palette shape/colour with animated eyes and a status ring (idle / listening with mic level / thinking / speaking / error / happy). Bot name, battery %, unread badge, status, caption (CJK font) | `ui.cpp`, `hal.cpp`, `bots.h` |
| Gestures | Swipe ←/→ change bot · swipe ↑ recent replies · swipe ↓ unread · tap replay (or stop while speaking) · long-press settings · swipe back from lists | `ui.cpp` |
| Watch face | Time/date (RTC → system clock at boot; NTP → RTC when online). Swipe between Unread / Battery / Bot. Shown on wake (setting) | `ui.cpp`, `hal.cpp` |
| Wake & sleep | Dim at 20 s, sleep at 45 s idle (not while recording, speaking, sending, or waiting ≤3 min for a reply). Sleep = backlight off, LCD sleep, **Wi-Fi off**, ESP32 light sleep. Wakes on BOOT, touch, or pick-up (QMI8658 checked every 300 ms; its INT pins aren't wired to the ESP32) | `main.cpp` `sleepUntilWake()` |
| Wi-Fi | No Wi-Fi in the code. First boot (or Settings → Wi-Fi setup) starts hotspot `PocketGrok-XXXX` with a random 8-digit WPA2 password and QR code on screen; captive page at 192.168.4.1 lists networks, saves up to 5 in NVS, forget button. Joins the strongest saved network in range | `net.cpp` |
| Lock | Passphrase needed on first use of the day or after the idle limit (setting, default 120 min). Lock screen: amber "Say your passphrase", dimmed avatar with narrow scanning eyes and pulsing amber ring. Hold BOOT and speak → `POST /v1/unlock`. Optional PIN pad if the Worker has `UNLOCK_PIN`. If the Worker has no `PASSPHRASE`, the lock switches itself off | `main.cpp`, `ui.cpp` |
| TLS | `setCACert()` with pinned roots (ISRG X1/X2, GTS R1/R4, SSL.com 2022 RSA/ECC); no `setInsecure()` | `ca_bundle.h` |
| Settings | Wi-Fi setup · STT language (auto/en/zh/yue/es/fr/ja/ko) · volume · lock idle (15–480 min) · watch on wake · lock now · version | `main.cpp` |

## Needs hardware testing (in rough order)
1. **LCD**: QSPI driver (opcodes 0x02/0x32, RAMWR→RAMWRC chunking), panel-revision read (reg 0x04 picks init table v1/v2), colour byte order (`LV_COLOR_16_SWAP 1`), orientation. 40 MHz clock (xiaozhi uses 80).
2. **Touch** coordinates/orientation, gestures feel; touch-INT wake from light sleep (might wake instantly if INT idles low).
3. **Audio**: ES8311/ES7210 register init (I2C 0x18/0x40), mic gain (`MIC_GAIN` + reg 0x43/0x44), speaker volume, L/R mic channel order, PA pin 9.
4. **IMU** pick-up threshold (`PICKUP_THRESHOLD_MG` 250 mg) and false wakes; **RTC** read/write; **BQ27220** SOC/current registers and "charging" sign.
5. **Battery**: light-sleep current, Wi-Fi reconnect time after wake (scan + join ≈ 2–5 s expected).
6. **TLS** handshake with the pinned bundle (heap use with 6 roots), upload of a 30 s clip (~960 KB).
7. Captive portal on iPhone/Android (auto-open), QR join.
8. PWR button is hardware power only (per Waveshare) – no firmware function.

## Setup

Clone this folder anywhere. Use PlatformIO IDE or `pio` on `PATH`. If PlatformIO Core is not in the default user directory, set `PLATFORMIO_CORE_DIR` (PowerShell example: `$env:PLATFORMIO_CORE_DIR = "$env:USERPROFILE\.platformio"`).

1. Copy `include/secrets.h.example` to `include/secrets.h` and set `DEVICE_TOKEN`, `DEVICE_ID`, `WORKER_BASE_URL`, and `DEFAULT_BOT`. `secrets.h` is gitignored. Do not put Wi-Fi SSIDs or passwords in source; the badge asks for them on its setup hotspot and stores them in NVS.
2. Optional in `secrets.h`: `OWNER_FIRST_NAME` (sent as `X-Owner-Name`; omit it to send no personal name) and `POCKET_TZ` (POSIX zone for the clock). Without `secrets.h`, the clock falls back to `UTC0`.
3. Open the folder in VS Code (PlatformIO IDE), **Build**, plug the board in by USB-C, **Upload**, then **Monitor** (115200). Flash helpers are in `FLASH.md` (`POCKET_FLASH_OUT`, `POCKET_COM`).
4. First boot shows the Wi-Fi setup screen. Join the hotspot from your phone (scan the QR). The hotspot password is a new random 8-digit code shown on the badge, not a value in this repo. Then pick your network.
5. Android companion (`bluetooth/android-app`): set `WORKER_BASE_URL=https://YOUR_WORKER.example.workers.dev` in gitignored `local.properties` (use your real origin), or pass `-PWORKER_BASE_URL=...`. The committed Gradle default is the same placeholder.

Replace the `example-*` ids in `src/bots.h` with the keys in your Worker's `BOT_WEBHOOKS`. `pocket` and `meeting` are special-cased by the firmware.

Libraries (auto-installed): `lvgl/lvgl@~8.3.11`, `bblanchon/ArduinoJson@^7.2`, `pschatzmann/arduino-libhelix@v0.8.6`.

## Notes / limits
- Saved Wi‑Fi passwords sit in NVS unencrypted (NVS/flash encryption not enabled in v1).
- `DEVICE_TOKEN` is compiled in from `secrets.h` (gitignored).
- Caption font covers ASCII + common CJK (SimSun 16); Japanese kana and Korean won't render on screen yet (audio is fine).
- `bots.h` ids must match the bot keys in the Worker's `BOT_WEBHOOKS`; unknown bots show "Bot not connected". The committed roster uses `example-*` placeholders except `pocket` and `meeting`.
