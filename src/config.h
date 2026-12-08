#pragma once
#ifndef SCREEN_AB_TEST
#define SCREEN_AB_TEST 0
#endif
// Board pins: Waveshare ESP32-S3-Touch-LCD-1.85B
// Source: docs.waveshare.com/ESP32-S3-Touch-LCD-1.85B (GPIO table) and
// xiaozhi-esp32 main/boards/waveshare/esp32-s3-touch-lcd-1.85b/config.h
#include <Arduino.h>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#warning "include/secrets.h missing - copy from secrets.h.example"
#endif
#ifndef DEVICE_TOKEN
#define DEVICE_TOKEN "CHANGEME"
#endif
#ifndef DEVICE_ID
#define DEVICE_ID "pocket-001"
#endif
#ifndef WORKER_BASE_URL
#define WORKER_BASE_URL "https://YOUR_WORKER.example.workers.dev"
#endif
#ifndef DEFAULT_BOT
#define DEFAULT_BOT "pocket"
#endif
#ifndef POCKET_GROK_VERSION
#define POCKET_GROK_VERSION "dev"
#endif
// Spoken address for bots (X-Owner-Name). Set OWNER_FIRST_NAME in secrets.h.
// Empty means the badge does not send a personal name.
#ifndef OWNER_FIRST_NAME
#define OWNER_FIRST_NAME ""
#endif
// POSIX TZ for the on-device clock. Override in secrets.h.
#ifndef POCKET_TZ
#define POCKET_TZ "UTC0"
#endif

// LCD ST77916 (QSPI)
#define PIN_LCD_PCLK 40
#define PIN_LCD_CS 21
#define PIN_LCD_D0 46
#define PIN_LCD_D1 45
#define PIN_LCD_D2 42
#define PIN_LCD_D3 41
#define PIN_LCD_RST 3
#define PIN_LCD_BL 5
#define LCD_W 360
#define LCD_H 360

// Shared I2C bus
#define PIN_I2C_SDA 11
#define PIN_I2C_SCL 10
#define PIN_TP_RST 1
#define PIN_TP_INT 4
#define PIN_RTC_INT 6

#define I2C_ADDR_TOUCH 0x15
#define I2C_ADDR_IMU 0x6B
#define I2C_ADDR_RTC 0x51
#define I2C_ADDR_GAUGE 0x55
#define I2C_ADDR_ES8311 0x18  // Waveshare lists 0x30 = 8-bit form
#define I2C_ADDR_ES7210 0x40  // Waveshare lists 0x80 = 8-bit form

// Audio I2S (shared by ES8311 out and ES7210 in)
#define PIN_I2S_MCLK 2
#define PIN_I2S_BCLK 48
#define PIN_I2S_WS 38
#define PIN_I2S_DIN 39   // from ES7210 (mics)
#define PIN_I2S_DOUT 47  // to ES8311 (speaker)
#define PIN_PA_EN 9

#define PIN_BOOT 0  // active low, push-to-talk

// Behaviour
#define SAMPLE_RATE 16000
#define MAX_RECORD_SEC 30
#define MAILBOX_POLL_MS 4000
#define SCREEN_DIM_MS 20000
#define SCREEN_OFF_MS 45000
#define WIFI_IDLE_OFF_MS 90000      // Wi-Fi off after this long without activity (mailbox poll stops)
#define LOCK_IDLE_MIN_DEFAULT 120   // require passphrase after this many idle minutes
#define PICKUP_THRESHOLD_MG 250     // accel change that counts as "picked up"
#define SETUP_AP_PREFIX "PocketGrok-"
#define MAX_SAVED_NETWORKS 5
