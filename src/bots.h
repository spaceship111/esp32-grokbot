#pragma once
// Bot roster with Grok Bot avatar shapes/colours (palette sampled in mockups/render.py).
// `id` is what the Worker receives in X-Bot and must match a key in BOT_WEBHOOKS.
#include <stdint.h>

enum AvatarShape : uint8_t { SH_CIRCLE, SH_HEX, SH_CLOUD, SH_RTRI, SH_HOUSE, SH_TEARDROP, SH_HOVAL, SH_RSQUARE, SH_TABLE };

struct BotDef {
  const char *id;
  const char *name;
  AvatarShape shape;
  uint32_t color;  // 0xRRGGBB
};

// `pocket` and `meeting` are special-cased by the firmware. Replace example-* ids
// with the keys in your Worker's BOT_WEBHOOKS before flashing a personal roster.
static const BotDef BOTS[] = {
    {"pocket", "Pocket", SH_CIRCLE, 0x13B8A3},          // teal
    {"meeting", "Meeting", SH_TABLE, 0xFC2C3E},         // meeting mode; swipe to enter
    {"example-a", "Example A", SH_CIRCLE, 0x14C370},    // green
    {"example-b", "Example B", SH_HEX, 0x1884FC},       // blue
    {"example-c", "Example C", SH_CLOUD, 0xFB3499},     // pink
    {"example-d", "Example D", SH_RTRI, 0x777777},      // grey
    {"example-e", "Example E", SH_HOUSE, 0xA16B39},     // brown
    {"example-f", "Example F", SH_TEARDROP, 0xFC2C3E},  // red
    {"example-g", "Example G", SH_HOVAL, 0xFB3499},     // pink
    {"example-h", "Example H", SH_CIRCLE, 0x905AFB},    // purple
    {"example-i", "Example I", SH_RSQUARE, 0x1884FC},   // blue
};
static const int BOT_COUNT = sizeof(BOTS) / sizeof(BOTS[0]);

static inline int botIndexById(const char *id) {
  for (int i = 0; i < BOT_COUNT; i++) {
    const char *a = BOTS[i].id, *b = id;
    while (*a && *b && (*a == *b || (*a | 0x20) == (*b | 0x20))) { a++; b++; }
    if (!*a && !*b) return i;
  }
  return -1;
}
