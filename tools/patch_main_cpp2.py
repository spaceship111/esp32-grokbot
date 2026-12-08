# -*- coding: utf-8 -*-
from pathlib import Path
import re

p = Path(__file__).resolve().parent.parent / "src" / "main.cpp"
text = p.read_text(encoding="utf-8", errors="surrogateescape")

def must_replace(old, new, label):
    global text
    if old not in text:
        raise SystemExit("MISSING [%s]: %r" % (label, old[:120]))
    text = text.replace(old, new, 1)
    print("ok", label)

if "J_UNLOCK_PATTERN" in text and "A_PATTERN_SUBMIT" in text:
    print("already fully patched")
    raise SystemExit(0)

must_replace('#include "ui.h"', '#include "ui.h"\n#include "sec.h"', "include sec")

must_replace(
"enum JobType { J_UTTER, J_UNLOCK_WAV, J_UNLOCK_PIN, J_POLL, J_PLAY, J_REPLAY_LAST, J_LOCK_STATE, J_LOCK_NOW };",
"enum JobType { J_UTTER, J_UNLOCK_WAV, J_UNLOCK_PIN, J_UNLOCK_PATTERN, J_POLL, J_PLAY, J_REPLAY_LAST, J_LOCK_STATE, J_LOCK_NOW };",
"job enum")

must_replace(
"  BaseType_t ok = (t == J_UTTER || t == J_UNLOCK_WAV || t == J_UNLOCK_PIN || t == J_PLAY || t == J_REPLAY_LAST)",
"  BaseType_t ok = (t == J_UTTER || t == J_UNLOCK_WAV || t == J_UNLOCK_PIN || t == J_UNLOCK_PATTERN || t == J_PLAY || t == J_REPLAY_LAST)",
"enqueue priority")

m = re.search(r"    case J_UNLOCK_WAV:\r?\n    case J_UNLOCK_PIN: \{.*?\r?\n    \}", text, re.S)
if not m:
    raise SystemExit("unlock block missing")
orig_u = m.group(0)
si = orig_u.find("if (r.status == 200)")
if si < 0:
    raise SystemExit("status check missing")
rest = orig_u[si:]
new_unlock = (
    "    case J_UNLOCK_WAV:\n"
    "    case J_UNLOCK_PIN:\n"
    "    case J_UNLOCK_PATTERN: {\n"
    "      ApiResult r;\n"
    "      if (j.type == J_UNLOCK_WAV) {\n"
    "        r = apiPostWav(idPath(\"/v1/unlock/\").c_str(), j.data, j.len, \"\", sttLang);\n"
    "      } else if (j.type == J_UNLOCK_PATTERN) {\n"
    "        String arg = j.arg;\n"
    "        int bar = arg.indexOf('|');\n"
    "        String ts = bar > 0 ? arg.substring(0, bar) : \"0\";\n"
    "        String mac = bar > 0 ? arg.substring(bar + 1) : \"\";\n"
    "        String body = String(\"{\\\"method\\\":\\\"pattern\\\",\\\"ts\\\":\") + ts + \",\\\"hmac\\\":\\\"\" + mac + \"\\\"}\";\n"
    "        r = apiPostJson(idPath(\"/v1/unlock/\").c_str(), body);\n"
    "      } else {\n"
    "        r = apiPostJson(idPath(\"/v1/unlock/\").c_str(), String(\"{\\\"pin\\\":\\\"\") + j.arg + \"\\\"}\");\n"
    "      }\n"
    "      " + rest.lstrip()
)
text = text[:m.start()] + new_unlock + text[m.end():]
print("ok unlock cases")

helper = """
static bool patternConfigured = false;
static bool pendingLockAfterAnime = false;
static bool enrollMode = false;

static bool lockActive() { return locked && (lockEnabled || patternConfigured); }

static void refreshPatternFlag() { patternConfigured = secPatternConfigured(); }

static void doLocalLock() {
  locked = true;
  lastUnlockDay = -1;
  saveSettings();
  if (wifiUp()) enqueue(J_LOCK_NOW);
}

static void beginLockWithAnime() {
  if (recording || recordingForUnlock) return;
  if (lockActive()) return;
  refreshPatternFlag();
  if (!(lockEnabled || patternConfigured)) {
    showNotice("Set a pattern in Settings first", 2500, T_IDLE, "no pattern");
    return;
  }
  pendingLockAfterAnime = true;
  if (speaking || playActive()) playStop();
  uiShowLockAnime();
  beep(520, 60);
}

static void showLockScreen() {
  refreshPatternFlag();
  if (patternConfigured) {
    uiShowPattern(false);
  } else {
    uiShowLock(pinEnabled);
    uiPatternConfiguredHint(false);
  }
}

"""

must_replace("static String apName, apPass;", helper + "\nstatic String apName, apPass;", "helpers")

must_replace(
"""static void showHome() {
  if (locked && lockEnabled) uiShowLock(pinEnabled);
  else uiShowMain();
}""",
"""static void showHome() {
  if (lockActive()) showLockScreen();
  else uiShowMain();
}""",
"showHome")

must_replace(
"""static void applyLockPolicy() {
  if (!lockEnabled) { locked = false; return; }
  int today = localDay();
  uint32_t idleMin = (millis() - lastActivity) / 60000;
  if (today < 0 || today != lastUnlockDay || idleMin >= (uint32_t)lockIdleMin) locked = true;
}""",
"""static void applyLockPolicy() {
  refreshPatternFlag();
  if (!(lockEnabled || patternConfigured)) { locked = false; return; }
  int today = localDay();
  uint32_t idleMin = (millis() - lastActivity) / 60000;
  if (today < 0 || today != lastUnlockDay || idleMin >= (uint32_t)lockIdleMin) locked = true;
}""",
"applyLockPolicy")

lines = text.splitlines(keepends=True)
out_lines = []
inserted = False
for line in lines:
    out_lines.append(line)
    if (not inserted) and ("Watch face on wake" in line) and line.rstrip().endswith(","):
        out_lines.append('      String("Pattern lock: ") + (secPatternConfigured() ? "change" : "set"),\n')
        inserted = True
        print("ok settings pattern row")
if not inserted:
    raise SystemExit("Watch face settings line not found")
text = "".join(out_lines)

must_replace(
"""        case 5: watchOnWake = !watchOnWake; break;
        case 6:
          if (lockEnabled) { locked = true; enqueue(J_LOCK_NOW); saveSettings(); showHome(); return; }
          break;
        case 7: sleepRequested = true; showHome(); return;
        case 9: showHome(); return;  // Back (index 8 = version)""",
"""        case 5: watchOnWake = !watchOnWake; break;
        case 6:  // set / change pattern (must be unlocked)
          if (lockActive()) { showNotice("Unlock first", 1500, T_IDLE, "enroll locked"); return; }
          enrollMode = true;
          uiShowPattern(true);
          return;
        case 7:
          beginLockWithAnime();
          return;
        case 8: sleepRequested = true; showHome(); return;
        case 10: showHome(); return;  // Back (index 9 = version)""",
"settings cases")
must_replace(
"""static void onUi(UiAction a, int idx, const char *arg) {
  touchActivity();
  switch (a) {
    case A_NEXT_BOT:
    case A_PREV_BOT:
      botIdx = (botIdx + (a == A_NEXT_BOT ? 1 : BOT_COUNT - 1)) % BOT_COUNT;
      uiSetBot(botIdx);
      uiSetCaption("");
      saveSettings();
      break;
    case A_REPLAY:
      if (speaking) playStop();
      else if (lastMp3) enqueue(J_REPLAY_LAST);
      break;
    case A_SETTINGS:
      applySettingsTitle();
      uiShowSettings(settingsItems());
      break;""",
"""static void parsePatternArg(const char *arg, uint8_t *out, size_t *nOut) {
  *nOut = 0;
  if (!arg) return;
  while (arg[*nOut] && *nOut < 9) {
    char c = arg[*nOut];
    if (c < '0' || c > '8') { *nOut = 0; return; }
    out[*nOut] = (uint8_t)(c - '0');
    (*nOut)++;
  }
}

static void onUi(UiAction a, int idx, const char *arg) {
  touchActivity();
  switch (a) {
    case A_NEXT_BOT:
    case A_PREV_BOT:
      if (lockActive()) break;
      botIdx = (botIdx + (a == A_NEXT_BOT ? 1 : BOT_COUNT - 1)) % BOT_COUNT;
      uiSetBot(botIdx);
      uiSetCaption("");
      saveSettings();
      break;
    case A_REPLAY:
      if (lockActive()) break;
      if (speaking) playStop();
      else if (lastMp3) enqueue(J_REPLAY_LAST);
      break;
    case A_SETTINGS:
      if (lockActive()) break;
      applySettingsTitle();
      uiShowSettings(settingsItems());
      break;""",
"onUi gate")

must_replace(
"    case A_VOLUME: uiShowVolumeScreen(volumePct); break;",
"    case A_VOLUME: if (lockActive()) break; uiShowVolumeScreen(volumePct); break;",
"gate volume")

must_replace(
"""    case A_RECENT: openList(false); break;
    case A_UNREAD: openList(true); break;""",
"""    case A_RECENT: if (lockActive()) break; openList(false); break;
    case A_UNREAD: if (lockActive()) break; openList(true); break;""",
"gate lists")
must_replace(
"""    case A_USE_PIN: uiShowPin(); break;
    case A_PIN_SUBMIT:
      enqueue(J_UNLOCK_PIN, nullptr, 0, arg);
      uiPinClear();
      uiShowLock(pinEnabled);
      uiSetLockStatus("Checking PIN...");
      break;
    case A_PIN_CANCEL: uiShowLock(pinEnabled); break;
    case A_WIFI_CANCEL:""",
"""    case A_USE_PIN: uiShowPin(); break;
    case A_USE_PATTERN: uiShowPattern(false); break;
    case A_USE_VOICE: uiShowLock(pinEnabled); uiSetLockStatus("Hold BOOT and say it"); break;
    case A_QUICK_LOCK:
      if (recording || speaking) break;
      beginLockWithAnime();
      break;
    case A_LOCK_ANIME_DONE:
      if (pendingLockAfterAnime) {
        pendingLockAfterAnime = false;
        doLocalLock();
        showLockScreen();
      }
      break;
    case A_PATTERN_SUBMIT: {
      if (!secCanAttempt()) {
        uint32_t secLeft = (secLockoutRemainingMs() + 999) / 1000;
        char b[48];
        snprintf(b, sizeof b, "Wait %lu s", (unsigned long)secLeft);
        uiSetPatternStatus(b);
        break;
      }
      uint8_t cells[9]; size_t n = 0;
      parsePatternArg(arg, cells, &n);
      if (n < 5 || !secPatternVerify(cells, n)) {
        secRecordFail();
        uiPatternShakeWrong();
        beep(280, 100);
        break;
      }
      secClearFails();
      locked = false;
      lastUnlockDay = localDay();
      saveSettings();
      secElevateNow();
      uiShowMain();
      showNotice("Unlocked", 1500, T_IDLE, "pattern ok", MOOD_HAPPY);
      beep(784, 80);
      if (wifiUp()) {
        time_t nowt = time(nullptr);
        uint32_t ts = (nowt > 1700000000) ? (uint32_t)nowt : (uint32_t)(millis() / 1000);
        String mac = secPatternUnlockHmac(ts);
        if (mac.length()) {
          String arg2 = String(ts) + "|" + mac;
          enqueue(J_UNLOCK_PATTERN, nullptr, 0, arg2.c_str());
        }
      }
      break;
    }
    case A_PATTERN_ENROLL_DONE: {
      uint8_t cells[9]; size_t n = 0;
      parsePatternArg(arg, cells, &n);
      if (n < 5 || !secPatternSet(cells, n)) {
        uiSetPatternStatus("Could not save");
        break;
      }
      refreshPatternFlag();
      enrollMode = false;
      showNotice("Pattern saved", 2000, T_IDLE, "pattern set", MOOD_HAPPY);
      applySettingsTitle();
      uiShowSettings(settingsItems());
      beep(784, 80);
      break;
    }
    case A_PATTERN_CANCEL:
      enrollMode = false;
      showHome();
      break;
    case A_PIN_SUBMIT:
      enqueue(J_UNLOCK_PIN, nullptr, 0, arg);
      uiPinClear();
      showLockScreen();
      uiSetLockStatus("Checking PIN...");
      break;
    case A_PIN_CANCEL: showLockScreen(); break;
    case A_WIFI_CANCEL:""",
"unlock actions")

must_replace(
"""    case E_LOCKSTATE:
      lockEnabled = e.c;
      pinEnabled = e.b;
      if (!lockEnabled) {
        locked = false;
        if (uiScreen() == SCR_LOCK) { uiShowMain(); if (turn == T_IDLE) showNotice("Lock off: no passphrase set", 2500, T_IDLE, "lock off", MOOD_IDLE); }
      } else if (e.a) {
        locked = true;
        if (uiScreen() == SCR_MAIN) showHome();
      }
      if (uiScreen() == SCR_LOCK) uiShowLock(pinEnabled);
      break;""",
"""    case E_LOCKSTATE:
      lockEnabled = e.c;
      pinEnabled = e.b;
      refreshPatternFlag();
      if (!(lockEnabled || patternConfigured)) {
        locked = false;
        if (uiScreen() == SCR_LOCK || uiScreen() == SCR_PATTERN) {
          uiShowMain();
          if (turn == T_IDLE) showNotice("Lock off: no passphrase set", 2500, T_IDLE, "lock off", MOOD_IDLE);
        }
      } else if (e.a || patternConfigured) {
        if (e.a) locked = true;
        if (uiScreen() == SCR_MAIN && locked) showHome();
      }
      if (uiScreen() == SCR_LOCK || uiScreen() == SCR_PATTERN) showLockScreen();
      break;""",
"E_LOCKSTATE")

must_replace(
'      if (uiScreen() == SCR_LOCK) uiSetLockStatus(e.s1->c_str());',
'      if (uiScreen() == SCR_LOCK) uiSetLockStatus(e.s1->c_str());\n'
      'else if (uiScreen() == SCR_PATTERN) uiSetPatternStatus(e.s1->c_str());',
"E_FAIL pattern")

must_replace(
"""      } else {
        uiSetLockStatus(e.s1 ? e.s1->c_str() : "Try again");
        beep(280, 100);  // soft fail
      }""",
"""      } else {
        if (uiScreen() == SCR_PATTERN) uiSetPatternStatus(e.s1 ? e.s1->c_str() : "Try again");
        else uiSetLockStatus(e.s1 ? e.s1->c_str() : "Try again");
        beep(280, 100);  // soft fail
      }""",
"E_UNLOCK fail")

must_replace(
"""  recordingForUnlock = locked && lockEnabled;
  if (recordingForUnlock) { if (s != SCR_LOCK) uiShowLock(pinEnabled); uiSetLockStatus("Listening..."); }""",
"""  recordingForUnlock = lockActive();
  if (recordingForUnlock) {
    if (s != SCR_LOCK && s != SCR_PATTERN) showLockScreen();
    uiSetLockStatus("Listening...");
    uiSetPatternStatus("Listening...");
  }""",
"pttDown unlock")

must_replace(
"""    case SCR_PIN: return "PIN";
    case SCR_LIST: return "LIST";""",
"""    case SCR_PIN: return "PIN";
    case SCR_PATTERN: return "PATTERN";
    case SCR_LOCK_ANIME: return "LOCK_ANIME";
    case SCR_LIST: return "LIST";""",
"scrName")

must_replace(
"  applyLockPolicy();  // first use of day / long idle -> passphrase",
"  refreshPatternFlag();\n  applyLockPolicy();  // first use of day / long idle -> passphrase / pattern",
"setup lock")

text = text.replace("!(locked && lockEnabled)", "!lockActive()")
text = text.replace("(locked && lockEnabled)", "lockActive()")
print("ok lockActive rewrites")

p.write_text(text, encoding="utf-8")
print("main.cpp patched OK", len(text))
