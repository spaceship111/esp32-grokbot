/**
 * pocket-grok v1 â€" push-to-talk pocket device for Grok Bot bots
 * Waveshare ESP32-S3-Touch-LCD-1.85B
 *
 *  BOOT held  -> record 16 kHz mic audio -> release -> WAV to Worker /v1/utterance
 *  Worker     -> Whisper STT -> bot webhook; bot replies -> mailbox
 *  Device     -> polls /v1/mailbox?tts=1 -> downloads MeloTTS WAV (22.05 kHz) -> speaker
 *
 * See ../README.md for what is done and what still needs testing on the board.
 */
#include <Arduino.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <Preferences.h>
#include <esp_sleep.h>
#include <driver/gpio.h>
#include <sys/time.h>
#include <vector>
#include "config.h"
#include "hal.h"
#include "audio.h"
#include "net.h"
#include "ima.h"  // meeting13: 4-bit IMA ADPCM meeting uplink
#include "ui.h"
#include "sec.h"
#if SCREEN_AB_TEST
#include "screen_ab_test.h"
#endif
#include "bots.h"
#include "ble_link.h"  // meeting17: BLE phase 1 (advertise + stub GATT)
#include <lvgl.h>
#include <esp_attr.h>
#include <esp_system.h>
#include <nvs.h>  // meeting25b: read cfg/bt_mode before setup

// meeting20: BT controller RAM. Linking NimBLE pulls the BT controller's .data/.bss into internal
// DRAM, and Arduino 2.0.17 only frees it at boot (esp_bt_controller_mem_release(BTDM) in
// initArduino) when btInUse() is false. Its default (esp32-hal-bt.c, weak) returns true, so
// meeting17/18 kept ~40 KB of internal RAM reserved forever -> TLS ran out (esp-sha, -9984).
// Now: normal boot -> btInUse()=false -> memory released (BLE impossible until reboot).
// Bluetooth mode = software restart with an RTC flag -> btInUse()=true -> BLE available.
#define BT_BOOT_MAGIC 0xB7B0071Eu
RTC_NOINIT_ATTR static uint32_t btBootMagic;
RTC_NOINIT_ATTR static uint32_t btCrashRuns;  // meeting25: unexpected resets in a row while in BT
static bool btResetKeepsBt(esp_reset_reason_t r) {
  return r == ESP_RST_SW || r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT ||
         r == ESP_RST_WDT || r == ESP_RST_BROWNOUT;
}
static bool btBootSession = false;
// meeting25b (user-approved NVS exception, t535u): one key cfg/bt_mode (u8) persists Bluetooth mode
// across power-off / unplug / flat battery. Set on Settings -> Bluetooth, cleared on Settings leave
// or by the crash-loop fallback. Written only on change. Read here with the raw read-only API
// (initArduino has already run nvs_flash_init when it calls btInUse).
static bool btNvsWanted() {
  nvs_handle_t h;
  if (nvs_open("cfg", NVS_READONLY, &h) != ESP_OK) return false;
  uint8_t v = 0;
  esp_err_t e = nvs_get_u8(h, "bt_mode", &v);
  nvs_close(h);
  return e == ESP_OK && v == 1;
}
static bool btUnexpectedReset(esp_reset_reason_t r) { return r != ESP_RST_SW && btResetKeepsBt(r); }
static bool btCrashLoopFallback = false;
extern "C" bool btInUse() {
  static int8_t cached = -1;  // initArduino and setup both ask; decide once
  if (cached >= 0) return cached == 1;
  esp_reset_reason_t r = esp_reset_reason();
  bool rtcOk = btBootMagic == BT_BOOT_MAGIC;  // RTC survived (SW / panic / WDT / brownout)
  bool want = rtcOk || btNvsWanted();
  bool on = want;
  // meeting25: crash loop -> Wi-Fi (counter only trusted while the RTC flag is intact).
  if (on && rtcOk && btUnexpectedReset(r) && btCrashRuns >= 3) { on = false; btCrashLoopFallback = true; }
  cached = on ? 1 : 0;
  return on;
}

// ===================== settings (NVS "cfg") =====================

static Preferences cfg;

static int botIdx = 0;

static String sttLang = "auto";   // speech-to-text hint

static String uiLang = "en";     // interface language en|zh

static String ttsVoice = "auto"; // MeloTTS voice lang auto|en|es|fr|zh|ja|ko

static int volumePct = 100;

static int lockIdleMin = LOCK_IDLE_MIN_DEFAULT;

static bool watchOnWake = true;

static int lastUnlockDay = -1;

static const char *LANG_CHOICES[] = {"auto", "en", "zh", "yue", "es", "fr", "ja", "ko"};

static const int LANG_N = 8;
// Cloudflare MeloTTS exposes language voices (not separate speaker IDs): 6 langs + auto.

static const char *VOICE_CHOICES[] = {"auto", "en", "zh", "ja", "ko", "es", "fr"};

static const int VOICE_N = 7;

static const char *UI_LANG_CHOICES[] = {"en", "zh"};

static const int UI_LANG_N = 2;

static const int IDLE_CHOICES[] = {15, 30, 60, 120, 240, 480};

static void loadSettings() {
  cfg.begin("cfg", true);
  int b = botIndexById(cfg.getString("bot", DEFAULT_BOT).c_str());
  botIdx = b < 0 ? 0 : b;
  sttLang = cfg.getString("lang", "auto");
  uiLang = cfg.getString("uilang", "en");
  ttsVoice = "auto";  // always auto - Voice picker removed
  volumePct = cfg.getInt("vol", 100);
  if (volumePct < 85) volumePct = 100;  // vol migrate: prior soft builds saved quiet levels
  lockIdleMin = cfg.getInt("idle", LOCK_IDLE_MIN_DEFAULT);
  watchOnWake = cfg.getBool("watch", true);
  lastUnlockDay = cfg.getInt("uday", -1);
  cfg.end();
}

static void btNvsSet(bool on) {  // meeting25b: only cfg/bt_mode, only on change
  if (btNvsWanted() == on) return;
  cfg.begin("cfg", false);
  cfg.putUChar("bt_mode", on ? 1 : 0);
  cfg.end();
  Serial.printf("NVS cfg/bt_mode -> %d\n", on ? 1 : 0);
}

static void saveSettings() {
  cfg.begin("cfg", false);
  cfg.putString("bot", BOTS[botIdx].id);
  cfg.putString("lang", sttLang);
  cfg.putString("uilang", uiLang);
  cfg.putString("voice", "auto");
  cfg.putInt("vol", volumePct);
  cfg.putInt("idle", lockIdleMin);
  cfg.putBool("watch", watchOnWake);
  cfg.putInt("uday", lastUnlockDay);
  cfg.end();
}

// ===================== time helpers =====================

static int64_t daysFromCivil(int y, unsigned m, unsigned d) {  // H. Hinnant
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int64_t)doe - 719468;
}

static void systemTimeFromRtc() {
  struct tm u;
  if (!rtcRead(&u)) { log_w("RTC time invalid"); return; }
  time_t t = daysFromCivil(u.tm_year + 1900, u.tm_mon + 1, u.tm_mday) * 86400 + u.tm_hour * 3600 + u.tm_min * 60 + u.tm_sec;
  struct timeval tv = {t, 0};
  settimeofday(&tv, nullptr);
}

static bool timeValid() { return time(nullptr) > 1700000000; }

static int localDay() {
  if (!timeValid()) return -1;
  time_t t = time(nullptr);
  struct tm lt;
  localtime_r(&t, &lt);
  return (lt.tm_year + 1900) * 1000 + lt.tm_yday;
}

// ===================== replies =====================
struct ReplyItem {
  int id;
  String bot;
  String text;
  String audioUrl;
  bool played;
};

static std::vector<ReplyItem> history;  // newest last, max 20

static uint8_t *lastMp3 = nullptr;

static size_t lastMp3Len = 0;

static int lastPlayedId = -1;
// J_POLL prefetches audio while main shows caption; playHistory waits if still in flight.

static volatile int prefetchId = 0;    // reply id currently downloading in J_POLL (0 = none)

static volatile int pendingPlayId = 0; // playHistory wants this id once prefetch finishes

static std::vector<int> listIndex;  // maps list rows -> history index

static int unreadCount() {
  int n = 0;
  for (auto &r : history) n += !r.played;
  return n;
}

// ===================== net worker task =====================
enum JobType { J_UTTER, J_UNLOCK_WAV, J_UNLOCK_PATTERN, J_POLL, J_PLAY, J_REPLAY_LAST, J_LOCK_STATE, J_LOCK_NOW,
               J_PP_SET, J_PP_CLEAR,  // lock5: spoken passphrase set (arg "1"/"2") / remove
               J_MEET_START, J_MEET_CHUNK, J_MEET_END, J_MEET_SUMMARIZE };  // meeting7: +opt-in summary
struct Job {
  JobType type;
  uint8_t *data;
  size_t len;
  int id;
  char arg[384];  // audio_url can be long
  uint8_t tries;  // meeting12: meeting chunk upload attempts so far (requeue with backoff)
  uint32_t enqMs; // meeting16: millis() at first enqueue (queue wait in the per-chunk log)
};
// meeting16: meeting_id whose post-stop upload hit MEETING_DRAIN_LIMIT_MS. Written by the UI loop before
// it enqueues /end (queue = barrier); the net task drops still-queued chunks of that take.
static char meetingAbortId[64] = "";
enum EvType { E_UTTER_OK, E_FAIL, E_LOCKED, E_UNLOCK, E_LOCKSTATE, E_REPLY, E_SPEAK_START, E_SPEAK_END, E_WIFI, E_PP,
               E_MEET, E_CHOICE };  // meeting7: E_CHOICE s1=choice_id s2=prompt s3=options\n-sep
enum { MEET_FAIL = 0, MEET_STARTED = 1, MEET_CHUNK_OK = 2, MEET_ENDED = 3, MEET_SUM_OK = 4, MEET_SUM_FAIL = 5,
       MEET_RETRY = 6 };  // meeting12: chunk upload retrying in background (b=seq, c=tries)
// lock5: E_PP.a result, E_PP.b = 1 set / 2 clear, E_PP.s1 = message
enum PpResult { PP_ERR, PP_STEP1_OK, PP_SAVED, PP_RETRY, PP_SAY_AGAIN, PP_NEED_UNLOCK, PP_CLEARED };
// lock5: E_UNLOCK.c for a voice miss: 1 = wrong phrase (counts), 2 = server lockout, 3 = no passphrase on Worker
enum { UNL_OTHER = 0, UNL_MISMATCH = 1, UNL_LOCKOUT = 2, UNL_NONE = 3 };
struct Ev {
  EvType type;
  int a, b, c;
  String *s1, *s2, *s3;
};

static QueueHandle_t jobQ, evQ;

static volatile bool netBusy = false;

static volatile bool pollQueued = false;
// Bring-up default: unlocked until Worker reports lock_enabled (no PASSPHRASE configured).

static bool locked = false;

static bool lockEnabled = false;

static void post(EvType t, int a = 0, int b = 0, int c = 0, String *s1 = nullptr, String *s2 = nullptr, String *s3 = nullptr) {
  Ev e{t, a, b, c, s1, s2, s3};
  xQueueSend(evQ, &e, portMAX_DELAY);
}

// ---- meeting12: link icon = verified HTTPS, not just WL_CONNECTED ----
// netVerified: an api* call got an HTTP status on the current association. Until then the icon is
// grey "connecting". Failures in the first NET_SETTLE_MS after link-up are not counted (first TLS
// on a fresh association used to give -1 -> amber -> heal -> ~30 s outage on a link that was fine).
static volatile bool netVerified = false;
// meeting18: Bluetooth mode. BLE and Wi-Fi are mutually exclusive (meeting17 crashed: the Wi-Fi driver
// aborts when BT is on and modem sleep is off, and BLE+Wi-Fi left ~27 KB internal heap for TLS).
// btMode=true blocks every Wi-Fi user: enqueue() refuses jobs, handleJob() drops queued ones before
// netSelfHeal/ensureWifi, the mailbox poll and netGateProbe stop. Wi-Fi is off while BLE is up.
static volatile bool btMode = false;
// meeting21: BLE meeting stream state (must be above meetingBootToggle)
static bool bleMeetActive = false;
static bool bleMeetStarting = false;
static uint16_t bleMeetStreamId = 1;
static uint16_t bleMeetSeq = 0;
static int32_t bleMeetPred = 0;
static int bleMeetIdx = 0;
static bool bleMeetStarted = false;
static uint32_t bleMeetSamples = 0;
static uint32_t bleMeetTakeStartMs = 0;
static char bleMeetId[48] = {0};

static volatile uint32_t netLinkUpMs = 0;      // when the current association came up
static volatile uint32_t netFirstFailMs = 0;   // first counted failure of the current streak
static volatile bool netConnecting = false;    // wifiConnect in progress (net task)
static volatile int netConnectFails = 0;       // wifiConnect failures in a row (icon amber at >= 2)
static const uint32_t NET_SETTLE_MS = 20000;
static const uint32_t NET_BAD_WINDOW_MS = 15000;   // amber only after failures spanning this long
static const uint32_t NET_HEAL_WINDOW_MS = 30000;  // Wi-Fi restart only after this long failing
static volatile int netFailStreak = 0;      // consecutive api* status < 0 while Wi-Fi reports connected
static volatile bool netHealPending = false; // restart Wi-Fi before the next job
static volatile bool netLinkBad = false;     // repeated api* failures: icon amber

static void netLinkFresh(const char *why) {
  netLinkUpMs = millis();
  netVerified = false;
  netLinkBad = false;
  netFailStreak = 0;
  netFirstFailMs = 0;
  Serial.printf("NET link fresh (%s): connecting until first HTTPS ok\n", why);
}

// meeting15: one link-state rule for the icon AND the BOOT connectivity gate.
static LinkState linkStateNow() {
  if (btMode) return LINK_BT;  // meeting20: Bluetooth mode (Wi-Fi off); BOOT uses blePhoneOnline()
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
static bool netUsable() {
  if (btMode) return bleConnected() && blePhoneOnline();  // meeting20: phone link + hello(online)
  return linkStateNow() == LINK_ONLINE;
}
static bool pttNoNetBlocked = false;  // this BOOT press was refused for no connection
static void netGateProbe(bool lockedNow);  // meeting15: defined after enqueue()
static const char *noNetMsg() {
  if (btMode) {
    if (!bleConnected()) return "No phone link";
    if (!blePhoneOnline()) return "Phone offline";
    return "No connection";
  }
  return linkStateNow() == LINK_CONNECTING ? "No connection yet" : "No connection";
}

// meeting14: Wi-Fi join deadlock fix (main.cpp only; net.cpp frozen).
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
    Serial.printf("NET join: clearing stale STA attempt (wl=%d)\n", (int)WiFi.status());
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
    Serial.printf("NET join failed x%d (wl=%d) -> background joins paused %lus\n", (int)netConnectFails,
                  (int)WiFi.status(), (unsigned long)(back / 1000));
  }
  if (ok || prevFails == 0 || netConnectFails == 2) post(E_WIFI, ok);  // no event storm while down
  return ok;
}

static String idPath(const char *base) { return String(base) + DEVICE_ID; }

static String withTtsLang(String url) {
  if (ttsVoice.length() && ttsVoice != "auto" && url.length()) {
    url += (url.indexOf('?') >= 0) ? "&" : "?";
    url += "lang=" + ttsVoice;
  }
  return url;
}

static String httpFailMsg(int code) {
  // ESP32 HTTPClient negative codes (HTTPClient.h). Keep short for round LCD.
  switch (code) {
    case -1: return "Send fail -1 refused";
    case -2: return "Send fail -2 headers";
    case -3: return "Send fail -3 TLS drop";
    case -4: return "Send fail -4 no conn";
    case -5: return "Send fail -5 lost";
    case -8: return "Send fail -8 low RAM";
    case -11: return "Send fail -11 timeout";
    default: return String("Send fail (") + code + ")";
  }
}

// ---- lock5c: net diagnostics + self-heal (main.cpp only; net.cpp / TLS retry untouched) ----
static volatile bool meetingNetHold = false;  // meeting10: defer wifiOff heal; keep radio awake across chunks
static void meetingNetHoldSet(bool on);
static void meetingNetHoldKick();
static bool meetingTakeLive();  // meeting11: hold only valid while a take is live
static volatile int netHealsNoGood = 0;  // meeting11: heals in a row that did not fix sends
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
    case J_MEET_START: return "meet_start";
    case J_MEET_CHUNK: return "meet_chunk";
    case J_MEET_END: return "meet_end";
    case J_MEET_SUMMARIZE: return "meet_sum";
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
  if (st > 0) {
    if (!netVerified)
      Serial.printf("NET verified (%s) %lums after link-up\n", job, (unsigned long)(millis() - netLinkUpMs));
    netVerified = true;
    netFailStreak = 0; netLinkBad = false; netHealsNoGood = 0; netFirstFailMs = 0;
    return;
  }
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
  uint32_t now = millis();
  if (!netVerified && netLinkUpMs && now - netLinkUpMs < NET_SETTLE_MS) {
    Serial.printf("NET[%s] st=%d %lums after link-up: settle window, not counted\n", job, st,
                  (unsigned long)(now - netLinkUpMs));
    return;
  }
  int n = netFailStreak + 1;
  netFailStreak = n;
  if (!netFirstFailMs) netFirstFailMs = now;
  uint32_t span = now - netFirstFailMs;
  if ((n >= 3 && span >= NET_BAD_WINDOW_MS) || n >= 6) netLinkBad = true;
  if (n >= 4 && span >= NET_HEAL_WINDOW_MS) netHealPending = true;
  Serial.printf("NET fail streak=%d span=%lums bad=%d heal=%d\n", n, (unsigned long)span,
                (int)netLinkBad, (int)netHealPending);
}

// Runs between jobs only (never inside an api* call or the TLS retry).
static void netSelfHeal(const char *why) {
  if (!netHealPending) return;
  // meeting10: wifiOff/reconnect mid-meeting is a known Send-fail -1 source.
  // meeting11: a stale hold (no live take) used to block heals forever -> Send fail -1 on everything.
  if (meetingNetHold && !meetingTakeLive()) {
    Serial.printf("NET stale meetingNetHold cleared (no live take) why=%s\n", why);
    meetingNetHoldSet(false);
  }
  if ((meetingNetHold || meetingTakeLive()) && netFailStreak < 6) {  // meeting13: was 3
    Serial.printf("NET heal deferred (meetingNetHold) why=%s streak=%d\n", why, (int)netFailStreak);
    return;  // keep netHealPending set for after the take
  }
  if (!meetingTakeLive() && netHealsNoGood >= 3 && millis() > 600000UL) {  // max ~1 reboot / 10 min
    Serial.printf("NET %d heals did not help -> reboot (%s)\n", (int)netHealsNoGood, why);
    delay(200);
    ESP.restart();
  }
  netHealsNoGood = netHealsNoGood + 1;
  netHealPending = false;
  if (portalActive()) return;
  Serial.printf("NET heal: %d fails in a row with Wi-Fi up -> restart Wi-Fi (%s)\n", (int)netFailStreak, why);
  netDiag("heal", "pre", 0);
  netFailStreak = 0;
  netVerified = false;
  netConnecting = true;
  wifiOff();
  delay(300);
  bool ok = wifiConnect(12000);
  netConnecting = false;
  if (ok) { netLinkFresh("heal"); delay(800); }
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

// meeting12: a failed meeting chunk goes back on the queue (audio kept) instead of being freed.
static const int MEETING_CHUNK_TRIES = 8;  // ~40 s of backoff before a chunk is given up
static bool meetChunkRequeue(Job &j, int status) {
  if (j.type != J_MEET_CHUNK) return false;
  if (meetingAbortId[0] && strcmp(j.arg, meetingAbortId) == 0) return false;  // meeting16
  bool retryable = status < 0 || status >= 500 || status == 429;
  if (!retryable || j.tries + 1 >= MEETING_CHUNK_TRIES) return false;
  j.tries++;
  uint32_t backoff = 1500u * j.tries;
  if (backoff > 6000u) backoff = 6000u;
  Serial.printf("meeting chunk seq=%d st=%d -> requeue try %d/%d in %lums\n", j.id, status, j.tries + 1,
                MEETING_CHUNK_TRIES, (unsigned long)backoff);
  if (j.tries >= 2) post(E_MEET, MEET_RETRY, j.id, j.tries, nullptr, new String(j.arg));
  delay(backoff);
  // meeting13: retry goes back to the FRONT so chunks upload in seq order (was: back -> 3,5,2,4,0,1).
  if (xQueueSendToFront(jobQ, &j, 0) != pdTRUE) {
    Serial.printf("meeting chunk seq=%d requeue FAILED (queue full)\n", j.id);
    return false;
  }
  j.data = nullptr;  // ownership moved to the queued copy
  return true;
}

static void handleJob(Job &j) {
  if (j.type == J_POLL) pollQueued = false;
  if (j.type == J_MEET_CHUNK && meetingAbortId[0] && strcmp(j.arg, meetingAbortId) == 0) {  // meeting16
    Serial.printf("meeting chunk seq=%d DROPPED (post-stop upload limit hit) bytes=%u queued_ms=%lu\n", j.id,
                  (unsigned)j.len, (unsigned long)(millis() - j.enqMs));
    free(j.data);
    return;
  }
  if (btMode) {  // meeting18: Wi-Fi is off in Bluetooth mode; never let a job re-enable it
    Serial.printf("BT mode: job %s dropped (no Wi-Fi)\n", jobName(j.type));
    if (j.type == J_POLL) pollQueued = false;
    free(j.data);
    return;
  }
  netSelfHeal(jobName(j.type));  // lock5c
  if (!ensureWifi(j.type == J_POLL || j.type == J_LOCK_STATE)) {  // meeting14: background backoff
    if (meetChunkRequeue(j, -4)) return;  // meeting12: keep the audio, try again after backoff
    if (j.type == J_MEET_START || j.type == J_MEET_END) meetingNetHoldSet(false);  // meeting11
    if (j.type == J_MEET_START || j.type == J_MEET_CHUNK || j.type == J_MEET_END) {
      // meeting11: dropped meeting job used to leave pending>0 / hold set forever.
      post(E_MEET, MEET_FAIL, j.type == J_MEET_CHUNK ? j.id : 0, j.type == J_MEET_CHUNK ? 1 : 0, new String("No Wi-Fi"),
           j.type == J_MEET_START ? nullptr : new String(j.arg));
    } else if (j.type != J_POLL && j.type != J_LOCK_STATE) post(E_FAIL, 0, 0, 0, new String(wifiSavedCount() ? "No Wi-Fi in range" : "Set up Wi-Fi first"));
    free(j.data);
    return;
  }
  switch (j.type) {
    case J_UTTER: {
      ApiResult r = dPostWav("utter", "/v1/utterance", j.data, j.len, j.arg, sttLang);
      if ((r.status == -1 || r.status == -4) && !netVerified) {
        // meeting12: connect-phase failure on a link never verified yet -> one calm retry.
        Serial.printf("utter retry (link not verified yet) after %d\n", r.status);
        delay(1200);
        r = dPostWav("utter2", "/v1/utterance", j.data, j.len, j.arg, sttLang);
      }
      if (r.status == 423) { post(E_LOCKED); break; }
      if (r.status != 200) {
        Serial.printf("utter FAIL bot=%s HTTP %d\n", j.arg, r.status);
        // meeting25: Worker 403 {error:"elevation_required"} = non-free bot while not elevated.
        if (r.status == 403 && (r.body.indexOf("elevation_required") >= 0 || r.body.length() == 0)) {
          post(E_FAIL, r.status, 0, 0, new String("Unlock to use this bot")); break;
        }
        post(E_FAIL, r.status, 0, 0, new String(httpFailMsg(r.status))); break;
      }
      JsonDocument d;
      deserializeJson(d, r.body);
      bool fwd = d["forwarded"] | false;
      bool known = d["known_bot"] | false;
      Serial.printf("utterance bot=%s known_bot=%d forwarded=%d text_len=%u\n",
                    j.arg, (int)known, (int)fwd, (unsigned)strlen(d["text"] | ""));
      bool asyncOk = d["async"] | false;
      post(E_UTTER_OK, fwd, known, asyncOk ? 1 : 0, new String((const char *)(d["text"] | "")));
      break;
    }
    case J_UNLOCK_WAV:
    case J_UNLOCK_PATTERN: {
      ApiResult r;
      if (j.type == J_UNLOCK_WAV) {
        // lock5: badge-set passphrase route (falls back to the PASSPHRASE secret Worker-side). Fail-closed.
        r = dPostWav("unlock_wav", (String("/v1/passphrase/") + DEVICE_ID + "/unlock").c_str(), j.data, j.len, "", sttLang);
      } else if (j.type == J_UNLOCK_PATTERN) {
        String arg = j.arg;
        int bar = arg.indexOf('|');
        String ts = bar > 0 ? arg.substring(0, bar) : "0";
        String mac = bar > 0 ? arg.substring(bar + 1) : "";
        String body = String("{\"method\":\"pattern\",\"ts\":") + ts + ",\"hmac\":\"" + mac + "\"}";
        r = dPostJson("unlock_pat", idPath("/v1/unlock/").c_str(), body);
      }
      // lock4: no PIN job. The PIN is checked on the badge and never sent to the Worker.
      if (j.type == J_UNLOCK_PATTERN) {
        // Fail open: badge already unlocked locally (secPatternVerify / secPinVerify). Worker HMAC
        // support is optional (gated tiers enforced Worker-side later) - never re-lock here.
        log_i("pattern unlock notify HTTP %d (informational)", r.status);
        break;
      }
      if (r.status == 200) post(E_UNLOCK, 1);
      else if (r.status == 429) {
        JsonDocument d;
        deserializeJson(d, r.body);
        post(E_UNLOCK, 0, d["retry_after_s"] | 600, UNL_LOCKOUT, new String("Too many tries. Wait 10 min."));
      } else if (r.status == 403) post(E_UNLOCK, 0, 0, UNL_MISMATCH, new String("That didn't match. Try again."));
      else if (r.status == 409) post(E_UNLOCK, 0, 0, UNL_NONE, new String("No passphrase set. Use pattern."));
      else if (r.status == 422) post(E_UNLOCK, 0, 0, UNL_OTHER, new String("Didn't catch that. Hold BOOT, speak."));
      else if (r.status == 502) post(E_UNLOCK, 0, 0, UNL_OTHER, new String("Speech check down. Use pattern."));
      else if (r.status < 0) post(E_UNLOCK, 0, 0, UNL_OTHER, new String(httpFailMsg(r.status)));
      else post(E_UNLOCK, 0, 0, UNL_OTHER, new String("Unlock failed (" + String(r.status) + ")"));
      break;
    }
    case J_POLL: {
      // meeting7: client=badge keeps no_badge transcript for Pocket app/web.
      ApiResult r = dGet("poll", idPath("/v1/mailbox/") + "?tts=1&client=badge" +
                       (ttsVoice.length() && ttsVoice != "auto" ? String("&voice=") + ttsVoice : String("")));
      if (r.status == 423) { post(E_LOCKED); break; }
      if (r.status != 200) break;
      JsonDocument d;
      if (deserializeJson(d, r.body)) break;
      for (JsonObject o : d["replies"].as<JsonArray>()) {
        int id = o["id"] | 0;
        String bot = (const char *)(o["bot"] | "");
        String text = (const char *)(o["text"] | "");
        String audioUrl = (const char *)(o["audio_url"] | "");
        const char *kind = o["kind"] | "";
        // meeting7: big-button choice - do not scroll as credits.
        if (kind && !strcmp(kind, "choice")) {
          String choiceId = (const char *)(o["choice_id"] | "");
          String prompt = (const char *)(o["prompt"] | "Choose");
          String opts;
          JsonArray arr = o["options"].as<JsonArray>();
          if (!arr.isNull()) {
            for (JsonVariant v : arr) {
              const char *os = v.as<const char *>();
              if (opts.length()) opts += '\n';
              opts += os ? os : "";
            }
          }
          if (!opts.length()) { opts = "Yes"; opts += '\n'; opts += "No"; }
          // Short history row (b=1 => skip auto-play; E_CHOICE owns the UI).
          post(E_REPLY, id, 1, 0, new String(bot), new String(text.length() ? text : prompt), new String(""));
          post(E_CHOICE, id, 0, 0, new String(choiceId), new String(prompt), new String(opts));
          continue;
        }
        // Defense: never show full meeting transcript on the badge.
        if (text.startsWith("Meeting transcript")) {
          Serial.printf("J_POLL skip transcript body id=%d len=%u\n", id, (unsigned)text.length());
          continue;
        }
        // Claim prefetch before posting so playHistory can wait instead of a second download.
        if (audioUrl.length()) prefetchId = id;
        post(E_REPLY, id, 0, 0, new String(bot), new String(text), new String(audioUrl));
        // Prefetch on this job thread (TLS stays warm). playHistory shows caption; we play if it asked.
        if (!audioUrl.length()) continue;
        size_t n = 0;
        String url = withTtsLang(audioUrl);
        Serial.printf("J_POLL prefetch id=%d\n", id);
        uint8_t *mp3 = dDownload("poll_dl", url, &n, 2000000);
        if (!mp3) {
          Serial.printf("J_POLL prefetch FAIL id=%d\n", id);
          if (prefetchId == id) prefetchId = 0;
          if (pendingPlayId == id) {
            // Main already skipped enqueue - fall back to a normal J_PLAY.
            pendingPlayId = 0;
            Job pj{J_PLAY, nullptr, 0, id, {0}};
            strlcpy(pj.arg, url.c_str(), sizeof pj.arg);
            if (xQueueSendToFront(jobQ, &pj, 0) != pdTRUE) log_w("prefetch-fail J_PLAY queue full");
          }
          continue;
        }
        free(lastMp3);
        lastMp3 = mp3;
        lastMp3Len = n;
        lastPlayedId = id;
        Serial.printf("J_POLL prefetch ok id=%d bytes=%u pending=%d\n", id, (unsigned)n, (int)pendingPlayId);
        if (prefetchId == id) prefetchId = 0;
        if (pendingPlayId == id) {
          pendingPlayId = 0;
          post(E_SPEAK_START, id);
          playAudio(lastMp3, lastMp3Len);
          post(E_SPEAK_END, id);
        }
        // else: buffer ready; playHistory (or unread later) uses J_REPLAY_LAST
      }
      break;
    }
    case J_PLAY: {
      size_t n = 0;
      Serial.printf("J_PLAY fetch %.80s\n", j.arg);
      uint8_t *mp3 = dDownload("play", j.arg, &n, 2000000);
      if (!mp3) { post(E_FAIL, 0, 0, 0, new String("Couldn't fetch the voice reply")); break; }
      Serial.printf("J_PLAY got %u bytes\n", (unsigned)n);
      free(lastMp3);
      lastMp3 = mp3;
      lastMp3Len = n;
      lastPlayedId = j.id;
      post(E_SPEAK_START, j.id);
      playAudio(lastMp3, lastMp3Len);
      post(E_SPEAK_END, j.id);
      break;
    }
    case J_REPLAY_LAST:
      if (lastMp3) {
        post(E_SPEAK_START, lastPlayedId);
        playAudio(lastMp3, lastMp3Len);
        post(E_SPEAK_END, lastPlayedId);
      }
      break;
    case J_LOCK_STATE: {
      ApiResult r = dGet("lock_state", idPath("/v1/lock/"));
      if (r.status != 200) {
        log_w("lock-state HTTP %d (keeping lockEnabled=%d locked=%d)", r.status, (int)lockEnabled, (int)locked);
        break;
      }
      JsonDocument d;
      deserializeJson(d, r.body);
      bool srvLocked = d["locked"] | false;
      bool srvPin = d["pin_enabled"] | false;
      bool srvEn = d["lock_enabled"] | false;
      bool srvPp = d["passphrase_set"] | false;  // lock5 (Worker 1.4.0+); absent = no Speak button
      log_i("lock-state locked=%d pin=%d enabled=%d pp=%d", (int)srvLocked, (int)srvPin, (int)srvEn, (int)srvPp);
      post(E_LOCKSTATE, srvLocked, srvPin, (srvEn ? 1 : 0) | (srvPp ? 2 : 0));
      break;
    }
    case J_PP_SET: {
      const bool second = j.arg[0] == '2';
      String path = String("/v1/passphrase/") + DEVICE_ID + (second ? "/set2" : "/set1");
      ApiResult r = dPostWav("pp_set", path.c_str(), j.data, j.len, "", sttLang);
      if (r.status < 0) {
        // lock5c: keep the take, let the link settle, restore Wi-Fi if needed, resend once.
        Serial.printf("passphrase set%d HTTP %d -> retry once\n", second ? 2 : 1, r.status);
        delay(1500);
        netSelfHeal("pp_set retry");
        if (ensureWifi()) r = dPostWav("pp_set", path.c_str(), j.data, j.len, "", sttLang);
      }
      Serial.printf("passphrase set%d HTTP %d\n", second ? 2 : 1, r.status);  // never log the body
      JsonDocument d;
      if (r.status > 0) deserializeJson(d, r.body);
      String err = (const char *)(d["error"] | "");
      if (r.status == 200) post(E_PP, second ? PP_SAVED : PP_STEP1_OK, 1);
      else if (r.status == 409 || r.status == 410)
        post(E_PP, PP_RETRY, 1, 0, new String(r.status == 409 ? "Didn't match. Start again." : "Took too long. Start again."));
      else if (r.status == 422)
        post(E_PP, PP_SAY_AGAIN, 1, 0, new String(err == "too_short" ? "Too short: 8+ letters" : "Didn't catch that. Try again."));
      else if (r.status == 403) post(E_PP, PP_NEED_UNLOCK, 1);
      else if (r.status == 502) post(E_PP, PP_SAY_AGAIN, 1, 0, new String("Speech check busy. Try again."));
      else if (r.status == 404) post(E_PP, PP_ERR, 1, 0, new String("Worker needs update (404)"));
      else post(E_PP, PP_ERR, 1, 0, new String(r.status < 0 ? String("Network error, try again") : String("Save failed (") + r.status + ")"));
      break;
    }
    case J_PP_CLEAR: {
      ApiResult r = dPostJson("pp_clear", (String("/v1/passphrase/") + DEVICE_ID + "/clear").c_str(), "{}");
      Serial.printf("passphrase clear HTTP %d\n", r.status);
      if (r.status == 200) post(E_PP, PP_CLEARED, 2);
      else if (r.status == 403) post(E_PP, PP_NEED_UNLOCK, 2);
      else if (r.status == 404) post(E_PP, PP_ERR, 2, 0, new String("Worker needs update (404)"));
      else post(E_PP, PP_ERR, 2, 0, new String(r.status < 0 ? String("Network error, try again") : String("Remove failed (") + r.status + ")"));
      break;
    }
    case J_MEET_START: {
      // meeting2: if Worker still has a zombie "recording" meeting (409 already_recording),
      // end it once and retry /start so a short test can actually capture audio.
      ApiResult r = dPostJson("meet_start", (String("/v1/meeting/") + DEVICE_ID + "/start").c_str(), "{}");
      Serial.printf("meeting start HTTP %d\n", r.status);
      // meeting12: the mic is already recording locally; retry transient start failures.
      for (int t = 2; t <= 4 && (r.status < 0 || r.status >= 500); t++) {
        delay(1500u * (t - 1));
        if (!wifiUp()) ensureWifi();
        meetingNetHoldKick();
        r = dPostJson("meet_start", (String("/v1/meeting/") + DEVICE_ID + "/start").c_str(), "{}");
        Serial.printf("meeting start try %d HTTP %d\n", t, r.status);
      }
      if (r.status == 409) {
        JsonDocument d409;
        deserializeJson(d409, r.body);
        const char *stale = d409["meeting_id"] | "";
        Serial.printf("meeting start 409 already_recording stale=%s -> end+retry\n", stale);
        if (stale[0]) {
          ApiResult er = dPostJson("meet_end_stale", (String("/v1/meeting/") + DEVICE_ID + "/" + stale + "/end").c_str(), "{}");
          Serial.printf("meeting stale end HTTP %d\n", er.status);
          r = dPostJson("meet_start", (String("/v1/meeting/") + DEVICE_ID + "/start").c_str(), "{}");
          Serial.printf("meeting start retry HTTP %d\n", r.status);
        }
      }
      meetingNetHoldKick();
      if (r.status != 200) {
        meetingNetHoldSet(false);
        post(E_MEET, MEET_FAIL, 0, 0, new String(r.status < 0 ? String("Start ") + httpFailMsg(r.status) : String("Start fail (") + r.status + ")"));
        break;
      }
      JsonDocument d;
      deserializeJson(d, r.body);
      const char *mid = d["meeting_id"] | "";
      if (!mid[0]) { meetingNetHoldSet(false); post(E_MEET, MEET_FAIL, 0, 0, new String("No meeting id")); break; }
      post(E_MEET, MEET_STARTED, 0, 0, new String(mid));
      break;
    }
    case J_MEET_CHUNK: {
      // arg = meeting_id, id = seq
      String path = String("/v1/meeting/") + DEVICE_ID + "/" + j.arg + "/chunk?seq=" + String(j.id);
      uint32_t upT0 = millis();
      uint32_t waitedMs = upT0 - j.enqMs;
      ApiResult r = dPostWav("meet_chunk", path.c_str(), j.data, j.len, BOTS[botIdx].id, sttLang);
      uint32_t upMs = millis() - upT0;
      meetingNetHoldKick();  // apiPostWav re-enables sleep on exit
      // meeting16: time per chunk upload (includes TLS handshake + apiPostWav's own one retry).
      Serial.printf("meeting chunk seq=%d try=%d HTTP %d bytes=%u up_ms=%lu rate=%.1fKB/s since_enqueue_ms=%lu\n",
                    j.id, j.tries + 1, r.status, (unsigned)j.len, (unsigned long)upMs,
                    upMs ? (double)j.len / 1.024 / (double)upMs : 0.0, (unsigned long)waitedMs);
      if (r.status == 200) { post(E_MEET, MEET_CHUNK_OK, j.id, 0, nullptr, new String(j.arg)); break; }
      // meeting12: transient failure -> requeue with backoff (Worker /chunk is idempotent per seq).
      if (meetChunkRequeue(j, r.status)) return;
      post(E_MEET, MEET_FAIL, j.id, 1, new String(r.status < 0 ? String("Chunk ") + httpFailMsg(r.status) : String("Chunk fail (") + r.status + ")"),
           new String(j.arg));
      break;
    }
    case J_MEET_END: {
      String endPath = String("/v1/meeting/") + DEVICE_ID + "/" + j.arg + "/end";
      String endBody = String("{\"take_ms\":") + String(j.id > 0 ? j.id : 0) + "}";
      ApiResult r = dPostJson("meet_end", endPath.c_str(), endBody);
      Serial.printf("meeting end HTTP %d\n", r.status);
      for (int t = 2; t <= 5 && (r.status < 0 || r.status >= 500); t++) {  // meeting13
        delay(2000u * (t - 1));
        if (!wifiUp()) ensureWifi();
        r = dPostJson("meet_end", endPath.c_str(), endBody);
        Serial.printf("meeting end try %d HTTP %d\n", t, r.status);
      }
      meetingNetHoldSet(false);  // STT is Worker-side now
      if (r.status == 200) post(E_MEET, MEET_ENDED, 0, 0, nullptr, new String(j.arg));
      else post(E_MEET, MEET_FAIL, 0, 0, new String(r.status < 0 ? String("End ") + httpFailMsg(r.status) : String("End fail (") + r.status + ")"),
                new String(j.arg));
      break;
    }
    case J_MEET_SUMMARIZE: {
      ApiResult r = dPostJson("meet_sum", (String("/v1/meeting/") + DEVICE_ID + "/" + j.arg + "/summarize").c_str(), "{}");
      Serial.printf("meeting summarize HTTP %d\n", r.status);
      if (r.status == 200) post(E_MEET, MEET_SUM_OK, 0, 0, new String(j.arg));
      else post(E_MEET, MEET_SUM_FAIL, 0, 0, new String(r.status < 0 ? String("Sum ") + httpFailMsg(r.status) : String("Summary fail (") + r.status + ")"));
      break;
    }
    case J_LOCK_NOW:
      dPostJson("lock_now", idPath("/v1/lock/").c_str(), "{}");
      break;
  }
  free(j.data);
}

static void netTask(void *) {
  Job j;
  for (;;) {
    if (xQueueReceive(jobQ, &j, portMAX_DELAY) == pdTRUE) {
      netBusy = true;
      handleJob(j);
      netBusy = uxQueueMessagesWaiting(jobQ) > 0;
    }
  }
}

static bool enqueue(JobType t, uint8_t *data = nullptr, size_t len = 0, const char *arg = "", int id = 0) {
  if (btMode) {  // meeting18: no network jobs in Bluetooth mode
    Serial.printf("BT mode: enqueue %s refused\n", jobName(t));
    if (t == J_POLL) pollQueued = false;
    free(data);
    return false;
  }
  Job j{t, data, len, id, {0}, 0, millis()};
  strlcpy(j.arg, arg ? arg : "", sizeof j.arg);
  netBusy = true;
  // Utter/unlock jump the queue â€" lock-state SSL was blocking replies for ~15s.
  BaseType_t ok = (t == J_UTTER || t == J_UNLOCK_WAV || t == J_UNLOCK_PATTERN || t == J_PLAY || t == J_REPLAY_LAST ||
                       t == J_PP_SET || t == J_PP_CLEAR ||  // lock5c
                       t == J_MEET_START || t == J_MEET_SUMMARIZE)  // meeting7; meeting13: chunks/end FIFO
                      ? xQueueSendToFront(jobQ, &j, 0)
                      : xQueueSend(jobQ, &j, 0);
  if (ok != pdTRUE) { free(data); log_w("job queue full"); Serial.printf("enqueue %s FAILED: queue full\n", jobName(t)); return false; }
  if (t == J_UTTER) Serial.println("enqueue UTTER (front)");
  return true;
}

// meeting15
static void netGateProbe(bool lockedNow) {
  // A refused BOOT press nudges one reconnect/verify round trip (max every 5 s) so the icon can
  // go green soon. Unlocked: mailbox poll (same as the 2 s verify poll). Locked: lock-state call
  // (no mailbox while locked), like wake-from-sleep. Clears the meeting14 join backoff once.
  static uint32_t lastProbe = 0;
  uint32_t now = millis();
  if (btMode) return;  // meeting18
  if (portalActive() || (lastProbe && now - lastProbe < 5000)) return;
  lastProbe = now;
  if (!wifiUp()) netNextJoinMs = 0;
  if (lockedNow) { enqueue(J_LOCK_STATE); return; }
  if (!pollQueued) { pollQueued = true; enqueue(J_POLL); }
}

// ===================== app state =====================

// lock4: PIN is local (salted hash in NVS "sec"). The Worker's pin_enabled flag is ignored,
// so the PIN button only appears when a PIN hash exists on this badge.
static bool pinConfigured = false;

static bool pinEnrollMode = false;

static bool recording = false;

static bool recordingForUnlock = false;

// ---- lock5: spoken passphrase (backup unlock; hash lives on the Worker) ----
static bool passphraseSet = false;       // from GET /v1/lock passphrase_set (RAM only)
static int ppEnrollStep = 0;             // 0 = off, 1 = first take, 2 = confirm take
static int ppPending = 0;                // 1 = set, 2 = remove: waiting for a pattern/PIN confirm
static bool recordingForEnroll = false;

// ---- meeting2: standby mode vs active recording; STT only after /end (Worker 1.5.0+) ----
static bool meetingMode = false;         // in meeting UI (standby or recording) - distinct from normal pocket
static bool meetingActive = false;       // Worker meeting started; capturing + uploading
static bool meetingStopping = false;     // user asked to stop; flush last chunk then /end
static bool meetingStartPending = false; // waiting for /start HTTP
static bool meetingRec = false;          // mic open for a meeting chunk (uses recordStart/Stop)
static int meetingPendingUploads = 0;    // meeting4: WAV copies in flight (PSRAM); capture continues while >0
static bool meetingBusy = false;         // meeting8/9: STT/summary in flight - not BOOT=start
static bool meetingAwaitingSummary = false; // meeting9: Yes chosen; keep "Summary is coming..." until reply/err
static uint32_t meetingSummarySinceMs = 0;  // meeting9: when Yes was pressed (timeout)
static const uint32_t MEETING_SUMMARY_TIMEOUT_MS = 90000;
static const char *meetingBusyLabel();
static void meetingClearSummaryWait();
static bool meetingUiLive();             // defined with isMeetingBotSelected
static void meetingAbortProvisionalMic();
static void meetingRecLine(char *buf, size_t n);  // meeting12: shared Recording status line
static void meetingUploadLine(char *buf, size_t n);  // meeting16: "Uploading n left"
static char meetingId[64] = "";
static int meetingSeq = 0;
static uint32_t meetingChunkStart = 0;
static uint32_t meetingRecStartedMs = 0;  // wall clock for elapsed UI
// meeting16: 25 s chunks (was 8 s). Every chunk is a fresh TLS handshake on the badge (frozen net.cpp),
// so fewer, bigger chunks cut the per-chunk overhead ~3x. IMA ADPCM: 25 s ≈ 200 KB on the wire
// (Worker decodes to an 800 KB WAV; per-chunk cap 1.2 MB). Must stay below the 30 s capture buffer.
static const uint32_t MEETING_CHUNK_MS = 25000;
static const size_t MEETING_MIN_CHUNK = 500;    // keep short final takes (~0.15 s)
// meeting12: the mic NEVER pauses for uploads. audio.cpp double-buffers (recordCut, gapless). We cut
// every 8 s while < MEETING_MAX_PENDING uploads are queued; if uploads lag, the chunk just grows
// (30 s capture buffer) and is cut once a slot frees, or forced near-full if PSRAM allows.
static const int MEETING_MAX_PENDING = 3;   // meeting16: 3 x ~200 KB queued (was 4 x 8 s)
static const int MEETING_HARD_PENDING = 6;
static const size_t MEETING_FORCE_CUT_SAMPLES = 16000u * 28u;  // meeting16: 28 s of the 30 s buffer (was 26 s)
// meeting16: after BOOT=stop, give the remaining uploads at most this long, then /end with what arrived.
static const uint32_t MEETING_DRAIN_LIMIT_MS = 180000;
static uint32_t meetingStopSinceMs = 0;     // when meetingStopping became true (0 = not stopping)
static int meetingDrainDropped = 0;         // chunks given up by the drain limit (for the end notice)
static uint8_t *meetingEarlyWav = nullptr;  // stop pressed before /start returned: upload once id arrives
static size_t meetingEarlyLen = 0;
static int meetingLostChunks = 0;           // chunks given up after all retries (real loss)
static uint32_t meetingTakeMs = 0;  // meeting13: press-to-stop length, sent with /end
static bool meetingNetWeak = false;         // uploads retrying / backlog: subtle hint only

static bool speaking = false;
// ---- Turn state: the ONE owner of the main-screen status line. ----
// Only setTurn(T_IDLE) may show "Hold BOOT to talk".
enum Turn { T_IDLE, T_RECORDING, T_SENDING, T_WAITING, T_REPLY, T_NOTICE };

static Turn turn = T_IDLE;

static uint32_t turnSince = 0;

static Turn noticeNext = T_IDLE;     // where T_NOTICE goes when it expires

static uint32_t noticeUntil = 0;

static Turn resumeTurn = T_IDLE;     // turn to return to if a recording is discarded

static bool replyOutstanding = false;  // utterance sent, bot reply not yet received

static const uint32_t WAIT_TIMEOUT_MS = 60000;

static const uint32_t REPLY_TIMEOUT_MS = 240000;

static uint32_t pttDownMs = 0;

static uint32_t lastQuickTapMs = 0;

static bool pttViaBoot = false;

static volatile bool sleepRequested = false;  // PWR key is not readable on 1.85B: BOOT double-press / Settings

static uint32_t lastActivity = 0;

static uint32_t lastPoll = 0;

static uint32_t lastBattery = 0;

static bool screenDim = false;

static void showNotice(const char *msg, uint32_t ms, Turn next, const char *reason, Mood m = MOOD_ERROR);

static bool patternConfigured = false;

static bool pendingLockAfterAnime = false;

static bool enrollMode = false;

// A local lock factor (pattern or PIN) is set on this badge.
static bool localLockConfigured() { return patternConfigured || pinConfigured; }

static bool lockActive() { return locked && (lockEnabled || localLockConfigured()); }

static void refreshPatternFlag() {
  patternConfigured = secPatternConfigured();
  pinConfigured = secPinConfigured();
  uiSetPinAvailable(pinConfigured);
}

// lock5b: while locked and the Worker reports a passphrase, holding BOOT on the pattern screen
// (or the PIN pad, or the plain lock face) records the passphrase and sends it straight to
// /v1/passphrase/<id>/unlock - no "Speak" tap. With no passphrase, PTT stays gated as before.
static bool voiceUnlockAvailable() {
  if (!passphraseSet || ppEnrollStep != 0 || ppPending || enrollMode) return false;
  Screen s = uiScreen();
  return s == SCR_LOCK || s == SCR_PATTERN || (s == SCR_PIN && !pinEnrollMode);
}

static uint32_t voiceCheckUntil = 0;  // lock5b: a voice unlock is uploading; don't redraw the lock screen

// lock5b: put a voice-unlock message on whichever lock screen is showing.
static void voiceLockMsg(const char *m) {
  Screen s = uiScreen();
  if (s == SCR_PATTERN) uiSetPatternStatus(m);
  else if (s == SCR_PIN) uiSetPinStatus(m);
  else uiSetLockStatus(m);
}

static void voiceLockoutMsg() {
  uint32_t secLeft = (secLockoutRemainingMs() + 999) / 1000;
  char b[48];
  if (secLeft >= 60) snprintf(b, sizeof b, "Locked out. Wait %lum %02lus", (unsigned long)(secLeft / 60), (unsigned long)(secLeft % 60));
  else snprintf(b, sizeof b, "Locked out. Wait %lu s", (unsigned long)secLeft);
  voiceLockMsg(b);
}

static void doLocalLock() {
  locked = true;
  ppEnrollStep = 0;
  ppPending = 0;
  lastUnlockDay = -1;
  // meeting2: drop meeting UI on lock (passphrase BOOT must work on pattern).
  // Active upload/end may still finish in the background via meetingTick.
  meetingMode = false;
  meetingStartPending = false;
  uiSetMeetingMode(false);
  saveSettings();
  // Pattern lock is local-only: do not server-lock (Worker can't verify pattern yet,
  // so a server lock would 423 every PTT). PIN/voice-only setups keep the server lock.
  if (wifiUp() && !localLockConfigured()) enqueue(J_LOCK_NOW);
}

static void beginLockWithAnime() {
  if (recording || recordingForUnlock) return;
  if (lockActive()) return;
  refreshPatternFlag();
  if (!(lockEnabled || localLockConfigured())) {
    showNotice("Set a pattern or PIN first", 2500, T_IDLE, "no lock set");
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
  } else if (pinConfigured) {
    uiShowPin(false);  // PIN-only lock: go straight to the pad
  } else {
    uiShowLock(false);
    uiPatternConfiguredHint(false);
  }
}

static String apName, apPass;

static int bootResetReason = 0;

static void touchActivity() { lastActivity = millis(); }

static void showHome() {
  if (lockActive()) showLockScreen();
  else uiShowMain();
}

static const char *turnName(Turn t) {
  switch (t) {
    case T_IDLE: return "IDLE";
    case T_RECORDING: return "RECORDING";
    case T_SENDING: return "SENDING";
    case T_WAITING: return "WAITING";
    case T_REPLY: return "REPLY_SHOWING";
    case T_NOTICE: return "NOTICE";
  }
  return "?";
}

static void renderTurn() {
  const bool zh = (uiLang == "zh");
  switch (turn) {
    case T_IDLE:
      if (btMode) {  // meeting21
        uiSetBusy(nullptr);
        uiSetMood(MOOD_IDLE);
        if (!bleConnected()) uiSetStatus("Bluetooth: pair in app");
        else if (!blePhoneOnline()) uiSetStatus("Bluetooth: phone offline");
        else if (meetingUiLive()) uiSetStatus(bleMeetActive || meetingRec ? "Recording | BOOT=stop" : "BOOT = start");
        else if (lockActive()) uiSetStatus("Locked - draw pattern");
        else uiSetStatus("Hold BOOT to talk");
        break;
      }
      if (meetingUiLive()) {
        // meeting8: Meeting-bot only; Working while STT/summary; else BOOT=start standby
        uiSetMeetingMode(true);
        if ((meetingActive || meetingStartPending) && meetingRec) {
          uiSetBusy(nullptr);
          uiSetMood(MOOD_MEETING);
          char buf[64];
          meetingRecLine(buf, sizeof buf);
          uiSetStatus(buf);
        } else if (meetingActive || (meetingStartPending && meetingStopping)) {
          uiSetBusy(nullptr);
          uiSetMood(MOOD_WORK);
          uiSetMicLevel(0);
          char ub[48];
          meetingUploadLine(ub, sizeof ub);  // meeting16
          uiSetStatus(ub);
        } else if (meetingBusy) {
          uiSetMood(MOOD_WORK);
          uiSetMicLevel(0);
          uiSetBusy(meetingBusyLabel());
        } else {
          uiSetBusy(nullptr);
          uiSetMood(MOOD_IDLE);
          uiSetStatus("BOOT = start");
        }
      } else {
        uiSetMood(MOOD_IDLE);
        uiSetStatus(zh ? "按住 BOOT 说话" : "Hold BOOT to talk");
      }
      break;
    case T_RECORDING:
      uiSetMood(MOOD_LISTEN);
      uiSetStatus(zh ? "正在听..." : "Listening...");
      break;
    case T_SENDING:
      uiSetMood(MOOD_THINK);
      uiSetBusy(zh ? "发送中" : "Sending");
      break;
    case T_WAITING:
      uiSetMood(MOOD_THINK);
      uiSetBusy(zh ? "思考中" : "Thinking");
      break;
    case T_REPLY:
      uiSetMood(MOOD_SPEAK);  // credits own the screen; status label hidden under caption
      uiSetStatus(zh ? "播放中" : "Speaking");  // stops Working dots; hidden while credits show
      break;
    case T_NOTICE:
      break;  // text + mood set by showNotice()
  }
}

static void setTurn(Turn t, const char *reason) {
  if (t != turn) Serial.printf("turn: %s -> %s (%s)\n", turnName(turn), turnName(t), reason);
  else Serial.printf("turn: %s refresh (%s)\n", turnName(t), reason);
  turn = t;
  turnSince = millis();
  if (t == T_REPLY) uiTakeCreditsDone();  // drop any stale "credits finished" flag
  renderTurn();
}
// Error / info line shown for ms, then go to `next` (IDLE unless a request is still out).

static void showNotice(const char *msg, uint32_t ms, Turn next, const char *reason, Mood m) {
  if (recording) {  // never stomp on Listening; just fix where we resume to
    Serial.printf("turn: notice '%s' deferred while recording -> resume %s\n", msg, turnName(next));
    resumeTurn = next;
    return;
  }
  setTurn(T_NOTICE, reason);
  noticeNext = next;
  noticeUntil = millis() + ms;
  uiSetMood(m);
  uiSetStatus(msg);
}

static void turnLoop() {
  uint32_t now = millis();
  if (meetingAwaitingSummary && meetingSummarySinceMs &&
      (now - meetingSummarySinceMs) > MEETING_SUMMARY_TIMEOUT_MS) {
    meetingClearSummaryWait();
    showNotice("Summary timeout", 3000, T_IDLE, "meet sum timeout", MOOD_ERROR);
  } else if (turn == T_NOTICE && (int32_t)(now - noticeUntil) >= 0) {
    setTurn(noticeNext == T_NOTICE ? T_IDLE : noticeNext, "notice expired");
  } else if ((turn == T_SENDING || turn == T_WAITING) && now - turnSince > WAIT_TIMEOUT_MS) {
    replyOutstanding = false;  // a late reply still lands in history / unread
    showNotice("No reply yet", 3000, T_IDLE, "wait timeout 60s");
  } else if (turn == T_REPLY) {
    if (uiTakeCreditsDone()) {
      if (speaking || playActive()) Serial.println("turn: credits done but TTS still playing");
      else setTurn(T_IDLE, "credits+3s+TTS done");
    } else if (now - turnSince > REPLY_TIMEOUT_MS && !speaking && !playActive()) {
      uiSetCaption("");
      setTurn(T_IDLE, "reply safety timeout");
    }
  }
}

static void applyLockPolicy() {
  refreshPatternFlag();
  if (!(lockEnabled || localLockConfigured())) { locked = false; return; }
  int today = localDay();
  uint32_t idleMin = (millis() - lastActivity) / 60000;
  bool shouldLock = (today < 0 || today != lastUnlockDay || idleMin >= (uint32_t)lockIdleMin);
  if (shouldLock && !locked) {
    // meeting2: auto-lock must not leave meetingActive stealing future passphrase BOOT
    meetingMode = false;
    meetingStartPending = false;
    uiSetMeetingMode(false);
    if (meetingActive) {
      meetingStopping = true;
      // Finish open chunk so meetingTick can /end (meetingFinishChunk is below; inline stop here)
      if (meetingRec) {
        meetingRec = false;
        recording = false;
        size_t len = 0; uint32_t ms = 0;
        uint8_t *wav = recordStop(&len, &ms, false);  // meeting12: no trim
        if (wav && len >= MEETING_MIN_CHUNK) {
          int seq = meetingSeq++;
          meetingPendingUploads++;
          if (!enqueue(J_MEET_CHUNK, wav, len, meetingId, seq)) { meetingPendingUploads--; meetingLostChunks++; }
        } else {
          free(wav);
        }
      }
    }
  }
  if (shouldLock) locked = true;
}

// ---- meeting2 helpers (PSRAM short buffer only; no SPIFFS / no custom partitions) ----
// meeting4: finish may start the next chunk immediately (double-buffer of upload copies).

// meeting10: keep modem awake across back-to-back chunk TLS (apiPostWav re-enables sleep on exit).
static void meetingNetHoldSet(bool on) {
  meetingNetHold = on;
  WiFi.setSleep(!on);
  Serial.printf("meetingNetHold=%d (WiFi.setSleep=%d)\n", (int)on, (int)(!on));
}
static void meetingNetHoldKick() {
  if (!meetingNetHold) return;
  WiFi.setSleep(false);
}
static bool meetingTakeLive() {
  return meetingActive || meetingStartPending || meetingRec || meetingStopping;
}

static void meetingStartChunk();
static bool meetingUiLive();  // meeting8: defined below with isMeetingBotSelected
static void meetingAbortProvisionalMic();
static const char *meetingBusyLabel() {
  return meetingAwaitingSummary ? "Summary is coming" : "Working";
}
static void meetingClearSummaryWait() {
  meetingAwaitingSummary = false;
  meetingSummarySinceMs = 0;
  meetingBusy = false;
}
static void meetingPaintStandby() {
  if (!meetingUiLive()) return;
  uiSetMeetingMode(true);
  uiSetMicLevel(0);
  if (meetingBusy) {
    uiSetMood(MOOD_WORK);
    uiSetBusy(meetingBusyLabel());
  } else {
    uiSetMood(MOOD_IDLE);  // meeting6: static ring + big mic; ready to record
    uiSetBusy(nullptr);
    uiSetStatus("BOOT = start");
  }
}

static void meetingRecLine(char *buf, size_t n) {
  uint32_t sec = meetingRecStartedMs ? (millis() - meetingRecStartedMs) / 1000u : 0;
  // meeting12: uploads are silent. Only repeated trouble shows, and only as a short suffix.
  const char *tail = meetingLostChunks ? "some audio lost" : (meetingNetWeak ? "Wi-Fi weak" : "BOOT = stop");
  snprintf(buf, n, "Recording %lu:%02lu | %s", (unsigned long)(sec / 60), (unsigned long)(sec % 60), tail);
}

static void meetingPaintRecording() {
  if (!meetingUiLive()) return;
  uiSetMeetingMode(true);
  uiSetMood(MOOD_MEETING);  // meeting6: pulse ring + red mic only while mic open
  char buf[64];
  meetingRecLine(buf, sizeof buf);  // mic is live - user can speak now
  uiSetBusy(nullptr);
  uiSetStatus(buf);
}

static void meetingUploadLine(char *buf, size_t n) {
  // meeting16: "Uploading 3 left" (chunks queued or in flight after stop).
  if (meetingPendingUploads > 0) snprintf(buf, n, "Uploading %d left", meetingPendingUploads);
  else snprintf(buf, n, "Uploading...");
}

static void meetingPaintUploading() {
  // meeting12: only after the user pressed stop (final drain). Never mid-meeting.
  if (!meetingUiLive()) return;
  uiSetMeetingMode(true);
  uiSetMood(MOOD_WORK);
  uiSetMicLevel(0);
  uiSetBusy(nullptr);
  char buf[48];
  meetingUploadLine(buf, sizeof buf);
  uiSetStatus(buf);
}

static int meetingPrevBot = 0;  // bot to restore when leaving Meeting

static bool isMeetingBotSelected() {
  return botIdx >= 0 && botIdx < BOT_COUNT && strcmp(BOTS[botIdx].id, "meeting") == 0;
}

// meeting8: Meeting chrome / BOOT record steal only while Meeting bot is selected.
static bool meetingUiLive() { return meetingMode && isMeetingBotSelected(); }

static void meetingAbortProvisionalMic() {
  meetingStartPending = false;
  if (meetingRec && !meetingActive) {
    meetingRec = false;
    recording = false;
    size_t len = 0; uint32_t ms = 0;
    uint8_t *wav = recordStop(&len, &ms);
    free(wav);
    meetingRecStartedMs = 0;
  }
}

static void selectMeetingBot() {
  int mi = botIndexById("meeting");
  if (mi < 0) return;
  if (!isMeetingBotSelected()) meetingPrevBot = botIdx;
  botIdx = mi;
  uiSetBot(botIdx);
  saveSettings();
}

static void meetingEnterMode() {
  if (lockActive()) return;
  if (meetingMode) {
    selectMeetingBot();
    meetingPaintStandby();
    uiShowMain();
    return;
  }
  if (recording || speaking || meetingActive || meetingStartPending) {
    showNotice("Busy", 1500, T_IDLE, "meet busy");
    return;
  }
  meetingMode = true;
  meetingActive = false;
  meetingStopping = false;
  meetingStartPending = false;
  meetingRec = false;
  meetingPendingUploads = 0;
  meetingClearSummaryWait();
  meetingId[0] = 0;
  meetingSeq = 0;
  meetingRecStartedMs = 0;
  selectMeetingBot();
  uiShowMain();
  meetingPaintStandby();
  beep(700, 50);
  Serial.println("meeting mode ENTER standby (Meeting bot)");
}

static void meetingExitMode() {
  // Leave UI mode; if a meeting is still uploading/ending, let tick finish /end.
  meetingMode = false;
  meetingClearSummaryWait();
  meetingStartPending = false;
  uiSetMeetingMode(false);
  uiSetBusy(nullptr);
  if (!meetingActive && !meetingStopping) {
    meetingId[0] = 0;
    meetingSeq = 0;
    meetingRecStartedMs = 0;
  }
  // Swap back off the Meeting bot (unless user already swiped away).
  if (isMeetingBotSelected()) {
    int restore = meetingPrevBot;
    if (restore < 0 || restore >= BOT_COUNT || strcmp(BOTS[restore].id, "meeting") == 0)
      restore = 0;  // Pocket
    botIdx = restore;
    uiSetBot(botIdx);
    saveSettings();
  }
  if (uiScreen() == SCR_MAIN && !lockActive()) {
    setTurn(T_IDLE, "meet exit");
  }
  Serial.println("meeting mode EXIT");
}

// meeting17: make the meeting UI state match the selected bot. Boot, wake and unlock call this so a badge
// that is already on the Meeting bot shows "BOOT = start" (and BOOT starts a meeting) without a bot swap.
// Lock (doLocalLock / applyLockPolicy) clears meetingMode; nothing restored it before meeting17.
// Same state the bot-swap path reaches via meetingEnterMode(), minus its beep / reset of a live take.
static void meetingSyncToBot(const char *why) {
  if (lockActive() || !isMeetingBotSelected()) return;
  meetingMode = true;
  uiSetMeetingMode(true);
  if (uiScreen() == SCR_MAIN && turn == T_IDLE) setTurn(T_IDLE, why);  // renderTurn -> meeting standby
  Serial.printf("meeting mode SYNC (%s) live=%d\n", why, (int)meetingUiLive());
}

static void meetingQueueWav(uint8_t *wav, size_t len, uint32_t ms, const char *why) {
  if (!wav || len < MEETING_MIN_CHUNK) {
    free(wav);
    Serial.printf("meeting %s chunk too short ms=%u len=%u\n", why, (unsigned)ms, (unsigned)(wav ? len : 0));
    return;
  }
  // meeting13: 16-bit PCM is 32 KB/s; measured badge uplink was ~5-17 KB/s, so the backlog grew for
  // the whole take and drained for minutes after stop. IMA ADPCM = 8 KB/s (Worker 1.5.9 decodes).
  if (len > 44) {
    size_t n = (len - 44) / 2;
    uint8_t *ima = (uint8_t *)ps_malloc(imaEncodedSize(n));
    if (ima) {
      size_t il = imaEncode((const int16_t *)(wav + 44), n, SAMPLE_RATE, ima);
      free(wav);
      wav = ima;
      len = il;
    } else {
      Serial.println("meeting ima: PSRAM short, sending 16-bit WAV");
    }
  }
  int seq = meetingSeq++;
  meetingPendingUploads++;
  Serial.printf("meeting enqueue chunk seq=%d bytes=%u ms=%u pending=%d (%s) dropped=%u\n", seq, (unsigned)len,
                (unsigned)ms, meetingPendingUploads, why, (unsigned)recordDroppedSamples());
  if (!enqueue(J_MEET_CHUNK, wav, len, meetingId, seq)) {  // enqueue freed wav (ima or wav)
    meetingPendingUploads--;
    meetingLostChunks++;
  }
}

// meeting12: mid-meeting cut. The mic keeps running (gapless buffer swap; no trim, no restart).
static void meetingCutChunk() {
  if (!meetingRec || !meetingId[0]) return;
  size_t len = 0;
  uint32_t ms = 0;
  uint8_t *wav = recordCut(&len, &ms);
  if (!wav && recordBufferedSamples() > 0) {
    // No second buffer / PSRAM short: fall back to stop + restart (tiny gap, logged).
    Serial.println("meeting cut fallback: stop+restart");
    wav = recordStop(&len, &ms, false);
    if (!recordStart(true)) {
      meetingRec = false;
      recording = false;
    }
  }
  meetingChunkStart = millis();
  meetingQueueWav(wav, len, ms, "cut");
}

// Final chunk: close the mic (stop pressed, or the capture task ended).
static void meetingFinishChunk() {
  if (!meetingRec) return;
  meetingRec = false;
  recording = false;
  size_t len = 0;
  uint32_t ms = 0;
  uint8_t *wav = recordStop(&len, &ms, false);  // meeting12: keep every sample (no trim)
  if (!meetingId[0]) {
    free(wav);
    Serial.println("meeting finish: no meeting_id (dropped)");
    return;
  }
  meetingQueueWav(wav, len, ms, "final");
  if (meetingStopping) meetingPaintUploading();
}

static void meetingStartChunk() {
  // meeting12: (re)open the mic for an active meeting. Never gated on pending uploads.
  if (!meetingActive || meetingStopping || meetingRec || recording) return;
  if (!meetingId[0]) return;
  if (!recordStart(true)) {
    showNotice("Mic error", 2000, T_IDLE, "meet mic");
    return;
  }
  meetingRec = true;
  recording = true;
  meetingChunkStart = millis();
  if (!meetingRecStartedMs) meetingRecStartedMs = millis();
  meetingPaintRecording();
  uiSetMicLevel(0);
}

static void meetingRequestStop() {
  if (!meetingActive) return;
  meetingStopping = true;
  meetingTakeMs = meetingRecStartedMs ? millis() - meetingRecStartedMs : 0;  // meeting13
  if (meetingRec) meetingFinishChunk();
  else meetingPaintUploading();
}

static void bleMeetPump();
static void bleMeetAbort(const char *why);
static void meetingBootToggle() {
  // Press (edge) toggles record start/stop. Does NOT exit meeting mode.
  // meeting6: open the mic IMMEDIATELY so the user can speak now; /start runs in parallel.
  if (meetingStopping) {
    Serial.println("meeting BOOT ignored (stopping)");
    return;
  }
  if (meetingActive || meetingRec) {
    // Already recording (or active with id) -> stop.
    Serial.println("meeting BOOT -> stop");
    beep(520, 60);
    if (btMode && (bleMeetActive || bleMeetStarting || meetingRec)) {
      // meeting21: finish BLE meeting stream
      bleMeetPump();
      recording = false;
      meetingRec = false;
      size_t len = 0; uint32_t ms = 0;
      uint8_t *wav = recordStop(&len, &ms, false);
      if (wav && len > 44) {
        size_t nSamp = (len - 44) / 2;
        const int16_t *pcm = (const int16_t *)(wav + 44);
        bool first = !bleMeetStarted;
        if (first && nSamp) { bleMeetPred = pcm[0]; bleMeetIdx = 0; }
        bleSendPcmAdpcm(PG_MEETING, bleMeetStreamId, &bleMeetSeq, pcm, nSamp,
                        first, true, &bleMeetPred, &bleMeetIdx);
        bleMeetStarted = true;
        bleMeetSamples += (uint32_t)nSamp;
      } else if (bleMeetStarted) {
        bleSendAudio(PG_MEETING, PG_F_END, bleMeetStreamId, bleMeetSeq, 0, 0, 0, (const uint8_t *)"", 0);
      }
      if (wav) free(wav);
      uint32_t takeMs = bleMeetSamples * 1000UL / 16000UL;
      if (!takeMs && bleMeetTakeStartMs) takeMs = millis() - bleMeetTakeStartMs;
      char js[128];
      snprintf(js, sizeof js, "{\"t\":\"meeting_stop\",\"take_ms\":%u,\"stream_id\":%u}",
               (unsigned)takeMs, (unsigned)bleMeetStreamId);
      bleSendCtrl(js);
      bleMeetActive = false;
      bleMeetStarting = false;
      meetingStopping = true;
      meetingBusy = true;
      meetingActive = true;  // wait for choice/summary via phone mailbox forward
      uiSetMicLevel(0);
      uiSetMood(MOOD_WORK);
      uiSetBusy("Working");
      uiSetStatus("Working...");
      Serial.printf("BLE meeting stop samples=%u take_ms=%u id=%s\n",
                    (unsigned)bleMeetSamples, (unsigned)takeMs, bleMeetId);
      return;
    }
    if (meetingActive) meetingRequestStop();
    else {
      // meeting12: provisional take, /start still in flight. Keep the audio and upload it as
      // seq 0 once the id arrives (used to be thrown away -> "partial transcript").
      meetingRec = false;
      recording = false;
      size_t len = 0; uint32_t ms = 0;
      uint8_t *wav = recordStop(&len, &ms, false);
      if (wav && len >= 44 + 16000u) {  // >= 0.5 s
        free(meetingEarlyWav);
        meetingEarlyWav = wav;
        meetingEarlyLen = len;
        meetingStopping = true;
        Serial.printf("meeting early stop: %u ms kept until /start returns\n", (unsigned)ms);
        meetingPaintUploading();
      } else {
        free(wav);
        meetingStartPending = false;
        meetingNetHoldSet(false);
        meetingRecStartedMs = 0;
        meetingPaintStandby();
      }
    }
    return;
  }
  if (meetingStartPending) {
    Serial.println("meeting BOOT ignored (start pending)");
    return;
  }
  if (recording || speaking) {
    showNotice("Busy", 1500, T_IDLE, "meet busy");
    return;
  }
  if (!netUsable()) {  // meeting15 / meeting21 BLE online
    Serial.printf("meeting BOOT start refused: %s\n", noNetMsg());
    beep(280, 100);
    showNotice(noNetMsg(), 2500, T_IDLE, "meet no net", MOOD_ERROR);
    netGateProbe(false);
    return;
  }
  // meeting21: Meeting over BLE - phone runs STT + Worker /v1/meeting/.../text
  if (btMode) {
    Serial.println("meeting BOOT -> start (BLE)");
    meetingStartPending = true;
    meetingStopping = false;
    meetingPendingUploads = 0;
    meetingLostChunks = 0;
    meetingSeq = 0;
    meetingId[0] = 0;
    bleMeetId[0] = 0;
    meetingRecStartedMs = millis();
    bleMeetTakeStartMs = millis();
    bleMeetStreamId = (uint16_t)((bleMeetStreamId + 1) & 0xffff);
    if (!bleMeetStreamId) bleMeetStreamId = 1;
    bleMeetSeq = 0; bleMeetPred = 0; bleMeetIdx = 0;
    bleMeetStarted = false; bleMeetSamples = 0;
    bleMeetStarting = true; bleMeetActive = false;
    beep(880, 60);
    {
      char js[128];
      snprintf(js, sizeof js, "{\"t\":\"meeting_start\",\"bot\":\"meeting\",\"lang\":\"%s\"}",
               sttLang.c_str());
      bleSendCtrl(js);
    }
    if (!recordStart(true)) {
      meetingStartPending = false;
      bleMeetStarting = false;
      showNotice("Mic error", 2000, T_IDLE, "ble meet mic");
      return;
    }
    meetingRec = true;
    recording = true;
    bleMeetActive = true;  // stream immediately; meeting_ack fills id
    meetingPaintRecording();
    return;
  }
  Serial.println("meeting BOOT -> start (mic now)");
  meetingNetHoldSet(true);  // meeting10
  meetingStartPending = true;
  meetingStopping = false;
  meetingPendingUploads = 0;
  meetingLostChunks = 0;
  meetingDrainDropped = 0;  // meeting16
  meetingNetWeak = false;
  free(meetingEarlyWav);
  meetingEarlyWav = nullptr;
  meetingEarlyLen = 0;
  meetingSeq = 0;
  meetingId[0] = 0;
  meetingRecStartedMs = millis();
  beep(880, 60);
  // Mic first - status only becomes Recording once recordStart succeeds.
  if (!recordStart(true)) {
    meetingStartPending = false;
    meetingNetHoldSet(false);
    meetingRecStartedMs = 0;
    showNotice("Mic error", 2000, T_IDLE, "meet mic");
    return;
  }
  meetingRec = true;
  recording = true;
  meetingChunkStart = millis();
  meetingPaintRecording();  // "Recording ... BOOT = stop" - speak now
  uiSetMicLevel(0);
  if (!enqueue(J_MEET_START)) {
    meetingAbortProvisionalMic();
    meetingNetHoldSet(false);
    showNotice("Busy, try again", 2000, T_IDLE, "meet start q");
  }
}

static void meetingTick() {
  // meeting16: post-stop upload clock (covers every path that sets meetingStopping).
  if (meetingStopping && meetingActive) {
    if (!meetingStopSinceMs) {
      meetingStopSinceMs = millis();
      if (!meetingStopSinceMs) meetingStopSinceMs = 1;
      Serial.printf("meeting stop: draining %d chunk(s), limit %lus\n", meetingPendingUploads,
                    (unsigned long)(MEETING_DRAIN_LIMIT_MS / 1000));
    }
  } else if (!meetingStopping) {
    meetingStopSinceMs = 0;
  }
  // meeting6: also tick while provisional mic is open (start pending, id not yet known).
  if (!meetingActive && !(meetingStartPending && meetingRec)) return;
  if (meetingStopping && !meetingRec) {  // meeting16: keep "Uploading n left" fresh
    static uint32_t lastUpPaint = 0;
    if (millis() - lastUpPaint >= 1000) { lastUpPaint = millis(); meetingPaintUploading(); }
  }
  if (meetingActive && meetingStopping && !meetingRec && meetingPendingUploads > 0 && meetingStopSinceMs &&
      millis() - meetingStopSinceMs >= MEETING_DRAIN_LIMIT_MS) {
    // meeting16: give up cleanly. Chunk in flight (if any) still finishes before /end (FIFO); the
    // still-queued ones are dropped by the net task. Worker transcribes what arrived (partial).
    meetingDrainDropped = meetingPendingUploads;
    strlcpy(meetingAbortId, meetingId, sizeof meetingAbortId);
    Serial.printf("meeting post-stop upload limit %lus hit after %lums: %d chunk(s) not sent -> /end with what arrived\n",
                  (unsigned long)(MEETING_DRAIN_LIMIT_MS / 1000), (unsigned long)(millis() - meetingStopSinceMs),
                  meetingDrainDropped);
    meetingLostChunks += meetingDrainDropped;
    meetingPendingUploads = 0;
    beep(280, 100);
    showNotice("Upload timed out", 3000, T_IDLE, "meet drain limit", MOOD_ERROR);
  }
  // Refresh elapsed REC label while mic is open (uploads may still be in flight)
  if (meetingRec && !meetingStopping) {
    static uint32_t lastPaint = 0;
    if (millis() - lastPaint >= 500) { lastPaint = millis(); meetingPaintRecording(); }
  }
  // Cut chunks only once we have a meeting_id (keep recording into one buffer until then).
  if (meetingRec && meetingId[0] && !meetingStopping) {
    bool due = (int32_t)(millis() - meetingChunkStart) >= (int32_t)MEETING_CHUNK_MS;
    size_t buffered = recordBufferedSamples();
    if (due && meetingPendingUploads < MEETING_MAX_PENDING) {
      meetingCutChunk();
    } else if (buffered >= MEETING_FORCE_CUT_SAMPLES && meetingPendingUploads < MEETING_HARD_PENDING &&
               ESP.getFreePsram() > 2u * 1024u * 1024u) {
      Serial.printf("meeting force cut: buffer %u s, pending=%d\n", (unsigned)(buffered / 16000u), meetingPendingUploads);
      meetingCutChunk();
    } else if (due && !meetingNetWeak) {
      meetingNetWeak = true;  // backlog: still recording, just a hint
      Serial.printf("meeting backlog pending=%d (mic keeps recording, buffer %u s)\n", meetingPendingUploads,
                    (unsigned)(buffered / 16000u));
    }
  }
  // After uploads drain while stopping -> end
  if (meetingActive && meetingStopping && !meetingRec && meetingPendingUploads <= 0) {
    Serial.printf("meeting end id=%s chunks=%d lost=%d drain_ms=%lu\n", meetingId, meetingSeq, meetingLostChunks,
                  (unsigned long)(meetingStopSinceMs ? millis() - meetingStopSinceMs : 0));
    enqueue(J_MEET_END, nullptr, 0, meetingId, (int)meetingTakeMs);  // meeting13: take length for coverage
    meetingActive = false;
    meetingStopping = false;
    meetingPendingUploads = 0;
    meetingId[0] = 0;
    meetingRecStartedMs = 0;
    if (meetingUiLive()) {
      meetingBusy = true;
      if (!meetingDrainDropped) {  // meeting16: else the "Upload timed out" notice stays up
        uiSetMood(MOOD_WORK);
        uiSetBusy("Working");
      }
    }
  } else if (meetingActive && !meetingStopping && !meetingRec) {
    meetingStartChunk();
  }
}

// ===================== meeting18: Bluetooth mode (exclusive with Wi-Fi) =====================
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
  showNotice("Switching to Bluetooth...", 30000, T_IDLE, "bt enter", MOOD_WORK);
}

static void btModeFinishEnter() {
  if (!btBootSession) {
    // meeting19: BT controller RAM was released at boot -> restart straight into Bluetooth mode.
    btHeapLine("BT mode: restarting into Bluetooth boot,");
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    showNotice("Restarting into Bluetooth...", 5000, T_IDLE, "bt reboot", MOOD_WORK);
    lv_timer_handler();
    Serial.flush();
    delay(400);
    btNvsSet(true);  // meeting25b: survive power-off
    btBootMagic = BT_BOOT_MAGIC;
    btCrashRuns = 0;
    esp_restart();
    return;
  }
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
  bleInit(DEVICE_ID, "meeting25b");
  btPhase = BT_ON;
  btPhaseMs = btLastLinkMs = millis();
  btWasConnected = false;
  btHeapLine("BT mode ON");
  beep(988, 80);
  showNotice("Bluetooth on. Pair in app", 3000, T_IDLE, "bt on", MOOD_HAPPY);
}

// Leave Bluetooth mode. restartWifi=false on the sleep path (wake re-queues Wi-Fi itself).
static void blePttAbort(const char *why);  // meeting20: defined with BLE PTT helpers below
static void btModeLeave(const char *why, bool restartWifi) {
  if (!btMode && btPhase == BT_OFF) return;
  blePttAbort(why);
  BtPhase was = btPhase;
  Serial.printf("BT mode leaving (%s, phase=%d)\n", why, (int)was);
  if (bleUp()) {
    btHeapLine("BT mode OFF: before BLE deinit,");
    bleSuspend();  // NimBLEDevice::deinit(true): host + controller released
  }
  btPhase = BT_OFF;
  if (btBootSession) {
    // meeting19: BT controller RAM is still reserved in this boot -> clean Wi-Fi boot instead
    // (gets ~40 KB internal heap back for TLS). Lock/settings state is in NVS as before.
    Serial.printf("BT mode OFF -> restart to Wi-Fi mode (%s)\n", why);
    Serial.flush();
    delay(200);
    btBootMagic = 0;
    esp_restart();
  }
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
  if (was == BT_ON) showNotice("Wi-Fi mode", 2000, T_IDLE, "bt off", MOOD_IDLE);
  else if (turn == T_NOTICE) setTurn(T_IDLE, "bt enter cancelled");
}

static void btModeTick() {
  if (!btMode) return;
  uint32_t now = millis();
  if (btPhase == BT_ENTER_WAIT) {
    // Wait for the one in-flight job (if any) to finish; queued jobs are dropped by handleJob.
    if (!netBusy && uxQueueMessagesWaiting(jobQ) == 0) { btModeFinishEnter(); return; }
    if (now - btPhaseMs > BT_ENTER_WAIT_MAX_MS) {
      if (btBootSession) {  // meeting25: never bounce a BT boot back to Wi-Fi
        Serial.println("BT boot: net task still busy, entering Bluetooth anyway");
        btModeFinishEnter();
        return;
      }
      btModeLeave("net task busy too long", true);
      showNotice("Wi-Fi busy, try again", 2500, T_IDLE, "bt enter timeout", MOOD_ERROR);
    }
    return;
  }
  if (btPhase != BT_ON) return;
  // meeting21: stay in BT when locked so pattern/PIN/passphrase unlock go over BLE (phone does HTTPS).
  bool c = bleConnected();
  if (c) btLastLinkMs = now;
  if (c != btWasConnected) {
    btWasConnected = c;
    Serial.printf("BT mode: phone %s\n", c ? "connected" : "disconnected");
    if (turn == T_IDLE) renderTurn();
  }
  // meeting22: do not auto-leave BT on idle. Screen-off keeps NimBLE up;
  // only Settings 'leave Bluetooth mode' restarts into Wi-Fi.
  (void)BT_IDLE_OFF_MS;
}

static std::vector<String> settingsItems() {
  const bool zh = (uiLang == "zh");
  auto S = [](const char *a, const char *b, bool useZh) -> String { return String(useZh ? b : a); };
  return {
      String(LV_SYMBOL_WIFI) + S(" Wi-Fi setup (", " Wi-Fi 设置 (", zh) + String(wifiSavedCount()) + S(" saved)", ")", zh),
      S("Speech language: ", "语音识别: ", zh) + sttLang,
      S("Interface: ", "界面语言: ", zh) + uiLang,
      S("Volume: ", "音量: ", zh) + String(volumePct) + "%  " + String(LV_SYMBOL_RIGHT),
      S("Lock after idle: ", "闲置锁定: ", zh) + String(lockIdleMin) + " min",
      S("Watch face on wake: ", "唤醒显示表盘: ", zh) + S(watchOnWake ? "on" : "off", watchOnWake ? "开" : "关", zh),
      String("Pattern lock: ") + (secPatternConfigured() ? "change" : "set"),
      String(secPinConfigured() ? "Change PIN" : "Set PIN"),
      String("Passphrase: ") + (passphraseSet ? "change" : "set"),
      String(passphraseSet ? "Remove passphrase" : "Remove passphrase (none)"),
      String(meetingMode ? (meetingActive ? "Meeting: recording..." : "Meeting: swipe to leave") : "Meeting bot (or swipe)"),
      String(LV_SYMBOL_EYE_CLOSE) + S(" Lock now", " 立即锁定", zh),
      String(LV_SYMBOL_POWER) + S(" Sleep screen", " 熄屏", zh),
      String(LV_SYMBOL_BLUETOOTH) + (btMode ? " Bluetooth mode: ON" : " Bluetooth mode: off"),  // meeting18 (idx 13)
      String("v" POCKET_GROK_VERSION "  ") + DEVICE_ID,
      String(LV_SYMBOL_LEFT) + S(" Back", " 返回", zh),
  };
}

static void applySettingsTitle() {
  uiSetSettingsTitle(uiLang == "zh" ? LV_SYMBOL_SETTINGS " 设置" : LV_SYMBOL_SETTINGS " Settings");
}
// Top-center link icon: green Wi-Fi when associated, amber warning when not.
// (Long text used to sit TOP_LEFT and was clipped by the round bezel.)

static void updateLinkUi() {
  // meeting12: green only after a verified HTTPS round trip on this association. No more
  // "netBusy = green" (that painted green at boot before Wi-Fi even joined).
  static int last = -1;
  static bool wasUp = false;
  bool up = wifiUp();
  uint32_t now = millis();
  if (up && !wasUp && now - netLinkUpMs > 3000) netLinkFresh("assoc");  // came up outside ensureWifi
  if (!up && wasUp) netVerified = false;
  wasUp = up;
  LinkState st = linkStateNow();  // meeting15: shared with the BOOT gate
  if ((int)st == last) return;
  last = (int)st;
  Serial.printf("link icon -> %s\n", st == LINK_BT ? "bluetooth" : st == LINK_ONLINE ? "online" : (st == LINK_CONNECTING ? "connecting" : "offline"));
  uiSetLinkState(st);
}

static void startPortal() {
  portalStart(apName, apPass);
  uiShowWifi(apName, apPass);
}

static void openList(bool unreadOnly) {
  std::vector<String> items;
  listIndex.clear();
  for (int i = (int)history.size() - 1; i >= 0; i--) {
    if (unreadOnly && history[i].played) continue;
    int bi = botIndexById(history[i].bot.c_str());
    items.push_back(String(bi >= 0 ? BOTS[bi].name : history[i].bot.c_str()) + ": " + history[i].text.substring(0, 160));
    listIndex.push_back(i);
  }
  Serial.printf("openList %s count=%u history=%u\n", unreadOnly ? "Unread" : "Recent",
                (unsigned)items.size(), (unsigned)history.size());
  uiShowList(unreadOnly ? "Unread" : "Recent", items);
}

static String captionLive(const String &full) {
  // History keeps full text; live credits omit "You:" and addressing by name.
  String s = full;
  auto stripPrefix = [&](const String &pfx) {
    if (s.length() >= pfx.length() && s.substring(0, pfx.length()).equalsIgnoreCase(pfx)) {
      s = s.substring(pfx.length());
      while (s.length() && (s[0] == ' ' || s[0] == ',' || s[0] == '!' || s[0] == ':' || s[0] == '-' || (uint8_t)s[0] == 0xEF)) {
        // also skip UTF-8 BOM-ish / fullwidth colon lead bytes conservatively via spaces only in loop below
        if (s[0] == ' ' || s[0] == ',' || s[0] == '!' || s[0] == ':' || s[0] == '-') s.remove(0, 1);
        else break;
      }
    }
  };
  stripPrefix("You:");
  stripPrefix("you:");
  stripPrefix("YOU:");
  stripPrefix("You：");  // fullwidth colon
  stripPrefix("you：");
  const char *n = OWNER_FIRST_NAME;
  if (n && n[0]) {
    String name = String(n);
    stripPrefix(String("Hi ") + name + ",");
    stripPrefix(String("Hey ") + name + ",");
    stripPrefix(String("Hello ") + name + ",");
    stripPrefix(String("Hi ") + name + "!");
    stripPrefix(String("Hey ") + name);
    stripPrefix(String("Hello ") + name);
    stripPrefix(name + ",");
    stripPrefix(name + "!");
    stripPrefix(name + ":");
  }
  return s;
}

static void playHistory(int hi) {
  if (hi < 0 || hi >= (int)history.size()) return;
  ReplyItem &r = history[hi];
  setTurn(T_REPLY, "play reply");
  uiSetCaption(captionLive(r.text));
  int bi = botIndexById(r.bot.c_str());
  if (bi >= 0 && bi != botIdx) { botIdx = bi; uiSetBot(bi); }
  if (r.id == prefetchId) {
    // Publish intent first, then re-check - prefetch may finish in between.
    pendingPlayId = r.id;
    if (r.id != prefetchId && r.id == lastPlayedId && lastMp3) {
      pendingPlayId = 0;
      Serial.printf("playHistory REPLAY (post-prefetch) id=%d bytes=%u\n", r.id, (unsigned)lastMp3Len);
      enqueue(J_REPLAY_LAST);
    } else if (r.id == prefetchId) {
      Serial.printf("playHistory WAIT prefetch id=%d\n", r.id);
      uiSetMood(MOOD_WORK);
    } else if (r.id == lastPlayedId && lastMp3) {
      pendingPlayId = 0;
      Serial.printf("playHistory REPLAY id=%d bytes=%u\n", r.id, (unsigned)lastMp3Len);
      enqueue(J_REPLAY_LAST);
    } else if (r.audioUrl.length()) {
      pendingPlayId = 0;
      Serial.printf("playHistory PLAY id=%d url_len=%u\n", r.id, (unsigned)r.audioUrl.length());
      uiSetMood(MOOD_WORK);
      enqueue(J_PLAY, nullptr, 0, withTtsLang(r.audioUrl).c_str(), r.id);
    } else {
      pendingPlayId = 0;
      uiNotifySpeakEnded();
    }
  } else if (r.id == lastPlayedId && lastMp3) {
    Serial.printf("playHistory REPLAY id=%d bytes=%u\n", r.id, (unsigned)lastMp3Len);
    enqueue(J_REPLAY_LAST);
  } else if (r.audioUrl.length()) {
    Serial.printf("playHistory PLAY id=%d url_len=%u\n", r.id, (unsigned)r.audioUrl.length());
    uiSetMood(MOOD_WORK);
    enqueue(J_PLAY, nullptr, 0, withTtsLang(r.audioUrl).c_str(), r.id);
  } else {
    Serial.printf("playHistory NO audio_url id=%d (text only)\n", r.id);
    uiNotifySpeakEnded();
  }
}

static void parsePatternArg(const char *arg, uint8_t *out, size_t *nOut) {
  *nOut = 0;
  if (!arg) return;
  while (arg[*nOut] && *nOut < 9) {
    char c = arg[*nOut];
    if (c < '0' || c > '8') { *nOut = 0; return; }
    out[*nOut] = (uint8_t)(c - '0');
    (*nOut)++;
  }
}

// Shared success path for a local pattern or PIN unlock: unlock now, then (background,
// fail-open) send the signed "pattern|<deviceId>|<ts>" notify so the Worker opens the
// 15-min elevated session. The badge vouches for the unlock; no secret is sent.
static void runPpPending();

static void localUnlockOk(const char *reason, bool notifyWorker = true) {
  secClearFails();
  locked = false;
  lastUnlockDay = localDay();
  saveSettings();
  secElevateNow();
  uiShowMain();
  showNotice("Unlocked", 1500, T_IDLE, reason, MOOD_HAPPY);
  beep(784, 80);
  meetingSyncToBot("unlock");  // meeting17
  if (notifyWorker) {
    time_t nowt = time(nullptr);
    uint32_t ts = (nowt > 1700000000) ? (uint32_t)nowt : (uint32_t)(millis() / 1000);
    String mac = secPatternUnlockHmac(ts);
    if (btMode && bleConnected() && bleEncrypted() && mac.length()) {
      char js[192];
      snprintf(js, sizeof js,
               "{\"t\":\"unlock\",\"method\":\"pattern\",\"ok\":true,\"ts\":%u,\"hmac\":\"%s\"}",
               (unsigned)ts, mac.c_str());
      bleSendCtrl(js);
      Serial.println("BLE unlock notify (pattern/PIN) sent to phone");
    } else if (wifiUp() && mac.length()) {
      String arg2 = String(ts) + "|" + mac;
      enqueue(J_UNLOCK_PATTERN, nullptr, 0, arg2.c_str());
    }
  }
  if (ppPending) runPpPending();
}

// lock5: start the two-take passphrase setup on SCR_LOCK.
static void startPpEnroll() {
  ppEnrollStep = 1;
  uiShowVoiceEnroll("Set passphrase", "Hold BOOT, say it (1 of 2)");
}

// lock5: setting/removing the passphrase needs a pattern/PIN unlock in the last 15 min
// (that unlock's signed notify opens the Worker's elevated session). Otherwise confirm first.
static void ppConfirmFirst(int what) {
  refreshPatternFlag();
  ppPending = what;
  if (patternConfigured) { uiShowPattern(false); uiSetPatternStatus("Confirm pattern first"); }
  else { pinEnrollMode = false; uiShowPin(false); uiSetPinStatus("Confirm PIN first"); }
}

static void runPpPending() {
  int what = ppPending;
  ppPending = 0;
  if (what == 1) startPpEnroll();
  else if (what == 2) { enqueue(J_PP_CLEAR); showNotice("Removing passphrase...", 3000, T_IDLE, "pp clear"); }
}

static void ppBackToSettings() {
  ppEnrollStep = 0;
  ppPending = 0;
  applySettingsTitle();
  uiShowSettings(settingsItems());
}

static void onUi(UiAction a, int idx, const char *arg) {
  touchActivity();
  switch (a) {
    case A_NEXT_BOT:
    case A_PREV_BOT:
      if (lockActive()) break;
      // meeting8: leaving Meeting fully drops UI + provisional mic (no leak onto other bots).
      if (meetingMode && isMeetingBotSelected()) {
        if (meetingActive) meetingRequestStop();
        meetingAbortProvisionalMic();
        meetingMode = false;
        meetingClearSummaryWait();
        meetingStartPending = false;
        uiSetMeetingMode(false);
        uiSetBusy(nullptr);
        Serial.println("meeting mode EXIT via bot-swap");
      }
      botIdx = (botIdx + (a == A_NEXT_BOT ? 1 : BOT_COUNT - 1)) % BOT_COUNT;
      uiSetBot(botIdx);
      uiSetCaption("");
      saveSettings();
      if (isMeetingBotSelected()) {
        meetingEnterMode();
      } else if (uiScreen() == SCR_MAIN && !lockActive() && turn == T_IDLE) {
        setTurn(T_IDLE, "bot-swap leave meeting");  // Hold BOOT to talk
      }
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
      break;
    case A_VOLUME: if (lockActive()) break; uiShowVolumeScreen(volumePct); break;
    case A_VOL_UP:
    case A_VOL_DOWN:
      volumePct += (a == A_VOL_UP ? 10 : -10);
      if (volumePct > 100) volumePct = 100;
      if (volumePct < 10) volumePct = 10;
      audioSetVolume(volumePct);
      saveSettings();
      uiShowVolumeScreen(volumePct);
      Serial.printf("volume -> %d%% (volume page)\n", volumePct);
      beep(700, 80);
      break;
    case A_RECENT: if (lockActive()) break; openList(false); break;
    case A_UNREAD: if (lockActive()) break; openList(true); break;
    case A_BACK:
      ppPending = 0; ppEnrollStep = 0; showHome();
      if (meetingUiLive() && !lockActive() && uiScreen() == SCR_MAIN) {
        if (meetingActive && meetingRec) meetingPaintRecording();
        else if (meetingActive) meetingPaintUploading();
        else meetingPaintStandby();
      }
      break;
    case A_LIST_ITEM:
      if (idx < (int)listIndex.size()) { playHistory(listIndex[idx]); uiShowMain(); }
      break;
    case A_WATCH_TAP: showHome(); break;
    case A_SETTING_ITEM:
      switch (idx) {
        case 0:  // Wi-Fi setup portal
          if (btMode) { showHome(); showNotice("Leave Bluetooth mode first", 2500, T_IDLE, "portal bt", MOOD_IDLE); return; }
          startPortal(); return;
        case 1: {  // Speech (STT) language
          int k = 0;
          for (; k < LANG_N && sttLang != LANG_CHOICES[k]; k++) {}
          sttLang = LANG_CHOICES[(k + 1) % LANG_N];
          break;
        }
        case 2: {  // Interface language
          int k = 0;
          for (; k < UI_LANG_N && uiLang != UI_LANG_CHOICES[k]; k++) {}
          uiLang = UI_LANG_CHOICES[(k + 1) % UI_LANG_N];
          break;
        }
        case 3: uiShowVolumeScreen(volumePct); return;  // Volume page
        case 4: {
          int k = 0;
          for (; k < 6 && IDLE_CHOICES[k] != lockIdleMin; k++) {}
          lockIdleMin = IDLE_CHOICES[(k + 1) % 6];
          break;
        }
        case 5: watchOnWake = !watchOnWake; break;
        case 6:  // set / change pattern (must be unlocked)
          if (lockActive()) { showNotice("Unlock first", 1500, T_IDLE, "enroll locked"); return; }
          enrollMode = true;
          uiShowPattern(true);
          return;
        case 7:  // lock4: set / change PIN (must be unlocked)
          if (lockActive()) { showNotice("Unlock first", 1500, T_IDLE, "pin enroll locked"); return; }
          pinEnrollMode = true;
          uiShowPin(true);
          return;
        case 8:   // lock5: set / change spoken passphrase (must be unlocked; pattern or PIN required)
        case 9: { // lock5: remove spoken passphrase
          if (lockActive()) { showNotice("Unlock first", 1500, T_IDLE, "pp locked"); return; }
          refreshPatternFlag();
          if (!localLockConfigured()) { showNotice("Set a pattern or PIN first", 2500, T_IDLE, "pp no local lock"); return; }
          if (idx == 9 && !passphraseSet) { showNotice("No passphrase set", 1500, T_IDLE, "pp none"); return; }
          int what = idx == 8 ? 1 : 2;
          if (!secElevatedActive()) { ppConfirmFirst(what); return; }
          ppPending = what;
          runPpPending();
          return;
        }
        case 10: {  // meeting2: enter / exit meeting mode (BOOT starts/stops record)
          if (lockActive()) { showNotice("Unlock first", 1500, T_IDLE, "meet locked"); return; }
          if (meetingMode) {
            if (meetingActive) meetingRequestStop();
            meetingExitMode();
            showHome();
          } else {
            meetingEnterMode();
          }
          return;
        }
        case 11:
          beginLockWithAnime();
          return;
        case 12: sleepRequested = true; showHome(); return;
        case 13:  // meeting18: Bluetooth mode on/off
          showHome();
          if (btMode) { btNvsSet(false); btModeLeave("settings", true); }  // meeting25b: only explicit leave clears
          else btModeRequestEnter();
          return;
        case 15: showHome(); return;  // Back (index 14 = version)
      }
      saveSettings();
      applySettingsTitle();
      uiShowSettings(settingsItems());
      if (idx == 2) {  // Interface language: refresh home status + offline label text
        renderTurn();
        updateLinkUi();
      }
      break;
    case A_USE_PIN:
      if (!pinConfigured) { showLockScreen(); break; }  // no PIN set -> no PIN path at all
      pinEnrollMode = false;
      uiShowPin(false);
      break;
    case A_USE_PATTERN: uiShowPattern(false); break;
    case A_USE_VOICE:
      // lock5: voice mode only while locked and a passphrase exists; otherwise back to pattern/PIN.
      if (!lockActive() || !passphraseSet) { if (lockActive()) showLockScreen(); break; }
      refreshPatternFlag();
      uiShowLock(pinConfigured);
      uiPatternConfiguredHint(patternConfigured);
      if (!secCanAttempt()) {
        char b[48];
        snprintf(b, sizeof b, "Wait %lu s", (unsigned long)((secLockoutRemainingMs() + 999) / 1000));
        uiSetLockStatus(b);
      }
      break;
    case A_VOICE_CANCEL: ppBackToSettings(); break;
    case A_MEETING_ENTER:
      if (lockActive()) break;
      meetingEnterMode();
      break;
    case A_MEETING_EXIT:
      if (meetingActive) meetingRequestStop();
      meetingExitMode();
      showHome();
      break;
    case A_CHOICE: {
      // meeting7: reusable big-button answer. idx=option, arg=choiceId.
      const char *cid = arg ? arg : "";
      Serial.printf("A_CHOICE idx=%d id=%s\n", idx, cid);
      if (!strncmp(cid, "meeting_summary:", 16)) {
        const char *mid = cid + 16;
        if (idx == 0 && mid[0]) {
          // Yes -> /summarize; keep "Summary is coming..." until summary reply / error / timeout.
          uiShowMain();
          meetingBusy = true;
          meetingAwaitingSummary = true;
          meetingSummarySinceMs = millis();
          if (meetingUiLive()) meetingPaintStandby();
          else { uiSetMood(MOOD_WORK); uiSetBusy("Summary is coming"); }
          if (btMode && bleConnected()) {
            char js[160];
            snprintf(js, sizeof js, "{\"t\":\"choice\",\"id\":\"%s\",\"value\":\"yes\"}", cid);
            bleSendCtrl(js);
            Serial.println("BLE choice yes -> phone summarize");
          } else {
            enqueue(J_MEET_SUMMARIZE, nullptr, 0, mid);
          }
        } else {
          if (btMode && bleConnected()) {
            char js[160];
            snprintf(js, sizeof js, "{\"t\":\"choice\",\"id\":\"%s\",\"value\":\"no\"}", cid);
            bleSendCtrl(js);
          }
          // No / other -> transcript already on Pocket conversation; idle standby.
          meetingClearSummaryWait();
          uiShowMain();
          if (meetingUiLive()) {
            meetingPaintStandby();
            uiSetStatus("Transcript ready on Pocket");
          } else {
            uiSetStatus("Transcript ready on Pocket");
          }
        }
      } else {
        // Future generic questions: dismiss to main; callers can specialize later.
        Serial.printf("A_CHOICE generic id=%s idx=%d\n", cid, idx);
        uiShowMain();
        if (meetingUiLive()) meetingPaintStandby();
      }
      break;
    }
    case A_QUICK_LOCK:
      if (recording || speaking || meetingRec) break;  // meeting2: no lock mid-record
      if (meetingMode && meetingActive) meetingRequestStop();
      if (meetingMode) meetingExitMode();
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
      localUnlockOk("pattern ok");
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
      ppPending = 0;
      showHome();
      break;
    case A_PIN_SUBMIT: {
      // lock4: local check only. The PIN never leaves the badge. No PIN set -> never unlocks.
      if (pinEnrollMode) break;
      if (!pinConfigured) { showLockScreen(); break; }
      if (!lockActive() && !ppPending) { showHome(); break; }  // lock5: ppPending = confirm while unlocked
      if (!secCanAttempt()) {
        char b[48];
        snprintf(b, sizeof b, "Wait %lu s", (unsigned long)((secLockoutRemainingMs() + 999) / 1000));
        uiSetPinStatus(b);
        break;
      }
      if (!secPinVerify(arg)) {
        secRecordFail();  // shared with the pattern: 5 fails -> 10 min lockout
        if (!secCanAttempt()) {
          char b[48];
          snprintf(b, sizeof b, "Too many tries. Wait %lu s", (unsigned long)((secLockoutRemainingMs() + 999) / 1000));
          uiSetPinStatus(b);
        } else {
          uiSetPinStatus("Wrong PIN");
        }
        beep(280, 100);
        break;
      }
      localUnlockOk("pin ok");
      break;
    }
    case A_PIN_ENROLL_DONE: {
      if (!pinEnrollMode || lockActive()) { pinEnrollMode = false; showHome(); break; }
      if (!secPinSet(arg)) { uiSetPinStatus("Could not save"); break; }
      pinEnrollMode = false;
      refreshPatternFlag();
      showNotice("PIN saved", 2000, T_IDLE, "pin set", MOOD_HAPPY);
      applySettingsTitle();
      uiShowSettings(settingsItems());
      beep(784, 80);
      break;
    }
    case A_PIN_CANCEL:
      if (ppPending && !lockActive()) { ppBackToSettings(); break; }
      if (pinEnrollMode) {
        pinEnrollMode = false;
        applySettingsTitle();
        uiShowSettings(settingsItems());
      } else {
        showLockScreen();
      }
      break;
    case A_WIFI_CANCEL:
      portalStop();
      showHome();
      enqueue(J_LOCK_STATE);
      break;
  }
}

static void handleEvent(Ev &e) {
  if (e.type != E_WIFI) touchActivity();  // meeting14: background Wi-Fi results must not block sleep
  switch (e.type) {
    case E_WIFI:
      if (portalActive()) uiSetWifiStatus(e.a ? "Connected!" : "Couldn't join. Check the password.");
      updateLinkUi();  // refresh top icon after assoc attempt
      break;
    case E_UTTER_OK:
      uiSetCaption("");  // never scroll "You:" in live credits
      // e.c = Worker async accept (1.2.4+): STT still running; empty text is normal.
      if (e.c) {
        if (!e.b) {
          Serial.printf("E_UTTER_OK async unknown bot id=%s\n", BOTS[botIdx].id);
          char msg[64];
          snprintf(msg, sizeof msg, "%s not connected", BOTS[botIdx].name);
          replyOutstanding = false;
          showNotice(msg, 3000, T_IDLE, "unknown bot");
        } else if (!e.a) {
          Serial.println("E_UTTER_OK async not forwarded");
          replyOutstanding = false;
          showNotice("Bot unreachable", 3000, T_IDLE, "not forwarded");
        } else {
          lastPoll = 0;
          if (recording) resumeTurn = T_WAITING;
          else if (turn == T_SENDING) setTurn(T_WAITING, "upload ok, async STT");
          else Serial.printf("turn: E_UTTER_OK async in %s - no change\n", turnName(turn));
        }
      } else if (e.s1->isEmpty()) {
        Serial.println("E_UTTER_OK empty");
        replyOutstanding = false;
        showNotice("Didn't catch that", 3000, T_IDLE, "stt empty");
      } else if (!e.b) {
        Serial.printf("E_UTTER_OK unknown bot id=%s (not in Worker BOT_WEBHOOKS)\n", BOTS[botIdx].id);
        char msg[64];
        snprintf(msg, sizeof msg, "%s not connected", BOTS[botIdx].name);
        replyOutstanding = false;
        showNotice(msg, 3000, T_IDLE, "unknown bot");
      } else if (!e.a) {
        Serial.println("E_UTTER_OK not forwarded");
        replyOutstanding = false;
        showNotice("Bot unreachable", 3000, T_IDLE, "not forwarded");
      } else {
        lastPoll = 0;
        if (recording) resumeTurn = T_WAITING;
        else if (turn == T_SENDING) setTurn(T_WAITING, "upload ok, forwarded");
        else Serial.printf("turn: E_UTTER_OK in %s (reply already in?) - no change\n", turnName(turn));
      }
      break;
    case E_FAIL:
      voiceCheckUntil = 0;  // lock5b: a failed voice upload must not block the next try
      Serial.printf("E_FAIL %d %s\n", e.a, e.s1 ? e.s1->c_str() : "");
      if (uiScreen() == SCR_PIN) uiSetPinStatus(e.s1->c_str());
      else if (uiScreen() == SCR_LOCK) uiSetLockStatus(e.s1->c_str());
else if (uiScreen() == SCR_PATTERN) uiSetPatternStatus(e.s1->c_str());
      else {
        if (turn == T_REPLY) uiSetCaption("");
        showNotice(e.s1->c_str(), 3000, T_IDLE, "net fail");
      }
      replyOutstanding = false;
      break;
    case E_LOCKED:
      locked = true;
      lockEnabled = true;
      replyOutstanding = false;
      setTurn(T_IDLE, "locked by server");
      showHome();
      uiSetLockStatus("Locked by server");
      break;
    case E_UNLOCK:
      voiceCheckUntil = 0;  // lock5b
      if (e.a) {
        // lock5: voice unlock verified by the Worker (it already opened the elevated session).
        localUnlockOk("voice ok", false);
      } else {
        if (e.c == UNL_MISMATCH) secRecordFail();               // shared 5-try / 10-min badge lockout
        else if (e.c == UNL_LOCKOUT) secLockoutFor((uint32_t)e.b * 1000UL);
        else if (e.c == UNL_NONE) { passphraseSet = false; uiSetVoiceAvailable(false); }
        if (uiScreen() == SCR_PATTERN) uiSetPatternStatus(e.s1 ? e.s1->c_str() : "Try again");
        else if (uiScreen() == SCR_PIN) uiSetPinStatus(e.s1 ? e.s1->c_str() : "Try again");
        else uiSetLockStatus(e.s1 ? e.s1->c_str() : "Try again");
        beep(280, 100);  // soft fail
      }
      break;
    case E_LOCKSTATE:
      lockEnabled = e.c & 1;
      passphraseSet = (e.c & 2) != 0;  // lock5
      uiSetVoiceAvailable(passphraseSet);
      if (ppEnrollStep) break;  // lock5: don't yank the set-passphrase screen
      // lock4: e.b (Worker pin_enabled) deliberately ignored; PIN is local-only.
      refreshPatternFlag();
      if (!(lockEnabled || localLockConfigured())) {
        locked = false;
        if (uiScreen() == SCR_LOCK || uiScreen() == SCR_PATTERN) {
          uiShowMain();
          if (turn == T_IDLE) showNotice("Lock off: no passphrase set", 2500, T_IDLE, "lock off", MOOD_IDLE);
        }
        meetingSyncToBot("lock off");  // meeting17
      } else if (e.a || localLockConfigured()) {
        if (e.a && !localLockConfigured()) locked = true;  // pattern = local lock (fail open)
        if (uiScreen() == SCR_MAIN && locked) showHome();
      }
      // lock5: keep the voice-mode lock screen (Speak) and a pattern/PIN confirm in place.
      // lock5b: and don't wipe "Listening..."/"Checking..." during a voice unlock.
      if (!ppPending && !((recording && recordingForUnlock) ||
                          (voiceCheckUntil && (int32_t)(millis() - voiceCheckUntil) < 0)) && (uiScreen() == SCR_PATTERN || (uiScreen() == SCR_LOCK && !passphraseSet))) showLockScreen();
      break;
    case E_PP: {  // lock5
      const char *msg = e.s1 ? e.s1->c_str() : "";
      switch (e.a) {
        case PP_STEP1_OK:
          ppEnrollStep = 2;
          uiShowVoiceEnroll("Set passphrase", "Hold BOOT, say it again (2 of 2)");
          beep(784, 60);
          break;
        case PP_SAVED:
          passphraseSet = true;
          uiSetVoiceAvailable(true);
          ppBackToSettings();
          showNotice("Passphrase saved", 2000, T_IDLE, "pp set", MOOD_HAPPY);
          beep(784, 80);
          break;
        case PP_RETRY:
          ppEnrollStep = 1;
          uiShowVoiceEnroll("Set passphrase", "Hold BOOT, say it (1 of 2)");
          uiSetLockStatus(msg);
          beep(280, 100);
          break;
        case PP_NEED_UNLOCK:
          // Worker's 15-min elevated window is gone: confirm with pattern/PIN, then carry on.
          ppEnrollStep = 0;
          secElevateClear();
          ppConfirmFirst(e.b == 2 ? 2 : 1);
          beep(280, 100);
          break;
        case PP_CLEARED:
          passphraseSet = false;
          uiSetVoiceAvailable(false);
          ppBackToSettings();
          showNotice("Passphrase removed", 2000, T_IDLE, "pp cleared", MOOD_HAPPY);
          break;
        default:  // PP_SAY_AGAIN / PP_ERR: stay on the current step
          if (ppEnrollStep && uiScreen() == SCR_LOCK && e.a == PP_ERR) {
            // lock5c: BOOT here is still a passphrase take, not PTT. Cancel goes back to Settings.
            uiShowVoiceEnroll("Set passphrase", "Hold BOOT to try again, or back");
            uiSetLockStatus(msg);
          } else if (ppEnrollStep && uiScreen() == SCR_LOCK) uiSetLockStatus(msg);
          else showNotice(msg, 3000, T_IDLE, "pp err");
          beep(280, 100);
          break;
      }
      break;
    }
    case E_MEET: {  // meeting2
      const char *msg = e.s1 ? e.s1->c_str() : "";
      // meeting13: per-meeting isolation. Late chunk/end results from an older take must not change
      // the counters or state of the take that is live now (they used to end it early / wipe its id).
      if (e.s2 && e.a != MEET_STARTED && e.a != MEET_SUM_OK && e.a != MEET_SUM_FAIL) {
        const char *evId = e.s2->c_str();
        bool live = meetingActive || meetingStartPending;
        bool abortedChunk = meetingAbortId[0] && strcmp(evId, meetingAbortId) == 0 &&
                            (e.a == MEET_CHUNK_OK || e.a == MEET_RETRY || (e.a == MEET_FAIL && e.c == 1));  // meeting16
        if (abortedChunk || (live && strcmp(evId, meetingId) != 0)) {
          Serial.printf("meeting stale event a=%d seq=%d id=%.8s (live=%.8s) ignored\n", e.a, e.b, evId, meetingId);
          if (e.a == MEET_ENDED) enqueue(J_POLL);
          break;
        }
      }
      if (e.a == MEET_STARTED) {
        strlcpy(meetingId, msg, sizeof meetingId);
        meetingActive = true;
        meetingStartPending = false;
        meetingPendingUploads = 0;
        bool early = meetingEarlyWav != nullptr;
        // Keep meetingSeq / meetingRecStartedMs if mic already open (meeting6 immediate record).
        if (!meetingRec && !early) {
          meetingSeq = 0;
          meetingRecStartedMs = millis();
        }
        if (early) {
          // meeting12: user stopped before /start returned - upload the kept take, then /end.
          meetingStopping = true;
          meetingSeq = 0;
          uint8_t *w = meetingEarlyWav;
          size_t wl = meetingEarlyLen;
          meetingEarlyWav = nullptr;
          meetingEarlyLen = 0;
          meetingQueueWav(w, wl, (uint32_t)((wl - 44) / 32), "early");
        } else {
          meetingStopping = false;
        }
        // meeting8: never re-enter meeting UI if user already swiped to another bot.
        if (!isMeetingBotSelected()) {
          Serial.printf("meeting started id=%s but not on Meeting bot - stop without UI steal\n", meetingId);
          meetingRequestStop();
          beep(280, 80);
        } else {
          meetingMode = true;
          meetingNetHoldSet(true);
          Serial.printf("meeting started id=%s rec=%d early=%d\n", meetingId, (int)meetingRec, (int)early);
          uiShowMain();
          if (early) meetingPaintUploading();
          else if (meetingRec) meetingPaintRecording();  // already speaking
          else { meetingPaintRecording(); meetingStartChunk(); }
          beep(880, 40);
        }
      } else if (e.a == MEET_RETRY) {
        // meeting12: background retry; capture continues. Subtle hint only.
        Serial.printf("meeting chunk seq=%d retrying (try %d)\n", e.b, e.c + 1);
        meetingNetWeak = true;
        if (meetingActive && meetingRec && !meetingStopping) meetingPaintRecording();
      } else if (e.a == MEET_CHUNK_OK) {
        if (meetingPendingUploads > 0) meetingPendingUploads--;
        if (meetingPendingUploads < 2) meetingNetWeak = false;
        Serial.printf("meeting chunk ok seq=%d pending=%d\n", e.b, meetingPendingUploads);
        if (meetingActive && meetingRec && !meetingStopping) meetingPaintRecording();
        else if (meetingActive && meetingStopping) meetingPaintUploading();
        else if (meetingActive && !meetingRec && !meetingStopping)
          meetingStartChunk();  // mic error recovery
      } else if (e.a == MEET_ENDED) {
        meetingActive = false;
        meetingStopping = false;
        meetingStartPending = false;
        meetingPendingUploads = 0;
        meetingId[0] = 0;
        meetingRecStartedMs = 0;
        if (meetingUiLive()) meetingBusy = true;  // Working until choice / fail
        beep(784, 80);
        enqueue(J_POLL);
        // STT async; keep Working... (not BOOT=start) until Yes/No choice arrives.
        if (meetingDrainDropped > 0) {  // meeting16: clear message after the post-stop limit
          char pb[64];
          snprintf(pb, sizeof pb, "Partial transcript: %d part%s not sent", meetingDrainDropped,
                   meetingDrainDropped == 1 ? "" : "s");
          meetingDrainDropped = 0;
          showNotice(pb, 4500, T_IDLE, "meet ended partial", MOOD_WORK);
        } else {
          showNotice(meetingUiLive() ? "Working..." : "Meeting done",
                     2500, T_IDLE, "meet ended", MOOD_WORK);
        }
      } else if (e.a == MEET_SUM_OK) {
        // HTTP ack only - summary text arrives later via mailbox E_REPLY.
        meetingBusy = true;
        meetingAwaitingSummary = true;
        if (!meetingSummarySinceMs) meetingSummarySinceMs = millis();
        if (meetingUiLive()) meetingPaintStandby();
        else { uiSetMood(MOOD_WORK); uiSetBusy("Summary is coming"); }
        enqueue(J_POLL);
      } else if (e.a == MEET_SUM_FAIL) {
        meetingClearSummaryWait();
        const char *msg = (e.s1 && e.s1->length()) ? e.s1->c_str() : "Summary failed";
        showNotice(msg, 3000, T_IDLE, "meet sum fail", MOOD_ERROR);
      } else {
        if (meetingPendingUploads > 0) meetingPendingUploads--;
        meetingStartPending = false;
        if (!meetingActive) {
          // Provisional mic may still be open - stop it before the notice.
          if (meetingRec) {
            meetingRec = false;
            recording = false;
            size_t len = 0; uint32_t ms = 0;
            uint8_t *wav = recordStop(&len, &ms);
            free(wav);
          }
          if (meetingEarlyWav) {  // meeting12: /start never succeeded; kept take cannot be sent
            free(meetingEarlyWav);
            meetingEarlyWav = nullptr;
            meetingEarlyLen = 0;
            meetingStopping = false;
          }
          meetingRecStartedMs = 0;
          showNotice(msg && msg[0] ? msg : "Meeting failed", 3000, T_IDLE, "meet fail", MOOD_ERROR);
          beep(280, 100);
        } else {
          // meeting12: a chunk was given up after all retries. Real loss -> short suffix on the
          // recording line; no error mood, no beep, recording continues.
          meetingLostChunks++;
          meetingNetWeak = true;
          Serial.printf("meeting chunk LOST seq=%d: %s pending=%d lost=%d\n", e.b, msg, meetingPendingUploads,
                        meetingLostChunks);
          if (meetingRec && !meetingStopping) meetingPaintRecording();
          else if (meetingStopping) meetingPaintUploading();
          else meetingStartChunk();
        }
      }
      break;
    }
    case E_REPLY: {
      ReplyItem r{e.a, *e.s1, *e.s2, *e.s3, false};
      history.push_back(r);
      if (history.size() > 20) history.erase(history.begin());
      Serial.printf("E_REPLY id=%d audio_url_len=%u text_len=%u\n",
                    r.id, (unsigned)r.audioUrl.length(), (unsigned)r.text.length());
      Serial.printf("E_REPLY turn=%s outstanding=%d\n", turnName(turn), (int)replyOutstanding);
      replyOutstanding = false;
      if (e.b == 1) {
        // meeting7: choice companion - history only; E_CHOICE shows the big buttons.
        uiSetUnread(unreadCount());
        break;
      }
      // meeting9: summary (or any non-choice reply) ends "Summary is coming...".
      if (meetingAwaitingSummary) meetingClearSummaryWait();
      if (recording || locked || speaking) {
        // Don't touch the screen mid-recording / locked / while another reply talks: just queue as unread.
        if (recording && !replyOutstanding) resumeTurn = T_IDLE;
        beep(700, 50);
      } else {
        if (uiScreen() != SCR_MAIN) uiShowMain();
        playHistory(history.size() - 1);  // -> T_REPLY; text-only or TTS
      }
      uiSetUnread(unreadCount());
      break;
    }
    case E_CHOICE: {
      // s1=choice_id, s2=prompt, s3=options newline-separated (max 4)
      const char *cid = (e.s1 && e.s1->length()) ? e.s1->c_str() : "";
      const char *prompt = (e.s2 && e.s2->length()) ? e.s2->c_str() : "Choose";
      String opts = e.s3 ? *e.s3 : String("Yes\nNo");
      static String slot[4];
      const char *parts[4] = {nullptr, nullptr, nullptr, nullptr};
      int n = 0;
      int start = 0;
      while (n < 4 && start <= (int)opts.length()) {
        int nl = opts.indexOf('\n', start);
        if (nl < 0) nl = opts.length();
        String piece = opts.substring(start, nl);
        piece.trim();
        if (piece.length()) {
          slot[n] = piece;
          parts[n] = slot[n].c_str();
          n++;
        }
        start = nl + 1;
        if (nl >= (int)opts.length()) break;
      }
      if (n < 1) { parts[0] = "Yes"; parts[1] = "No"; n = 2; }
      Serial.printf("E_CHOICE id=%s prompt=%s n=%d\n", cid, prompt, n);
      if (!strncmp(cid, "meeting_summary:", 16)) meetingBusy = false;  // choice replaces Working
      if (recording || locked || speaking || meetingRec) {
        beep(700, 50);
      } else {
        uiShowChoice(prompt, parts, n, cid);
        beep(880, 40);
      }
      break;
    }
    case E_SPEAK_START:
      speaking = true;
      for (auto &r : history) if (r.id == e.a) r.played = true;
      uiSetUnread(unreadCount());
      if (!recording) {
        if (turn != T_REPLY) setTurn(T_REPLY, "speak start");
        uiSetMood(MOOD_SPEAK);
      }
      break;
    case E_SPEAK_END:
      speaking = false;
      Serial.printf("E_SPEAK_END recording=%d turn=%s\n", (int)recording, turnName(turn));
      if (recording) break;
      if (turn == T_REPLY) uiNotifySpeakEnded();  // IDLE only after credits scroll + 3s (turnLoop)
      break;
  }
  delete e.s1;
  delete e.s2;
  delete e.s3;
}

// ===================== push-to-talk =====================

static const char *scrName(Screen s) {
  switch (s) {
    case SCR_MAIN: return "MAIN";
    case SCR_WATCH: return "WATCH";
    case SCR_LOCK: return "LOCK";
    case SCR_PIN: return "PIN";
    case SCR_PATTERN: return "PATTERN";
    case SCR_LOCK_ANIME: return "LOCK_ANIME";
    case SCR_LIST: return "LIST";
    case SCR_SETTINGS: return "SETTINGS";
    case SCR_WIFI: return "WIFI";
    case SCR_VOLUME: return "VOLUME";
    default: return "?";
  }
}


// ===================== meeting20: PTT over BLE =====================
static bool blePttActive = false;
static uint16_t blePttStreamId = 1;
static uint16_t blePttSeq = 0;
static int32_t blePttPred = 0;
static int blePttIdx = 0;
static bool blePttStarted = false;  // first ADPCM frame sent
static uint32_t blePttSamples = 0;
static bool bleAwaitReply = false;
static uint32_t bleAwaitSince = 0;



static void bleMeetAbort(const char *why) {
  if (!bleMeetActive && !bleMeetStarting) return;
  Serial.printf("BLE meeting abort: %s\n", why);
  if (bleMeetActive || bleMeetStarting) {
    char js[96];
    snprintf(js, sizeof js, "{\"t\":\"meeting_stop\",\"take_ms\":0,\"abort\":true}");
    bleSendCtrl(js);
  }
  bleMeetActive = false;
  bleMeetStarting = false;
  bleMeetId[0] = 0;
  meetingRec = false;
  meetingStartPending = false;
  meetingActive = false;
  meetingStopping = false;
  if (recording && !blePttActive) {
    size_t len; uint32_t ms;
    uint8_t *wav = recordStop(&len, &ms, false);
    if (wav) free(wav);
    recording = false;
  }
}

static void blePttAbort(const char *why) {
  if (!blePttActive && !bleAwaitReply && !bleMeetActive && !bleMeetStarting) return;
  Serial.printf("BLE PTT abort: %s\n", why);
  if (blePttActive) {
    char js[96];
    snprintf(js, sizeof js, "{\"t\":\"ptt_end\",\"stream_id\":%u,\"ms\":0,\"abort\":true}", (unsigned)blePttStreamId);
    bleSendCtrl(js);
  }
  bleMeetAbort(why);
  blePttActive = false;
  bleAwaitReply = false;
  if (recording) {
    size_t len; uint32_t ms;
    uint8_t *wav = recordStop(&len, &ms);
    if (wav) free(wav);
    recording = false;
  }
}

static void blePttPump() {
  if (!blePttActive || !recording) return;
  int16_t pcm[512];
  size_t n = recordDrainPcm(pcm, 512);
  if (!n) return;
  bool first = !blePttStarted;
  if (first) {
    blePttPred = pcm[0];
    blePttIdx = 0;
  }
  uint16_t sent = bleSendPcmAdpcm(PG_PTT, blePttStreamId, &blePttSeq, pcm, n,
                                 first, false, &blePttPred, &blePttIdx);
  if (sent) blePttStarted = true;
  blePttSamples += (uint32_t)n;
  uiSetMicLevel(recordLevel());
}

static void bleMeetPump() {
  if (!bleMeetActive || !recording) return;
  int16_t pcm[512];
  size_t n = recordDrainPcm(pcm, 512);
  if (!n) return;
  bool first = !bleMeetStarted;
  if (first) { bleMeetPred = pcm[0]; bleMeetIdx = 0; }
  uint16_t sent = bleSendPcmAdpcm(PG_MEETING, bleMeetStreamId, &bleMeetSeq, pcm, n,
                                  first, false, &bleMeetPred, &bleMeetIdx);
  if (sent) bleMeetStarted = true;
  bleMeetSamples += (uint32_t)n;
  uiSetMicLevel(recordLevel());
  // Refresh recording UI every ~1 s
  static uint32_t lastPaint = 0;
  if (millis() - lastPaint > 1000) { lastPaint = millis(); meetingPaintRecording(); }
}

static String mapTypographicAscii(const String &in);

static void bleHandleCtrlLine(const char *line) {
  // Minimal JSON field grabs (no full parser dependency beyond ArduinoJson which is already linked).
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, line);
  if (err) { Serial.printf("BLE ctrl bad json: %s\n", line); return; }
  const char *t = doc["t"] | "";
  if (!strcmp(t, "hello")) {
    bool online = doc["online"] | false;
    Serial.printf("BLE ctrl hello online=%d\n", (int)online);
    // meeting23: hand the app its per-device Worker credential (derived, never the shared token).
    if (bleEncrypted()) {
      String tok = secPhoneToken();
      if (tok.length() == 64) {
        char cred[160];
        snprintf(cred, sizeof cred, "{\"t\":\"cred\",\"device_id\":\"%s\",\"token\":\"%s\"}", DEVICE_ID, tok.c_str());
        bool sent = bleSendCtrl(cred);
        memset(cred, 0, sizeof cred);
        Serial.printf("BLE cred sent=%d (len 64, value not logged)\n", (int)sent);
      }
    } else {
      Serial.printf("BLE cred skipped: link not encrypted\n");
    }
    if (turn == T_IDLE) renderTurn();
    return;
  }
  if (!strcmp(t, "turn_ack")) {
    bool ok = doc["ok"] | false;
    Serial.printf("BLE turn_ack ok=%d code=%d\n", (int)ok, (int)(doc["code"] | 0));
    if (!ok) {
      bleAwaitReply = false;
      int code = doc["code"] | 0;
      const char *errS = doc["error"] | "";
      // meeting25: app forwards the Worker error; elevation_required gets a clear prompt.
      if (code == 403 && errS && !strcmp(errS, "elevation_required"))
        showNotice("Unlock to use this bot", 3000, T_IDLE, "ble turn_ack elevation", MOOD_ERROR);
      else
        showNotice("Send failed", 2500, T_IDLE, "ble turn_ack fail", MOOD_ERROR);
    } else if (turn == T_SENDING) {
      setTurn(T_WAITING, "ble turn_ack");
    }
    return;
  }
  if (!strcmp(t, "reply")) {
    const char *text = doc["text"] | "";
    bool noTts = doc["no_tts"] | false;
    bleAwaitReply = false;
    replyOutstanding = false;
    if (text && *text) {
      uiSetCaption(mapTypographicAscii(String(text)));
      setTurn(T_REPLY, "ble reply");
      if (noTts) {
        // Text-only (choice / meeting prompts): leave on screen.
      }
    } else {
      setTurn(T_IDLE, "ble empty reply");
    }
    return;
  }
  if (!strcmp(t, "err")) {
    const char *msg = doc["msg"] | "Phone error";
    bleAwaitReply = false;
    String em = mapTypographicAscii(String(msg));
    showNotice(em.c_str(), 3000, T_IDLE, "ble err", MOOD_ERROR);
    return;
  }
  if (!strcmp(t, "tts_begin") || !strcmp(t, "tts_end")) {
    return;
  }
  if (!strcmp(t, "meeting_ack")) {
    const char *mid = doc["meeting_id"] | "";
    strlcpy(bleMeetId, mid, sizeof bleMeetId);
    strlcpy(meetingId, mid, sizeof meetingId);
    meetingActive = true;
    meetingStartPending = false;
    bleMeetStarting = false;
    Serial.printf("BLE meeting_ack id=%s\n", bleMeetId);
    meetingPaintRecording();
    return;
  }
  if (!strcmp(t, "lock")) {
    bool lk = doc["locked"] | false;
    if (!lk) {
      // Phone confirmed unlock (e.g. passphrase via Worker)
      locked = false;
      lastUnlockDay = localDay();
      saveSettings();
      secElevateNow();
      secClearFails();
      uiShowMain();
      showNotice("Unlocked", 1500, T_IDLE, "ble lock false", MOOD_HAPPY);
      meetingSyncToBot("ble unlock");
    } else {
      locked = true;
      showLockScreen();
    }
    return;
  }
  if (!strcmp(t, "status")) {
    const char *text = doc["text"] | "";
    if (text && *text) {
      String st = mapTypographicAscii(String(text));
      if (bleMeetActive || meetingBusy) uiSetStatus(st.c_str());
      else if (turn == T_WAITING) uiSetStatus(st.c_str());
    }
    return;
  }
}


// meeting22: map typographic punctuation to ASCII so Montserrat-only labels
// and the SimSun+CJK path never have to look up U+2014 / U+2026 / quotes.
// CJK and other covered glyphs are left intact (uiSetCaption still sanitizes).
static String mapTypographicAscii(const String &in) {
  String out;
  out.reserve(in.length() + 8);
  const uint8_t *p = (const uint8_t *)in.c_str();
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
    const char *rep = nullptr;
    switch (cp) {
      case 0x2014: case 0x2013: case 0x2012: case 0x2010: case 0x2212: rep = "-"; break;
      case 0x2026: rep = "..."; break;
      case 0x2018: case 0x2019: case 0x02BC: rep = "'"; break;
      case 0x201C: case 0x201D: rep = "\""; break;
      case 0x00A0: case 0x2007: case 0x2009: case 0x202F: rep = " "; break;
      case 0x2022: case 0x00B7: rep = "-"; break;
      case 0x2192: case 0x21D2: rep = "->"; break;
      case 0x2713: case 0x2714: rep = "*"; break;
      default: break;
    }
    if (rep) out += rep;
    else { for (int i = 0; i < n; i++) out += (char)p[i]; }
    p += n;
  }
  return out;
}

static volatile bool bleTtsPlaying = false;  // meeting24

static void bleCtrlTick() {
  char line[1536];
  while (blePollCtrl(line, sizeof line)) bleHandleCtrlLine(line);
  // TTS playback when a full stream is ready. Cannot use J_PLAY (needs Wi-Fi / dropped in BT mode).
  const int16_t *pcm = nullptr;
  size_t n = 0;
  if (bleTakeTtsPcm(&pcm, &n) && pcm && n) {
    // meeting24: never free a WAV a previous bletts task is still playing.
    if (bleTtsPlaying) {
      playStop();
      for (int i = 0; i < 100 && bleTtsPlaying; i++) delay(10);
    }
    size_t dataBytes = n * 2;
    uint8_t *wav = (uint8_t *)ps_malloc(44 + dataBytes);
    if (wav) {
      auto put32 = [](uint8_t *p, uint32_t v) { p[0]=v; p[1]=v>>8; p[2]=v>>16; p[3]=v>>24; };
      auto put16 = [](uint8_t *p, uint16_t v) { p[0]=v; p[1]=v>>8; };
      memcpy(wav, "RIFF", 4); put32(wav+4, 36 + dataBytes); memcpy(wav+8, "WAVEfmt ", 8);
      put32(wav+16, 16); put16(wav+20, 1); put16(wav+22, 1); put32(wav+24, 16000);
      put32(wav+28, 32000); put16(wav+32, 2); put16(wav+34, 16);
      memcpy(wav+36, "data", 4); put32(wav+40, dataBytes);
      memcpy(wav+44, pcm, dataBytes);
      free(lastMp3);
      lastMp3 = wav;
      lastMp3Len = 44 + dataBytes;
      if (turn != T_REPLY) setTurn(T_REPLY, "ble tts");
      post(E_SPEAK_START, 0);
      // meeting21: play on a worker task so LVGL/BLE loop stays responsive
      Serial.printf("BLE TTS play start %u ms audio, volume %d%%\n", (unsigned)(n / 16), (int)volumePct);
      bleTtsPlaying = true;
      xTaskCreate([](void *) {
        uint32_t t0 = millis();
        bool ok = playAudio(lastMp3, lastMp3Len);
        // Whole stream is in PSRAM before play starts, so I2S never starves: underruns are 0 by design.
        Serial.printf("BLE TTS playback end ok=%d play_ms=%u underruns=0\n", (int)ok, (unsigned)(millis() - t0));
        bleTtsPlaying = false;
        post(E_SPEAK_END, 0);
        vTaskDelete(nullptr);
      }, "bletts", 8192, nullptr, 4, nullptr);
    }
  }
  if (bleAwaitReply && millis() - bleAwaitSince > 90000UL) {
    bleAwaitReply = false;
    showNotice("No reply yet", 3000, T_IDLE, "ble wait timeout");
  }
}


static void pttDown() {
  // meeting2: while locked, NEVER steal BOOT for meeting - passphrase/pattern unlock first
  // (meeting1 broke hold-BOOT passphrase on the pattern screen when meetingActive was set).
  // meeting8: only Meeting bot steals BOOT for start/stop record.
  if (!lockActive() && meetingUiLive()) {
    touchActivity();
    pttDownMs = millis();
    if (speaking || playActive()) playStop();
    meetingBootToggle();
    return;
  }
  touchActivity();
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
      Serial.printf("pttDown refused: %s (scr=%s)\n", m, scrName(gs));
      if (speaking || playActive()) playStop();
      beep(280, 100);
      netGateProbe(lockActive());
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
  // meeting24: in BT mode BOOT also drops a reply still arriving over BLE and tells the phone to stop sending.
  if (btMode && bleTtsCancel()) {
    bleSendCtrl("{\"t\":\"tts_stop\"}");
    Serial.printf("BLE TTS stopped by BOOT\n");
  }
  // Stop TTS first - old order beep()-then-playStop() blocked on i2sMutex for the whole reply (~60s).
  if (speaking || playActive()) playStop();
  beep(880, 140);  // PTT-down - must hear
  Screen s = uiScreen();
  log_i("pttDown gpio0=%d screen=%s locked=%d", digitalRead(PIN_BOOT), scrName(s), (int)locked);
  // PIN pad: BOOT does nothing, except a passphrase unlock while locked (lock5b).
  if (s == SCR_PIN && !(lockActive() && voiceUnlockAvailable())) return;
  recordingForEnroll = false;
  if (ppEnrollStep && s == SCR_LOCK && !lockActive()) {
    // lock5: one take of the passphrase being set. Never sent to a bot.
    recordingForUnlock = false;
    uiSetLockStatus("Listening...");
    recording = recordStart();
    if (recording) recordingForEnroll = true;
    else uiSetLockStatus("Mic error");
    return;
  }
  ppPending = 0;  // BOOT while confirming = abandon the passphrase change
  recordingForUnlock = lockActive();
  if (recordingForUnlock && localLockConfigured() && !voiceUnlockAvailable()) {
    // PTT gated while locked: no recording, no upload. Draw the pattern (or use PIN).
    recordingForUnlock = false;
    if (s != SCR_PATTERN && s != SCR_PIN) showLockScreen();
    uiSetPatternStatus("Draw pattern to unlock");
    return;
  }
  if (recordingForUnlock && voiceUnlockAvailable() && !secCanAttempt()) {
    // lock5: shared badge lockout also blocks voice tries (no recording, no upload).
    recordingForUnlock = false;
    voiceLockoutMsg();
    return;
  }
  if (recordingForUnlock && voiceCheckUntil && (int32_t)(millis() - voiceCheckUntil) < 0) {
    // lock5b: previous take still being checked - don't queue a second upload.
    recordingForUnlock = false;
    voiceLockMsg("Checking...");
    return;
  }
  if (recordingForUnlock) {
    if (s != SCR_LOCK && s != SCR_PATTERN && s != SCR_PIN) showLockScreen();
    voiceLockMsg("Listening...");
  }
  else {
    if (s != SCR_MAIN) uiShowMain();
    // Remember what to go back to if this press turns out to be a tap / too short.
    resumeTurn = replyOutstanding ? (turn == T_SENDING ? T_SENDING : T_WAITING) : T_IDLE;
    uiSetCaption("");
    setTurn(T_RECORDING, "BOOT down");
  }
  // meeting20: in Bluetooth mode, stream ADPCM to the phone (no Wi-Fi utter).
  if (btMode && !recordingForUnlock && !recordingForEnroll) {
    if (!bleConnected() || !blePhoneOnline()) {
      showNotice(noNetMsg(), 2500, resumeTurn, "ble ptt no phone", MOOD_ERROR);
      return;
    }
    blePttStreamId = (uint16_t)((blePttStreamId + 1) & 0xffff);
    if (!blePttStreamId) blePttStreamId = 1;
    blePttSeq = 0;
    blePttPred = 0;
    blePttIdx = 0;
    blePttStarted = false;
    blePttSamples = 0;
    bleAwaitReply = false;
    {
      char js[128];
      const char *bot = BOTS[botIdx].id;
      const char *lang = sttLang.c_str();
      snprintf(js, sizeof js, "{\"t\":\"ptt_start\",\"bot\":\"%s\",\"lang\":\"%s\",\"stream_id\":%u}",
               bot, lang, (unsigned)blePttStreamId);
      bleSendCtrl(js);
    }
    recording = recordStart(true);  // continuous so we can drain live
    blePttActive = recording;
    if (!recording) {
      log_w("pttDown: BLE recordStart failed");
      showNotice("Mic error", 3000, resumeTurn, "ble recordStart failed");
    } else {
      Serial.printf("BLE PTT start stream=%u bot=%s\n", (unsigned)blePttStreamId, BOTS[botIdx].id);
    }
    return;
  }
  recording = recordStart();
  if (!recording) {
    log_w("pttDown: recordStart failed");
    if (recordingForUnlock) voiceLockMsg("Mic error");
    else showNotice("Mic error", 3000, resumeTurn, "recordStart failed");
  }
}

static void pttUp() {
  touchActivity();
  log_i("pttUp recording=%d blePtt=%d", (int)recording, (int)blePttActive);
  // meeting13: releasing BOOT after the meeting START press used to land here (recording=true),
  // call recordStop() and kill the meeting mic until the first 8 s cut restarted it -> the first
  // chunk was only the ~0.2 s tap and ~8 s of every meeting was lost. The meeting owns the mic.
  if (meetingRec) {
    Serial.println("pttUp ignored (meeting mic)");
    return;
  }
  // meeting20: finish BLE PTT stream
  if (blePttActive) {
    uint32_t pressMs = millis() - pttDownMs;
    blePttPump();  // drain remaining
    recording = false;
    size_t len; uint32_t ms;
    uint8_t *wav = recordStop(&len, &ms, false);
    // Any leftover samples still in the final buffer: encode from WAV PCM if present.
    if (wav && len > 44) {
      size_t nSamp = (len - 44) / 2;
      const int16_t *pcm = (const int16_t *)(wav + 44);
      bool first = !blePttStarted;
      if (first && nSamp) { blePttPred = pcm[0]; blePttIdx = 0; }
      bleSendPcmAdpcm(PG_PTT, blePttStreamId, &blePttSeq, pcm, nSamp,
                      first, true, &blePttPred, &blePttIdx);
      blePttStarted = true;
      blePttSamples += (uint32_t)nSamp;
    } else if (blePttStarted) {
      // Send an empty END frame so the phone finalizes.
      bleSendAudio(PG_PTT, PG_F_END, blePttStreamId, blePttSeq, 0, 0, 0, (const uint8_t *)"", 0);
    }
    if (wav) free(wav);
    uiSetMicLevel(0);
    blePttActive = false;
    if (!blePttStarted || blePttSamples < 16000 / 4) {  // <250 ms
      if (pttViaBoot && pressMs < 400) {
        // quick tap / double-press sleep still works
        if (lastQuickTapMs && millis() - lastQuickTapMs < 800) {
          lastQuickTapMs = 0;
          sleepRequested = true;
        } else lastQuickTapMs = millis();
        setTurn(resumeTurn, "ble quick tap");
      } else {
        showNotice("Too short", 1500, resumeTurn, "ble too short");
      }
      char js[96];
      snprintf(js, sizeof js, "{\"t\":\"ptt_end\",\"stream_id\":%u,\"ms\":0,\"abort\":true}", (unsigned)blePttStreamId);
      bleSendCtrl(js);
      return;
    }
    uint32_t takeMs = blePttSamples * 1000UL / 16000UL;
    char js[128];
    snprintf(js, sizeof js, "{\"t\":\"ptt_end\",\"stream_id\":%u,\"ms\":%u}", (unsigned)blePttStreamId, (unsigned)takeMs);
    bleSendCtrl(js);
    replyOutstanding = true;
    bleAwaitReply = true;
    bleAwaitSince = millis();
    setTurn(T_SENDING, "ble ptt up");
    uiFlush();
    beep(660, 120);
    Serial.printf("BLE PTT end stream=%u samples=%u ms=%u frames_seq=%u\n", (unsigned)blePttStreamId, (unsigned)blePttSamples, (unsigned)takeMs, (unsigned)blePttSeq);
    return;
  }
  if (pttNoNetBlocked) {  // meeting15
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
  uint32_t ms;
  uint8_t *wav = recordStop(&len, &ms);
  uiSetMicLevel(0);
  uint32_t pressMs = millis() - pttDownMs;
  if (recordingForEnroll) {  // lock5
    recordingForEnroll = false;
    if (!wav) { uiSetLockStatus("Too short. Hold BOOT while speaking."); return; }
    uiSetLockStatus("Checking...");
    beep(660, 120);
    enqueue(J_PP_SET, wav, len, ppEnrollStep == 2 ? "2" : "1");
    return;
  }
  Serial.printf("pttUp pressMs=%u wavBytes=%u viaBoot=%d turn=%s resume=%s\n",
                (unsigned)pressMs, (unsigned)(wav ? len : 0), (int)pttViaBoot,
                turnName(turn), turnName(resumeTurn));
  if (!wav && pttViaBoot && pressMs < 400) {
    if (lastQuickTapMs && millis() - lastQuickTapMs < 800) {
      lastQuickTapMs = 0;
      sleepRequested = true;
      Serial.println("BOOT double-press -> sleep");
    } else {
      lastQuickTapMs = millis();
    }
    Serial.println("pttUp path=quick-tap");
    if (!recordingForUnlock) setTurn(resumeTurn, "quick tap");
    else voiceLockMsg("");  // lock5b: clear "Listening..." after a tap
    return;
  }
  if (!wav) {
    Serial.println("pttUp path=too-short");
    if (recordingForUnlock) voiceLockMsg("Too short. Hold BOOT while speaking.");
    else showNotice("Too short", 1500, resumeTurn, "recording too short");
    return;
  }
  log_i("recorded %u ms, %u bytes", ms, len);
  Serial.printf("PTT recorded %u ms %u bytes\n", (unsigned)ms, (unsigned)len);
  if (recordingForUnlock) {
    voiceLockMsg("Checking...");
    beep(660, 120);
    voiceCheckUntil = millis() + 30000;  // cleared by E_UNLOCK / E_FAIL
    if (!voiceCheckUntil) voiceCheckUntil = 1;
    if (btMode && bleConnected() && blePhoneOnline()) {
      // meeting21: stream passphrase audio to phone; phone posts /v1/passphrase/.../unlock
      size_t nSamp = (len > 44) ? (len - 44) / 2 : 0;
      const int16_t *pcm = (const int16_t *)(wav + 44);
      uint16_t sid = (uint16_t)((blePttStreamId + 7) & 0xffff);
      uint16_t seq = 0;
      int32_t pred = nSamp ? pcm[0] : 0;
      int idx = 0;
      bleSendCtrl("{\"t\":\"unlock\",\"method\":\"passphrase\"}");
      bleSendPcmAdpcm(PG_UNLOCK, sid, &seq, pcm, nSamp, true, true, &pred, &idx);
      free(wav);
      Serial.printf("BLE unlock passphrase streamed samples=%u\n", (unsigned)nSamp);
    } else {
      enqueue(J_UNLOCK_WAV, wav, len);
    }
  } else {
    // IMMEDIATE Sending on BOOT release - before beep / enqueue.
    replyOutstanding = true;
    lastPoll = millis();  // defer first poll until upload returns (E_UTTER_OK sets lastPoll=0)
    setTurn(T_SENDING, "BOOT up, wav ready");
    uiFlush();
    beep(660, 120);
    enqueue(J_UTTER, wav, len, BOTS[botIdx].id);
  }
}

// ===================== power =====================

static bool busy() {
  bool netWork = netBusy && !(netConnecting && !replyOutstanding && !meetingTakeLive() && turn == T_IDLE);  // meeting14
  return recording || speaking || netWork || portalActive() || ppEnrollStep != 0 ||  // lock5c
         meetingTakeLive() ||  // meeting12
         turn == T_SENDING || turn == T_WAITING || turn == T_REPLY;
}

static void screenOn() {
  lcdSleep(false);
  lcdBacklight(80);
  screenDim = false;
}
// Light sleep with Wi-Fi off. Wakes on BOOT, touch, or pick-up (IMU polled on a timer:
// the QMI8658 INT pins are not wired to the ESP32 on this board).

static void bootPinArm();

static void sleepUntilWake() {
  log_i("sleep");
  lcdBacklight(0);
  lcdSleep(true);
  if (btMode) {
    // meeting22: screen off only. Do not btModeLeave / wifiOff / light-sleep:
    // those deinit NimBLE and (in a BT boot session) restart into Wi-Fi, which
    // is why the phone lost the badge ~100 s after connect.
    Serial.printf("BT mode: screen off, BLE stays up\n");
    imuPickupDetected();
    uint32_t imuMs = millis();
    const char *wakeWhy = "BOOT/touch/motion";
    for (;;) {
      bleLoop();  // meeting25: heartbeat + adv duty cycle keep running with the screen off
      if (btMode) {
        blePttPump();
        bleMeetPump();
        bleCtrlTick();
      }
      // meeting25: drain the UI event queue; post() blocks forever on a full queue, which froze
      // the badge with the screen off (a power cycle then boots Wi-Fi).
      Ev ev;
      while (xQueueReceive(evQ, &ev, 0) == pdTRUE) handleEvent(ev);
      if (speaking || bleTtsPlaying || turn == T_SENDING || turn == T_WAITING || turn == T_REPLY) {
        wakeWhy = "reply/playback";
        break;
      }
      if (digitalRead(PIN_BOOT) == LOW) break;
      if (digitalRead(PIN_TP_INT) == LOW) break;
      if (millis() - imuMs >= 200) {
        imuMs = millis();
        if (imuPickupDetected()) break;
      }
      lv_timer_handler();
      delay(20);
    }
    Serial.printf("BT mode: screen on (%s)\n", wakeWhy);
    bootPinArm();
    screenOn();
    lv_disp_trig_activity(nullptr);
    touchActivity();
    return;
  }
  wifiOff();
  Serial.flush();
  gpio_wakeup_enable((gpio_num_t)PIN_BOOT, GPIO_INTR_LOW_LEVEL);
  gpio_wakeup_enable((gpio_num_t)PIN_TP_INT, GPIO_INTR_LOW_LEVEL);
  esp_sleep_enable_gpio_wakeup();
  imuPickupDetected();  // prime baseline
  bool byButton = false;
  for (;;) {
    esp_sleep_enable_timer_wakeup(300 * 1000);
    esp_light_sleep_start();
    if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_GPIO) { byButton = digitalRead(PIN_BOOT) == LOW; break; }
    if (imuPickupDetected()) break;
  }
  gpio_wakeup_disable((gpio_num_t)PIN_BOOT);
  gpio_wakeup_disable((gpio_num_t)PIN_TP_INT);
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
  log_i("wake (%s)", byButton ? "button" : "touch/motion");
  bootPinArm();  // re-arm after sleep
  Serial.printf("BOOT re-armed after wake\n");
  ppEnrollStep = 0;  // lock5: a half-done passphrase setup does not survive sleep
  ppPending = 0;
  applyLockPolicy();
  screenOn();
  lv_disp_trig_activity(nullptr);
  showHome();
  if (watchOnWake && !byButton && !lockActive()) uiStartClockWelcome();
  touchActivity();
  netNextJoinMs = 0;  // meeting14
  netConnectFails = 0;
  enqueue(J_LOCK_STATE);  // also reconnects Wi-Fi in the background
  pollQueued = true;
  enqueue(J_POLL);
  meetingSyncToBot("wake");  // meeting17
}

static void powerLoop() {
  uint32_t idle = min((uint32_t)lv_disp_get_inactive_time(nullptr), (uint32_t)(millis() - lastActivity));
  if (idle < SCREEN_DIM_MS) {
    if (screenDim) { lcdBacklight(80); screenDim = false; }
    return;
  }
  if (!screenDim) { lcdBacklight(15); screenDim = true; }
  if (idle >= SCREEN_OFF_MS && !busy()) sleepUntilWake();
}

// ===================== setup / loop =====================

static volatile uint32_t bootIrqCount = 0;

static volatile int bootIrqLevel = 1;

static volatile bool bootIsrDown = false;  // latched from ISR (GPIO0 active-low)

static void IRAM_ATTR bootIsr();

static void bootPinArm() {
  gpio_reset_pin((gpio_num_t)PIN_BOOT);
  pinMode(PIN_BOOT, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_BOOT), bootIsr, CHANGE);
}

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.printf("\npocket-grok %s  device=%s\n", POCKET_GROK_VERSION, DEVICE_ID);
  bootResetReason = (int)esp_reset_reason();
  btBootSession = btInUse();  // meeting19: decided before setup by initArduino (mem release)
  // meeting25: keep the BT flag for the whole BT session; only Settings "leave Bluetooth mode"
  // (btModeLeave) clears it. Unexpected resets count toward the crash-loop guard.
  if (btBootSession) {
    if (btBootMagic != BT_BOOT_MAGIC) {  // meeting25b: power-on boot from NVS -> arm RTC, fresh counter
      btBootMagic = BT_BOOT_MAGIC;
      btCrashRuns = 0;
    } else if (btUnexpectedReset((esp_reset_reason_t)bootResetReason)) {
      btCrashRuns++;
    }
  } else {
    btBootMagic = 0;
    if (btCrashLoopFallback) {  // meeting25b: no brick loop - forget Bluetooth mode
      Serial.println("BT crash loop (3 unexpected resets) -> Wi-Fi, clearing cfg/bt_mode");
      btNvsSet(false);
    }
  }
  Serial.printf("boot mode: %s\n", btBootSession ? "BLUETOOTH (BT controller RAM kept)" : "Wi-Fi (BT controller RAM released)");
  Serial.printf("reset reason=%d (1=pwr 3=sw 4=panic 5=intwdt 6=taskwdt 7=wdt 9=brownout) btCrashRuns=%u\n",
                bootResetReason, btBootSession ? (unsigned)btCrashRuns : 0u);
#if SCREEN_AB_TEST
  Serial.println("SCREEN_AB_TEST build - bypassing normal UI");
  screenAbTestRun();  // never returns
#endif
  setenv("TZ", POCKET_TZ, 1);
  tzset();
  bootPinArm();
  Serial.printf("BOOT pin=GPIO%d armed (pre-init)\n", PIN_BOOT);
  log_i("BOOT pin=GPIO%d pullup, irq attached", PIN_BOOT);
  i2cInit();
  rtcInit();
  systemTimeFromRtc();
  bool lcdOk = lcdInit();
  if (lcdOk) lcdMode9Smoke(0);  // no-op / non-blocking â€" never stall BOOT
  touchInit();
  imuInit();
  bool audioOk = audioInit();
  if (audioOk) audioBootChirp();
  bootPinArm();  // re-arm after peripheral init
  bootIrqCount = 0;
  bootIsrDown = false;
  Serial.printf("BOOT re-armed after peripherals gpio=%d\n", digitalRead(PIN_BOOT));
  log_i("lcd=%d audio=%d psram=%u", lcdOk, audioOk, ESP.getPsramSize());
  loadSettings();
  audioSetVolume(volumePct);
  jobQ = xQueueCreate(16, sizeof(Job));  // meeting12: room for buffered meeting chunks + retries
  evQ = xQueueCreate(16, sizeof(Ev));
  xTaskCreatePinnedToCore(netTask, "net", 12288, nullptr, 3, nullptr, 0);
  uiInit(onUi);
  uiSetBot(botIdx);
  if (isMeetingBotSelected()) {
    meetingMode = true;
    meetingPaintStandby();
  }
  BatteryInfo bi = batteryRead();
  uiSetBattery(bi.ok ? bi.soc : -1, bi.milliamps > 0);
  lcdBacklight(80);
  lastActivity = millis();
  refreshPatternFlag();
  applyLockPolicy();  // first use of day / long idle -> passphrase / pattern
  if (wifiSavedCount() == 0) {
    startPortal();  // first boot: Wi-Fi setup screen
  } else {
    showHome();
    {
      const char *why = bootResetReason == ESP_RST_PANIC ? "Restarted: crash"
                      : bootResetReason == ESP_RST_BROWNOUT ? "Restarted: low power"
                      : (bootResetReason == ESP_RST_INT_WDT || bootResetReason == ESP_RST_TASK_WDT || bootResetReason == ESP_RST_WDT) ? "Restarted: watchdog"
                      : nullptr;
      if (why) showNotice(why, 5000, T_IDLE, "boot after abnormal reset");
      else if (watchOnWake && !lockActive()) uiStartClockWelcome();
    }
    if (!btBootSession) {  // meeting25: BT boot = no Wi-Fi join (it could time out BT entry)
      Serial.println("wifi: background join (non-blocking, immediate)");
      enqueue(J_LOCK_STATE);  // IPv4/TLS ready sooner; LCD already up - no deferred bootstrap
    }
    }
  meetingSyncToBot("boot");  // meeting17: after lock policy + home screen
  // meeting18: no BLE at boot (Wi-Fi mode default, no NimBLE heap). Settings -> Bluetooth mode.
  Serial.printf("BOOT HEAP after setup: internal free=%u largest=%u min=%u psram=%u (%s boot)\n",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), btBootSession ? "Bluetooth" : "Wi-Fi");
  if (btBootSession) {
    // meeting19: user asked for Bluetooth mode before the restart (unlocked then). Queued Wi-Fi
    // jobs are dropped while btMode; btModeTick turns Wi-Fi off and starts NimBLE.
    btMode = true;
    btPhase = BT_ENTER_WAIT;
    btPhaseMs = millis();
    showNotice("Starting Bluetooth...", 30000, T_IDLE, "bt boot", MOOD_WORK);
  }
}

static void IRAM_ATTR bootIsr() {
  int lvl = gpio_get_level((gpio_num_t)PIN_BOOT);
  bootIrqLevel = lvl;
  bootIsrDown = (lvl == 0);
  bootIrqCount++;
}

void loop() {
  // BOOT button (active low) with simple debounce â€" poll + ISR count
  static bool held = false;
  static uint32_t edge = 0;
  static uint32_t seenIrq = 0;
  static uint32_t lastHb = 0;
  static uint32_t lastLoop = 0;
  uint32_t now = millis();
  uint32_t loopDt = lastLoop ? (now - lastLoop) : 0;
  lastLoop = now;
  // Prefer raw gpio_get_level; OR with ISR latch so a short press is not missed between polls.
  bool pinDown = gpio_get_level((gpio_num_t)PIN_BOOT) == 0;
  if (!pinDown) bootIsrDown = false;  // release clears latch
  bool down = pinDown || bootIsrDown;
  uint32_t irqs = bootIrqCount;
  if (irqs != seenIrq) {
    log_i("BOOT irq n=%u level=%d poll=%d latch=%d", (unsigned)irqs, bootIrqLevel, (int)pinDown, (int)bootIsrDown);
    Serial.printf("BOOT irq n=%u level=%d poll=%d latch=%d\n", (unsigned)irqs, bootIrqLevel, (int)pinDown, (int)bootIsrDown);
    seenIrq = irqs;
  }
  if (down != held && now - edge > 20) {
    edge = now;
    held = down;
    log_i("BOOT edge %s", down ? "DOWN" : "UP");
    Serial.printf("BOOT edge %s irqs=%u gpio=%d\n", down ? "DOWN" : "UP", (unsigned)bootIrqCount, (int)pinDown);
    if (down) { pttViaBoot = true; pttDown(); } else pttUp();
  }
  // Touch: UI only (swipe/settings/volume). PTT is BOOT button only - no touch-to-talk.
  {
    static uint32_t touchDownMs = 0;
    static uint32_t touchSeenMs = 0;
    static int16_t lastTouchY = 0;
    int16_t tx, ty;
    bool touching = touchRead(&tx, &ty);
    if (touching) lastTouchY = ty;
    Screen sc = uiScreen();
    bool talkScreen = (sc == SCR_MAIN || sc == SCR_LOCK || sc == SCR_WATCH);
    if (touching) touchSeenMs = now;
    else if (touchDownMs && now - touchSeenMs > 50) touchDownMs = 0;
    if (touching && touchDownMs == 0) touchDownMs = now;
    if (!touching && touchDownMs && !recording && !held && talkScreen) {
      uint32_t dur = now - touchDownMs;
      if (dur >= 40 && dur < 300 && lastTouchY < 56) {
        volumePct = volumePct >= 100 ? 20 : volumePct + 10;
        audioSetVolume(volumePct);
        saveSettings();
        uiShowVolume(volumePct);
        beep(700, 70);
        Serial.printf("volume -> %d%% (tap top)\n", volumePct);
      }
      touchDownMs = 0;
    }
  }
  if (recording) {
    uiSetMicLevel(recordLevel());
    if (meetingRec) {
      // meeting12: continuous capture never stops by itself; if the task ended, flush + reopen.
      if (!recordActive() && meetingActive) {
        Serial.println("meeting mic task ended -> flush + reopen");
        meetingFinishChunk();
      }
    } else if (!recordActive()) {
      pttUp();  // hit MAX_RECORD_SEC
    }
  }
  meetingTick();
  btModeTick();  // meeting18
  if (btBootSession && btCrashRuns && now > 120000) btCrashRuns = 0;  // meeting25: stable again
  bleLoop();     // meeting17/20: heartbeat + adv duty cycle (no-op unless Bluetooth mode)
  if (btMode) {
    blePttPump();
    bleMeetPump();
    bleCtrlTick();
  }
  Ev e;
  while (xQueueReceive(evQ, &e, 0) == pdTRUE) handleEvent(e);
  if (sleepRequested && !recording && !meetingTakeLive()) {
    sleepRequested = false;
    if (speaking || playActive()) playStop();
    sleepUntilWake();
  }
  if (portalActive()) {
    portalLoop();
    if (portalGotNewNetwork()) {
      uiSetWifiStatus("Saved. Connecting...");
      enqueue(J_LOCK_STATE);  // net task joins the new network
    }
  }
  // Mailbox polling while awake and unlocked (Wi-Fi is off during sleep).
  // meeting12: probe every 2 s until the link is verified, so the icon turns green quickly.
  uint32_t pollEvery = replyOutstanding ? 1000u : ((wifiUp() && !netVerified) ? 2000u : (uint32_t)MAILBOX_POLL_MS);
  // meeting13: a poll is a full TLS handshake on the one net task; during a take they competed with
  // chunk uploads (and could prefetch/play TTS there). Uplink first.
  if (meetingTakeLive() || meetingPendingUploads > 0) pollEvery = 20000u;
  // meeting16: no mailbox poll at all while this take has chunks queued/in flight or is draining after
  // stop (each poll is a full TLS handshake ahead of the next chunk). MEET_ENDED enqueues one poll.
  bool meetUplinkBusy = meetingTakeLive() && (meetingPendingUploads > 0 || meetingStopping);
  bool joinPaused = !wifiUp() && netNextJoinMs && (int32_t)(now - netNextJoinMs) < 0;  // meeting14
  if (!btMode && !locked && !pollQueued && !portalActive() && !joinPaused && !meetUplinkBusy && now - lastPoll >= pollEvery) {
    lastPoll = now;
    pollQueued = true;
    enqueue(J_POLL);
  }
  turnLoop();
  if (now - lastBattery > 30000) {
    lastBattery = now;
    BatteryInfo bi = batteryRead();
    uiSetBattery(bi.ok ? bi.soc : -1, bi.milliamps > 0);
  }
  if (now - lastHb >= 2000) {
    lastHb = now;
    log_i("hb gpio0=%d screen=%s locked=%d loopDt=%ums irqs=%u",
          digitalRead(PIN_BOOT), scrName(uiScreen()), (int)locked, (unsigned)loopDt, (unsigned)bootIrqCount);
    Serial.printf("hb gpio0=%d scr=%s locked=%d loopDt=%ums irqs=%u (PTT=BOOT key/GPIO0 only; not PWR)\n",
          gpio_get_level((gpio_num_t)PIN_BOOT), scrName(uiScreen()), (int)locked, (unsigned)loopDt, (unsigned)bootIrqCount);
  }
  updateLinkUi();
  uiLoop();
  powerLoop();
  delay(5);
}
