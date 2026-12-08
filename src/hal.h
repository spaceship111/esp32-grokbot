#pragma once
#include <Arduino.h>
#include <time.h>

// ---- I2C helpers (shared bus GPIO11/10) ----
void i2cInit();
bool i2cWrite(uint8_t addr, uint8_t reg, uint8_t val);
bool i2cWriteBuf(uint8_t addr, uint8_t reg, const uint8_t *buf, size_t n);
bool i2cRead(uint8_t addr, uint8_t reg, uint8_t *buf, size_t n);
bool i2cProbe(uint8_t addr);

// ---- LCD (ST77916 QSPI) ----
bool lcdInit();
void lcdDrawBitmap(int x1, int y1, int x2, int y2, const uint16_t *pixels);
void lcdSleep(bool sleep);
void lcdBacklight(uint8_t percent);  // 0..100
void lcdMode9Smoke(uint32_t hold_ms);  // full-screen mode9 pattern before LVGL
#if SCREEN_AB_TEST
void lcdWriteMadctl(uint8_t madctl);
void lcdReinitPanel(bool useV2);  // RST + V1/V2 init + COLMOD; MADCTL left 0x00
#endif

// ---- Touch (CST816S) ----
bool touchInit();
bool touchRead(int16_t *x, int16_t *y);  // true while finger down

// ---- RTC (PCF85063) ----
bool rtcInit();
bool rtcRead(struct tm *t);
bool rtcWrite(const struct tm *t);

// ---- IMU (QMI8658) ----
bool imuInit();
bool imuReadAccel(int16_t *x_mg, int16_t *y_mg, int16_t *z_mg);
bool imuPickupDetected();  // compares with previous sample

// ---- Battery gauge (BQ27220) ----
struct BatteryInfo {
  bool ok;
  int soc;         // %
  int millivolts;
  int milliamps;   // negative = discharging
};
BatteryInfo batteryRead();
