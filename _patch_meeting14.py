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

# 1) ensureWifi: clean join + backoff for background jobs.
rep('''static bool ensureWifi() {
  if (wifiUp()) return true;
  if (portalActive()) return false;
  netConnecting = true;
  bool ok = wifiConnect(12000);
  netConnecting = false;
  netConnectFails = ok ? 0 : netConnectFails + 1;
  if (ok) {
    netLinkFresh("ensureWifi");
    delay(800);  // meeting12: let DHCP/DNS settle before the first TLS on a fresh association
  }
  post(E_WIFI, ok);
  return ok;
}''', '''// meeting14: Wi-Fi join deadlock fix (main.cpp only; net.cpp frozen).
// Seen on meeting13 (serial, Oct 29): after one failed join, Arduino 2.0.17 auto-reconnect retries
// WiFi.begin() forever on 4WAY_HANDSHAKE_TIMEOUT. Every 4 s a mailbox poll called wifiConnect(),
// whose scanNetworks() ran on top of that handshake: the scan failed ("no saved network in range")
// and pulled the radio off-channel, so the next handshake timed out too. Never recovers.
// Fix: before our own join, stop the driver's half-done attempt (only when NOT connected; never on
// the send path), and back off background joins so polls cannot hammer scans.
static volatile uint32_t netNextJoinMs = 0;  // background jobs skip joins until this time
static bool ensureWifi(bool background = false) {
  if (wifiUp()) return true;
  if (portalActive()) return false;
  uint32_t now = millis();
  if (background && netNextJoinMs && (int32_t)(now - netNextJoinMs) < 0) return false;
  netConnecting = true;
  if (WiFi.getMode() != WIFI_OFF) {  // driver may be mid auto-reconnect: give the scan a quiet radio
    Serial.printf("NET join: clearing stale STA attempt (wl=%d)\\n", (int)WiFi.status());
    wifiOff();
    delay(300);
  }
  bool ok = wifiConnect(12000);
  netConnecting = false;
  int prevFails = netConnectFails;
  netConnectFails = ok ? 0 : netConnectFails + 1;
  if (ok) {
    netNextJoinMs = 0;
    netLinkFresh("ensureWifi");
    delay(800);  // meeting12: let DHCP/DNS settle before the first TLS on a fresh association
  } else {
    uint32_t back = 5000u << (netConnectFails > 4 ? 4 : netConnectFails - 1);  // 5,10,20,40,80 s
    if (back > 60000u) back = 60000u;
    netNextJoinMs = millis() + back;
    Serial.printf("NET join failed x%d (wl=%d) -> background joins paused %lus\\n", (int)netConnectFails,
                  (int)WiFi.status(), (unsigned long)(back / 1000));
  }
  if (ok || prevFails == 0 || netConnectFails == 2) post(E_WIFI, ok);  // no event storm while down
  return ok;
}''')

# 2) handleJob: polls / lock-state are background (honor backoff)
rep('''  netSelfHeal(jobName(j.type));  // lock5c
  if (!ensureWifi()) {''', '''  netSelfHeal(jobName(j.type));  // lock5c
  if (!ensureWifi(j.type == J_POLL || j.type == J_LOCK_STATE)) {  // meeting14: background backoff''')

# 3) E_WIFI is not user activity (it kept the screen awake forever while Wi-Fi was down)
rep('''static void handleEvent(Ev &e) {
  touchActivity();''', '''static void handleEvent(Ev &e) {
  if (e.type != E_WIFI) touchActivity();  // meeting14: background Wi-Fi results must not block sleep''')

# 4) Wake: fresh join right away (sleep turned Wi-Fi off anyway)
rep('''  touchActivity();
  enqueue(J_LOCK_STATE);  // also reconnects Wi-Fi in the background''', '''  touchActivity();
  netNextJoinMs = 0;  // meeting14
  netConnectFails = 0;
  enqueue(J_LOCK_STATE);  // also reconnects Wi-Fi in the background''')

# 5) No mailbox polls while Wi-Fi is down and joins are backed off (keeps netBusy false -> can sleep)
rep('''  if (!locked && !pollQueued && !portalActive() && now - lastPoll >= pollEvery) {''',
    '''  bool joinPaused = !wifiUp() && netNextJoinMs && (int32_t)(now - netNextJoinMs) < 0;  // meeting14
  if (!locked && !pollQueued && !portalActive() && !joinPaused && now - lastPoll >= pollEvery) {''')

# 6) busy(): an idle background join must not hold the screen on
rep('''  return recording || speaking || netBusy || portalActive() || ppEnrollStep != 0 ||  // lock5c''',
    '''  bool netWork = netBusy && !(netConnecting && !replyOutstanding && !meetingTakeLive() && turn == T_IDLE);  // meeting14
  return recording || speaking || netWork || portalActive() || ppEnrollStep != 0 ||  // lock5c''')
open(p, 'w', encoding='utf-8', errors='surrogateescape').write(s)
print("meeting14 patch OK, edits:", n_ok)
