// Low-level drivers for the Waveshare ESP32-S3-Touch-LCD-1.85B.
// Register maps from the chip datasheets; LCD init sequence from xiaozhi-esp32 (MIT).
// All of this is UNTESTED ON HARDWARE (board not yet delivered).
#include "hal.h"
#include <string.h>
#include "config.h"
#include <Wire.h>
#include <driver/spi_master.h>
#include <driver/ledc.h>
#include <esp_heap_caps.h>

// ===================== I2C =====================
static SemaphoreHandle_t i2cMutex;

void i2cInit() {
  if (!i2cMutex) i2cMutex = xSemaphoreCreateMutex();
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL, 400000);
}

bool i2cWriteBuf(uint8_t addr, uint8_t reg, const uint8_t *buf, size_t n) {
  xSemaphoreTake(i2cMutex, portMAX_DELAY);
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (n) Wire.write(buf, n);
  bool ok = Wire.endTransmission() == 0;
  xSemaphoreGive(i2cMutex);
  return ok;
}

bool i2cWrite(uint8_t addr, uint8_t reg, uint8_t val) { return i2cWriteBuf(addr, reg, &val, 1); }

bool i2cRead(uint8_t addr, uint8_t reg, uint8_t *buf, size_t n) {
  xSemaphoreTake(i2cMutex, portMAX_DELAY);
  Wire.beginTransmission(addr);
  Wire.write(reg);
  bool ok = Wire.endTransmission(false) == 0;
  if (ok) {
    ok = Wire.requestFrom((int)addr, (int)n) == (int)n;
    for (size_t i = 0; ok && i < n; i++) buf[i] = Wire.read();
  }
  xSemaphoreGive(i2cMutex);
  return ok;
}

bool i2cProbe(uint8_t addr) {
  xSemaphoreTake(i2cMutex, portMAX_DELAY);
  Wire.beginTransmission(addr);
  bool ok = Wire.endTransmission() == 0;
  xSemaphoreGive(i2cMutex);
  return ok;
}

// ===================== LCD: ST77916 QSPI (raw SPI + Waveshare init/ID path) =====================
// Arduino-ESP32 2.x esp_lcd lacks quad_mode; use SPI_TRANS_MODE_QIO with Waveshare tables.
#include "esp_lcd_st77916.h"
#include "waveshare_vendor_init.h"

static spi_device_handle_t lcdDev = nullptr;
static const int LCD_MAX_TRANSFER = LCD_W * 40 * 2;
static uint16_t *lcdBounce = nullptr;
static uint8_t lcdVcom = 0x28;
static size_t lcdBouncePx = 0;

static bool lcdEnsureBounce() {
  if (lcdBounce) return true;
  lcdBouncePx = (size_t)LCD_W * 40;
  lcdBounce = (uint16_t *)heap_caps_malloc(lcdBouncePx * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  return lcdBounce != nullptr;
}

// 32-bit QSPI command word: opcode in [31:24], LCD reg in [15:8] (Waveshare/esp_lcd packing).
static void lcdCmd(uint8_t lcd_reg, const void *data, size_t len) {
  // Proven wire format: 8-bit opcode 0x02 + 24-bit addr (reg<<8) == Waveshare 0x02|reg<<8.
  spi_transaction_t t = {};
  t.cmd = 0x02;
  t.addr = ((uint32_t)lcd_reg) << 8;
  t.length = len * 8;
  t.tx_buffer = len ? data : nullptr;
  spi_device_polling_transmit(lcdDev, &t);
}

static bool lcdReadId(uint8_t out[4]) {
  spi_transaction_ext_t te = {};
  te.base.flags = SPI_TRANS_VARIABLE_DUMMY;
  te.base.cmd = 0x0B;
  te.base.addr = 0x04 << 8;
  te.base.rxlength = 32;
  te.base.length = 0;
  te.base.rx_buffer = out;
  te.dummy_bits = 8;  // yields 02 7f 7f 00 (= Waveshare V2 00 02 7f 7f rotated)
  memset(out, 0, 4);
  return spi_device_polling_transmit(lcdDev, (spi_transaction_t *)&te) == ESP_OK;
}

static void lcdRunVendorInit(const st77916_lcd_init_cmd_t *cmds, size_t n) {
  for (size_t i = 0; i < n; i++) {
    lcdCmd((uint8_t)cmds[i].cmd, cmds[i].data, cmds[i].data_bytes);
    if (cmds[i].delay_ms) delay(cmds[i].delay_ms);
  }
}

static void backlightInit() {
  ledc_timer_config_t tc = {};
  tc.speed_mode = LEDC_LOW_SPEED_MODE;
  tc.duty_resolution = LEDC_TIMER_10_BIT;
  tc.timer_num = LEDC_TIMER_1;
  tc.freq_hz = 20000;
  tc.clk_cfg = LEDC_AUTO_CLK;
  ledc_timer_config(&tc);
  ledc_channel_config_t cc = {};
  cc.gpio_num = PIN_LCD_BL;
  cc.speed_mode = LEDC_LOW_SPEED_MODE;
  cc.channel = LEDC_CHANNEL_1;
  cc.timer_sel = LEDC_TIMER_1;
  cc.duty = 0;
  ledc_channel_config(&cc);
}

void lcdBacklight(uint8_t percent) {
  if (percent > 100) percent = 100;
  ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, (1023 * percent) / 100);
  ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1);
}

static bool lcdAddDevice(uint32_t hz) {
  if (lcdDev) {
    spi_bus_remove_device(lcdDev);
    lcdDev = nullptr;
  }
  spi_device_interface_config_t dev = {};
  dev.command_bits = 8;
  dev.address_bits = 24;
  dev.mode = 0;
  dev.clock_speed_hz = (int)hz;
  dev.spics_io_num = PIN_LCD_CS;
  dev.queue_size = 4;
  dev.flags = SPI_DEVICE_HALFDUPLEX;
  return spi_bus_add_device(SPI2_HOST, &dev, &lcdDev) == ESP_OK;
}

bool lcdInit() {
  backlightInit();
  pinMode(PIN_LCD_RST, OUTPUT);
  digitalWrite(PIN_LCD_RST, LOW);
  delay(10);
  digitalWrite(PIN_LCD_RST, HIGH);
  delay(50);

  spi_bus_config_t bus = {};
  bus.data0_io_num = PIN_LCD_D0;
  bus.data1_io_num = PIN_LCD_D1;
  bus.sclk_io_num = PIN_LCD_PCLK;
  bus.data2_io_num = PIN_LCD_D2;
  bus.data3_io_num = PIN_LCD_D3;
  bus.max_transfer_sz = LCD_MAX_TRANSFER;
  bus.flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_QUAD;
  if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) return false;

  // Waveshare: ID at 5 MHz, then full-speed IO.
  if (!lcdAddDevice(5 * 1000 * 1000)) return false;
  uint8_t id[4] = {0};
  bool id_ok = lcdReadId(id);
  log_i("ST77916 reg04: %02x %02x %02x %02x (ok=%d)", id[0], id[1], id[2], id[3], (int)id_ok);

  const st77916_lcd_init_cmd_t *init_cmds = WAVESHARE_ST77916_INIT_V1;
  size_t init_size = WAVESHARE_ST77916_INIT_V1_SIZE;
  const char *which = "V1-fallback";
  // Waveshare: 00 7F 7F 7F -> V1, 00 02 7F 7F -> V2. Our 8-dummy read was rotated one byte.
  bool is_v1 = (id[0] == 0x00 && id[1] == 0x7F && id[2] == 0x7F && id[3] == 0x7F) ||
               (id[0] == 0x7F && id[1] == 0x7F && id[2] == 0x7F);
  bool is_v2 = (id[0] == 0x00 && id[1] == 0x02 && id[2] == 0x7F && id[3] == 0x7F) ||
               (id[0] == 0x02 && id[1] == 0x7F && id[2] == 0x7F);  // rotated
  if (is_v1) {
    which = "V1";
  } else if (is_v2) {
    init_cmds = WAVESHARE_ST77916_INIT_V2;
    init_size = WAVESHARE_ST77916_INIT_V2_SIZE;
    which = "V2";
  }
  log_i("ST77916 using Waveshare init %s (%u cmds)", which, (unsigned)init_size);

  #ifndef LCD_QSPI_HZ
#define LCD_QSPI_HZ (20 * 1000 * 1000)
#endif
  if (!lcdAddDevice(LCD_QSPI_HZ)) return false;
  lcdRunVendorInit(init_cmds, init_size);

  // TE experiment: panel TE pin is GPIO18 on this board; leave it high-Z and force TEOFF.
  pinMode(18, INPUT);
  lcdCmd(0x34, nullptr, 0);  // TEOFF (overrides any TEON in vendor table)
  // V2 enables INVON (0x21); faint purple grid on black — try INVOFF.
  lcdCmd(0x20, nullptr, 0);  // INVOFF

  // Waveshare panel_config uses RGB element order (MADCTL bit clear).
  uint8_t madctl = 0x00, colmod = 0x55;
  lcdCmd(0x36, &madctl, 1);
  lcdCmd(0x3A, &colmod, 1);
  lcdCmd(0x29, nullptr, 0);

  lcdVcom = 0x28; Serial.printf("lcdInit WS-init+8+24 init=%s id=%02x%02x%02x%02x BE-swap clk=%uHz VCOM=0x%02X TEOFF INVOFF swInvert pureBlackBg\n", which, id[0], id[1], id[2], id[3], (unsigned)LCD_QSPI_HZ, lcdVcom);

#if !SCREEN_AB_TEST
  {
    static uint16_t block[LCD_W * 40];
    for (int i = 0; i < LCD_W * 40; i++) block[i] = 0x0000;  // black
    uint32_t t0 = millis();
    for (int y = 0; y < LCD_H; y += 40) {
      int rows = (LCD_H - y) < 40 ? (LCD_H - y) : 40;
      lcdDrawBitmap(0, y, LCD_W - 1, y + rows - 1, block);
    }
    log_i("lcd GRAM black clear %u ms @%u Hz", (unsigned)(millis() - t0), (unsigned)LCD_QSPI_HZ);
  }
#endif
  lcdBacklight(80);
  return true;
}

void lcdWriteMadctl(uint8_t madctl) { lcdCmd(0x36, &madctl, 1); }

void lcdSetVcom(uint8_t v) {
  lcdVcom = v;
  lcdCmd(0xDD, &v, 1);
  lcdCmd(0xDE, &v, 1);
  Serial.printf("lcd VCOM=0x%02X\n", v);
}

uint8_t lcdGetVcom() { return lcdVcom; }

uint8_t lcdCycleVcom() {
  // Stripe-tuning ladder (lower was better from 0x4F -> 0x35).
  static const uint8_t steps[] = {0x28, 0x20, 0x18, 0x12, 0x0C, 0x35, 0x4F};
  int i = 0;
  for (; i < (int)(sizeof steps); i++) if (steps[i] == lcdVcom) break;
  i = (i + 1) % (int)(sizeof steps);
  lcdSetVcom(steps[i]);
  return lcdVcom;
}


void lcdReinitPanel(bool useV2) {
  digitalWrite(PIN_LCD_RST, LOW);
  delay(10);
  digitalWrite(PIN_LCD_RST, HIGH);
  delay(50);
  const st77916_lcd_init_cmd_t *cmds = useV2 ? WAVESHARE_ST77916_INIT_V2 : WAVESHARE_ST77916_INIT_V1;
  size_t n = useV2 ? WAVESHARE_ST77916_INIT_V2_SIZE : WAVESHARE_ST77916_INIT_V1_SIZE;
  lcdRunVendorInit(cmds, n);
  uint8_t madctl = 0x00, colmod = 0x55;
  lcdCmd(0x36, &madctl, 1);
  lcdCmd(0x3A, &colmod, 1);
  lcdCmd(0x29, nullptr, 0);
}

#if !SCREEN_AB_TEST
void lcdMode9Smoke(uint32_t) {
  Serial.println("lcdMode9Smoke: skipped");
}
#endif

void lcdDrawBitmap(int x1, int y1, int x2, int y2, const uint16_t *pixels) {
  if (x2 < x1 || y2 < y1 || !pixels || !lcdDev) return;
  if (!lcdEnsureBounce()) return;

  const int w = x2 - x1 + 1;
  int y = y1;
  int rows_left = y2 - y1 + 1;
  const uint16_t *src = pixels;

  // Full-width / row-aligned bursts (hChunk80 did not clear stripes; restore).
  while (rows_left > 0) {
    size_t max_rows = lcdBouncePx / (size_t)w;
    if (max_rows < 1) max_rows = 1;
    size_t rows = (size_t)rows_left < max_rows ? (size_t)rows_left : max_rows;
    while (rows > 1 && ((rows * (size_t)w) & 3) != 0) rows--;
    size_t n = rows * (size_t)w;

    for (size_t i = 0; i < n; i++) {
      uint16_t c = src[i];
      c ^= 0xFFFF;  // SW invert: panel needs INVOFF (INVON caused stripes) but is natively inverted
      lcdBounce[i] = (uint16_t)((c << 8) | (c >> 8));
    }

    int y2c = y + (int)rows - 1;
    uint8_t ca[4] = {(uint8_t)(x1 >> 8), (uint8_t)x1, (uint8_t)(x2 >> 8), (uint8_t)x2};
    uint8_t ra[4] = {(uint8_t)(y >> 8), (uint8_t)y, (uint8_t)(y2c >> 8), (uint8_t)y2c};
    lcdCmd(0x2A, ca, 4);
    lcdCmd(0x2B, ra, 4);

    spi_transaction_t tr = {};
    tr.flags = SPI_TRANS_MODE_QIO;
    tr.cmd = 0x32;
    tr.addr = (uint32_t)(0x2C << 8);
    tr.length = n * 2 * 8;
    tr.tx_buffer = lcdBounce;
    spi_device_polling_transmit(lcdDev, &tr);

    src += n;
    y += (int)rows;
    rows_left -= (int)rows;
  }
}

void lcdSleep(bool sleep) {
  if (sleep) {
    lcdCmd(0x28, nullptr, 0);
    lcdCmd(0x10, nullptr, 0);
  } else {
    lcdCmd(0x11, nullptr, 0);
    delay(120);
    lcdCmd(0x29, nullptr, 0);
  }
}

bool touchInit() {
  pinMode(PIN_TP_RST, OUTPUT);
  digitalWrite(PIN_TP_RST, LOW);
  delay(10);
  digitalWrite(PIN_TP_RST, HIGH);
  delay(60);
  pinMode(PIN_TP_INT, INPUT_PULLUP);
  // 0xFE DisAutoSleep = 1 so the INT line keeps working while we light-sleep.
  i2cWrite(I2C_ADDR_TOUCH, 0xFE, 0x01);
  uint8_t chip = 0;
  bool ok = i2cRead(I2C_ADDR_TOUCH, 0xA7, &chip, 1);
  log_i("CST816S chip id 0x%02x (%s)", chip, ok ? "ok" : "no ack");
  return ok;
}

static bool touchWasDown = false;

bool touchRead(int16_t *x, int16_t *y) {
  // CST816S (Waveshare): 0x01 GestureID, 0x02 FingerNum, 0x03 XH, 0x04 XL, 0x05 YH, 0x06 YL
  uint8_t b[6];
  if (!i2cRead(I2C_ADDR_TOUCH, 0x01, b, 6)) {
    touchWasDown = false;
    return false;
  }
  uint8_t fingers = b[1] & 0x0F;
  if (fingers == 0) {
    touchWasDown = false;
    return false;
  }
  int16_t rx = ((b[2] & 0x0F) << 8) | b[3];
  int16_t ry = ((b[4] & 0x0F) << 8) | b[5];
  if (!touchWasDown) {
    log_i("touch down raw=%d,%d fingers=%u gest=0x%02x", (int)rx, (int)ry, (unsigned)fingers, b[0]);
  }
  touchWasDown = true;
  *x = rx;
  *y = ry;
  if (*x >= LCD_W) *x = LCD_W - 1;
  if (*y >= LCD_H) *y = LCD_H - 1;
  if (*x < 0) *x = 0;
  if (*y < 0) *y = 0;
  return true;
}

// ===================== RTC: PCF85063 =====================
static uint8_t bcd2bin(uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); }
static uint8_t bin2bcd(uint8_t v) { return ((v / 10) << 4) | (v % 10); }

bool rtcInit() {
  // Control_1: normal mode, 24h, cap 7pF default
  return i2cWrite(I2C_ADDR_RTC, 0x00, 0x00);
}

bool rtcRead(struct tm *t) {
  uint8_t b[7];
  if (!i2cRead(I2C_ADDR_RTC, 0x04, b, 7)) return false;
  if (b[0] & 0x80) return false;  // OS flag: clock integrity not guaranteed (never set)
  t->tm_sec = bcd2bin(b[0] & 0x7F);
  t->tm_min = bcd2bin(b[1] & 0x7F);
  t->tm_hour = bcd2bin(b[2] & 0x3F);
  t->tm_mday = bcd2bin(b[3] & 0x3F);
  t->tm_wday = b[4] & 0x07;
  t->tm_mon = bcd2bin(b[5] & 0x1F) - 1;
  t->tm_year = bcd2bin(b[6]) + 100;
  t->tm_isdst = 0;
  return t->tm_year >= 124;  // sanity: 2024+
}

bool rtcWrite(const struct tm *t) {
  uint8_t b[7] = {bin2bcd(t->tm_sec), bin2bcd(t->tm_min), bin2bcd(t->tm_hour), bin2bcd(t->tm_mday),
                  (uint8_t)t->tm_wday, bin2bcd(t->tm_mon + 1), bin2bcd(t->tm_year % 100)};
  return i2cWriteBuf(I2C_ADDR_RTC, 0x04, b, 7);
}

// ===================== IMU: QMI8658 =====================
static bool imuOk = false;
static int16_t lastAx, lastAy, lastAz;
static bool haveLast = false;

bool imuInit() {
  uint8_t who = 0;
  i2cRead(I2C_ADDR_IMU, 0x00, &who, 1);
  if (who != 0x05) {
    log_w("QMI8658 WHO_AM_I=0x%02x (expected 0x05)", who);
    return false;
  }
  i2cWrite(I2C_ADDR_IMU, 0x02, 0x60);  // CTRL1: address auto-increment, little endian
  i2cWrite(I2C_ADDR_IMU, 0x03, 0x1C);  // CTRL2: accel +-4g, low ODR (~31 Hz) to save power
  i2cWrite(I2C_ADDR_IMU, 0x08, 0x01);  // CTRL7: accel only, gyro off
  imuOk = true;
  return true;
}

bool imuReadAccel(int16_t *x, int16_t *y, int16_t *z) {
  if (!imuOk) return false;
  uint8_t b[6];
  if (!i2cRead(I2C_ADDR_IMU, 0x35, b, 6)) return false;
  // +-4g => 8192 LSB/g
  *x = (int16_t)(b[0] | (b[1] << 8)) * 1000 / 8192;
  *y = (int16_t)(b[2] | (b[3] << 8)) * 1000 / 8192;
  *z = (int16_t)(b[4] | (b[5] << 8)) * 1000 / 8192;
  return true;
}

bool imuPickupDetected() {
  int16_t x, y, z;
  if (!imuReadAccel(&x, &y, &z)) return false;
  bool moved = false;
  if (haveLast) {
    int d = abs(x - lastAx) + abs(y - lastAy) + abs(z - lastAz);
    moved = d > PICKUP_THRESHOLD_MG;
  }
  lastAx = x; lastAy = y; lastAz = z; haveLast = true;
  return moved;
}

// ===================== Battery: BQ27220 =====================
BatteryInfo batteryRead() {
  BatteryInfo bi = {false, -1, 0, 0};
  uint8_t b[2];
  if (i2cRead(I2C_ADDR_GAUGE, 0x2C, b, 2)) { bi.soc = b[0] | (b[1] << 8); bi.ok = true; }
  if (i2cRead(I2C_ADDR_GAUGE, 0x08, b, 2)) bi.millivolts = b[0] | (b[1] << 8);
  if (i2cRead(I2C_ADDR_GAUGE, 0x0C, b, 2)) bi.milliamps = (int16_t)(b[0] | (b[1] << 8));
  if (bi.soc > 100) bi.soc = 100;
  return bi;
}
