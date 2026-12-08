# -*- coding: utf-8 -*-
from pathlib import Path
p = Path(__file__).resolve().parent.parent / "src" / "ui.cpp"
text = p.read_text(encoding="utf-8")
orig = text

def must_replace(old, new, label):
    global text
    if old not in text:
        raise SystemExit(f"MISSING [{label}]: {old[:80]!r}")
    text = text.replace(old, new, 1)
    print("ok", label)

must_replace("static lv_obj_t *scr[8];", "static lv_obj_t *scr[10];", "scr array")

must_replace(
"""static lv_obj_t *lblLockMsg, *lblLockHint, *lblLockStatus, *btnPin;
static lv_obj_t *lblPinDots;
static String pinEntry;""",
"""static lv_obj_t *lblLockMsg, *lblLockHint, *lblLockStatus, *btnPin, *btnPattern, *btnVoice;
static lv_obj_t *lblPinDots;
static String pinEntry;

// ---- pattern lock (3x3) ----
static lv_obj_t *patDots[9], *patLineLayer, *lblPatTitle, *lblPatStatus;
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
static uint32_t lastMainTapMs = 0;""",
"lock/pattern state")

must_replace(
"""static void mainEvent(lv_event_t *e) {
  lv_event_code_t c = lv_event_get_code(e);
  if (c == LV_EVENT_GESTURE) {
    lv_dir_t d = lv_indev_get_gesture_dir(lv_indev_get_act());
    // Finger swipe down (DIR_BOTTOM) -> previous messages (Recent)
    if (d == LV_DIR_LEFT) fire(A_NEXT_BOT);
    else if (d == LV_DIR_RIGHT) fire(A_PREV_BOT);
    else if (d == LV_DIR_BOTTOM) fire(A_RECENT);
    else if (d == LV_DIR_TOP) fire(A_VOLUME);  // swipe up = volume page
    lv_indev_wait_release(lv_indev_get_act());
  } else if (c == LV_EVENT_CLICKED) {
    fire(A_REPLAY);
  } else if (c == LV_EVENT_LONG_PRESSED) {
    fire(A_SETTINGS);
  }
}""",
"""static void mainEvent(lv_event_t *e) {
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
}""",
"mainEvent double-tap")

must_replace(
"""static void buildLock() {
  lv_obj_t *s = scr[SCR_LOCK] = newScreen();
  lv_obj_add_event_cb(s, lockEvent, LV_EVENT_CLICKED, nullptr);
  avatarCreate(avLock, s, -28);
  lblLockMsg = mkLabel(s, &lv_font_montserrat_24, AMBER, LV_ALIGN_TOP_MID, 0, 28, "Passphrase");
  lblLockHint = mkLabel(s, &lv_font_montserrat_14, DIM, LV_ALIGN_TOP_MID, 0, 236, "Hold BOOT and say it");
  lblLockStatus = mkLabel(s, &lv_font_montserrat_14, FG, LV_ALIGN_TOP_MID, 0, 258, "");
  btnPin = mkButton(s, "Use PIN", LV_ALIGN_BOTTOM_MID, 0, -36, [](lv_event_t *) { fire(A_USE_PIN); });
}""",
"""static void buildLock() {
  lv_obj_t *s = scr[SCR_LOCK] = newScreen();
  lv_obj_add_event_cb(s, lockEvent, LV_EVENT_CLICKED, nullptr);
  avatarCreate(avLock, s, -28);
  lblLockMsg = mkLabel(s, &lv_font_montserrat_24, AMBER, LV_ALIGN_TOP_MID, 0, 28, "Locked");
  lblLockHint = mkLabel(s, &lv_font_montserrat_14, DIM, LV_ALIGN_TOP_MID, 0, 220, "Hold BOOT and say passphrase");
  lblLockStatus = mkLabel(s, &lv_font_montserrat_14, FG, LV_ALIGN_TOP_MID, 0, 242, "");
  btnPattern = mkButton(s, "Pattern", LV_ALIGN_BOTTOM_MID, -78, -36, [](lv_event_t *) { fire(A_USE_PATTERN); }, 0x2A3A4A);
  btnVoice = mkButton(s, "Say phrase", LV_ALIGN_BOTTOM_MID, 0, -36, [](lv_event_t *) { fire(A_USE_VOICE); }, 0x2A3A4A);
  btnPin = mkButton(s, "PIN", LV_ALIGN_BOTTOM_MID, 78, -36, [](lv_event_t *) { fire(A_USE_PIN); });
  lv_obj_set_size(btnPattern, 88, 40);
  lv_obj_set_size(btnVoice, 100, 40);
  lv_obj_set_size(btnPin, 72, 40);
}""",
"buildLock")

# Insert pattern + anime builders before buildPin
pat_code = r'''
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
      lv_label_set_text(lblPatStatus, "Mismatch — try again");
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
  mkButton(s, "Say phrase", LV_ALIGN_BOTTOM_MID, -70, -28,
           [](lv_event_t *) { fire(A_USE_VOICE); }, 0x2A3A4A);
  mkButton(s, "PIN", LV_ALIGN_BOTTOM_MID, 70, -28,
           [](lv_event_t *) { fire(A_USE_PIN); }, 0x2A3A4A);
}

static void buildLockAnime() {
  lv_obj_t *s = scr[SCR_LOCK_ANIME] = newScreen();
  lblAnimeIcon = mkLabel(s, &lv_font_montserrat_48, AMBER, LV_ALIGN_CENTER, 0, -20, LV_SYMBOL_EYE_CLOSE);
  lblAnimeMsg = mkLabel(s, &lv_font_montserrat_20, FG, LV_ALIGN_CENTER, 0, 40, "Locking...");
}

'''

needle_build_pin = "static void buildPin() {"
if needle_build_pin not in text:
    raise SystemExit("buildPin missing")
text = text.replace(needle_build_pin, pat_code + "\nstatic void buildPin() {", 1)
print("ok inserted pattern builders")

must_replace(
"""  buildLock();
  buildPin();
  buildList();""",
"""  buildLock();
  buildPin();
  buildPattern();
  buildLockAnime();
  buildList();""",
"uiInit builds")

must_replace(
"""void uiShowLock(bool pinEnabled) {
  avatarSetBot(avLock, botIdx, 45);
  if (pinEnabled) lv_obj_clear_flag(btnPin, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(btnPin, LV_OBJ_FLAG_HIDDEN);
  show(SCR_LOCK);
}
void uiShowPin() { uiPinClear(); show(SCR_PIN); }
void uiPinClear() { pinEntry = ""; lv_label_set_text(lblPinDots, "Enter PIN"); }""",
"""void uiShowLock(bool pinEnabled) {
  avatarSetBot(avLock, botIdx, 45);
  if (pinEnabled) lv_obj_clear_flag(btnPin, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(btnPin, LV_OBJ_FLAG_HIDDEN);
  show(SCR_LOCK);
}
void uiShowPin() { uiPinClear(); show(SCR_PIN); }
void uiPinClear() { pinEntry = ""; lv_label_set_text(lblPinDots, "Enter PIN"); }

void uiShowPattern(bool enroll) {
  patEnroll = enroll;
  patEnroll1Len = 0;
  patResetTrail();
  lv_label_set_text(lblPatTitle, enroll ? "Set pattern" : "Draw pattern");
  lv_label_set_text(lblPatStatus, enroll ? "Connect 5+ dots" : "");
  show(SCR_PATTERN);
}

void uiShowLockAnime() {
  animeUntil = millis() + 700;
  lv_label_set_text(lblAnimeMsg, "Locking...");
  show(SCR_LOCK_ANIME);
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

void uiPatternClearTrail() { patResetTrail(); }""",
"show pattern/anime APIs")

# Patch uiLoop — find the function and inject timers near the top after now=
# Read how uiLoop starts
idx = text.find("void uiLoop()")
if idx < 0:
    raise SystemExit("uiLoop missing")
# Find first '{' after uiLoop
brace = text.find("{", idx)
# Insert after opening brace
insert = """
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
"""
text = text[:brace+1] + insert + text[brace+1:]
print("ok uiLoop timers")

# Animate SCR_PATTERN / SCR_LOCK_ANIME moods if needed — extend avatar animate branch
old_anim = "else if (cur == SCR_LOCK) avatarAnimate(avLock, MOOD_LOCKED, now);"
# may appear once
if old_anim in text:
    text = text.replace(old_anim,
        "else if (cur == SCR_LOCK) avatarAnimate(avLock, MOOD_LOCKED, now);\n"
        "    // pattern/anime screens have no avatar ring", 1)
    print("ok avatar branch note")

# Need string.h for memcpy/memcmp — check includes
if "#include <string.h>" not in text and "#include <cstring>" not in text:
    text = text.replace("#include <lvgl.h>", "#include <lvgl.h>\n#include <string.h>\n#include <stdlib.h>", 1)
    print("ok includes")

if text == orig:
    raise SystemExit("no changes?")
p.write_text(text, encoding="utf-8")
print("ui.cpp patched, bytes", len(text))
