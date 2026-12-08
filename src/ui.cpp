// LVGL 8.3 user interface: bot avatars, status/captions, gestures, watch face,
// lock screen (passphrase prompt face), PIN pad, lists, settings, Wi-Fi setup.
#include "ui.h"
#include <math.h>
#include "config.h"
#include "hal.h"
#include "bots.h"
#include <lvgl.h>
#include <time.h>
#include <string.h>

LV_FONT_DECLARE(lv_font_simsun_16_cjk);
LV_FONT_DECLARE(lv_font_cjk_30);  // Noto Sans SC/TC subset: GB2312-L1 + Big5-L1 + CJK punct
static lv_font_t fontReply;  // Montserrat 32 + CJK 30 fallback
static lv_font_t fontList;   // SimSun 16 + CJK 30 fallback (punctuation)
static lv_font_t fontStatus; // Montserrat 20 + CJK 30 fallback (status / offline)

static UiActionCb actionCb;
static Screen cur = SCR_MAIN;
static Mood mood = MOOD_IDLE;
static int botIdx = 0;
static int micLevel = 0;
static int unread = 0;
static int battSoc = -1;
static bool battChg = false;

static const lv_color_t BG = lv_color_black();  // pure black = clean L/R bands (was 0x10121C)
static const lv_color_t FG = lv_color_hex(0xF0F2FA);
static const lv_color_t DIM = lv_color_hex(0x8C92AA);
static const lv_color_t AMBER = lv_color_hex(0xF69412);

// ===================== LVGL drivers =====================
static lv_disp_draw_buf_t drawBuf;
static lv_disp_drv_t dispDrv;
static lv_indev_drv_t indevDrv;

static void flushCb(lv_disp_drv_t *d, const lv_area_t *a, lv_color_t *px) {
  // Direct flush only. Expand-to-zero painted clean L/R black boxes that never matched center BG.
  lcdDrawBitmap(a->x1, a->y1, a->x2, a->y2, (const uint16_t *)px);
  lv_disp_flush_ready(d);
}

static bool pointerEnabled = true;

void uiPointerEnable(bool en) { pointerEnabled = en; }

static void touchCb(lv_indev_drv_t *, lv_indev_data_t *data) {
  int16_t x, y;
  if (!pointerEnabled) { data->state = LV_INDEV_STATE_REL; return; }
  if (touchRead(&x, &y)) {
    data->state = LV_INDEV_STATE_PR;
    data->point.x = x;
    data->point.y = y;
    static int16_t lastLoggedX = -1, lastLoggedY = -1;
    if (x != lastLoggedX || y != lastLoggedY) {
      // touchRead already logs once per press; this catches remapped/clamped values
      if (x == 0 && y == 0) log_w("touch mapped to 0,0 (possible bad read)");
      else if (x >= LCD_W - 1 || y >= LCD_H - 1) log_w("touch at edge %d,%d", (int)x, (int)y);
      lastLoggedX = x;
      lastLoggedY = y;
    }
  } else {
    data->state = LV_INDEV_STATE_REL;
  }
}

// ===================== avatar =====================
// Grok-Bot-like face: coloured angular body + two vertical dark oval eyes.
// NEVER transform_zoom/angle the whole cont/canvas (that flashed the body).
// Head tilt = small transform_angle on the transparent `face` group only.
struct Avatar {
  lv_obj_t *cont, *canvas, *face, *eyeL, *eyeR, *ring;
  lv_obj_t *dot[3];
  lv_color_t *buf;
  int shapeDrawn = -1;
  uint32_t colorDrawn = 0;
  int lastTilt = 0x7fff;  // cache so we only rewrite angle when it changes
};
static const int AV = 150;  // canvas size

static lv_color_t mixc(uint32_t c, uint8_t pct) {  // pct of colour over BG
  return lv_color_mix(lv_color_hex(c), BG, pct * 255 / 100);
}

static void roundPoly(lv_obj_t *cv, lv_point_t *p, int n, int rad, lv_color_t col) {
  lv_draw_rect_dsc_t r;
  lv_draw_rect_dsc_init(&r);
  r.bg_color = col;
  r.bg_opa = LV_OPA_COVER;
  lv_canvas_draw_polygon(cv, p, n, &r);
  lv_draw_line_dsc_t l;
  lv_draw_line_dsc_init(&l);
  l.color = col;
  l.width = rad * 2;
  l.round_start = l.round_end = 1;
  for (int i = 0; i < n; i++) {
    lv_point_t seg[2] = {p[i], p[(i + 1) % n]};
    lv_canvas_draw_line(cv, seg, 2, &l);
  }
}

static void disc(lv_obj_t *cv, int cx, int cy, int r, lv_color_t col) {
  lv_draw_rect_dsc_t d;
  lv_draw_rect_dsc_init(&d);
  d.bg_color = col;
  d.radius = LV_RADIUS_CIRCLE;
  lv_canvas_draw_rect(cv, cx - r, cy - r, 2 * r, 2 * r, &d);
}


// meeting5: bots-around-table avatar (3D table, varied shapes, animated eyes).
static void drawMiniBot(lv_obj_t *cv, int cx, int cy, int br, int shape, lv_color_t col,
                        int eyeDx, int eyeDy) {
  lv_point_t p[6];
  switch (shape) {
    case 0:  // circle
      disc(cv, cx, cy, br, col);
      break;
    case 1: {  // rounded square
      lv_draw_rect_dsc_t d;
      lv_draw_rect_dsc_init(&d);
      d.bg_color = col;
      d.bg_opa = LV_OPA_COVER;
      d.radius = br / 2;
      lv_canvas_draw_rect(cv, cx - br, cy - br, 2 * br, 2 * br, &d);
      break;
    }
    case 2:  // triangle / teardrop tip up
      p[0] = {(lv_coord_t)cx, (lv_coord_t)(cy - br)};
      p[1] = {(lv_coord_t)(cx + br), (lv_coord_t)(cy + br * 3 / 4)};
      p[2] = {(lv_coord_t)(cx - br), (lv_coord_t)(cy + br * 3 / 4)};
      roundPoly(cv, p, 3, br / 3, col);
      break;
    default: {  // hex-ish diamond
      p[0] = {(lv_coord_t)cx, (lv_coord_t)(cy - br)};
      p[1] = {(lv_coord_t)(cx + br), (lv_coord_t)(cy - br / 4)};
      p[2] = {(lv_coord_t)(cx + br * 3 / 4), (lv_coord_t)(cy + br)};
      p[3] = {(lv_coord_t)(cx - br * 3 / 4), (lv_coord_t)(cy + br)};
      p[4] = {(lv_coord_t)(cx - br), (lv_coord_t)(cy - br / 4)};
      roundPoly(cv, p, 5, br / 3, col);
      break;
    }
  }
  // Moving eye dots (white sclera + black pupil for readability at tiny size)
  disc(cv, cx - 3 + eyeDx, cy - 2 + eyeDy, 3, lv_color_white());
  disc(cv, cx + 3 + eyeDx, cy - 2 + eyeDy, 3, lv_color_white());
  disc(cv, cx - 3 + eyeDx, cy - 2 + eyeDy, 2, lv_color_black());
  disc(cv, cx + 3 + eyeDx, cy - 2 + eyeDy, 2, lv_color_black());
}

static void drawMeetingScene(lv_obj_t *cv, lv_color_t roomCol, uint32_t tMs) {
  lv_canvas_fill_bg(cv, BG, LV_OPA_COVER);
  const int c = AV / 2, r = AV / 2 - 12;
  // Soft room wash
  disc(cv, c, c, (int)(r * 0.92f), roomCol);

  lv_draw_rect_dsc_t td;
  lv_draw_rect_dsc_init(&td);
  td.bg_opa = LV_OPA_COVER;
  td.radius = LV_RADIUS_CIRCLE;

  // Pedestal / leg (under table) for depth
  td.bg_color = lv_color_hex(0x2A1A10);
  td.radius = 4;
  lv_canvas_draw_rect(cv, c - (int)(r * 0.10f), c + (int)(r * 0.18f),
                      (int)(r * 0.20f), (int)(r * 0.38f), &td);
  td.radius = LV_RADIUS_CIRCLE;

  // Table side (darker ellipse, lower) = cylinder rim
  td.bg_color = lv_color_hex(0x3E2814);
  lv_canvas_draw_rect(cv, c - (int)(r * 0.52f), c - (int)(r * 0.02f),
                      (int)(r * 1.04f), (int)(r * 0.42f), &td);
  // Mid rim band
  td.bg_color = lv_color_hex(0x5C3A1E);
  lv_canvas_draw_rect(cv, c - (int)(r * 0.50f), c - (int)(r * 0.06f),
                      (int)(r * 1.00f), (int)(r * 0.34f), &td);
  // Table top (lighter, higher, slightly smaller) = 3D disc
  td.bg_color = lv_color_hex(0x8B5A2B);
  lv_canvas_draw_rect(cv, c - (int)(r * 0.48f), c - (int)(r * 0.18f),
                      (int)(r * 0.96f), (int)(r * 0.30f), &td);
  // Specular highlight on top-left of table
  td.bg_color = lv_color_hex(0xC4A06A);
  lv_canvas_draw_rect(cv, c - (int)(r * 0.34f), c - (int)(r * 0.16f),
                      (int)(r * 0.42f), (int)(r * 0.12f), &td);
  // Thin top edge line (lighter rim)
  td.bg_color = lv_color_hex(0xD4B896);
  lv_canvas_draw_rect(cv, c - (int)(r * 0.46f), c - (int)(r * 0.18f),
                      (int)(r * 0.92f), (int)(r * 0.05f), &td);

  // Four mini-bots: circle, square, triangle, hex - different colors + moving eyes
  const uint32_t bc[] = {0x13B8A3, 0x14C370, 0x1884FC, 0xFB3499};
  const float pos[][2] = {{0.0f, -0.68f}, {-0.60f, 0.22f}, {0.60f, 0.22f}, {0.0f, 0.70f}};
  const int br = (int)(r * 0.18f);
  for (int i = 0; i < 4; i++) {
    int bx = c + (int)(pos[i][0] * r);
    int by = c + (int)(pos[i][1] * r * 0.88f);
    float ph = i * 1.7f;
    int eyeDx = (int)(2.0f * sinf((tMs / 420.0f) + ph));
    int eyeDy = (int)(1.5f * cosf((tMs / 530.0f) + ph * 0.8f));
    // Soft shadow under each bot
    disc(cv, bx, by + br / 2 + 2, br / 2 + 1, lv_color_hex(0x1A1008));
    drawMiniBot(cv, bx, by, br, i, lv_color_hex(bc[i]), eyeDx, eyeDy);
  }
}


// meeting6: large center microphone for standby / recording (table kept for SH_TABLE roster).
static void drawMeetingMic(lv_obj_t *cv, bool recording, uint32_t tMs) {
  lv_canvas_fill_bg(cv, BG, LV_OPA_COVER);
  const int c = AV / 2;
  const int r = AV / 2 - 10;
  // Soft wash
  disc(cv, c, c, (int)(r * 0.92f), lv_color_hex(recording ? 0x3A1018 : 0x1A2030));

  float pulse = recording ? (0.92f + 0.08f * fabsf(sinf(tMs / 320.0f))) : 1.0f;
  lv_color_t body = lv_color_hex(recording ? 0xFC2C3E : 0xE8ECF4);
  lv_color_t cradle = lv_color_hex(recording ? 0xFF6B7A : 0x8C92AA);
  lv_color_t stem = lv_color_hex(recording ? 0xC41828 : 0x5A6078);

  // Capsule mic head (vertical rounded rect)
  const int hw = (int)(r * 0.28f * pulse);
  const int hh = (int)(r * 0.42f * pulse);
  const int hy = c - (int)(r * 0.18f);
  lv_draw_rect_dsc_t d;
  lv_draw_rect_dsc_init(&d);
  d.bg_color = body;
  d.bg_opa = LV_OPA_COVER;
  d.radius = hw;  // full pill
  lv_canvas_draw_rect(cv, c - hw, hy - hh, 2 * hw, 2 * hh, &d);

  // Grill lines
  lv_draw_rect_dsc_init(&d);
  d.bg_color = lv_color_hex(recording ? 0x8A1018 : 0x3A4058);
  d.bg_opa = LV_OPA_COVER;
  d.radius = 1;
  for (int i = -2; i <= 2; i++) {
    int gy = hy + i * (hh / 3);
    lv_canvas_draw_rect(cv, c - hw + 4, gy - 1, 2 * hw - 8, 2, &d);
  }

  // U-cradle under head
  const int cr = (int)(r * 0.38f);
  disc(cv, c, hy + hh - 2, cr, cradle);
  disc(cv, c, hy + hh - 2, cr - 7, lv_color_hex(recording ? 0x3A1018 : 0x1A2030));
  // Cover top of cradle disc so only U shows
  lv_draw_rect_dsc_init(&d);
  d.bg_color = lv_color_hex(recording ? 0x3A1018 : 0x1A2030);
  d.bg_opa = LV_OPA_COVER;
  d.radius = 0;
  lv_canvas_draw_rect(cv, c - cr - 2, hy + hh - cr - 2, 2 * cr + 4, cr, &d);

  // Stem + base
  lv_draw_rect_dsc_init(&d);
  d.bg_color = stem;
  d.bg_opa = LV_OPA_COVER;
  d.radius = 2;
  lv_canvas_draw_rect(cv, c - 3, hy + hh + 6, 6, (int)(r * 0.28f), &d);
  d.radius = 4;
  lv_canvas_draw_rect(cv, c - (int)(r * 0.22f), hy + hh + 6 + (int)(r * 0.26f),
                      (int)(r * 0.44f), 8, &d);

  // Recording: orbit ticks outside the mic (do not cover the icon).
  if (recording) {
    int pr = (int)(r * (0.82f + 0.05f * fabsf(sinf(tMs / 280.0f))));
    for (int k = 0; k < 4; k++) {
      float a = k * 1.5708f + tMs / 400.0f;
      int tx = c + (int)(pr * cosf(a));
      int ty = c + (int)(pr * sinf(a));
      disc(cv, tx, ty, 4, lv_color_hex(0xFC2C3E));
    }
  }
}

static void drawShape(lv_obj_t *cv, AvatarShape sh, lv_color_t col) {
  lv_canvas_fill_bg(cv, BG, LV_OPA_COVER);
  const int c = AV / 2, r = AV / 2 - 12;
  lv_point_t p[8];
  switch (sh) {
    case SH_CIRCLE: disc(cv, c, c, r, col); break;
    case SH_HEX:
      // Flat-top rounded hex / angular blob (Grok Bot body)
      for (int i = 0; i < 6; i++) {
        float a = -PI / 6.0f + i * PI / 3.0f;
        float rr = (i % 3 == 1) ? r * 0.92f : r * 0.86f;  // slight side stretch
        p[i] = {(lv_coord_t)(c + rr * cosf(a)), (lv_coord_t)(c + rr * 0.96f * sinf(a))};
      }
      roundPoly(cv, p, 6, r / 4, col);
      break;
    case SH_CLOUD: {
      const float L[][3] = {{-.35f, -.15f, .5f}, {.35f, -.18f, .48f}, {.05f, .12f, .55f}, {-.5f, .22f, .38f},
                            {.5f, .2f, .36f}, {-.15f, .4f, .34f}, {.25f, .42f, .32f}, {-.6f, .62f, .14f}};
      for (auto &l : L) disc(cv, c + l[0] * r, c + l[1] * r - 8, l[2] * r, col);
      break;
    }
    case SH_RTRI:
      p[0] = {(lv_coord_t)(c - r * .6f), (lv_coord_t)(c - r * .75f)};
      p[1] = {(lv_coord_t)(c + r * .8f), (lv_coord_t)c};
      p[2] = {(lv_coord_t)(c - r * .6f), (lv_coord_t)(c + r * .75f)};
      roundPoly(cv, p, 3, r / 5, col);
      break;
    case SH_HOUSE:
      p[0] = {(lv_coord_t)c, (lv_coord_t)(c - r * .8f)};
      p[1] = {(lv_coord_t)(c + r * .75f), (lv_coord_t)(c - r * .15f)};
      p[2] = {(lv_coord_t)(c + r * .75f), (lv_coord_t)(c + r * .7f)};
      p[3] = {(lv_coord_t)(c - r * .75f), (lv_coord_t)(c + r * .7f)};
      p[4] = {(lv_coord_t)(c - r * .75f), (lv_coord_t)(c - r * .15f)};
      roundPoly(cv, p, 5, r / 6, col);
      break;
    case SH_TEARDROP:
      disc(cv, c, c + r * .2f, r * .75f, col);
      p[0] = {(lv_coord_t)c, (lv_coord_t)(c - r * .95f)};
      p[1] = {(lv_coord_t)(c + r * .68f), (lv_coord_t)(c + r * .05f)};
      p[2] = {(lv_coord_t)(c - r * .68f), (lv_coord_t)(c + r * .05f)};
      roundPoly(cv, p, 3, 4, col);
      break;
    case SH_HOVAL: {
      lv_draw_rect_dsc_t d;
      lv_draw_rect_dsc_init(&d);
      d.bg_color = col;
      d.radius = LV_RADIUS_CIRCLE;
      lv_canvas_draw_rect(cv, c - r, c - r * .65f, 2 * r, r * 1.3f, &d);
      break;
    }
    case SH_RSQUARE: {
      const float h = r * .7f, a = 12 * PI / 180;
      const float pts[4][2] = {{-h, -h}, {h, -h}, {h, h}, {-h, h}};
      for (int i = 0; i < 4; i++)
        p[i] = {(lv_coord_t)(c + pts[i][0] * cosf(a) - pts[i][1] * sinf(a)),
                (lv_coord_t)(c + pts[i][0] * sinf(a) + pts[i][1] * cosf(a))};
      roundPoly(cv, p, 4, r / 4, col);
      break;
    }
    case SH_TABLE: {
      // meeting5: 3D-ish round table + 4 differently shaped mini-bots with moving eyes.
      // tMs comes from a.colorDrawn high bits when animated; static draw uses 0.
      drawMeetingScene(cv, col, 0);
      break;
    }
  }
}

// Vertical dark pill/oval eye (Grok "pause bar"), not white sclera + pupil.
static lv_obj_t *mkEyeSlot(lv_obj_t *parent) {
  lv_obj_t *e = lv_obj_create(parent);
  lv_obj_remove_style_all(e);
  lv_obj_set_style_bg_color(e, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(e, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(e, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_border_width(e, 0, 0);
  lv_obj_clear_flag(e, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_HIDDEN);
  return e;
}

static lv_obj_t *mkThinkDot(lv_obj_t *parent) {
  lv_obj_t *d = lv_obj_create(parent);
  lv_obj_remove_style_all(d);
  lv_obj_set_style_bg_color(d, lv_color_hex(0x0B0E16), 0);
  lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_size(d, 10, 10);
  lv_obj_add_flag(d, LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(d, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
  return d;
}

static void avatarCreate(Avatar &a, lv_obj_t *parent, int yOfs) {
  a.cont = lv_obj_create(parent);
  lv_obj_remove_style_all(a.cont);
  lv_obj_set_size(a.cont, 200, 200);
  lv_obj_align(a.cont, LV_ALIGN_CENTER, 0, yOfs);
  lv_obj_clear_flag(a.cont, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
  // Eyes may sit near the edge; without this LVGL 8.3 clips children (esp. if any transform remains).
  lv_obj_add_flag(a.cont, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

  a.ring = lv_arc_create(a.cont);
  lv_obj_set_size(a.ring, 196, 196);
  lv_obj_center(a.ring);
  lv_obj_remove_style(a.ring, nullptr, LV_PART_KNOB);
  lv_obj_clear_flag(a.ring, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_arc_width(a.ring, 6, LV_PART_MAIN);
  lv_obj_set_style_arc_width(a.ring, 6, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(a.ring, lv_color_hex(0x262A3A), LV_PART_MAIN);
  lv_arc_set_bg_angles(a.ring, 0, 360);
  lv_arc_set_rotation(a.ring, 270);
  lv_arc_set_range(a.ring, 0, 100);
  lv_arc_set_value(a.ring, 0);

  a.buf = (lv_color_t *)ps_malloc(LV_CANVAS_BUF_SIZE_TRUE_COLOR(AV, AV));
  a.canvas = lv_canvas_create(a.cont);
  lv_canvas_set_buffer(a.canvas, a.buf, AV, AV, LV_IMG_CF_TRUE_COLOR);
  lv_obj_center(a.canvas);

  // Eyes + dots are direct children of cont (above canvas). No transform_angle -
  // LVGL 8.3 often clips/vanishes rotated children. Lucius look = tall narrow ovals + Y offset.
  a.face = a.cont;  // alias for tilt cache API; we do not transform cont/canvas
  a.eyeL = mkEyeSlot(a.cont);
  a.eyeR = mkEyeSlot(a.cont);
  lv_obj_set_size(a.eyeL, 18, 24);
  lv_obj_set_size(a.eyeR, 18, 24);
  lv_obj_align(a.eyeL, LV_ALIGN_CENTER, -22, -4);
  lv_obj_align(a.eyeR, LV_ALIGN_CENTER, 22, -4);
  for (int i = 0; i < 3; i++) a.dot[i] = mkThinkDot(a.cont);
  lv_obj_move_foreground(a.eyeL);
  lv_obj_move_foreground(a.eyeR);
  for (int i = 0; i < 3; i++) lv_obj_move_foreground(a.dot[i]);
  a.lastTilt = 0x7fff;
}

static void avatarSetBot(Avatar &a, int idx, uint8_t colorPct) {
  const BotDef &b = BOTS[idx];
  uint32_t key = b.color ^ colorPct;
  if (a.shapeDrawn == b.shape && a.colorDrawn == key) return;
  drawShape(a.canvas, b.shape, mixc(b.color, colorPct));
  a.shapeDrawn = b.shape;
  a.colorDrawn = key;
  // Canvas redraw can leave eyes under/hidden; force visible black ovals on top.
  if (a.eyeL) {
    lv_obj_clear_flag(a.eyeL, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_opa(a.eyeL, LV_OPA_COVER, 0);
    lv_obj_move_foreground(a.eyeL);
  }
  if (a.eyeR) {
    lv_obj_clear_flag(a.eyeR, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_opa(a.eyeR, LV_OPA_COVER, 0);
    lv_obj_move_foreground(a.eyeR);
  }
}

static void setFaceTilt(Avatar &a, int tilt01) {
  // Intentionally no-op on cont/canvas (transform there flashed body / hid eyes).
  (void)a; (void)tilt01;
}

static void showDots(Avatar &a, bool on) {
  for (int i = 0; i < 3; i++) {
    if (on) lv_obj_clear_flag(a.dot[i], LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(a.dot[i], LV_OBJ_FLAG_HIDDEN);
  }
}

// Solid black oval. No transform_angle (LVGL 8.3 clips/vanishes tilted objs).
// Lucius look for non-pocket: taller/narrower oval + opposite Y offsets (caller).
static void placeEye(lv_obj_t *eye, int w, int h, int x, int y) {
  if (h < 3) h = 3;  // blink floor - never zero size
  lv_obj_clear_flag(eye, LV_OBJ_FLAG_HIDDEN);
  lv_obj_set_style_bg_color(eye, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(eye, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(eye, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_transform_angle(eye, 0, 0);  // force no tilt
  lv_obj_set_size(eye, w, h);
  lv_obj_align(eye, LV_ALIGN_CENTER, x, y);
  lv_obj_move_foreground(eye);
}

static bool isPocketBot() {
  return botIdx >= 0 && botIdx < BOT_COUNT && strcmp(BOTS[botIdx].id, "pocket") == 0;
}

static bool isMeetingBot() {
  return botIdx >= 0 && botIdx < BOT_COUNT && strcmp(BOTS[botIdx].id, "meeting") == 0;
}

// Pocket = egg ovals (wider, no offset). Other bots = Lucius via tall/narrow + L-up/R-down.
// Eyes always drawn every frame; blink only shortens height. Never uses transform_angle.
static void avatarAnimate(Avatar &a, Mood m, uint32_t t) {
  const bool pocket = isPocketBot();
  const bool meetingBot = isMeetingBot();
  // Meeting avatar is the table scene - hide the big eye slots.
  if (meetingBot) {
    if (a.eyeL) lv_obj_add_flag(a.eyeL, LV_OBJ_FLAG_HIDDEN);
    if (a.eyeR) lv_obj_add_flag(a.eyeR, LV_OBJ_FLAG_HIDDEN);
    showDots(a, false);
    // meeting6: big mic on standby/record/upload; SH_TABLE (table-of-bots) stays for roster drawShape.
    static uint32_t lastMeetDraw = 0;
    if (t - lastMeetDraw >= 80) {
      lastMeetDraw = t;
      bool rec = (m == MOOD_MEETING);
      drawMeetingMic(a.canvas, rec, t);
      a.shapeDrawn = -2;  // not SH_TABLE - force repaint when leaving meeting moods
    }
    lv_color_t ringCol = lv_color_hex(0xFC2C3E);
    int ringVal = 0;
    lv_opa_t ringOpa = LV_OPA_COVER;
    if (m == MOOD_MEETING) {
      // Only while actually recording - pulsing / mic-driven ring.
      ringVal = 55 + (int)(45 * fabsf(sinf(t / 380.0f)));
      ringOpa = (lv_opa_t)(160 + (int)(80 * fabsf(sinf(t / 380.0f))));
      if (micLevel > 0) ringVal = constrain(micLevel, 30, 100);
    } else if (m == MOOD_WORK || m == MOOD_THINK) {
      // Uploading / processing: spin, not "recording".
      lv_arc_set_rotation(a.ring, (t / 4) % 360);
      ringVal = 42;
      ringCol = lv_color_hex(m == MOOD_WORK ? 0xFC2C3E : BOTS[botIdx].color);
    } else if (m == MOOD_HAPPY) {
      ringVal = 100;
    } else if (m == MOOD_ERROR) {
      ringVal = 100;
    } else {
      // Standby: static low ring + large mic (recordable).
      ringVal = 8;
      ringOpa = LV_OPA_60;
      ringCol = lv_color_hex(0x5A2030);
    }
    if (m != MOOD_WORK && m != MOOD_THINK) lv_arc_set_rotation(a.ring, 270);
    lv_obj_set_style_arc_color(a.ring, ringCol, LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(a.ring, ringOpa, LV_PART_INDICATOR);
    lv_arc_set_value(a.ring, ringVal);
    return;
  }
  int w = pocket ? 18 : 11;
  int h = pocket ? 24 : 30;
  int gap = pocket ? 22 : 24;
  int dx = 0, dy = 0;
  // Mild diagonal without rotation: left eye slightly up, right slightly down.
  int eyeDy = pocket ? 0 : 4;
  float s = sinf(t / 1000.0f * 2 * PI);
  float breathe = sinf(t / 1800.0f * 2 * PI);
  int sacX = (int)(2.5f * sinf(t / 480.0f) + 1.5f * sinf(t / 1210.0f));
  int sacY = (int)(1.5f * sinf(t / 630.0f + 1.0f));
  bool blink = (t % 3800) < 110 || ((t + 1900) % 5100) < 90;
  lv_color_t ringCol = lv_color_hex(BOTS[botIdx].color);
  int ringVal = 0;
  lv_opa_t ringOpa = LV_OPA_COVER;
  bool useDots = false;

  switch (m) {
    case MOOD_IDLE:
      if (pocket) { w = 18; h = 24 + (int)(1.5f * breathe); }
      else { w = 11; h = 30 + (int)(1.5f * breathe); eyeDy = 4; }
      dx = sacX; dy = (int)(2 * breathe) + sacY;
      if (blink) h = 4;
      break;
    case MOOD_LISTEN:
      if (pocket) { w = 22; h = 28; gap = 24; }
      else { w = 13; h = 34; gap = 26; eyeDy = 5; }
      dy = -3 + sacY / 2; dx = sacX / 2;
      ringVal = micLevel;
      if (blink) h = 5;
      break;
    case MOOD_THINK:
      useDots = true;
      dx = sacX; dy = (int)(2 * sinf(t / 700.0f));
      if (!pocket) eyeDy = 3;
      lv_arc_set_rotation(a.ring, (t / 5) % 360);
      ringVal = 28;
      if (blink) h = 4;
      break;
    case MOOD_WORK:
      dx = sacX; dy = (int)(2 * sinf(t / 600.0f)) + sacY;
      if (!pocket) eyeDy = 5;
      ringVal = 40;
      if (blink) h = 4;
      break;
    case MOOD_SPEAK:
      h = (pocket ? 18 : 22) + (int)(10 * fabsf(s));
      if (!pocket) { w = 12; eyeDy = 4 + (int)(2 * s); }
      dy = (int)(4 * s);
      ringVal = 100;
      ringOpa = (lv_opa_t)(140 + (int)(80 * fabsf(s)));
      if (blink) h = 5;
      break;
    case MOOD_HAPPY:
      w = pocket ? 20 : 14; h = 8; dy = -4;
      if (!pocket) eyeDy = 2;
      ringVal = 100;
      break;
    case MOOD_ERROR:
      w = 20; h = 5; eyeDy = 0;
      ringCol = lv_color_hex(0xFC2C3E); ringVal = 100;
      break;
    case MOOD_SLEEPY:
      h = 5; dy = 6;
      if (!pocket) eyeDy = 2;
      break;
    case MOOD_MEETING:
      // Distinct from normal listen: red pulsing ring + alert eyes (meeting mode).
      if (pocket) { w = 20; h = 26; gap = 24; }
      else { w = 12; h = 32; gap = 26; eyeDy = 5; }
      dy = -2 + sacY / 2; dx = sacX / 2;
      ringCol = lv_color_hex(0xFC2C3E);
      ringVal = 55 + (int)(45 * fabsf(sinf(t / 380.0f)));
      ringOpa = (lv_opa_t)(160 + (int)(80 * fabsf(sinf(t / 380.0f))));
      if (micLevel > 0) ringVal = constrain(micLevel, 30, 100);
      if (blink) h = 5;
      break;
    case MOOD_LOCKED:
      w = pocket ? 16 : 12; h = pocket ? 12 : 18; gap = 22;
      dx = (int)(12 * sinf(t / 650.0f));
      if (!pocket) eyeDy = 3;
      ringCol = AMBER; ringVal = 100;
      ringOpa = (lv_opa_t)(100 + (int)(140 * fabsf(sinf(t / 850.0f))));
      if ((t % 2800) < 110) h = 4;
      break;
  }

  if (m != MOOD_THINK) lv_arc_set_rotation(a.ring, 270);
  lv_obj_set_style_arc_color(a.ring, ringCol, LV_PART_INDICATOR);
  lv_obj_set_style_arc_opa(a.ring, ringOpa, LV_PART_INDICATOR);
  lv_arc_set_value(a.ring, ringVal);

  showDots(a, useDots);
  placeEye(a.eyeL, w, h, -gap + dx, -4 + dy - eyeDy);
  placeEye(a.eyeR, w, h, gap + dx, -4 + dy + eyeDy);

  if (useDots) {
    // Very bottom of the 200x200 face (chin), not under the eyes.
    // BOTTOM_MID -24 clears the 6px ring and round bezel (~360px circle).
    for (int i = 0; i < 3; i++) {
      float ph = sinf(t / 280.0f + i * 1.1f);
      int sz = 8 + (int)(4 * (ph > 0 ? ph : 0));
      lv_opa_t opa = (lv_opa_t)(120 + (int)(100 * (0.5f + 0.5f * ph)));
      lv_obj_set_size(a.dot[i], sz, sz);
      lv_obj_set_style_bg_color(a.dot[i], lv_color_black(), 0);
      lv_obj_set_style_bg_opa(a.dot[i], opa, 0);
      lv_obj_clear_flag(a.dot[i], LV_OBJ_FLAG_HIDDEN);
      lv_obj_align(a.dot[i], LV_ALIGN_BOTTOM_MID, (i - 1) * 18 + dx, -24 + dy);
      lv_obj_move_foreground(a.dot[i]);
    }
  }
}

// ===================== screens =====================
static lv_obj_t *scr[12];  // meeting7: +SCR_CHOICE
static void show(Screen s);
static Avatar avMain, avLock;
static lv_obj_t *lblBot, *lblBadge, *lblBatt, *lblStatus, *lblCaption, *captionClip, *lblClock, *lblLink;
static lv_obj_t *btnMeet, *btnMeetExit;  // meeting2: enter / exit meeting mode
static bool meetingUiOn = false;
static uint32_t clockWelcomeUntil = 0;
static bool clockSettling = false;
static int creditsOffset = 0;
static uint32_t creditsStartMs = 0;
static bool creditsRolling = false;
static bool speakEndedPendingIdle = false;  // TTS done; wait for credits then Hold BOOT
static bool creditsFinishedOnce = false;
static bool creditsDoneFlag = false;  // reply display finished; main's turn machine goes IDLE
static uint32_t creditsClearAt = 0;  // millis when reply text should clear (scroll end + 3s)
static lv_obj_t *lblTime, *lblDate, *lblWatchInfo, *watchDots;
static int watchPage = 0;
static lv_obj_t *lblLockMsg, *lblLockHint, *lblLockStatus, *btnPin, *btnPattern, *btnVoice;
static lv_obj_t *lblPatVoiceHint, *btnVoiceCancel;  // lock5b: hint replaces the Speak button
static bool voiceAvail = false;                 // lock5: passphrase set on the Worker
static lv_obj_t *lblPinDots;
static String pinEntry;

// ---- pattern lock (3x3) ----
static lv_obj_t *patDots[9], *lblPatTitle, *lblPatStatus;
static lv_obj_t *patTrail;  // thin line canvas via connected dots (lv_line)
static lv_point_t patPts[10];
static uint8_t patSeq[9];
static uint8_t patLen = 0;
static uint8_t patEnroll1[9];
static uint8_t patEnroll1Len = 0;
static bool patEnroll = false;
static bool patDrawing = false;
static uint32_t patShakeUntil = 0;
static int patShakePhase = 0;

// ---- lock anime ----
static lv_obj_t *lblAnimeIcon, *lblAnimeMsg;
static uint32_t animeUntil = 0;

// ---- double-tap quick lock (defer single-tap replay) ----
static uint32_t pendingReplayAt = 0;
static uint32_t lastMainTapMs = 0;
static lv_obj_t *listTitle, *listObj, *settingsList, *settingsTitle, *wifiQr, *lblWifi, *lblWifiStatus;

static lv_obj_t *newScreen() {
  lv_obj_t *s = lv_obj_create(nullptr);
  lv_obj_set_style_bg_color(s, BG, 0);
  lv_obj_set_style_text_color(s, FG, 0);
  lv_obj_clear_flag(s, LV_OBJ_FLAG_SCROLLABLE);
  return s;
}

static lv_obj_t *mkLabel(lv_obj_t *p, const lv_font_t *f, lv_color_t col, lv_align_t al, int x, int y, const char *txt = "") {
  lv_obj_t *l = lv_label_create(p);
  lv_obj_set_style_text_font(l, f, 0);
  lv_obj_set_style_text_color(l, col, 0);
  lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_text(l, txt);
  lv_obj_align(l, al, x, y);
  return l;
}

static void fire(UiAction a, int idx = 0, const char *arg = nullptr) {
  if (actionCb) actionCb(a, idx, arg);
}

static void mainEvent(lv_event_t *e) {
  lv_event_code_t c = lv_event_get_code(e);
  if (c == LV_EVENT_GESTURE) {
    lv_dir_t d = lv_indev_get_gesture_dir(lv_indev_get_act());
    // Finger swipe down (DIR_BOTTOM) -> previous messages (Recent)
    pendingReplayAt = 0;  // cancel deferred replay on swipe
    if (d == LV_DIR_LEFT) fire(A_NEXT_BOT);
    else if (d == LV_DIR_RIGHT) fire(A_PREV_BOT);
    else if (d == LV_DIR_BOTTOM) fire(A_RECENT);
    else if (d == LV_DIR_TOP) fire(A_VOLUME);  // swipe up = volume page
    lv_indev_wait_release(lv_indev_get_act());
  } else if (c == LV_EVENT_CLICKED) {
    uint32_t now = millis();
    if (lastMainTapMs && now - lastMainTapMs < 420) {
      // double-tap -> quick lock (cancel pending replay)
      pendingReplayAt = 0;
      lastMainTapMs = 0;
      fire(A_QUICK_LOCK);
    } else {
      lastMainTapMs = now;
      pendingReplayAt = now + 380;  // single tap -> replay after short delay
    }
  } else if (c == LV_EVENT_LONG_PRESSED) {
    pendingReplayAt = 0;
    lastMainTapMs = 0;
    fire(A_SETTINGS);
  }
}

static void updateWatchInfo() {
  static const char *names[] = {"Unread", "Battery", "Bot"};
  char buf[64];
  if (watchPage == 0) snprintf(buf, sizeof buf, "%s: %d", names[0], unread);
  else if (watchPage == 1) snprintf(buf, sizeof buf, "%s: %s%d%%", names[1], battChg ? LV_SYMBOL_CHARGE " " : "", battSoc);
  else snprintf(buf, sizeof buf, "%s: %s", names[2], BOTS[botIdx].name);
  lv_label_set_text(lblWatchInfo, buf);
  lv_obj_set_style_text_color(lblWatchInfo, watchPage == 2 ? lv_color_hex(BOTS[botIdx].color) : FG, 0);
  lv_label_set_text(watchDots, watchPage == 0 ? "o  .  ." : watchPage == 1 ? ".  o  ." : ".  .  o");
}

static void watchEvent(lv_event_t *e) {
  lv_event_code_t c = lv_event_get_code(e);
  if (c == LV_EVENT_GESTURE) {
    lv_dir_t d = lv_indev_get_gesture_dir(lv_indev_get_act());
    if (d == LV_DIR_LEFT) watchPage = (watchPage + 1) % 3;
    else if (d == LV_DIR_RIGHT) watchPage = (watchPage + 2) % 3;
    updateWatchInfo();
  } else if (c == LV_EVENT_CLICKED) {
    fire(A_WATCH_TAP);
  }
}

static void backGesture(lv_event_t *e) {
  if (lv_event_get_code(e) == LV_EVENT_GESTURE) {
    lv_dir_t d = lv_indev_get_gesture_dir(lv_indev_get_act());
    if (d == LV_DIR_RIGHT || d == LV_DIR_BOTTOM || d == LV_DIR_TOP) fire(A_BACK);
  }
}

static lv_obj_t *lblPinTitle, *btnPatPin;
static bool pinEnroll = false;
static String pinEnroll1;  // first entry while setting a PIN (RAM only, wiped after)
static bool pinAvail = false;

static void pinWipe(String &s) {
  for (size_t i = 0; i < s.length(); i++) s.setCharAt(i, '0');
  s = "";
}

static void pinShowDots() {
  String dots;
  for (size_t i = 0; i < pinEntry.length(); i++) dots += "* ";
  lv_label_set_text(lblPinDots, dots.length() ? dots.c_str() : (pinEnroll ? "4-8 digits" : "Enter PIN"));
}

static void pinEvent(lv_event_t *e) {
  lv_obj_t *m = lv_event_get_target(e);
  const char *t = lv_btnmatrix_get_btn_text(m, lv_btnmatrix_get_selected_btn(m));
  if (!t) return;
  if (!strcmp(t, LV_SYMBOL_BACKSPACE)) { if (pinEntry.length()) pinEntry.remove(pinEntry.length() - 1); }
  else if (!strcmp(t, LV_SYMBOL_OK)) {
    if (pinEntry.length() < 4) { lv_label_set_text(lblPinDots, "At least 4 digits"); return; }
    String entered = pinEntry;
    pinWipe(pinEntry);
    lv_label_set_text(lblPinDots, pinEnroll ? "4-8 digits" : "Enter PIN");
    if (pinEnroll) {
      if (!pinEnroll1.length()) {
        pinEnroll1 = entered;
        pinWipe(entered);
        lv_label_set_text(lblPinTitle, "Enter again");
        return;
      }
      bool same = pinEnroll1 == entered;
      pinWipe(pinEnroll1);
      lv_label_set_text(lblPinTitle, "Set PIN");
      if (!same) { pinWipe(entered); lv_label_set_text(lblPinDots, "Mismatch - try again"); return; }
      fire(A_PIN_ENROLL_DONE, 0, entered.c_str());
    } else {
      fire(A_PIN_SUBMIT, 0, entered.c_str());
    }
    pinWipe(entered);
    return;  // main may have set a status line; don't overwrite it with dots
  }
  else if (!strcmp(t, LV_SYMBOL_CLOSE)) { pinWipe(pinEntry); pinWipe(pinEnroll1); fire(A_PIN_CANCEL); return; }
  else if (pinEntry.length() < 8) pinEntry += t;
  pinShowDots();
}

static lv_obj_t *mkButton(lv_obj_t *p, const char *txt, lv_align_t al, int x, int y, lv_event_cb_t cb, uint32_t col = 0x262A3A) {
  lv_obj_t *b = lv_btn_create(p);
  lv_obj_set_style_bg_color(b, lv_color_hex(col), 0);
  lv_obj_set_style_radius(b, 20, 0);
  lv_obj_align(b, al, x, y);
  lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *l = lv_label_create(b);
  lv_label_set_text(l, txt);
  lv_obj_center(l);
  return b;
}


// ---- main-screen layout (360px round panel: keep everything inside the circle) ----
static const int FACE_Y_IDLE = 4;      // face centre offset, normal
static const int FACE_Y_CAPTION = -34; // face lifted while reply credits show
static const int FACE_Y_SPLASH = 46;   // face under the splash clock
static bool captionShown = false;
static const char *busyBase = nullptr;
static uint32_t busyLastMs = 0;
static int busyDots = 0;

// ---- time-of-day sky icon (lightweight lv objects, no image assets) ----
struct Sky { lv_obj_t *cont, *rays[8], *stars[7], *disc, *cut, *ground, *horizon; int phase = -1; };
static Sky skyMain, skyWatch;
static lv_obj_t *wFace, *wEyeL, *wEyeR;

static lv_obj_t *mkDot(lv_obj_t *p, int sz, uint32_t col) {
  lv_obj_t *o = lv_obj_create(p);
  lv_obj_remove_style_all(o);
  lv_obj_set_size(o, sz, sz);
  lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(o, lv_color_hex(col), 0);
  lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
  lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
  return o;
}

static void skyCreate(Sky &k, lv_obj_t *parent, int y) {
  k.cont = lv_obj_create(parent);
  lv_obj_remove_style_all(k.cont);
  lv_obj_set_size(k.cont, 120, 66);
  lv_obj_align(k.cont, LV_ALIGN_TOP_MID, 0, y);
  lv_obj_clear_flag(k.cont, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
  for (int i = 0; i < 8; i++) k.rays[i] = mkDot(k.cont, 6, 0xFFD23C);
  static const int8_t SX[7] = {-48, -30, -10, 26, 44, 52, -54};
  static const int8_t SY[7] = {-20, 8, -26, -22, 2, -14, 14};
  for (int i = 0; i < 7; i++) {
    k.stars[i] = mkDot(k.cont, (i % 3 == 0) ? 4 : 3, 0xFFFFFF);
    lv_obj_align(k.stars[i], LV_ALIGN_CENTER, SX[i], SY[i]);
  }
  k.disc = mkDot(k.cont, 34, 0xFFD23C);
  k.cut = mkDot(k.cont, 30, 0x000000);
  k.ground = lv_obj_create(k.cont);
  lv_obj_remove_style_all(k.ground);
  lv_obj_set_size(k.ground, 120, 26);
  lv_obj_set_style_bg_color(k.ground, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(k.ground, LV_OPA_COVER, 0);
  lv_obj_align(k.ground, LV_ALIGN_BOTTOM_MID, 0, 0);
  k.horizon = lv_obj_create(k.cont);
  lv_obj_remove_style_all(k.horizon);
  lv_obj_set_size(k.horizon, 104, 3);
  lv_obj_set_style_radius(k.horizon, 2, 0);
  lv_obj_set_style_bg_opa(k.horizon, LV_OPA_COVER, 0);
  lv_obj_align(k.horizon, LV_ALIGN_BOTTOM_MID, 0, -25);
}

static int skyPhaseNow() {
  time_t tt = time(nullptr);
  struct tm lt;
  localtime_r(&tt, &lt);
  if (lt.tm_year < 124) return 2;
  int h = lt.tm_hour;
  if (h >= 5 && h < 9) return 1;    // sunrise
  if (h >= 9 && h < 16) return 2;   // midday sun
  if (h >= 16 && h < 19) return 3;  // sunset
  return 0;                         // moon + stars
}

static void vis(lv_obj_t *o, bool v) { if (v) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN); }
static void fillClockLabel(lv_obj_t *lbl);

static void skyUpdate(Sky &k) {
  if (!k.cont) return;
  int ph = skyPhaseNow();
  if (ph == k.phase) return;
  k.phase = ph;
  bool rays = ph == 1 || ph == 2, stars = ph == 0 || ph == 3, ground = ph == 1 || ph == 3;
  uint32_t discCol = ph == 0 ? 0xF2EFD0 : ph == 1 ? 0xFFA040 : ph == 2 ? 0xFFD23C : 0xFF5A3C;
  uint32_t rayCol = ph == 1 ? 0xFF8A3C : 0xFFD23C;
  uint32_t horCol = ph == 1 ? 0xFF7A3C : 0xC0408A;
  int discY = ground ? 8 : 0;
  lv_obj_set_style_bg_color(k.disc, lv_color_hex(discCol), 0);
  lv_obj_align(k.disc, LV_ALIGN_CENTER, ph == 0 ? 6 : 0, ph == 0 ? -4 : discY);
  for (int i = 0; i < 8; i++) {
    float a = i * PI / 4;
    bool upper = sinf(a) <= 0.01f;
    vis(k.rays[i], rays && (ph == 2 || upper));
    lv_obj_set_style_bg_color(k.rays[i], lv_color_hex(rayCol), 0);
    lv_obj_align(k.rays[i], LV_ALIGN_CENTER, (int)(27 * cosf(a)), discY + (int)(27 * sinf(a)));
  }
  for (int i = 0; i < 7; i++) {
    vis(k.stars[i], stars && (ph == 0 || i < 2));
    lv_obj_set_style_bg_color(k.stars[i], lv_color_hex(ph == 0 ? 0xFFFFFF : 0x9090B0), 0);
  }
  vis(k.cut, ph == 0);
  lv_obj_align(k.cut, LV_ALIGN_CENTER, 16, -10);
  vis(k.ground, ground);
  vis(k.horizon, ground);
  lv_obj_set_style_bg_color(k.horizon, lv_color_hex(horCol), 0);
  Serial.printf("sky phase=%d\n", ph);
}

static void setAvatarDim(bool dim) {
  if (!avMain.cont) return;
  // Dim body+eyes while credits scroll over the face (not hidden).
  lv_obj_set_style_opa(avMain.cont, dim ? (lv_opa_t)90 : LV_OPA_COVER, 0);
}

static void applyMainLayout() {
  if (!avMain.cont) return;
  // Keep face in place; credits scroll over it (captionClip above face).
  lv_obj_align(avMain.cont, LV_ALIGN_CENTER, 0, FACE_Y_IDLE);
  setAvatarDim(captionShown);
  vis(lblBot, !captionShown);
  // Hide status entirely while credits scroll so it never overlaps the text.
  vis(lblStatus, !captionShown);
  vis(captionClip, captionShown);
  if (captionShown && captionClip) lv_obj_move_foreground(captionClip);
  // Idle/settled clock must stay on main (Wi-Fi icon change had left it hidden
  // unless wake splash ran, and link move_foreground could cover it).
  if (!clockSettling && lblClock) {
    lv_obj_set_style_text_font(lblClock, &lv_font_montserrat_20, 0);
    lv_obj_align(lblClock, LV_ALIGN_TOP_MID, 0, 30);
    vis(lblClock, true);
    lv_obj_move_foreground(lblClock);
  }
}


// UTF-8 -> drop emoji/ZWJ/variation selectors; drop + log glyphs the reply font lacks (no tofu boxes)
static String sanitizeForFont(const String &in, const lv_font_t *f) {
  String out;
  out.reserve(in.length());
  const uint8_t *p = (const uint8_t *)in.c_str();
  int logged = 0;
  while (*p) {
    uint32_t cp;
    int n;
    if (*p < 0x80) { cp = *p; n = 1; }
    else if ((*p & 0xE0) == 0xC0) { cp = *p & 0x1F; n = 2; }
    else if ((*p & 0xF0) == 0xE0) { cp = *p & 0x0F; n = 3; }
    else if ((*p & 0xF8) == 0xF0) { cp = *p & 0x07; n = 4; }
    else { p++; continue; }
    bool bad = false;
    for (int i = 1; i < n; i++) {
      if ((p[i] & 0xC0) != 0x80) { bad = true; break; }
      cp = (cp << 6) | (p[i] & 0x3F);
    }
    if (bad) { p++; continue; }
    if (cp == '\n') { out += '\n'; p += n; continue; }
    if (cp == '\r') { p += n; continue; }
    if (cp == '\t') { out += ' '; p += n; continue; }
    bool emoji = cp >= 0x1F000 || (cp >= 0x2600 && cp <= 0x27BF) || (cp >= 0xFE00 && cp <= 0xFE0F) ||
                 (cp >= 0x200B && cp <= 0x200D) || (cp >= 0x2B00 && cp <= 0x2BFF) || (cp >= 0xE000 && cp <= 0xF8FF);
    lv_font_glyph_dsc_t g;
    if (!emoji && lv_font_get_glyph_dsc(f, &g, cp, 0)) {
      for (int i = 0; i < n; i++) out += (char)p[i];
    } else if (logged < 12) {
      Serial.printf("caption %s U+%04X\n", emoji ? "strip emoji" : "missing glyph", (unsigned)cp);
      logged++;
    }
    p += n;
  }
  return out;
}

static void buildMain() {
  lv_obj_t *s = scr[SCR_MAIN] = newScreen();
  lv_obj_add_flag(s, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_clear_flag(s, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_event_cb(s, mainEvent, LV_EVENT_ALL, nullptr);
  // Status row near top center (round bezel only shows ~+/-55px at y=10).
  // Compact Wi-Fi/warn left of battery; HH:MM clock stays centered under them.
  lblLink = mkLabel(s, &lv_font_montserrat_14, AMBER, LV_ALIGN_TOP_MID, -40, 8, "");
  lv_obj_add_flag(lblLink, LV_OBJ_FLAG_HIDDEN);
  lblBatt = mkLabel(s, &lv_font_montserrat_14, DIM, LV_ALIGN_TOP_MID, 36, 8);
  // Settled clock under status row; welcome anim enlarges it (see uiStartClockWelcome).
  lblClock = mkLabel(s, &lv_font_montserrat_20, FG, LV_ALIGN_TOP_MID, 0, 30, "");
  fillClockLabel(lblClock);  // visible on idle even if wake splash is skipped
  lblBot = mkLabel(s, &lv_font_montserrat_20, FG, LV_ALIGN_TOP_MID, 0, 52);
  lblBadge = mkLabel(s, &lv_font_montserrat_14, lv_color_white(), LV_ALIGN_TOP_MID, 78, 50);
  lv_obj_set_style_bg_color(lblBadge, lv_color_hex(0xFC2C3E), 0);
  lv_obj_set_style_bg_opa(lblBadge, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(lblBadge, 10, 0);
  lv_obj_set_style_pad_hor(lblBadge, 6, 0);
  avatarCreate(avMain, s, FACE_Y_IDLE);

  // Credits-style caption viewport (below face, above bottom status)
  // Full-height credits lane so reply text can scroll up over the bot face.
  captionClip = lv_obj_create(s);
  lv_obj_remove_style_all(captionClip);
  lv_obj_set_size(captionClip, 300, 280);
  lv_obj_align(captionClip, LV_ALIGN_TOP_MID, 0, 40);
  lv_obj_set_style_bg_opa(captionClip, LV_OPA_TRANSP, 0);
  lv_obj_clear_flag(captionClip, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(captionClip, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  lv_obj_move_foreground(captionClip);
  lblCaption = lv_label_create(captionClip);
  fontReply = lv_font_montserrat_32;
  fontReply.fallback = &lv_font_cjk_30;
  lv_obj_set_style_text_font(lblCaption, &fontReply, 0);
  lv_obj_set_style_text_color(lblCaption, FG, 0);
  lv_obj_set_style_text_align(lblCaption, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_width(lblCaption, 280);
  lv_label_set_long_mode(lblCaption, LV_LABEL_LONG_WRAP);
  lv_label_set_text(lblCaption, "");
  lv_obj_align(lblCaption, LV_ALIGN_TOP_MID, 0, 0);

  // Status near bottom (Sending / Hold BOOT / Speaking) - below face; CJK via fontStatus
  lblStatus = mkLabel(s, &fontStatus, FG, LV_ALIGN_BOTTOM_MID, 0, -46, "Hold BOOT to talk");
  lv_obj_set_width(lblStatus, 280);
  lv_label_set_long_mode(lblStatus, LV_LABEL_LONG_DOT);
  // meeting5: enter/leave Meeting only via bot-swap. No Exit pill.
  btnMeet = nullptr;
  btnMeetExit = nullptr;
  // Splash sky (shown only during the wake clock)
  skyCreate(skyMain, s, 18);
  lv_obj_add_flag(skyMain.cont, LV_OBJ_FLAG_HIDDEN);
  applyMainLayout();
}

static void buildWatch() {
  lv_obj_t *s = scr[SCR_WATCH] = newScreen();
  lv_obj_set_style_bg_color(s, lv_color_black(), 0);
  lv_obj_add_event_cb(s, watchEvent, LV_EVENT_ALL, nullptr);
  skyCreate(skyWatch, s, 20);
  lblTime = mkLabel(s, &lv_font_montserrat_48, FG, LV_ALIGN_TOP_MID, 0, 86, "--:--");
  lblDate = mkLabel(s, &lv_font_montserrat_20, DIM, LV_ALIGN_TOP_MID, 0, 140, "");
  wFace = mkDot(s, 84, BOTS[0].color);
  lv_obj_align(wFace, LV_ALIGN_CENTER, 0, 58);
  lv_obj_add_flag(wFace, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  // Mild Lucius look without transform_angle: taller/narrower + L-up / R-down.
  wEyeL = mkDot(wFace, 11, 0x000000);
  wEyeR = mkDot(wFace, 11, 0x000000);
  lv_obj_set_style_radius(wEyeL, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_radius(wEyeR, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_size(wEyeL, 9, 16);
  lv_obj_set_size(wEyeR, 9, 16);
  lv_obj_set_style_transform_angle(wEyeL, 0, 0);
  lv_obj_set_style_transform_angle(wEyeR, 0, 0);
  lv_obj_clear_flag(wEyeL, LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(wEyeR, LV_OBJ_FLAG_HIDDEN);
  lv_obj_align(wEyeL, LV_ALIGN_CENTER, -14, -7);
  lv_obj_align(wEyeR, LV_ALIGN_CENTER, 14, -1);
  lv_obj_move_foreground(wEyeL);
  lv_obj_move_foreground(wEyeR);
  lblWatchInfo = mkLabel(s, &lv_font_montserrat_20, FG, LV_ALIGN_BOTTOM_MID, 0, -46, "");
  watchDots = mkLabel(s, &lv_font_montserrat_14, DIM, LV_ALIGN_BOTTOM_MID, 0, -24, "");
  updateWatchInfo();
}

static void lockEvent(lv_event_t *e) {
  // Face tap was previously a no-op on SCR_LOCK (only Use PIN had a handler).
  if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
    lv_label_set_text(lblLockStatus, "Touch OK - hold BOOT to unlock");
  }
}

static void buildLock() {
  lv_obj_t *s = scr[SCR_LOCK] = newScreen();
  lv_obj_add_event_cb(s, lockEvent, LV_EVENT_CLICKED, nullptr);
  avatarCreate(avLock, s, -28);
  lblLockMsg = mkLabel(s, &lv_font_montserrat_24, AMBER, LV_ALIGN_TOP_MID, 0, 28, "Locked");
  lblLockHint = mkLabel(s, &lv_font_montserrat_14, DIM, LV_ALIGN_TOP_MID, 0, 220, "Hold BOOT, say passphrase");
  lblLockStatus = mkLabel(s, &lv_font_montserrat_14, FG, LV_ALIGN_TOP_MID, 0, 242, "");
  btnPattern = mkButton(s, "Pattern", LV_ALIGN_BOTTOM_MID, -78, -36, [](lv_event_t *) { fire(A_USE_PATTERN); }, 0x2A3A4A);
  btnVoice = mkButton(s, "Speak", LV_ALIGN_BOTTOM_MID, 0, -36, [](lv_event_t *) { fire(A_USE_VOICE); }, 0x2A3A4A);
  lv_obj_add_flag(btnVoice, LV_OBJ_FLAG_HIDDEN);  // lock5: this screen IS the voice mode; button not needed
  btnVoiceCancel = mkButton(s, "Cancel", LV_ALIGN_BOTTOM_MID, 0, -36, [](lv_event_t *) { fire(A_VOICE_CANCEL); }, 0x4A2A2A);
  lv_obj_add_flag(btnVoiceCancel, LV_OBJ_FLAG_HIDDEN);
  btnPin = mkButton(s, "PIN", LV_ALIGN_BOTTOM_MID, 78, -36, [](lv_event_t *) { fire(A_USE_PIN); });
  lv_obj_add_flag(btnPin, LV_OBJ_FLAG_HIDDEN);  // lock4: shown only when a PIN is set
  lv_obj_set_size(btnPattern, 88, 40);
  lv_obj_set_size(btnVoice, 100, 40);
  lv_obj_set_size(btnPin, 72, 40);
}


static int patCellAt(lv_coord_t x, lv_coord_t y) {
  // 3x3 grid centered; cell centres at offsets -56,0,56 from screen centre (180,180)
  const int cx0 = 180, cy0 = 168, step = 56, hit = 28;
  for (int r = 0; r < 3; r++) {
    for (int c = 0; c < 3; c++) {
      int i = r * 3 + c;
      int cx = cx0 + (c - 1) * step;
      int cy = cy0 + (r - 1) * step;
      if (abs((int)x - cx) <= hit && abs((int)y - cy) <= hit) return i;
    }
  }
  return -1;
}

static void patRefreshTrail() {
  if (!patTrail) return;
  if (patLen < 1) {
    lv_obj_add_flag(patTrail, LV_OBJ_FLAG_HIDDEN);
    return;
  }
  for (uint8_t i = 0; i < patLen; i++) {
    int cell = patSeq[i];
    int r = cell / 3, c = cell % 3;
    patPts[i].x = 180 + (c - 1) * 56;
    patPts[i].y = 168 + (r - 1) * 56;
  }
  lv_line_set_points(patTrail, patPts, patLen);
  lv_obj_clear_flag(patTrail, LV_OBJ_FLAG_HIDDEN);
}

static void patHighlight(int cell, bool on) {
  if (cell < 0 || cell > 8 || !patDots[cell]) return;
  lv_obj_set_style_bg_color(patDots[cell], lv_color_hex(on ? 0x13B8A3 : 0x5A6178), 0);
  lv_obj_set_style_bg_opa(patDots[cell], on ? LV_OPA_COVER : LV_OPA_70, 0);
}

static void patResetTrail() {
  for (int i = 0; i < 9; i++) patHighlight(i, false);
  patLen = 0;
  patDrawing = false;
  patRefreshTrail();
}

static void patAddCell(int cell) {
  if (cell < 0 || cell > 8) return;
  for (uint8_t i = 0; i < patLen; i++) if (patSeq[i] == (uint8_t)cell) return;
  if (patLen >= 9) return;
  patSeq[patLen++] = (uint8_t)cell;
  patHighlight(cell, true);
  patRefreshTrail();
}

static void patSubmit() {
  if (patLen < 5) {
    lv_label_set_text(lblPatStatus, "Connect at least 5 dots");
    patResetTrail();
    return;
  }
  if (patEnroll) {
    if (patEnroll1Len == 0) {
      memcpy(patEnroll1, patSeq, patLen);
      patEnroll1Len = patLen;
      lv_label_set_text(lblPatStatus, "Draw again to confirm");
      patResetTrail();
      return;
    }
    bool same = patEnroll1Len == patLen && memcmp(patEnroll1, patSeq, patLen) == 0;
    if (!same) {
      lv_label_set_text(lblPatStatus, "Mismatch - try again");
      patEnroll1Len = 0;
      patShakeUntil = millis() + 450;
      patResetTrail();
      return;
    }
    // encode sequence as hex string for main (cells as chars '0'+n)
    char buf[12];
    for (uint8_t i = 0; i < patLen; i++) buf[i] = (char)('0' + patSeq[i]);
    buf[patLen] = 0;
    patEnroll1Len = 0;
    fire(A_PATTERN_ENROLL_DONE, patLen, buf);
    patResetTrail();
    return;
  }
  char buf[12];
  for (uint8_t i = 0; i < patLen; i++) buf[i] = (char)('0' + patSeq[i]);
  buf[patLen] = 0;
  fire(A_PATTERN_SUBMIT, patLen, buf);
  patResetTrail();
}

static void patTouch(lv_event_t *e) {
  lv_event_code_t c = lv_event_get_code(e);
  lv_indev_t *in = lv_indev_get_act();
  if (!in) return;
  lv_point_t pt;
  lv_indev_get_point(in, &pt);
  if (c == LV_EVENT_PRESSED) {
    patDrawing = true;
    patLen = 0;
    for (int i = 0; i < 9; i++) patHighlight(i, false);
    int cell = patCellAt(pt.x, pt.y);
    if (cell >= 0) patAddCell(cell);
  } else if (c == LV_EVENT_PRESSING && patDrawing) {
    int cell = patCellAt(pt.x, pt.y);
    if (cell >= 0) patAddCell(cell);
  } else if (c == LV_EVENT_RELEASED || c == LV_EVENT_PRESS_LOST) {
    if (patDrawing) {
      patDrawing = false;
      patSubmit();
    }
  }
}

static void buildPattern() {
  lv_obj_t *s = scr[SCR_PATTERN] = newScreen();
  lv_obj_add_flag(s, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_clear_flag(s, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_event_cb(s, patTouch, LV_EVENT_ALL, nullptr);
  lblPatTitle = mkLabel(s, &lv_font_montserrat_20, AMBER, LV_ALIGN_TOP_MID, 0, 36, "Draw pattern");
  lblPatStatus = mkLabel(s, &lv_font_montserrat_14, DIM, LV_ALIGN_TOP_MID, 0, 62, "");
  patTrail = lv_line_create(s);
  lv_obj_set_style_line_width(patTrail, 4, 0);
  lv_obj_set_style_line_color(patTrail, lv_color_hex(0x13B8A3), 0);
  lv_obj_set_style_line_rounded(patTrail, true, 0);
  lv_obj_add_flag(patTrail, LV_OBJ_FLAG_HIDDEN);
  for (int r = 0; r < 3; r++) {
    for (int c = 0; c < 3; c++) {
      int i = r * 3 + c;
      patDots[i] = lv_obj_create(s);
      lv_obj_remove_style_all(patDots[i]);
      lv_obj_set_size(patDots[i], 22, 22);
      lv_obj_set_style_radius(patDots[i], LV_RADIUS_CIRCLE, 0);
      lv_obj_set_style_bg_color(patDots[i], lv_color_hex(0x5A6178), 0);
      lv_obj_set_style_bg_opa(patDots[i], LV_OPA_70, 0);
      lv_obj_clear_flag(patDots[i], LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
      lv_obj_align(patDots[i], LV_ALIGN_TOP_LEFT, 180 + (c - 1) * 56 - 11, 168 + (r - 1) * 56 - 11);
    }
  }
  // lock5b: no Speak button. Holding BOOT on this screen sends the passphrase directly;
  // this hint shows only when a passphrase is set (and never while setting a pattern).
  lblPatVoiceHint = mkLabel(s, &lv_font_montserrat_14, DIM, LV_ALIGN_BOTTOM_MID, 0, -76, "Hold BOOT: say passphrase");
  if (!voiceAvail) lv_obj_add_flag(lblPatVoiceHint, LV_OBJ_FLAG_HIDDEN);
  btnPatPin = mkButton(s, "PIN", LV_ALIGN_BOTTOM_MID, 0, -28,
           [](lv_event_t *) { fire(A_USE_PIN); }, 0x2A3A4A);
  lv_obj_add_flag(btnPatPin, LV_OBJ_FLAG_HIDDEN);  // lock4: shown only when a PIN is set
}

static void buildLockAnime() {
  lv_obj_t *s = scr[SCR_LOCK_ANIME] = newScreen();
  lblAnimeIcon = mkLabel(s, &lv_font_montserrat_48, AMBER, LV_ALIGN_CENTER, 0, -20, LV_SYMBOL_EYE_CLOSE);
  lblAnimeMsg = mkLabel(s, &lv_font_montserrat_20, FG, LV_ALIGN_CENTER, 0, 40, "Locking...");
}


static void buildPin() {
  lv_obj_t *s = scr[SCR_PIN] = newScreen();
  lblPinTitle = mkLabel(s, &lv_font_montserrat_14, AMBER, LV_ALIGN_TOP_MID, 0, 24, "");
  lblPinDots = mkLabel(s, &lv_font_montserrat_20, FG, LV_ALIGN_TOP_MID, 0, 44, "Enter PIN");
  static const char *map[] = {"1", "2", "3", "\n", "4", "5", "6", "\n", "7", "8", "9", "\n",
                              LV_SYMBOL_CLOSE, "0", LV_SYMBOL_BACKSPACE, "\n", LV_SYMBOL_OK, ""};
  lv_obj_t *m = lv_btnmatrix_create(s);
  lv_btnmatrix_set_map(m, map);
  lv_obj_set_size(m, 230, 250);
  lv_obj_align(m, LV_ALIGN_TOP_MID, 0, 76);
  lv_obj_set_style_bg_opa(m, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(m, 0, 0);
  lv_obj_set_style_bg_color(m, lv_color_hex(0x262A3A), LV_PART_ITEMS);
  lv_obj_set_style_text_color(m, FG, LV_PART_ITEMS);
  lv_obj_set_style_text_font(m, &lv_font_montserrat_20, LV_PART_ITEMS);
  lv_obj_add_event_cb(m, pinEvent, LV_EVENT_VALUE_CHANGED, nullptr);
}

static void buildList() {
  lv_obj_t *s = scr[SCR_LIST] = newScreen();
  lv_obj_add_event_cb(s, backGesture, LV_EVENT_GESTURE, nullptr);
  listTitle = mkLabel(s, &lv_font_montserrat_20, FG, LV_ALIGN_TOP_MID, 0, 30);
  listObj = lv_list_create(s);
  lv_obj_set_size(listObj, 300, 270);
  lv_obj_align(listObj, LV_ALIGN_TOP_MID, 0, 62);
  lv_obj_set_style_bg_opa(listObj, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(listObj, 0, 0);
  fontList = lv_font_simsun_16_cjk;
  fontList.fallback = &lv_font_cjk_30;
  lv_obj_set_style_text_font(listObj, &fontList, 0);
  lv_obj_add_flag(listObj, LV_OBJ_FLAG_GESTURE_BUBBLE);
}

static void settingsClick(lv_event_t *e) { fire(A_SETTING_ITEM, (int)(intptr_t)lv_event_get_user_data(e)); }

static void buildSettings() {
  lv_obj_t *s = scr[SCR_SETTINGS] = newScreen();
  lv_obj_add_event_cb(s, backGesture, LV_EVENT_GESTURE, nullptr);
  settingsTitle = mkLabel(s, &fontList, FG, LV_ALIGN_TOP_MID, 0, 30, LV_SYMBOL_SETTINGS " Settings");
  settingsList = lv_list_create(s);
  lv_obj_set_size(settingsList, 250, 260);
  lv_obj_align(settingsList, LV_ALIGN_TOP_MID, 0, 62);
  lv_obj_set_style_bg_opa(settingsList, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(settingsList, 0, 0);
  lv_obj_set_style_text_font(settingsList, &fontList, 0);
}

static void buildWifi() {
  lv_obj_t *s = scr[SCR_WIFI] = newScreen();
  mkLabel(s, &lv_font_montserrat_20, FG, LV_ALIGN_TOP_MID, 0, 26, LV_SYMBOL_WIFI " Wi-Fi setup");
  wifiQr = lv_qrcode_create(s, 110, lv_color_black(), lv_color_white());
  lv_obj_align(wifiQr, LV_ALIGN_TOP_MID, 0, 58);
  lblWifi = mkLabel(s, &lv_font_montserrat_14, FG, LV_ALIGN_TOP_MID, 0, 176);
  lblWifiStatus = mkLabel(s, &lv_font_montserrat_14, AMBER, LV_ALIGN_TOP_MID, 0, 270);
  mkButton(s, "Done", LV_ALIGN_BOTTOM_MID, 0, -26, [](lv_event_t *) { fire(A_WIFI_CANCEL); });
}



// ---- meeting7: reusable big-button choice UI ----
static lv_obj_t *lblChoicePrompt;
static lv_obj_t *btnChoice[4];
static lv_obj_t *lblChoiceHint;
static char choiceIdBuf[96];
static int choiceN = 0;

static void choiceBtnCb(lv_event_t *e) {
  int idx = (int)(intptr_t)lv_event_get_user_data(e);
  if (idx < 0 || idx >= choiceN) return;
  fire(A_CHOICE, idx, choiceIdBuf);
}

static lv_obj_t *mkChoiceButton(lv_obj_t *p, int idx, uint32_t col) {
  lv_obj_t *b = lv_btn_create(p);
  lv_obj_set_size(b, 240, 56);
  lv_obj_set_style_bg_color(b, lv_color_hex(col), 0);
  lv_obj_set_style_radius(b, 18, 0);
  lv_obj_add_event_cb(b, choiceBtnCb, LV_EVENT_CLICKED, (void *)(intptr_t)idx);
  lv_obj_t *l = lv_label_create(b);
  lv_label_set_text(l, "-");
  lv_obj_set_style_text_font(l, &lv_font_montserrat_28, 0);
  lv_obj_center(l);
  lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
  return b;
}

static void buildChoice() {
  lv_obj_t *s = scr[SCR_CHOICE] = newScreen();
  lblChoicePrompt = mkLabel(s, &lv_font_montserrat_24, FG, LV_ALIGN_TOP_MID, 0, 42, "Choose");
  lv_obj_set_width(lblChoicePrompt, 280);
  lv_label_set_long_mode(lblChoicePrompt, LV_LABEL_LONG_WRAP);
  lv_obj_set_style_text_align(lblChoicePrompt, LV_TEXT_ALIGN_CENTER, 0);
  static const uint32_t cols[4] = { 0x1B7A6E, 0x3A4258, 0x2A3A4A, 0x2A3A4A };
  for (int i = 0; i < 4; i++) btnChoice[i] = mkChoiceButton(s, i, cols[i]);
  lblChoiceHint = mkLabel(s, &lv_font_montserrat_14, AMBER, LV_ALIGN_BOTTOM_MID, 0, -28, "Tap a button");
}

void uiShowChoice(const char *prompt, const char *const *options, int nOptions, const char *choiceId) {
  if (!scr[SCR_CHOICE]) return;
  if (nOptions < 1) nOptions = 1;
  if (nOptions > 4) nOptions = 4;
  choiceN = nOptions;
  strlcpy(choiceIdBuf, choiceId ? choiceId : "", sizeof choiceIdBuf);
  lv_label_set_text(lblChoicePrompt, prompt && prompt[0] ? prompt : "Choose");
  const int baseY = (nOptions <= 2) ? 130 : 110;
  const int gap = (nOptions <= 2) ? 70 : 58;
  for (int i = 0; i < 4; i++) {
    if (i < nOptions) {
      lv_obj_t *lab = lv_obj_get_child(btnChoice[i], 0);
      if (lab) lv_label_set_text(lab, options[i] ? options[i] : "-");
      lv_obj_align(btnChoice[i], LV_ALIGN_TOP_MID, 0, baseY + i * gap);
      lv_obj_clear_flag(btnChoice[i], LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_obj_add_flag(btnChoice[i], LV_OBJ_FLAG_HIDDEN);
    }
  }
  show(SCR_CHOICE);
}


static lv_obj_t *lblVolPct, *barVol;
static void buildVolume() {
  lv_obj_t *s = scr[SCR_VOLUME] = newScreen();
  lv_obj_add_event_cb(s, backGesture, LV_EVENT_GESTURE, nullptr);
  mkLabel(s, &lv_font_montserrat_24, FG, LV_ALIGN_TOP_MID, 0, 40, LV_SYMBOL_VOLUME_MAX "  Volume");
  lblVolPct = mkLabel(s, &lv_font_montserrat_48, FG, LV_ALIGN_CENTER, 0, -46, "--%");
  barVol = lv_bar_create(s);
  lv_obj_set_size(barVol, 220, 22);
  lv_obj_align(barVol, LV_ALIGN_CENTER, 0, 10);
  lv_bar_set_range(barVol, 0, 100);
  lv_obj_set_style_bg_color(barVol, lv_color_hex(0x262A3A), LV_PART_MAIN);
  lv_obj_set_style_bg_color(barVol, lv_color_hex(0x13B8A3), LV_PART_INDICATOR);
  lv_obj_t *bm = mkButton(s, LV_SYMBOL_MINUS, LV_ALIGN_CENTER, -66, 74, [](lv_event_t *) { fire(A_VOL_DOWN); });
  lv_obj_t *bp = mkButton(s, LV_SYMBOL_PLUS, LV_ALIGN_CENTER, 66, 74, [](lv_event_t *) { fire(A_VOL_UP); });
  lv_obj_set_size(bm, 96, 70);
  lv_obj_set_size(bp, 96, 70);
  lv_obj_set_style_text_font(lv_obj_get_child(bm, 0), &lv_font_montserrat_32, 0);
  lv_obj_set_style_text_font(lv_obj_get_child(bp, 0), &lv_font_montserrat_32, 0);
  mkButton(s, "Done", LV_ALIGN_BOTTOM_MID, 0, -24, [](lv_event_t *) { fire(A_BACK); });
}

void uiShowVolumeScreen(int percent) {
  char b[12];
  snprintf(b, sizeof b, "%d%%", percent);
  lv_label_set_text(lblVolPct, b);
  lv_bar_set_value(barVol, percent, LV_ANIM_OFF);
  if (cur != SCR_VOLUME) show(SCR_VOLUME);
}

// ===================== public =====================
void uiInit(UiActionCb cb) {
  actionCb = cb;
  lv_init();
  const size_t lines = 40;  // match LCD bounce; full-width flush = one RAMWR
  lv_color_t *b1 = (lv_color_t *)heap_caps_malloc(LCD_W * lines * sizeof(lv_color_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  lv_color_t *b2 = (lv_color_t *)heap_caps_malloc(LCD_W * lines * sizeof(lv_color_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  lv_disp_draw_buf_init(&drawBuf, b1, b2, LCD_W * lines);
  lv_disp_drv_init(&dispDrv);
  dispDrv.hor_res = LCD_W;
  dispDrv.ver_res = LCD_H;
  // full_refresh off: L/R boxes were expand-path artifacts; pure black BG matches clean bands
  dispDrv.flush_cb = flushCb;
  dispDrv.draw_buf = &drawBuf;
  lv_disp_drv_register(&dispDrv);
  lv_indev_drv_init(&indevDrv);
  indevDrv.type = LV_INDEV_TYPE_POINTER;
  indevDrv.read_cb = touchCb;
  lv_indev_drv_register(&indevDrv);

  // CJK-capable fonts before any screen that uses Chinese labels
  fontReply = lv_font_montserrat_32;
  fontReply.fallback = &lv_font_cjk_30;
  fontList = lv_font_simsun_16_cjk;
  fontList.fallback = &lv_font_cjk_30;
  fontStatus = lv_font_montserrat_20;
  fontStatus.fallback = &lv_font_cjk_30;

  buildMain();
  buildWatch();
  buildLock();
  buildPin();
  buildPattern();
  buildLockAnime();
  buildList();
  buildSettings();
  buildWifi();
  buildVolume();
  buildChoice();
  uiSetBot(0);
  uiSetUnread(0);
  lv_scr_load(scr[SCR_MAIN]);
}

static void show(Screen s) {
  cur = s;
  lv_scr_load(scr[s]);
}

Screen uiScreen() { return cur; }
void uiShowMain() { show(SCR_MAIN); }
void uiShowWatch() { updateWatchInfo(); skyWatch.phase = -1; skyUpdate(skyWatch); show(SCR_WATCH); }
void uiShowLock(bool pinEnabled) {
  avatarSetBot(avLock, botIdx, 45);
  lv_label_set_text(lblLockMsg, "Locked");
  lv_label_set_text(lblLockHint, "Hold BOOT, say passphrase");
  lv_label_set_text(lblLockStatus, "");
  if (btnVoiceCancel) lv_obj_add_flag(btnVoiceCancel, LV_OBJ_FLAG_HIDDEN);
  uiSetPinAvailable(pinEnabled);
  show(SCR_LOCK);
}

// lock5: same screen, set-passphrase layout: no unlock buttons, only Cancel.
void uiShowVoiceEnroll(const char *title, const char *hint) {
  avatarSetBot(avLock, botIdx, 45);
  lv_label_set_text(lblLockMsg, title ? title : "Set passphrase");
  lv_label_set_text(lblLockHint, hint ? hint : "");
  lv_label_set_text(lblLockStatus, "");
  if (btnPattern) lv_obj_add_flag(btnPattern, LV_OBJ_FLAG_HIDDEN);
  if (btnPin) lv_obj_add_flag(btnPin, LV_OBJ_FLAG_HIDDEN);
  if (btnVoiceCancel) lv_obj_clear_flag(btnVoiceCancel, LV_OBJ_FLAG_HIDDEN);
  show(SCR_LOCK);
}

void uiSetVoiceAvailable(bool on) {
  voiceAvail = on;
  if (lblPatVoiceHint) {
    if (on && !patEnroll) lv_obj_clear_flag(lblPatVoiceHint, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(lblPatVoiceHint, LV_OBJ_FLAG_HIDDEN);
  }
}
void uiShowPin(bool enroll) {
  pinEnroll = enroll;
  pinWipe(pinEnroll1);
  uiPinClear();
  lv_label_set_text(lblPinTitle, enroll ? "Set PIN" : "");
  show(SCR_PIN);
}
void uiPinClear() { pinWipe(pinEntry); lv_label_set_text(lblPinDots, pinEnroll ? "4-8 digits" : "Enter PIN"); }
void uiSetPinStatus(const char *s) { pinWipe(pinEntry); lv_label_set_text(lblPinDots, s ? s : "Enter PIN"); }
void uiSetPinAvailable(bool on) {
  pinAvail = on;
  if (btnPin) { if (on) lv_obj_clear_flag(btnPin, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(btnPin, LV_OBJ_FLAG_HIDDEN); }
  if (btnPatPin) { if (on) lv_obj_clear_flag(btnPatPin, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(btnPatPin, LV_OBJ_FLAG_HIDDEN); }
}

void uiShowPattern(bool enroll) {
  patEnroll = enroll;
  patEnroll1Len = 0;
  patResetTrail();
  lv_label_set_text(lblPatTitle, enroll ? "Set pattern" : "Draw pattern");
  lv_label_set_text(lblPatStatus, enroll ? "Connect 5+ dots" : "");
  uiSetVoiceAvailable(voiceAvail);  // lock5b: hint only on the unlock layout
  show(SCR_PATTERN);
}

static void animeOpaCb(void *o, int32_t v) { lv_obj_set_style_opa((lv_obj_t *)o, (lv_opa_t)v, 0); }
static void animeDropCb(void *o, int32_t v) { lv_obj_set_style_translate_y((lv_obj_t *)o, v, 0); }
static void animeShutCb(lv_anim_t *a) { lv_label_set_text((lv_obj_t *)a->var, LV_SYMBOL_EYE_CLOSE); }

// ~420 ms: eye-open drops in + fades (300 ms), then shuts. Two small labels only, cheap on 360x360.
void uiShowLockAnime() {
  animeUntil = millis() + 420;
  lv_label_set_text(lblAnimeMsg, "Locking...");
  lv_label_set_text(lblAnimeIcon, LV_SYMBOL_EYE_OPEN);
  show(SCR_LOCK_ANIME);
  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, lblAnimeIcon);
  lv_anim_set_time(&a, 300);
  lv_anim_set_values(&a, LV_OPA_20, LV_OPA_COVER);
  lv_anim_set_exec_cb(&a, animeOpaCb);
  lv_anim_set_ready_cb(&a, animeShutCb);
  lv_anim_start(&a);
  lv_anim_t d;
  lv_anim_init(&d);
  lv_anim_set_var(&d, lblAnimeIcon);
  lv_anim_set_time(&d, 300);
  lv_anim_set_values(&d, -24, 0);
  lv_anim_set_path_cb(&d, lv_anim_path_ease_out);
  lv_anim_set_exec_cb(&d, animeDropCb);
  lv_anim_start(&d);
}

bool uiPatternConfiguredHint(bool on) {
  if (!btnPattern) return false;
  if (on) lv_obj_clear_flag(btnPattern, LV_OBJ_FLAG_HIDDEN);
  else lv_obj_add_flag(btnPattern, LV_OBJ_FLAG_HIDDEN);
  return on;
}

void uiSetPatternStatus(const char *s) {
  if (lblPatStatus) lv_label_set_text(lblPatStatus, s ? s : "");
}

void uiPatternShakeWrong() {
  patShakeUntil = millis() + 450;
  patShakePhase = 0;
  if (lblPatStatus) lv_label_set_text(lblPatStatus, "Wrong pattern");
  for (int i = 0; i < 9; i++) {
    if (patDots[i]) lv_obj_set_style_bg_color(patDots[i], lv_color_hex(0xFC2C3E), 0);
  }
}

void uiPatternClearTrail() { patResetTrail(); }

void uiShowWifi(const String &ap, const String &pass) {
  String qr = "WIFI:T:WPA;S:" + ap + ";P:" + pass + ";;";
  lv_qrcode_update(wifiQr, qr.c_str(), qr.length());
  String t = "1. Scan, or join  " + ap + "\n   password  " + pass + "\n2. Open http://192.168.4.1\n3. Pick your network";
  lv_label_set_text(lblWifi, t.c_str());
  lv_label_set_text(lblWifiStatus, "");
  show(SCR_WIFI);
}

static void listClick(lv_event_t *e) { fire(A_LIST_ITEM, (int)(intptr_t)lv_event_get_user_data(e)); }

void uiShowList(const char *title, const std::vector<String> &items) {
  lv_label_set_text(listTitle, title);
  lv_obj_clean(listObj);
  if (items.empty()) {
    lv_obj_t *empty = lv_list_add_text(listObj, "No messages yet\nSwipe down after a reply");
    lv_obj_set_style_text_color(empty, DIM, 0);
    lv_obj_set_style_text_font(empty, &lv_font_montserrat_14, 0);
  }
  for (size_t i = 0; i < items.size(); i++) {
    lv_obj_t *b = lv_list_add_btn(listObj, nullptr, items[i].c_str());
    lv_obj_set_style_bg_color(b, lv_color_hex(0x1A1D2B), 0);
    lv_obj_set_style_text_color(b, FG, 0);
    lv_obj_set_style_text_font(b, &fontList, 0);
    lv_obj_set_style_pad_ver(b, 10, 0);
    lv_obj_add_flag(b, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_t *lbl = lv_obj_get_child(b, -1);
    if (!lbl) lbl = lv_obj_get_child(b, 0);
    if (lbl) {
      lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
      lv_obj_set_width(lbl, 260);
      lv_obj_set_style_text_font(lbl, &fontList, 0);
      lv_obj_set_style_text_color(lbl, FG, 0);
    }
    lv_obj_add_event_cb(b, listClick, LV_EVENT_CLICKED, (void *)(intptr_t)i);
  }
  show(SCR_LIST);
}

void uiShowSettings(const std::vector<String> &items) {
  lv_obj_clean(settingsList);
  for (size_t i = 0; i < items.size(); i++) {
    lv_obj_t *b = lv_list_add_btn(settingsList, nullptr, items[i].c_str());
    lv_obj_set_style_bg_color(b, lv_color_hex(0x1A1D2B), 0);
    lv_obj_set_style_text_color(b, FG, 0);
    lv_obj_set_style_text_font(b, &fontList, 0);
    lv_obj_set_style_pad_ver(b, 10, 0);
    lv_obj_add_flag(b, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_t *lbl = lv_obj_get_child(b, -1);
    if (!lbl) lbl = lv_obj_get_child(b, 0);
    if (lbl) {
      lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
      lv_obj_set_width(lbl, 210);
      lv_obj_set_style_text_font(lbl, &fontList, 0);
      lv_obj_set_style_text_color(lbl, FG, 0);
    }
    lv_obj_add_event_cb(b, settingsClick, LV_EVENT_CLICKED, (void *)(intptr_t)i);
  }
  show(SCR_SETTINGS);
}

void uiSetSettingsTitle(const char *title) {
  if (settingsTitle && title) lv_label_set_text(settingsTitle, title);
}

void uiSetLinkStatus(bool online) { uiSetLinkState(online ? LINK_ONLINE : LINK_OFFLINE); }

void uiSetLinkState(LinkState st) {
  if (!lblLink) return;
  // Compact phone-style glyph at top-center (visible in the round bezel).
  // Online: green Wi-Fi. Connecting: grey Wi-Fi. Offline: amber warning so cannot-send is obvious.
  if (st == LINK_BT) {  // meeting18: Bluetooth mode (Wi-Fi off)
    lv_label_set_text(lblLink, LV_SYMBOL_BLUETOOTH);
    lv_obj_set_style_text_color(lblLink, lv_color_hex(0x3B82F6), 0);  // blue
  } else if (st == LINK_ONLINE) {
    lv_label_set_text(lblLink, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_color(lblLink, lv_color_hex(0x3DDC84), 0);  // green
  } else if (st == LINK_CONNECTING) {
    lv_label_set_text(lblLink, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_color(lblLink, lv_color_hex(0x8A8F98), 0);  // grey: not verified yet
  } else {
    lv_label_set_text(lblLink, LV_SYMBOL_WARNING);
    lv_obj_set_style_text_color(lblLink, AMBER, 0);
  }
  // Keep hidden during wake clock splash; settleClockWelcome restores it.
  if (!clockSettling) {
    lv_obj_clear_flag(lblLink, LV_OBJ_FLAG_HIDDEN);
    // Clock stays above the icon so the HH:MM is never covered.
    if (lblClock && !lv_obj_has_flag(lblClock, LV_OBJ_FLAG_HIDDEN))
      lv_obj_move_foreground(lblClock);
  }
}

void uiSetBot(int idx) {
  botIdx = idx;
  lv_label_set_text(lblBot, BOTS[idx].name);
  lv_obj_set_style_text_color(lblBot, lv_color_hex(BOTS[idx].color), 0);
  avatarSetBot(avMain, idx, 100);
  avatarSetBot(avLock, idx, 45);
  if (wFace) lv_obj_set_style_bg_color(wFace, lv_color_hex(BOTS[idx].color), 0);
  updateWatchInfo();
}

void uiSetMood(Mood m) { mood = m; }
void uiSetStatus(const char *s) {
  busyBase = nullptr;
  lv_label_set_text(lblStatus, s);
  if (lblStatus) {
    if (captionShown) lv_obj_add_flag(lblStatus, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_clear_flag(lblStatus, LV_OBJ_FLAG_HIDDEN);
  }
}

void uiSetMeetingMode(bool on) {
  // meeting6: no Exit pill; flag kept for callers / future chrome.
  meetingUiOn = on;
}

void uiSetBusy(const char *base) {
  busyBase = base;
  busyDots = 0;
  busyLastMs = 0;
  if (base) {
    if (lblStatus) {
      lv_label_set_text_fmt(lblStatus, "%s.", base);
      // Never show status on top of scrolling credits.
      if (captionShown) lv_obj_add_flag(lblStatus, LV_OBJ_FLAG_HIDDEN);
      else lv_obj_clear_flag(lblStatus, LV_OBJ_FLAG_HIDDEN);
    }
    Serial.printf("ui busy: %s\n", base);
  }
}

static lv_obj_t *lblVolToast = nullptr;
static uint32_t volToastUntil = 0;

void uiShowVolume(int percent) {
  if (!scr[SCR_MAIN]) return;
  if (!lblVolToast) {
    lblVolToast = lv_label_create(scr[SCR_MAIN]);
    lv_obj_set_style_text_font(lblVolToast, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(lblVolToast, FG, 0);
    lv_obj_set_style_bg_color(lblVolToast, lv_color_hex(0x1A1E2A), 0);
    lv_obj_set_style_bg_opa(lblVolToast, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(lblVolToast, 16, 0);
    lv_obj_set_style_pad_all(lblVolToast, 12, 0);
    lv_obj_set_style_text_align(lblVolToast, LV_TEXT_ALIGN_CENTER, 0);
  }
  char buf[24];
  snprintf(buf, sizeof buf, LV_SYMBOL_VOLUME_MAX " %d%%", percent);
  lv_label_set_text(lblVolToast, buf);
  lv_obj_clear_flag(lblVolToast, LV_OBJ_FLAG_HIDDEN);
  lv_obj_align(lblVolToast, LV_ALIGN_CENTER, 0, 40);
  volToastUntil = millis() + 1200;
}

void uiSetCaption(const String &raw) {
  String s = sanitizeForFont(raw, &fontReply);
  s.trim();
  lv_label_set_text(lblCaption, s.c_str());
  bool show = s.length() > 0;
  if (show != captionShown) {
    captionShown = show;
    if (!clockSettling) applyMainLayout();
  }
  creditsOffset = 0;
  creditsStartMs = millis();
  creditsRolling = show;
  creditsFinishedOnce = !show;
  creditsClearAt = 0;
  if (!show) {
    setAvatarDim(false);
    if (speakEndedPendingIdle) { speakEndedPendingIdle = false; creditsDoneFlag = true; }
  } else {
    setAvatarDim(true);
  }
  // Start first line near vertical middle of the round screen, then scroll up.
  {
    int viewH = captionClip ? (int)lv_obj_get_height(captionClip) : 280;
    if (viewH < 1) viewH = 280;
    lv_obj_align(lblCaption, LV_ALIGN_TOP_MID, 0, show ? (viewH / 2) : 0);
  }
  if (show && captionClip) lv_obj_move_foreground(captionClip);
  // Slightly brighter while there is reply text
  lv_obj_set_style_text_color(lblCaption, s.length() ? FG : DIM, 0);
}
void uiSetUnread(int n) {
  unread = n;
  if (n > 0) { lv_label_set_text_fmt(lblBadge, "%d", n); lv_obj_clear_flag(lblBadge, LV_OBJ_FLAG_HIDDEN); }
  else lv_obj_add_flag(lblBadge, LV_OBJ_FLAG_HIDDEN);
  updateWatchInfo();
}
void uiSetBattery(int soc, bool charging) {
  battSoc = soc;
  battChg = charging;
  if (soc < 0) lv_label_set_text(lblBatt, "");
  else lv_label_set_text_fmt(lblBatt, "%s%d%%", charging ? LV_SYMBOL_CHARGE " " : "", soc);
  updateWatchInfo();
}
void uiSetLockStatus(const char *s) { lv_label_set_text(lblLockStatus, s); }
void uiSetWifiStatus(const char *s) { lv_label_set_text(lblWifiStatus, s); }
void uiSetMicLevel(int l) { micLevel = l; }

static void fillClockLabel(lv_obj_t *lbl) {
  time_t tt = time(nullptr);
  struct tm lt;
  localtime_r(&tt, &lt);
  if (lt.tm_year >= 124) {
    char b[16];
    strftime(b, sizeof b, "%H:%M", &lt);
    lv_label_set_text(lbl, b);
  } else {
    lv_label_set_text(lbl, "--:--");
  }
}

void uiStartClockWelcome() {
  if (cur != SCR_MAIN) uiShowMain();
  if (!lblClock) return;
  fillClockLabel(lblClock);
  lv_obj_set_style_text_font(lblClock, &lv_font_montserrat_48, 0);
  lv_obj_clear_flag(lblClock, LV_OBJ_FLAG_HIDDEN);
  lv_obj_align(lblClock, LV_ALIGN_TOP_MID, 0, 84);
  lv_obj_move_foreground(lblClock);
  skyMain.phase = -1;
  skyUpdate(skyMain);
  vis(skyMain.cont, true);
  // Bot face stays visible under the clock; hide text chrome
  vis(lblBot, false);
  vis(lblBadge, false);
  vis(lblLink, false);
  vis(captionClip, false);
  vis(lblStatus, false);
  vis(avMain.cont, true);
  lv_obj_align(avMain.cont, LV_ALIGN_CENTER, 0, FACE_Y_SPLASH);
  clockWelcomeUntil = millis() + 3000;
  clockSettling = true;
  Serial.printf("clock welcome start (3s)\n");
}

static void settleClockWelcome() {
  if (!lblClock) return;
  lv_obj_set_style_text_font(lblClock, &lv_font_montserrat_20, 0);
  fillClockLabel(lblClock);
  lv_obj_align(lblClock, LV_ALIGN_TOP_MID, 0, 30);  // under Wi-Fi + battery row
  vis(lblClock, true);
  lv_obj_move_foreground(lblClock);
  vis(skyMain.cont, false);
  vis(avMain.cont, true);
  if (lblBadge && unread > 0) vis(lblBadge, true);
  if (lblLink) {
    const char *t = lv_label_get_text(lblLink);
    if (t && t[0]) vis(lblLink, true);
  }
  clockSettling = false;
  clockWelcomeUntil = 0;
  applyMainLayout();
}

void uiNotifySpeakEnded() {
  speakEndedPendingIdle = true;
  if (!captionShown || !lblCaption) {
    speakEndedPendingIdle = false;
    setAvatarDim(false);
    creditsDoneFlag = true;
    Serial.println("credits: speak end, no caption -> done");
    return;
  }
  // Ensure 3s hold after scroll; if scroll already done, keep/refresh clear deadline.
  if (creditsFinishedOnce && !creditsClearAt) creditsClearAt = millis() + 3000;
  uiSetMood(MOOD_SPEAK);
  if (lblStatus) lv_obj_add_flag(lblStatus, LV_OBJ_FLAG_HIDDEN);
  Serial.println("credits: speak end -> wait scroll/hold");
}

bool uiTakeCreditsDone() {
  bool f = creditsDoneFlag;
  creditsDoneFlag = false;
  return f;
}

void uiFlush() {
  lv_timer_handler();
  // One extra pass helps the status label paint before a blocking beep.
  lv_timer_handler();
}

void uiLoop() {
  uint32_t nowUi = millis();
  if (pendingReplayAt && nowUi >= pendingReplayAt) {
    pendingReplayAt = 0;
    if (cur == SCR_MAIN) fire(A_REPLAY);
  }
  if (animeUntil && nowUi >= animeUntil) {
    animeUntil = 0;
    fire(A_LOCK_ANIME_DONE);
  }
  if (patShakeUntil) {
    if (nowUi >= patShakeUntil) {
      patShakeUntil = 0;
      for (int i = 0; i < 9; i++) if (patDots[i]) {
        lv_obj_set_style_bg_color(patDots[i], lv_color_hex(0x5A6178), 0);
        lv_obj_set_style_bg_opa(patDots[i], LV_OPA_70, 0);
      }
      if (scr[SCR_PATTERN]) lv_obj_set_style_translate_x(scr[SCR_PATTERN], 0, 0);
    } else {
      int dx = ((nowUi / 40) & 1) ? 6 : -6;
      if (scr[SCR_PATTERN]) lv_obj_set_style_translate_x(scr[SCR_PATTERN], dx, 0);
    }
  }

  static uint32_t lastAnim = 0, lastClock = 0;
  uint32_t now = millis();

  if (clockSettling && clockWelcomeUntil && (int32_t)(now - clockWelcomeUntil) >= 0) {
    settleClockWelcome();
  }
  if (lblVolToast && volToastUntil && (int32_t)(now - volToastUntil) >= 0) {
    lv_obj_add_flag(lblVolToast, LV_OBJ_FLAG_HIDDEN);
    volToastUntil = 0;
  }

  if (now - lastAnim >= 40) {
    lastAnim = now;
    if (cur == SCR_MAIN) avatarAnimate(avMain, mood, now);
    else if (cur == SCR_LOCK) avatarAnimate(avLock, MOOD_LOCKED, now);
    // pattern/anime screens have no avatar ring
    else if (cur == SCR_WATCH && wEyeL) {
      int eh = ((now % 3800) < 130) ? 3 : 16;
      lv_obj_clear_flag(wEyeL, LV_OBJ_FLAG_HIDDEN);
      lv_obj_clear_flag(wEyeR, LV_OBJ_FLAG_HIDDEN);
      lv_obj_set_style_bg_opa(wEyeL, LV_OPA_COVER, 0);
      lv_obj_set_style_bg_opa(wEyeR, LV_OPA_COVER, 0);
      lv_obj_set_height(wEyeL, eh);
      lv_obj_set_height(wEyeR, eh);
      lv_obj_move_foreground(wEyeL);
      lv_obj_move_foreground(wEyeR);
    }
    if (busyBase && now - busyLastMs >= 400) {
      busyLastMs = now;
      busyDots = (busyDots + 1) % 3;
      lv_label_set_text_fmt(lblStatus, "%s%s", busyBase, busyDots == 0 ? "." : busyDots == 1 ? ".." : "...");
    }

    // Movie end-credits: start mid-screen as soon as reply text arrives; crawl ~2.5s/line.
    // Do not gate on MOOD_SPEAK - caption shows during prefetch/WORK before TTS.
    if (cur == SCR_MAIN && captionShown && lblCaption && captionClip) {
      lv_obj_move_foreground(captionClip);
      lv_obj_update_layout(lblCaption);
      int textH = lv_obj_get_height(lblCaption);
      int viewH = lv_obj_get_height(captionClip);
      if (viewH < 1) viewH = 280;
      const lv_font_t *f = lv_obj_get_style_text_font(lblCaption, 0);
      int lineH = f ? lv_font_get_line_height(f) : 36;
      if (lineH < 8) lineH = 36;
      // Continuous crawl: lineH px every 2500 ms (~0.4 * lineH px/s).
      const int msPerLine = 2500;
      if (!creditsStartMs) creditsStartMs = now;
      int elapsed = (int)(now - creditsStartMs);
      int yStart = viewH / 2;                 // first line ~middle of clip (~screen centre)
      int yEnd = -(textH + lineH);            // last line clears the top
      int y = yStart - (elapsed * lineH / msPerLine);
      if (y < yEnd) {
        y = yEnd;
        if (!creditsFinishedOnce) {
          creditsFinishedOnce = true;
          creditsClearAt = now + 3000;  // hold text 3s after scroll stops
          Serial.printf("credits: scroll finished (ms/line=%d lineH=%d); clear in 3s\n", msPerLine, lineH);
        }
      }
      lv_obj_align(lblCaption, LV_ALIGN_TOP_MID, 0, y);
      creditsRolling = !creditsFinishedOnce;
      // Clear only after: scroll done + 3s hold + TTS finished (or text-only).
      if (speakEndedPendingIdle && creditsFinishedOnce && creditsClearAt &&
          (int32_t)(now - creditsClearAt) >= 0) {
        speakEndedPendingIdle = false;
        creditsRolling = false;
        creditsClearAt = 0;
        setAvatarDim(false);
        uiSetCaption("");
        creditsDoneFlag = true;
        Serial.println("credits: done after scroll+3s+TTS");
      }
    }
  }

  if (now - lastClock >= 1000) {
    lastClock = now;
    if (cur == SCR_WATCH) skyUpdate(skyWatch);
    if (cur == SCR_WATCH) {
      time_t tt = time(nullptr);
      struct tm lt;
      localtime_r(&tt, &lt);
      if (lt.tm_year >= 124) {
        char b[32];
        strftime(b, sizeof b, "%H:%M", &lt);
        lv_label_set_text(lblTime, b);
        strftime(b, sizeof b, "%a %d %b", &lt);
        lv_label_set_text(lblDate, b);
      } else {
        lv_label_set_text(lblTime, "--:--");
        lv_label_set_text(lblDate, "time not set");
      }
    } else if (cur == SCR_MAIN && lblClock && !lv_obj_has_flag(lblClock, LV_OBJ_FLAG_HIDDEN)) {
      fillClockLabel(lblClock);
    }
  }
  lv_timer_handler();
}
