# lock5c patch for main.cpp (net.cpp untouched). Byte-exact via latin-1.
import sys, hashlib
from pathlib import Path
src = Path(sys.argv[1])
t = src.read_text(encoding="latin-1")
assert "lock5c" not in t, "already patched"

def rep(old, new, count=1):
    global t
    n = t.count(old)
    if n != count:
        raise SystemExit(f"expected {count} of {old[:70]!r}, found {n}")
    t = t.replace(old, new)

# includes
rep('#include <Arduino.h>\n#include <ArduinoJson.h>\n',
    '#include <Arduino.h>\n#include <ArduinoJson.h>\n#include <WiFi.h>\n#include <esp_heap_caps.h>\n')

# helpers after httpFailMsg (before handleJob)
rep('static void handleJob(Job &j) {\n  if (j.type == J_POLL) pollQueued = false;\n',
r'''// ---- lock5c: net diagnostics + self-heal (main.cpp only; net.cpp / TLS retry untouched) ----
static volatile int netFailStreak = 0;      // consecutive api* status < 0 while Wi-Fi reports connected
static volatile bool netHealPending = false; // restart Wi-Fi before the next job
static volatile bool netLinkBad = false;     // last counted api* result failed: icon not green

static const char *jobName(JobType t) {
  switch (t) {
    case J_UTTER: return "utter";
    case J_UNLOCK_WAV: return "unlock_wav";
    case J_UNLOCK_PATTERN: return "unlock_pat";
    case J_POLL: return "poll";
    case J_PLAY: return "play";
    case J_REPLAY_LAST: return "replay";
    case J_LOCK_STATE: return "lock_state";
    case J_LOCK_NOW: return "lock_now";
    case J_PP_SET: return "pp_set";
    case J_PP_CLEAR: return "pp_clear";
  }
  return "?";
}

static void netDiag(const char *job, const char *ph, int st) {
  const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  Serial.printf("NET[%s] %s st=%d wl=%d ip=%s rssi=%d heapI=%u largestI=%u minI=%u psram=%u\n",
                job, ph, st, (int)WiFi.status(), WiFi.localIP().toString().c_str(), (int)WiFi.RSSI(),
                (unsigned)heap_caps_get_free_size(caps), (unsigned)heap_caps_get_largest_free_block(caps),
                (unsigned)heap_caps_get_minimum_free_size(caps), (unsigned)ESP.getFreePsram());
}

// After an api* call: log, and on failure check DNS + count toward a Wi-Fi restart.
static void netNote(const char *job, int st, bool countFail = true) {
  netDiag(job, "post", st);
  if (st > 0) { netFailStreak = 0; netLinkBad = false; return; }
  if (st >= 0) return;
  bool up = wifiUp();
  String host = WORKER_BASE_URL;
  int p = host.indexOf("://");
  if (p >= 0) host = host.substring(p + 3);
  p = host.indexOf('/');
  if (p >= 0) host = host.substring(0, p);
  IPAddress ip;
  int dns = up ? WiFi.hostByName(host.c_str(), ip) : 0;
  Serial.printf("NET[%s] fail st=%d wifiUp=%d dns(%s)=%s\n", job, st, (int)up, host.c_str(),
                dns == 1 ? ip.toString().c_str() : "FAIL");
  if (!countFail || !up) return;
  netLinkBad = true;
  int n = netFailStreak + 1;
  netFailStreak = n;
  if (n >= 2) netHealPending = true;
}

// Runs between jobs only (never inside an api* call or the TLS retry).
static void netSelfHeal(const char *why) {
  if (!netHealPending) return;
  netHealPending = false;
  if (portalActive()) return;
  Serial.printf("NET heal: %d fails in a row with Wi-Fi up -> restart Wi-Fi (%s)\n", (int)netFailStreak, why);
  netDiag("heal", "pre", 0);
  netFailStreak = 0;
  wifiOff();
  delay(300);
  bool ok = wifiConnect(12000);
  netDiag("heal", "post", ok ? 1 : 0);
  post(E_WIFI, ok);
}

static ApiResult dPostWav(const char *job, const char *path, const uint8_t *wav, size_t len, const String &bot, const String &lang) {
  netDiag(job, "pre", 0);
  ApiResult r = apiPostWav(path, wav, len, bot, lang);
  netNote(job, r.status);
  return r;
}
static ApiResult dPostJson(const char *job, const char *path, const String &json) {
  netDiag(job, "pre", 0);
  ApiResult r = apiPostJson(path, json);
  netNote(job, r.status);
  return r;
}
static ApiResult dGet(const char *job, const String &path) {
  netDiag(job, "pre", 0);
  ApiResult r = apiGet(path);
  netNote(job, r.status);
  return r;
}
// Downloads have no status code: log size (or -1), success resets the streak, failure is not counted.
static uint8_t *dDownload(const char *job, const String &path, size_t *len, size_t maxLen) {
  netDiag(job, "pre", 0);
  uint8_t *b = apiDownload(path, len, maxLen);
  netNote(job, b ? (int)*len : -1, false);
  return b;
}

static void handleJob(Job &j) {
  if (j.type == J_POLL) pollQueued = false;
  netSelfHeal(jobName(j.type));  // lock5c
''')

# call sites
rep('ApiResult r = apiPostWav("/v1/utterance", j.data, j.len, j.arg, sttLang);',
    'ApiResult r = dPostWav("utter", "/v1/utterance", j.data, j.len, j.arg, sttLang);')
rep('r = apiPostWav((String("/v1/passphrase/") + DEVICE_ID + "/unlock").c_str(), j.data, j.len, "", sttLang);',
    'r = dPostWav("unlock_wav", (String("/v1/passphrase/") + DEVICE_ID + "/unlock").c_str(), j.data, j.len, "", sttLang);')
rep('r = apiPostJson(idPath("/v1/unlock/").c_str(), body);',
    'r = dPostJson("unlock_pat", idPath("/v1/unlock/").c_str(), body);')
rep('ApiResult r = apiGet(idPath("/v1/mailbox/") + "?tts=1" +',
    'ApiResult r = dGet("poll", idPath("/v1/mailbox/") + "?tts=1" +')
rep('uint8_t *mp3 = apiDownload(url, &n, 2000000);',
    'uint8_t *mp3 = dDownload("poll_dl", url, &n, 2000000);')
rep('uint8_t *mp3 = apiDownload(j.arg, &n, 2000000);',
    'uint8_t *mp3 = dDownload("play", j.arg, &n, 2000000);')
rep('ApiResult r = apiGet(idPath("/v1/lock/"));',
    'ApiResult r = dGet("lock_state", idPath("/v1/lock/"));')
rep('''      ApiResult r = apiPostWav(path.c_str(), j.data, j.len, "", sttLang);
      Serial.printf("passphrase set%d HTTP %d\\n", second ? 2 : 1, r.status);  // never log the body''',
'''      ApiResult r = dPostWav("pp_set", path.c_str(), j.data, j.len, "", sttLang);
      if (r.status < 0) {
        // lock5c: keep the take, let the link settle, restore Wi-Fi if needed, resend once.
        Serial.printf("passphrase set%d HTTP %d -> retry once\\n", second ? 2 : 1, r.status);
        delay(1500);
        netSelfHeal("pp_set retry");
        if (ensureWifi()) r = dPostWav("pp_set", path.c_str(), j.data, j.len, "", sttLang);
      }
      Serial.printf("passphrase set%d HTTP %d\\n", second ? 2 : 1, r.status);  // never log the body''')
rep('''else post(E_PP, PP_ERR, 1, 0, new String(r.status < 0 ? httpFailMsg(r.status) : String("Save failed (") + r.status + ")"));''',
    '''else post(E_PP, PP_ERR, 1, 0, new String(r.status < 0 ? String("Network error, try again") : String("Save failed (") + r.status + ")"));''')
rep('ApiResult r = apiPostJson((String("/v1/passphrase/") + DEVICE_ID + "/clear").c_str(), "{}");',
    'ApiResult r = dPostJson("pp_clear", (String("/v1/passphrase/") + DEVICE_ID + "/clear").c_str(), "{}");')
rep('''else post(E_PP, PP_ERR, 2, 0, new String(r.status < 0 ? httpFailMsg(r.status) : String("Remove failed (") + r.status + ")"));''',
    '''else post(E_PP, PP_ERR, 2, 0, new String(r.status < 0 ? String("Network error, try again") : String("Remove failed (") + r.status + ")"));''')
rep('''    case J_LOCK_NOW:
      apiPostJson(idPath("/v1/lock/").c_str(), "{}");''',
'''    case J_LOCK_NOW:
      dPostJson("lock_now", idPath("/v1/lock/").c_str(), "{}");''')

# queue front for passphrase jobs
rep('''t == J_PLAY || t == J_REPLAY_LAST)
                      ? xQueueSendToFront''',
'''t == J_PLAY || t == J_REPLAY_LAST ||
                       t == J_PP_SET || t == J_PP_CLEAR)  // lock5c
                      ? xQueueSendToFront''')

# link icon: not green after a counted failure
rep('''  if (!up && netBusy) up = true;
  int online''',
'''  if (!up && netBusy) up = true;
  if (netLinkBad) up = false;  // lock5c: associated but HTTPS failing = not OK
  int online''')

# PP_ERR on the enroll screen
rep('''        default:  // PP_SAY_AGAIN / PP_ERR: stay on the current step
          if (ppEnrollStep && uiScreen() == SCR_LOCK) uiSetLockStatus(msg);''',
'''        default:  // PP_SAY_AGAIN / PP_ERR: stay on the current step
          if (ppEnrollStep && uiScreen() == SCR_LOCK && e.a == PP_ERR) {
            // lock5c: BOOT here is still a passphrase take, not PTT. Cancel goes back to Settings.
            uiShowVoiceEnroll("Set passphrase", "Hold BOOT to try again, or back");
            uiSetLockStatus(msg);
          } else if (ppEnrollStep && uiScreen() == SCR_LOCK) uiSetLockStatus(msg);''')

# no sleep during passphrase setup
rep('''  return recording || speaking || netBusy || portalActive() ||
         turn == T_SENDING''',
'''  return recording || speaking || netBusy || portalActive() || ppEnrollStep != 0 ||  // lock5c
         turn == T_SENDING''')

# no remaining raw api* calls in handleJob region
import re
hj = t[t.index('static void handleJob(Job &j) {'):t.index('static void netTask(void *)')]
left = re.findall(r'\bapi(PostWav|PostJson|Get|Download)\(', hj)
assert not left, left
src.write_text(t, encoding="latin-1")
print("patched OK", len(t))
