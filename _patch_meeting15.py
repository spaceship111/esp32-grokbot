import sys
p = sys.argv[1] if len(sys.argv) > 1 else 'src/main.cpp'
s = open(p, encoding='utf-8', errors='surrogateescape').read()
n_ok = 0
def rep(old, new, cnt=1):
    global s, n_ok
    c = s.count(old)
    if c != cnt:
        raise SystemExit(f"anchor count {c} != {cnt}: {old[:80]!r}")
    s = s.replace(old, new); n_ok += 1

# 1) single source of truth for the link state (icon + BOOT gate)
rep('''  Serial.printf("NET link fresh (%s): connecting until first HTTPS ok\\n", why);
}
''', '''  Serial.printf("NET link fresh (%s): connecting until first HTTPS ok\\n", why);
}

// meeting15: one link-state rule for the icon AND the BOOT connectivity gate.
static LinkState linkStateNow() {
  if (!wifiUp()) {
    // Grey while a join is in progress; amber once two joins in a row failed (no flapping).
    bool trying = ((netConnecting || netBusy) && wifiSavedCount() && !portalActive() && netConnectFails < 2) ||
                  millis() < 8000;
    return trying ? LINK_CONNECTING : LINK_OFFLINE;
  }
  if (netLinkBad) return LINK_OFFLINE;
  return netVerified ? LINK_ONLINE : LINK_CONNECTING;
}
// meeting15: BOOT may start mic/meeting/send only when the icon is green (verified HTTPS).
static bool netUsable() { return linkStateNow() == LINK_ONLINE; }
static bool pttNoNetBlocked = false;  // this BOOT press was refused for no connection
static void netGateProbe() {
  // Nudge a verification round trip so the icon can go green soon (respects join backoff).
  if (wifiUp() && !pollQueued && !portalActive()) { pollQueued = true; enqueue(J_POLL); }
}
static const char *noNetMsg() {
  return linkStateNow() == LINK_CONNECTING ? "No connection yet" : "No connection";
}
''')

# 2) updateLinkUi uses the shared rule
rep('''  LinkState st;
  if (!up) {
    // Grey while a join is in progress; amber once two joins in a row failed (no flapping).
    bool trying = ((netConnecting || netBusy) && wifiSavedCount() && !portalActive() && netConnectFails < 2) ||
                  now < 8000;
    st = trying ? LINK_CONNECTING : LINK_OFFLINE;
  } else if (netLinkBad) {
    st = LINK_OFFLINE;
  } else {
    st = netVerified ? LINK_ONLINE : LINK_CONNECTING;
  }
''', '''  LinkState st = linkStateNow();  // meeting15: shared with the BOOT gate
''')

# 3) meeting START gate (stop path above is untouched: stopping offline still works + retries)
rep('''  if (recording || speaking) {
    showNotice("Busy", 1500, T_IDLE, "meet busy");
    return;
  }
  Serial.println("meeting BOOT -> start (mic now)");''', '''  if (recording || speaking) {
    showNotice("Busy", 1500, T_IDLE, "meet busy");
    return;
  }
  if (!netUsable()) {  // meeting15: no connection -> no mic, no meeting
    Serial.printf("meeting BOOT start refused: %s\\n", noNetMsg());
    beep(280, 100);
    showNotice(noNetMsg(), 2500, T_IDLE, "meet no net", MOOD_ERROR);
    netGateProbe();
    return;
  }
  Serial.println("meeting BOOT -> start (mic now)");''')

# 4) PTT / passphrase gate, before the PTT-down beep
rep('''  touchActivity();
  pttDownMs = millis();
  // Stop TTS first''', '''  touchActivity();
  pttDownMs = millis();
  pttNoNetBlocked = false;
  {
    // meeting15: connectivity gate. Presses that never touch the network still work offline:
    // PIN pad, and pattern-only lock (shows the pattern screen).
    Screen gs = uiScreen();
    bool noNetNeeded = (gs == SCR_PIN && !(lockActive() && voiceUnlockAvailable())) ||
                       (lockActive() && localLockConfigured() && !voiceUnlockAvailable());
    if (!noNetNeeded && !netUsable()) {
      pttNoNetBlocked = true;
      const char *m = noNetMsg();
      Serial.printf("pttDown refused: %s (scr=%s)\\n", m, scrName(gs));
      if (speaking || playActive()) playStop();
      beep(280, 100);
      netGateProbe();
      if (gs == SCR_WIFI || portalActive()) return;  // Wi-Fi setup screen: just the error beep
      if (lockActive()) {
        if (gs != SCR_LOCK && gs != SCR_PATTERN && gs != SCR_PIN) showLockScreen();
        voiceLockMsg(localLockConfigured() ? "No connection. Use pattern or PIN." : m);
        return;
      }
      if (ppEnrollStep && gs == SCR_LOCK) { uiSetLockStatus("No connection. Try later."); return; }
      if (gs != SCR_MAIN) uiShowMain();
      Turn back = replyOutstanding ? (turn == T_SENDING ? T_SENDING : T_WAITING) : T_IDLE;
      showNotice(m, 2500, back, "ptt no net", MOOD_ERROR);
      return;
    }
  }
  // Stop TTS first''')

# 5) release of a refused press: no stop/send; keep BOOT double-press -> sleep
rep('''  if (!recording) return;
  recording = false;
  size_t len;
  uint32_t ms;''', '''  if (pttNoNetBlocked) {  // meeting15
    pttNoNetBlocked = false;
    uint32_t pm = millis() - pttDownMs;
    if (pttViaBoot && pm < 400) {
      if (lastQuickTapMs && millis() - lastQuickTapMs < 800) {
        lastQuickTapMs = 0;
        sleepRequested = true;
        Serial.println("BOOT double-press -> sleep (offline)");
      } else {
        lastQuickTapMs = millis();
      }
    }
    return;
  }
  if (!recording) return;
  recording = false;
  size_t len;
  uint32_t ms;''')

open(p, 'w', encoding='utf-8', errors='surrogateescape', newline='').write(s)
print("patched", n_ok)
