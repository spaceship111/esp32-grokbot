from pathlib import Path
p = Path(__file__).resolve().parent.parent / "src" / "net.cpp"
text = p.read_text(encoding="utf-8")
old = """ApiResult apiPostWav(const char *path, const uint8_t *wav, size_t len, const String &bot, const String &lang) {
  ApiResult r;
  WiFiClientSecure client;
  HTTPClient http;
  String p = path;
  if (lang.length() && lang != \"auto\") p += \"?lang=\" + lang;
  wifiRadioForUpload(true);
  if (!beginSecure(http, client, p)) { wifiRadioForUpload(false); return r; }
  addAuth(http);
  http.addHeader(\"Content-Type\", \"audio/wav\");
  if (bot.length()) http.addHeader(\"X-Bot\", bot);
  http.addHeader(\"X-Owner-Name\", OWNER_FIRST_NAME);  // bots may address user in TTS/text
  http.setTimeout(60000);
  r.status = http.POST(const_cast<uint8_t *>(wav), len);
  // -3 = HTTPC_ERROR_SEND_PAYLOAD_FAILED (WiFi/TLS drop mid-WAV). Retry with radio awake.
  if (r.status == -3 || r.status == -5 || r.status == -1 || r.status == -11) {
    Serial.printf(\"apiPostWav retry after %d\\n\", r.status);
    http.end();
    delay(400);
    if (!wifiUp()) wifiConnect(8000);
    wifiRadioForUpload(true);
    if (!beginSecure(http, client, p)) { wifiRadioForUpload(false); return r; }
    addAuth(http);
    http.addHeader(\"Content-Type\", \"audio/wav\");
    if (bot.length()) http.addHeader(\"X-Bot\", bot);
    http.addHeader(\"X-Owner-Name\", OWNER_FIRST_NAME);
    http.setTimeout(60000);
    r.status = http.POST(const_cast<uint8_t *>(wav), len);
  }
  if (r.status > 0) r.body = http.getString();
  http.end();
  wifiRadioForUpload(false);
  return r;
}"""
new = """ApiResult apiPostWav(const char *path, const uint8_t *wav, size_t len, const String &bot, const String &lang) {
  ApiResult r;
  WiFiClientSecure client;
  HTTPClient http;
  String p = path;
  if (lang.length() && lang != \"auto\") p += \"?lang=\" + lang;
  wifiRadioForUpload(true);
  // Associated != routable: no IP often surfaces as HTTPClient -1 (connection refused).
  if (!wifiUp() || WiFi.localIP() == IPAddress((uint32_t)0)) {
    Serial.printf(\"apiPostWav wifi not ready sta=%d ip=%s - reconnect\\n\",
                  (int)WiFi.status(), WiFi.localIP().toString().c_str());
    wifiConnect(10000);
    wifiRadioForUpload(true);
  }
  if (!beginSecure(http, client, p)) {
    Serial.printf(\"apiPostWav begin fail heap=%u\\n\", (unsigned)ESP.getFreeHeap());
    r.status = -4;  // not connected / begin failed (was ambiguous default -1)
    wifiRadioForUpload(false);
    return r;
  }
  addAuth(http);
  http.addHeader(\"Content-Type\", \"audio/wav\");
  if (bot.length()) http.addHeader(\"X-Bot\", bot);
  http.addHeader(\"X-Owner-Name\", OWNER_FIRST_NAME);  // bots may address user in TTS/text
  http.setTimeout(60000);
  r.status = http.POST(const_cast<uint8_t *>(wav), len);
  // -3 TLS drop / -1 refused / -11 timeout: hard Wi-Fi bounce then one retry.
  if (r.status == -3 || r.status == -5 || r.status == -1 || r.status == -11) {
    Serial.printf(\"apiPostWav retry after %d sta=%d ip=%s rssi=%d heap=%u\\n\",
                  r.status, (int)WiFi.status(), WiFi.localIP().toString().c_str(),
                  WiFi.RSSI(), (unsigned)ESP.getFreeHeap());
    http.end();
    delay(200);
    // Hard bounce: green-link association can linger while TCP/DNS is dead.
    WiFi.disconnect(false);
    delay(200);
    wifiConnect(12000);
    wifiRadioForUpload(true);
    if (!beginSecure(http, client, p)) {
      Serial.printf(\"apiPostWav retry begin fail\\n\");
      r.status = -4;
      wifiRadioForUpload(false);
      return r;
    }
    addAuth(http);
    http.addHeader(\"Content-Type\", \"audio/wav\");
    if (bot.length()) http.addHeader(\"X-Bot\", bot);
    http.addHeader(\"X-Owner-Name\", OWNER_FIRST_NAME);
    http.setTimeout(60000);
    r.status = http.POST(const_cast<uint8_t *>(wav), len);
  }
  if (r.status > 0) r.body = http.getString();
  http.end();
  wifiRadioForUpload(false);
  return r;
}"""
if old not in text:
    raise SystemExit("apiPostWav block mismatch — abort")
text = text.replace(old, new, 1)
a = 'if (!beginSecure(http, client, path)) { wifiRadioForUpload(false); return r; }\n  addAuth(http);\n  http.addHeader("Content-Type", "application/json");'
b = 'if (!beginSecure(http, client, path)) { r.status = -4; wifiRadioForUpload(false); return r; }\n  addAuth(http);\n  http.addHeader("Content-Type", "application/json");'
if a in text:
    text = text.replace(a, b, 1)
c = 'if (!beginSecure(http, client, path)) { wifiRadioForUpload(false); return r; }\n  addAuth(http);\n  http.setTimeout(20000);\n  r.status = http.GET();'
d = 'if (!beginSecure(http, client, path)) { r.status = -4; wifiRadioForUpload(false); return r; }\n  addAuth(http);\n  http.setTimeout(20000);\n  r.status = http.GET();'
if c in text:
    text = text.replace(c, d, 1)
p.write_text(text, encoding="utf-8")
print("patched OK")
