#include "net.h"
#include "config.h"
#include "hal.h"
#include "ca_bundle.h"
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <esp_sntp.h>
#include <esp_system.h>

// ===================== saved networks =====================
static Preferences prefs;

int wifiSavedCount() {
  prefs.begin("wifi", true);
  int n = prefs.getInt("n", 0);
  prefs.end();
  return n;
}

SavedNet wifiSaved(int i) {
  SavedNet s;
  prefs.begin("wifi", true);
  s.ssid = prefs.getString(("s" + String(i)).c_str(), "");
  s.pass = prefs.getString(("p" + String(i)).c_str(), "");
  prefs.end();
  return s;
}

static void writeAll(const std::vector<SavedNet> &v) {
  prefs.begin("wifi", false);
  prefs.clear();
  prefs.putInt("n", v.size());
  for (size_t i = 0; i < v.size(); i++) {
    prefs.putString(("s" + String(i)).c_str(), v[i].ssid);
    prefs.putString(("p" + String(i)).c_str(), v[i].pass);
  }
  prefs.end();
}

static std::vector<SavedNet> readAll() {
  std::vector<SavedNet> v;
  int n = wifiSavedCount();
  for (int i = 0; i < n; i++) v.push_back(wifiSaved(i));
  return v;
}

bool wifiSave(const String &ssid, const String &pass) {
  if (ssid.isEmpty() || ssid.length() > 32 || pass.length() > 63) return false;
  auto v = readAll();
  v.erase(std::remove_if(v.begin(), v.end(), [&](const SavedNet &s) { return s.ssid == ssid; }), v.end());
  v.insert(v.begin(), SavedNet{ssid, pass});
  if (v.size() > MAX_SAVED_NETWORKS) v.resize(MAX_SAVED_NETWORKS);
  writeAll(v);
  return true;
}

void wifiForget(const String &ssid) {
  auto v = readAll();
  v.erase(std::remove_if(v.begin(), v.end(), [&](const SavedNet &s) { return s.ssid == ssid; }), v.end());
  writeAll(v);
}

bool wifiUp() { return WiFi.status() == WL_CONNECTED; }

void wifiOff() {
  if (portalActive()) return;
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
}

bool wifiConnect(uint32_t timeoutMs) {
  if (wifiUp()) return true;
  auto saved = readAll();
  if (saved.empty()) return false;
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(true);  // modem sleep between packets
  int n = WiFi.scanNetworks(false, false, false, 120);
  // Choose the saved network with the best RSSI.
  int best = -1, bestRssi = -1000;
  for (int i = 0; i < n; i++) {
    for (size_t k = 0; k < saved.size(); k++) {
      if (WiFi.SSID(i) == saved[k].ssid && WiFi.RSSI(i) > bestRssi) { best = k; bestRssi = WiFi.RSSI(i); }
    }
  }
  WiFi.scanDelete();
  if (best < 0) {
    log_w("no saved network in range");
    return false;
  }
  log_i("joining %s (%d dBm)", saved[best].ssid.c_str(), bestRssi);
  WiFi.begin(saved[best].ssid.c_str(), saved[best].pass.c_str());
  uint32_t t0 = millis();
  while (!wifiUp() && millis() - t0 < timeoutMs) delay(100);
  if (wifiUp()) timeSyncStart();
  return wifiUp();
}

// ===================== captive portal =====================
static WebServer *web = nullptr;
static DNSServer *dns = nullptr;
static bool newNet = false;
static String scanOptions;

static String htmlEscape(const String &s) {
  String o;
  for (char c : s) {
    if (c == '<') o += "&lt;"; else if (c == '>') o += "&gt;"; else if (c == '&') o += "&amp;";
    else if (c == '"') o += "&quot;"; else o += c;
  }
  return o;
}

static void scanForPortal() {
  int n = WiFi.scanNetworks(false, false, false, 150);
  scanOptions = "";
  for (int i = 0; i < n && i < 20; i++) {
    String s = htmlEscape(WiFi.SSID(i));
    if (s.isEmpty()) continue;
    scanOptions += "<option value=\"" + s + "\">" + s + " (" + String(WiFi.RSSI(i)) + " dBm)</option>";
  }
  WiFi.scanDelete();
}

static const char PAGE_HEAD[] PROGMEM =
    "<!doctype html><html><head><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1'>"
    "<meta http-equiv='Cache-Control' content='no-cache'>"
    "<title>Pocket Grok Wi-Fi</title><style>"
    "*{box-sizing:border-box}body{font-family:system-ui,-apple-system,sans-serif;background:#0b0e16;color:#f0f2fa;"
    "max-width:440px;margin:0 auto;padding:20px 16px 40px}h1{font-size:1.35rem;margin:0 0 4px}"
    "p.sub{color:#8c92aa;margin:0 0 18px;font-size:.95rem}"
    "label{display:block;margin:14px 0 6px;color:#c5c9da;font-size:.85rem}"
    "input,select,button{width:100%;padding:12px 14px;border-radius:12px;border:0;font-size:16px;"
    "background:#1a1e2a;color:#f0f2fa}"
    "button{background:#1884fc;color:#fff;font-weight:600;margin-top:14px;cursor:pointer}"
    "button.sec{background:#262a3a;margin-top:8px}button.f{background:#fc2c3e;width:auto;padding:8px 12px;margin:0}"
    ".card{background:#121622;border-radius:16px;padding:16px;margin:14px 0}"
    "ul{list-style:none;padding:0;margin:0}li{display:flex;align-items:center;justify-content:space-between;"
    "gap:10px;padding:10px 0;border-bottom:1px solid #1e2433}li:last-child{border:0}"
    ".ssid{font-weight:600}.hint{color:#8c92aa;font-size:.8rem;margin-top:10px}"
    "</style></head><body><h1>Pocket Grok</h1><p class=sub>Choose a Wi-Fi network to save. "
    "The device keeps several networks and joins whichever is in range.</p>";

static String captiveJumpHtml() {
  return String(FPSTR(PAGE_HEAD)) +
         "<div class=card><p>Open Wi-Fi setup</p>"
         "<p class=hint>If this page did not open automatically, go to "
         "<a href='http://192.168.4.1/' style='color:#5ab0ff'>http://192.168.4.1/</a></p>"
         "<a href='http://192.168.4.1/'><button type=button>Continue</button></a></div>"
         "<script>location.replace('http://192.168.4.1/');</script></body></html>";
}

static void handleRoot() {
  String h = FPSTR(PAGE_HEAD);
  h += "<div class=card><form method=post action=/save>"
       "<label>Nearby networks</label><select name=ssid>" + scanOptions + "</select>"
       "<label>Or type a hidden network name</label>"
       "<input name=hidden maxlength=32 placeholder='SSID' autocomplete=off>"
       "<label>Password</label>"
       "<input name=pass type=password maxlength=63 placeholder='Wi-Fi password' autocomplete=current-password>"
       "<button type=submit>Save and connect</button></form>"
       "<form method=post action=/rescan><button class=sec type=submit>Rescan networks</button></form></div>";
  h += "<div class=card><h1 style='font-size:1.05rem;margin-bottom:8px'>Saved networks</h1><ul>";
  auto v = readAll();
  for (auto &s : v) {
    String e = htmlEscape(s.ssid);
    h += "<li><span class=ssid>" + e + "</span>"
         "<form method=post action=/forget style='margin:0'><input type=hidden name=ssid value=\"" + e +
         "\"><button class=f type=submit>Forget</button></form></li>";
  }
  if (v.empty()) h += "<li><span class=hint>None yet — save one above</span></li>";
  h += "</ul><p class=hint>Up to " + String(MAX_SAVED_NETWORKS) +
       " networks stored on device (NVS). Auto-joins the strongest saved SSID in range.</p></div></body></html>";
  web->send(200, "text/html", h);
}

static void handleSave() {
  String ssid = web->arg("hidden");
  if (ssid.isEmpty()) ssid = web->arg("ssid");
  if (wifiSave(ssid, web->arg("pass"))) {
    newNet = true;
    web->send(200, "text/html",
              String(FPSTR(PAGE_HEAD)) + "<div class=card><p>Saved <b>" + htmlEscape(ssid) +
                  "</b>.</p><p class=hint>The device will try to join it now. You can leave this hotspot.</p>"
                  "</div></body></html>");
  } else {
    web->send(400, "text/html",
              String(FPSTR(PAGE_HEAD)) + "<div class=card><p>Could not save — check the network name and password."
              "</p><a href=/><button type=button>Back</button></a></div></body></html>");
  }
}

static void redirectRoot() {
  web->sendHeader("Location", "http://192.168.4.1/", true);
  web->send(302, "text/plain", "");
}

// Captive-portal probes: return content that forces OS login / opens our page (not a clean 204).
static void handleCaptiveProbe() {
  web->send(200, "text/html", captiveJumpHtml());
}

void portalStart(String &apName, String &apPass) {
  if (web) portalStop();
  uint8_t mac[6];
  WiFi.macAddress(mac);
  apName = String(SETUP_AP_PREFIX) + String(mac[4], HEX) + String(mac[5], HEX);
  apName.toUpperCase();
  apName.replace("POCKETGROK", "PocketGrok");
  // Runtime-random 8-digit WPA2 password (shown on the Wi-Fi screen / QR).
  char passBuf[9];
  snprintf(passBuf, sizeof passBuf, "%08u", (unsigned)(esp_random() % 100000000u));
  apPass = passBuf;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(apName.c_str(), apPass.c_str());
  log_i("setup AP %s pass %s", apName.c_str(), apPass.c_str());
  delay(100);
  scanForPortal();
  dns = new DNSServer();
  dns->start(53, "*", WiFi.softAPIP());
  web = new WebServer(80);
  web->on("/", HTTP_GET, handleRoot);
  web->on("/save", HTTP_POST, handleSave);
  web->on("/rescan", HTTP_POST, []() { scanForPortal(); redirectRoot(); });
  web->on("/forget", HTTP_POST, []() { wifiForget(web->arg("ssid")); redirectRoot(); });
  // OS captive detection — do NOT answer with empty 204 (that means "internet ok").
  web->on("/generate_204", HTTP_GET, handleCaptiveProbe);
  web->on("/gen_204", HTTP_GET, handleCaptiveProbe);
  web->on("/hotspot-detect.html", HTTP_GET, handleCaptiveProbe);
  web->on("/library/test/success.html", HTTP_GET, handleCaptiveProbe);
  web->on("/connecttest.txt", HTTP_GET, []() { web->send(200, "text/plain", "PocketGrokCaptive"); });
  web->on("/ncsi.txt", HTTP_GET, []() { web->send(200, "text/plain", "PocketGrokCaptive"); });
  web->on("/canonical.html", HTTP_GET, handleCaptiveProbe);
  web->on("/success.txt", HTTP_GET, []() { web->send(200, "text/plain", "PocketGrokCaptive"); });
  web->onNotFound(handleCaptiveProbe);
  web->begin();
  newNet = false;
}

void portalLoop() {
  if (!web) return;
  dns->processNextRequest();
  web->handleClient();
}

void portalStop() {
  if (web) { web->stop(); delete web; web = nullptr; }
  if (dns) { dns->stop(); delete dns; dns = nullptr; }
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
}

bool portalActive() { return web != nullptr; }
bool portalGotNewNetwork() { bool r = newNet; newNet = false; return r; }

// ===================== HTTPS API =====================
static void addAuth(HTTPClient &http) {
  http.addHeader("Authorization", String("Bearer ") + DEVICE_TOKEN);
  http.addHeader("X-Device-Id", DEVICE_ID);
}


static void wifiRadioAwake(bool on) {
  // Modem sleep is fine idle, but TLS/WAV uploads die with -1/-3 if the radio naps mid-handshake.
  WiFi.setSleep(!on);
}

static bool beginSecure(HTTPClient &http, WiFiClientSecure &client, const String &path) {
  client.setCACert(WORKER_ROOT_CAS);  // pinned roots; no setInsecure()
  client.setHandshakeTimeout(8);
  // Worker may return absolute audio_url; do not prepend base twice.
  String url = path;
  if (!path.startsWith("http://") && !path.startsWith("https://")) url = String(WORKER_BASE_URL) + path;
  return http.begin(client, url);
}

ApiResult apiPostWav(const char *path, const uint8_t *wav, size_t len, const String &bot, const String &lang) {
  ApiResult r;
  wifiRadioAwake(true);
  WiFiClientSecure client;
  HTTPClient http;
  String p = path;
  if (lang.length() && lang != "auto") p += "?lang=" + lang;
  if (!beginSecure(http, client, p)) {
    Serial.printf("apiPostWav begin fail path=%.60s\n", p.c_str());
    r.status = -4;  // treat as not connected (distinct from refused -1 after connect attempt)
    wifiRadioAwake(false);
    return r;
  }
  addAuth(http);
  http.addHeader("Content-Type", "audio/wav");
  if (bot.length()) http.addHeader("X-Bot", bot);
  http.addHeader("X-Owner-Name", OWNER_FIRST_NAME);  // bots may address user in TTS/text
  http.setTimeout(60000);
  r.status = http.POST(const_cast<uint8_t *>(wav), len);
  // -3 = HTTPC_ERROR_SEND_PAYLOAD_FAILED (WiFi/TLS drop mid-WAV). One quick retry.
  if (r.status == -3 || r.status == -5 || r.status == -1) {
    Serial.printf("apiPostWav retry after %d\n", r.status);
    http.end();
    delay(200);
    if (!wifiUp()) wifiConnect(8000);
    wifiRadioAwake(true);
    if (!beginSecure(http, client, p)) {
      Serial.printf("apiPostWav retry begin fail\n");
      r.status = -4;
      wifiRadioAwake(false);
      return r;
    }
    addAuth(http);
    http.addHeader("Content-Type", "audio/wav");
    if (bot.length()) http.addHeader("X-Bot", bot);
    http.addHeader("X-Owner-Name", OWNER_FIRST_NAME);
    http.setTimeout(60000);
    r.status = http.POST(const_cast<uint8_t *>(wav), len);
  }
  if (r.status > 0) r.body = http.getString();
  http.end();
  wifiRadioAwake(false);
  return r;
}

ApiResult apiPostJson(const char *path, const String &json) {
  ApiResult r;
  wifiRadioAwake(true);
  WiFiClientSecure client;
  HTTPClient http;
  if (!beginSecure(http, client, path)) { r.status = -4; wifiRadioAwake(false); return r; }
  addAuth(http);
  http.addHeader("Content-Type", "application/json");
  http.setTimeout(20000);
  r.status = http.POST(json);
  if (r.status > 0) r.body = http.getString();
  http.end();
  wifiRadioAwake(false);
  return r;
}

ApiResult apiGet(const String &path) {
  ApiResult r;
  wifiRadioAwake(true);
  WiFiClientSecure client;
  HTTPClient http;
  if (!beginSecure(http, client, path)) { r.status = -4; wifiRadioAwake(false); return r; }
  addAuth(http);
  http.setTimeout(20000);
  r.status = http.GET();
  if (r.status > 0) r.body = http.getString();
  http.end();
  wifiRadioAwake(false);
  return r;
}

uint8_t *apiDownload(const String &path, size_t *len, size_t maxLen) {
  *len = 0;
  wifiRadioAwake(true);
  WiFiClientSecure client;
  HTTPClient http;
  if (!beginSecure(http, client, path)) { wifiRadioAwake(false); return nullptr; }
  addAuth(http);
  http.setTimeout(45000);
  int code = http.GET();
  if (code != 200) { Serial.printf("apiDownload HTTP %d url=%.80s\n", code, path.c_str()); http.end(); wifiRadioAwake(false); return nullptr; }
  int total = http.getSize();  // -1 when chunked
  size_t cap = total > 0 ? (size_t)total : 256 * 1024;
  if (cap > maxLen) cap = maxLen;
  uint8_t *buf = (uint8_t *)ps_malloc(cap);
  WiFiClient *s = http.getStreamPtr();
  size_t n = 0;
  uint32_t last = millis();
  while (buf && (http.connected() || s->available()) && (total < 0 || n < (size_t)total) && millis() - last < 10000) {
    int a = s->available();
    if (a <= 0) { delay(5); continue; }
    if (n + a > cap) {
      if (cap >= maxLen) break;
      size_t ncap = min(maxLen, cap * 2);
      uint8_t *nb = (uint8_t *)ps_realloc(buf, ncap);
      if (!nb) break;
      buf = nb; cap = ncap;
    }
    n += s->readBytes(buf + n, min((size_t)a, cap - n));
    last = millis();
  }
  http.end();
  wifiRadioAwake(false);
  *len = n;
  if (!n) { free(buf); return nullptr; }
  return buf;
}

// ===================== time =====================
static void onTimeSync(struct timeval *) {
  time_t now = time(nullptr);
  struct tm utc;
  gmtime_r(&now, &utc);
  rtcWrite(&utc);  // RTC keeps UTC
  log_i("time synced, RTC updated");
}

void timeSyncStart() {
  sntp_set_time_sync_notification_cb(onTimeSync);
  configTzTime(POCKET_TZ, "pool.ntp.org", "time.cloudflare.com");
}
