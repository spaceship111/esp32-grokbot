import sys, pathlib
d = pathlib.Path(sys.argv[1])
def sub(name, old, new, count=1):
    p = d / name
    s = p.read_bytes().decode('latin-1')
    n = s.count(old)
    if n != count:
        raise SystemExit(f"{name}: expected {count} match(es), got {n} for:\n{old[:120]}")
    s = s.replace(old, new)
    p.write_bytes(s.encode('latin-1'))

M = 'main.cpp'
# 1) btMode flag + link state
sub(M, "static volatile bool netVerified = false;\n",
"""static volatile bool netVerified = false;
// meeting18: Bluetooth mode. BLE and Wi-Fi are mutually exclusive (meeting17 crashed: the Wi-Fi driver
// aborts when BT is on and modem sleep is off, and BLE+Wi-Fi left ~27 KB internal heap for TLS).
// btMode=true blocks every Wi-Fi user: enqueue() refuses jobs, handleJob() drops queued ones before
// netSelfHeal/ensureWifi, the mailbox poll and netGateProbe stop. Wi-Fi is off while BLE is up.
static volatile bool btMode = false;
""")
sub(M, """static LinkState linkStateNow() {
  if (!wifiUp()) {""", """static LinkState linkStateNow() {
  if (btMode) return LINK_BT;  // meeting18: never "online" -> BOOT gate refuses sends
  if (!wifiUp()) {""")
sub(M, """static const char *noNetMsg() {
  return""", """static const char *noNetMsg() {
  if (btMode) return "Bluetooth test mode - no sends";  // meeting18
  return""")
# 2) handleJob guard (before netSelfHeal / ensureWifi)
sub(M, """  netSelfHeal(jobName(j.type));  // lock5c
""", """  if (btMode) {  // meeting18: Wi-Fi is off in Bluetooth mode; never let a job re-enable it
    Serial.printf("BT mode: job %s dropped (no Wi-Fi)\\n", jobName(j.type));
    if (j.type == J_POLL) pollQueued = false;
    free(j.data);
    return;
  }
  netSelfHeal(jobName(j.type));  // lock5c
""")
# 3) enqueue guard
sub(M, """  Job j{t, data, len, id, {0}, 0, millis()};
  strlcpy(j.arg, arg ? arg : "", sizeof j.arg);
  netBusy = true;
""", """  if (btMode) {  // meeting18: no network jobs in Bluetooth mode
    Serial.printf("BT mode: enqueue %s refused\\n", jobName(t));
    if (t == J_POLL) pollQueued = false;
    free(data);
    return false;
  }
  Job j{t, data, len, id, {0}, 0, millis()};
  strlcpy(j.arg, arg ? arg : "", sizeof j.arg);
  netBusy = true;
""")
# 4) netGateProbe
sub(M, """  if (portalActive() || (lastProbe && now - lastProbe < 5000)) return;
  lastProbe = now;""", """  if (btMode) return;  // meeting18
  if (portalActive() || (lastProbe && now - lastProbe < 5000)) return;
  lastProbe = now;""")
# 5) renderTurn idle status
sub(M, """    case T_IDLE:
      if (meetingUiLive()) {""", """    case T_IDLE:
      if (btMode) {  // meeting18
        uiSetBusy(nullptr);
        uiSetMood(MOOD_IDLE);
        uiSetStatus(bleConnected() ? "Bluetooth: phone linked" : "Bluetooth: pair in app");
        break;
      }
      if (meetingUiLive()) {""")
# 6) BT mode switch functions, placed before settingsItems()
sub(M, "static std::vector<String> settingsItems() {\n", r'''// ===================== meeting18: Bluetooth mode (exclusive with Wi-Fi) =====================
// Enter: Settings -> "Bluetooth mode: off" (unlocked only). Leave: same entry, lock, sleep, or 10 min
// without a phone connection. Wi-Fi is stopped before NimBLE init; NimBLE is fully deinit'd (memory
// freed) before Wi-Fi comes back through the normal job path (J_LOCK_STATE -> ensureWifi).
enum BtPhase { BT_OFF, BT_ENTER_WAIT, BT_ON };
static BtPhase btPhase = BT_OFF;
static uint32_t btPhaseMs = 0;        // when the current phase started
static uint32_t btLastLinkMs = 0;     // last time a phone was connected (or BT mode start)
static bool btWasConnected = false;
static const uint32_t BT_IDLE_OFF_MS = 10UL * 60UL * 1000UL;
static const uint32_t BT_ENTER_WAIT_MAX_MS = 30000;

static void btHeapLine(const char *tag) {
  Serial.printf("%s heap=%u largest=%u min=%u psram=%u wifiMode=%d\n", tag,
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (int)WiFi.getMode());
}

// Why Bluetooth mode cannot start right now (nullptr = ok).
static const char *btEnterBlocker() {
  if (meetingTakeLive() || meetingActive || meetingStartPending || meetingStopping || meetingRec ||
      meetingPendingUploads > 0)
    return "Meeting live - finish first";
  if (recording || speaking || replyOutstanding || turn == T_SENDING || turn == T_WAITING) return "Busy - try again";
  if (portalActive()) return "Close Wi-Fi setup first";
  if (lockActive()) return "Unlock first";
  return nullptr;
}

static void btModeRequestEnter() {
  if (btMode) return;
  const char *why = btEnterBlocker();
  if (why) {
    Serial.printf("BT mode refused: %s\n", why);
    beep(280, 100);
    showNotice(why, 2500, T_IDLE, "bt refused", MOOD_ERROR);
    return;
  }
  btMode = true;  // from here no new network job is accepted; queued ones are dropped
  btPhase = BT_ENTER_WAIT;
  btPhaseMs = millis();
  btHeapLine("BT mode requested (waiting for net task idle)");
  showNotice("Switching to Bluetooth...", 30000, T_IDLE, "bt enter");
}

static void btModeFinishEnter() {
  btHeapLine("BT mode: Wi-Fi stopping,");
  WiFi.disconnect(true);  // explicit mode switch (not the send path)
  WiFi.mode(WIFI_OFF);
  delay(200);
  if (WiFi.getMode() != WIFI_OFF) {
    Serial.printf("BT mode ABORT: Wi-Fi still on (mode=%d)\n", (int)WiFi.getMode());
    btMode = false;
    btPhase = BT_OFF;
    netNextJoinMs = 0;
    pollQueued = false;
    enqueue(J_LOCK_STATE);
    showNotice("Bluetooth failed", 2500, T_IDLE, "bt wifi not off", MOOD_ERROR);
    return;
  }
  netVerified = false;
  netConnecting = false;
  btHeapLine("BT mode: Wi-Fi off,");
  bleInit(DEVICE_ID, "meeting18");
  btPhase = BT_ON;
  btPhaseMs = btLastLinkMs = millis();
  btWasConnected = false;
  btHeapLine("BT mode ON");
  beep(988, 80);
  showNotice("Bluetooth on. Pair in app", 3000, T_IDLE, "bt on");
}

// Leave Bluetooth mode. restartWifi=false on the sleep path (wake re-queues Wi-Fi itself).
static void btModeLeave(const char *why, bool restartWifi) {
  if (!btMode && btPhase == BT_OFF) return;
  BtPhase was = btPhase;
  Serial.printf("BT mode leaving (%s, phase=%d)\n", why, (int)was);
  if (bleUp()) {
    btHeapLine("BT mode OFF: before BLE deinit,");
    bleSuspend();  // NimBLEDevice::deinit(true): host + controller released
  }
  btPhase = BT_OFF;
  // Fresh net state, same as wake from sleep (nothing stale from before Bluetooth mode).
  netVerified = false;
  netLinkBad = false;
  netFailStreak = 0;
  netFirstFailMs = 0;
  netHealPending = false;
  netConnecting = false;
  netConnectFails = 0;
  netNextJoinMs = 0;
  pollQueued = false;
  lastPoll = 0;
  btMode = false;
  btHeapLine("BT mode OFF");
  if (!restartWifi) return;
  enqueue(J_LOCK_STATE);  // normal background join (ensureWifi), like boot / wake
  if (!locked) { pollQueued = true; enqueue(J_POLL); }
  if (was == BT_ON) showNotice("Wi-Fi mode", 2000, T_IDLE, "bt off");
  else if (turn == T_NOTICE) setTurn(T_IDLE, "bt enter cancelled");
}

static void btModeTick() {
  if (!btMode) return;
  uint32_t now = millis();
  if (btPhase == BT_ENTER_WAIT) {
    // Wait for the one in-flight job (if any) to finish; queued jobs are dropped by handleJob.
    if (!netBusy && uxQueueMessagesWaiting(jobQ) == 0) { btModeFinishEnter(); return; }
    if (now - btPhaseMs > BT_ENTER_WAIT_MAX_MS) {
      btModeLeave("net task busy too long", true);
      showNotice("Wi-Fi busy, try again", 2500, T_IDLE, "bt enter timeout", MOOD_ERROR);
    }
    return;
  }
  if (btPhase != BT_ON) return;
  if (lockActive()) { btModeLeave("locked", true); return; }  // unlock paths may need Wi-Fi
  bool c = bleConnected();
  if (c) btLastLinkMs = now;
  if (c != btWasConnected) {
    btWasConnected = c;
    Serial.printf("BT mode: phone %s\n", c ? "connected" : "disconnected");
    if (turn == T_IDLE) renderTurn();
  }
  if (!c && now - btLastLinkMs > BT_IDLE_OFF_MS) btModeLeave("idle 10 min, no phone", true);
}

static std::vector<String> settingsItems() {
''')
p_ = d / M
s_ = p_.read_bytes().decode('latin-1')
assert s_.count('S(" Sleep screen"') == 1
i_ = s_.index('\n', s_.index('S(" Sleep screen"')) + 1
s_ = s_[:i_] + '      String(LV_SYMBOL_BLUETOOTH) + (btMode ? " Bluetooth mode: ON" : " Bluetooth mode: off"),  // meeting18 (idx 13)\n' + s_[i_:]
p_.write_bytes(s_.encode('latin-1'))
sub(M, """        case 0: startPortal(); return;  // Wi-Fi setup portal
""", """        case 0:  // Wi-Fi setup portal
          if (btMode) { showHome(); showNotice("Leave Bluetooth mode first", 2500, T_IDLE, "portal bt"); return; }
          startPortal(); return;
""")
sub(M, """        case 14: showHome(); return;  // Back (index 13 = version)
""", """        case 13:  // meeting18: Bluetooth mode on/off
          showHome();
          if (btMode) btModeLeave("settings", true);
          else btModeRequestEnter();
          return;
        case 15: showHome(); return;  // Back (index 14 = version)
""")
# 7) sleep / wake
sub(M, """  wifiOff();
  bleSuspend();  // meeting17
""", """  btModeLeave("sleep", false);  // meeting18: BLE deinit if on; wake returns to Wi-Fi mode
  wifiOff();
""")
sub(M, """  meetingSyncToBot("wake");  // meeting17
  bleResume();               // meeting17: re-init + fast advertising
""", """  meetingSyncToBot("wake");  // meeting17
""")
# 8) setup: no BLE at boot
sub(M, """  bleInit(DEVICE_ID, "meeting17");  // meeting17: BLE phase 1; logs "BLE up, heap=.. psram=.."
""", """  // meeting18: no BLE at boot (Wi-Fi mode default, no NimBLE heap). Settings -> Bluetooth mode.
  btHeapLine("boot: Wi-Fi mode (BLE not initialized)");
""")
# 9) loop
sub(M, """  bleLoop();  // meeting17: heartbeat + adv duty cycle
""", """  btModeTick();  // meeting18
  bleLoop();     // meeting17: heartbeat + adv duty cycle (no-op unless Bluetooth mode)
""")
sub(M, """  if (!locked && !pollQueued && !portalActive() && !joinPaused""", """  if (!btMode && !locked && !pollQueued && !portalActive() && !joinPaused""")

# ui.h / ui.cpp
sub('ui.h', "enum LinkState { LINK_OFFLINE = 0, LINK_CONNECTING = 1, LINK_ONLINE = 2 };",
"enum LinkState { LINK_OFFLINE = 0, LINK_CONNECTING = 1, LINK_ONLINE = 2, LINK_BT = 3 };  // meeting18: LINK_BT = Bluetooth mode")
sub('ui.cpp', """  if (st == LINK_ONLINE) {
    lv_label_set_text(lblLink, LV_SYMBOL_WIFI);""", """  if (st == LINK_BT) {  // meeting18: Bluetooth mode (Wi-Fi off)
    lv_label_set_text(lblLink, LV_SYMBOL_BLUETOOTH);
    lv_obj_set_style_text_color(lblLink, lv_color_hex(0x3B82F6), 0);  // blue
  } else if (st == LINK_ONLINE) {
    lv_label_set_text(lblLink, LV_SYMBOL_WIFI);""")
# ble_link.cpp
sub('ble_link.cpp', 'Serial.println("BLE suspended for sleep");', 'Serial.println("BLE deinit done (NimBLEDevice::deinit(true))");')
print("ok")
sub(M, 'showNotice("Switching to Bluetooth...", 30000, T_IDLE, "bt enter");', 'showNotice("Switching to Bluetooth...", 30000, T_IDLE, "bt enter", MOOD_WORK);')
sub(M, 'showNotice("Bluetooth on. Pair in app", 3000, T_IDLE, "bt on");', 'showNotice("Bluetooth on. Pair in app", 3000, T_IDLE, "bt on", MOOD_HAPPY);')
sub(M, 'showNotice("Wi-Fi mode", 2000, T_IDLE, "bt off");', 'showNotice("Wi-Fi mode", 2000, T_IDLE, "bt off", MOOD_IDLE);')
sub(M, 'showNotice("Leave Bluetooth mode first", 2500, T_IDLE, "portal bt");', 'showNotice("Leave Bluetooth mode first", 2500, T_IDLE, "portal bt", MOOD_IDLE);')
sub(M, '''Serial.printf("link icon -> %s\\n", st == LINK_ONLINE ? "online" : (st == LINK_CONNECTING ? "connecting" : "offline"));''',
'''Serial.printf("link icon -> %s\\n", st == LINK_BT ? "bluetooth" : st == LINK_ONLINE ? "online" : (st == LINK_CONNECTING ? "connecting" : "offline"));''')
print("ok2")
