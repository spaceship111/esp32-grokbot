// LCD A/B bring-up: cycle pixel endian / MADCTL / init table with a giant mode digit.
#if SCREEN_AB_TEST
#include "screen_ab_test.h"
#include "config.h"
#include "hal.h"
#include <Arduino.h>
#include <string.h>
#include <esp_heap_caps.h>

static constexpr int MODE_DWELL_MS = 4000;
static constexpr int DIGIT_SCALE = 28;  // 5x7 * 28 ~= 140x196

// 5x7 glyphs 0-9 (MSB left).
static const uint8_t FONT5X7[10][7] = {
  {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E},  // 0
  {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},  // 1
  {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F},  // 2
  {0x0E, 0x11, 0x01, 0x06, 0x01, 0x11, 0x0E},  // 3
  {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02},  // 4
  {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},  // 5
  {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E},  // 6
  {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},  // 7
  {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E},  // 8
  {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},  // 9
};

struct AbMode {
  int num;             // digit shown (1..)
  const char *name;
  bool useV2;
  uint8_t madctl;
  bool bePixels;       // true: emit byte-swapped RGB565 (LV_COLOR_16_SWAP=1 style)
  bool flushSwap;      // true: swap again in draw path
  uint16_t bgNative;   // RGB565 little-endian host value
  uint16_t fgNative;
};

// Host-native RGB565 (LE).
static constexpr uint16_t C_RED = 0xF800;
static constexpr uint16_t C_GRN = 0x07E0;
static constexpr uint16_t C_BLU = 0x001F;
static constexpr uint16_t C_WHT = 0xFFFF;
static constexpr uint16_t C_BLK = 0x0000;
static constexpr uint16_t C_YEL = 0xFFE0;
static constexpr uint16_t C_CYN = 0x07FF;
static constexpr uint16_t C_MAG = 0xF81F;

// Mode meanings match the parent brief (40 MHz QSPI always).
static const AbMode MODES[] = {
  // 1: SWAP=1 equiv, V1, no flush swap
  {1, "v1_be_noswap", false, 0x00, true, false, C_RED, C_WHT},
  // 2: SWAP=0 equiv, V1
  {2, "v1_le_noswap", false, 0x00, false, false, C_GRN, C_WHT},
  // 3: SWAP=1 + flush byte-swap
  {3, "v1_be_flushswap", false, 0x00, true, true, C_BLU, C_WHT},
  // 4: SWAP=0 + flush byte-swap
  {4, "v1_le_flushswap", false, 0x00, false, true, C_WHT, C_BLK},
  // 5: BGR (MADCTL bit3)
  {5, "v1_bgr_be", false, 0x08, true, false, C_BLK, C_YEL},
  // 6: V2 init (may blank)
  {6, "v2_be", true, 0x00, true, false, C_CYN, C_BLK},
  // 7: column mirror MX
  {7, "v1_mx_be", false, 0x40, true, false, C_MAG, C_WHT},
  // 8: MX|MY
  {8, "v1_mxmy_be", false, 0xC0, true, false, C_YEL, C_BLK},
  // 9: BGR + LE pixels
  {9, "v1_bgr_le", false, 0x08, false, false, C_BLU, C_YEL},
};
static constexpr int N_MODES = sizeof(MODES) / sizeof(MODES[0]);

static inline uint16_t bswap16(uint16_t v) { return (uint16_t)((v << 8) | (v >> 8)); }

static uint16_t wireColor(uint16_t native, bool bePixels) {
  return bePixels ? bswap16(native) : native;
}

static void fillFb(uint16_t *fb, uint16_t color) {
  for (int i = 0; i < LCD_W * LCD_H; i++) fb[i] = color;
}

static void drawDigit(uint16_t *fb, int digit, uint16_t fg, uint16_t bg) {
  if (digit < 0 || digit > 9) return;
  const int gw = 5 * DIGIT_SCALE;
  const int gh = 7 * DIGIT_SCALE;
  const int ox = (LCD_W - gw) / 2;
  const int oy = (LCD_H - gh) / 2;
  for (int row = 0; row < 7; row++) {
    uint8_t bits = FONT5X7[digit][row];
    for (int col = 0; col < 5; col++) {
      bool on = bits & (0x10 >> col);
      uint16_t c = on ? fg : bg;
      for (int dy = 0; dy < DIGIT_SCALE; dy++) {
        for (int dx = 0; dx < DIGIT_SCALE; dx++) {
          int x = ox + col * DIGIT_SCALE + dx;
          int y = oy + row * DIGIT_SCALE + dy;
          if ((unsigned)x < LCD_W && (unsigned)y < LCD_H) fb[y * LCD_W + x] = c;
        }
      }
    }
  }
  // Mode label bar at top: N thin ticks = mode number (backup if digit garbled)
  for (int i = 0; i < digit && i < 9; i++) {
    int x0 = 20 + i * 36;
    for (int y = 8; y < 28; y++)
      for (int x = x0; x < x0 + 24; x++)
        if ((unsigned)x < LCD_W) fb[y * LCD_W + x] = fg;
  }
}

static void present(uint16_t *fb, bool flushSwap) {
  if (!flushSwap) {
    lcdDrawBitmap(0, 0, LCD_W - 1, LCD_H - 1, fb);
    return;
  }
  // Swap into a line buffer so we don't mutate fb between modes incorrectly.
  static uint16_t line[LCD_W];
  for (int y = 0; y < LCD_H; y++) {
    const uint16_t *src = fb + y * LCD_W;
    for (int x = 0; x < LCD_W; x++) line[x] = bswap16(src[x]);
    lcdDrawBitmap(0, y, LCD_W - 1, y, line);
  }
}

static volatile uint32_t g_bootIrq = 0;
static void IRAM_ATTR bootIsrAb() { g_bootIrq++; }

static bool bootPressedEdge() {
  static bool held = false;
  static uint32_t edge = 0;
  static uint32_t seen = 0;
  uint32_t now = millis();
  bool down = digitalRead(PIN_BOOT) == LOW;
  uint32_t irqs = g_bootIrq;
  if (irqs != seen) seen = irqs;
  if (down != held && now - edge > 40) {
    edge = now;
    held = down;
    if (down) return true;  // advance on press
  }
  return false;
}

void screenAbTestRun() {
  Serial.println("ABTEST start — 40MHz QSPI, auto 4s or BOOT press to advance");
  pinMode(PIN_BOOT, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_BOOT), bootIsrAb, CHANGE);

  if (!lcdInit()) {
    Serial.println("ABTEST lcdInit FAILED");
    while (true) delay(1000);
  }
  lcdBacklight(100);

  uint16_t *fb = (uint16_t *)heap_caps_malloc((size_t)LCD_W * LCD_H * 2,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!fb) {
    fb = (uint16_t *)heap_caps_malloc((size_t)LCD_W * LCD_H * 2, MALLOC_CAP_8BIT);
  }
  if (!fb) {
    Serial.println("ABTEST no framebuffer");
    while (true) delay(1000);
  }

  int idx = 0;
  bool first = true;
  uint32_t shownAt = 0;

  while (true) {
    bool advance = false;
    if (first) {
      first = false;
      advance = true;
    } else if (bootPressedEdge()) {
      Serial.println("ABTEST BOOT advance");
      advance = true;
    } else if (millis() - shownAt >= MODE_DWELL_MS) {
      advance = true;
    }

    if (advance) {
      const AbMode &m = MODES[idx];
      Serial.printf("ABTEST mode=%d name=%s v2=%d madctl=0x%02x be=%d flushSwap=%d\n",
                    m.num, m.name, (int)m.useV2, m.madctl, (int)m.bePixels, (int)m.flushSwap);

      lcdReinitPanel(m.useV2);
      lcdWriteMadctl(m.madctl);

      uint16_t bg = wireColor(m.bgNative, m.bePixels);
      uint16_t fg = wireColor(m.fgNative, m.bePixels);
      fillFb(fb, bg);
      drawDigit(fb, m.num, fg, bg);
      present(fb, m.flushSwap);

      shownAt = millis();
      idx = (idx + 1) % N_MODES;
    }
    delay(20);
  }
}
#endif  // SCREEN_AB_TEST
