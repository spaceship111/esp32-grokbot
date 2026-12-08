p='src/main.cpp'
s=open(p,encoding='utf-8',errors='surrogateescape').read()
def rep(a,b):
    global s
    assert s.count(a)==1,(s.count(a),a[:60]); s=s.replace(a,b)
rep('static void netGateProbe();  // meeting15: defined after enqueue()\n','static void netGateProbe(bool lockedNow);  // meeting15: defined after enqueue()\n')
rep('''static void netGateProbe() {
  // Nudge a verification round trip so the icon can go green soon (respects join backoff).
  if (wifiUp() && !pollQueued && !portalActive()) { pollQueued = true; enqueue(J_POLL); }
}''','''static void netGateProbe(bool lockedNow) {
  // A refused BOOT press nudges one reconnect/verify round trip (max every 5 s) so the icon can
  // go green soon. Unlocked: mailbox poll (same as the 2 s verify poll). Locked: lock-state call
  // (no mailbox while locked), like wake-from-sleep. Clears the meeting14 join backoff once.
  static uint32_t lastProbe = 0;
  uint32_t now = millis();
  if (portalActive() || (lastProbe && now - lastProbe < 5000)) return;
  lastProbe = now;
  if (!wifiUp()) netNextJoinMs = 0;
  if (lockedNow) { enqueue(J_LOCK_STATE); return; }
  if (!pollQueued) { pollQueued = true; enqueue(J_POLL); }
}''')
rep('''    showNotice(noNetMsg(), 2500, T_IDLE, "meet no net", MOOD_ERROR);
    netGateProbe();''','''    showNotice(noNetMsg(), 2500, T_IDLE, "meet no net", MOOD_ERROR);
    netGateProbe(false);''')
rep('''      beep(280, 100);
      netGateProbe();
      if (gs == SCR_WIFI || portalActive()) return;''','''      beep(280, 100);
      netGateProbe(lockActive());
      if (gs == SCR_WIFI || portalActive()) return;''')
open(p,'w',encoding='utf-8',errors='surrogateescape',newline='').write(s)
print('ok')
