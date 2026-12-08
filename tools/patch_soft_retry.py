from pathlib import Path
p = Path(__file__).resolve().parent.parent / "src" / "net.cpp"
t = p.read_text(encoding="utf-8")
marker = "Hard bounce: green-link association can linger while TCP/DNS is dead."
if marker not in t:
    raise SystemExit("marker missing")
# Replace from the comment before the if through the closing brace of the retry block
start = t.find("  // -3 TLS drop / -1 refused / -11 timeout: hard Wi-Fi bounce then one retry.")
if start < 0:
    raise SystemExit("start missing")
end = t.find("  if (r.status > 0) r.body = http.getString();", start)
if end < 0:
    raise SystemExit("end missing")
new = '''  // Soft retry on -1/-3/-5/-11: keep STA (hard disconnect flickered amber warn).
  if (r.status == -3 || r.status == -5 || r.status == -1 || r.status == -11) {
    Serial.printf("apiPostWav soft-retry after %d sta=%d ip=%s rssi=%d heap=%u\\n",
                  r.status, (int)WiFi.status(), WiFi.localIP().toString().c_str(),
                  WiFi.RSSI(), (unsigned)ESP.getFreeHeap());
    http.end();
    delay(300);
    wifiRadioForUpload(true);
    if (!wifiUp() || WiFi.localIP() == IPAddress((uint32_t)0)) {
      wifiConnect(12000);
      wifiRadioForUpload(true);
    } else {
      // Association up but TCP dead: gentle reconnect, no disconnect/scan.
      WiFi.reconnect();
      uint32_t t0 = millis();
      while ((!wifiUp() || WiFi.localIP() == IPAddress((uint32_t)0)) && millis() - t0 < 8000)
        delay(100);
      wifiRadioForUpload(true);
    }
    if (!beginSecure(http, client, p)) {
      Serial.printf("apiPostWav soft-retry begin fail\\n");
      r.status = -4;
      wifiRadioForUpload(false);
      return r;
    }
    addAuth(http);
    http.addHeader("Content-Type", "audio/wav");
    if (bot.length()) http.addHeader("X-Bot", bot);
    http.addHeader("X-Owner-Name", OWNER_FIRST_NAME);
    http.setTimeout(60000);
    r.status = http.POST(const_cast<uint8_t *>(wav), len);
  }
'''
# match file newlines
nl = "\r\n" if "\r\n" in t[:200] else "\n"
new = new.replace("\n", nl)
t2 = t[:start] + new + t[end:]
p.write_text(t2, encoding="utf-8")
print("OK", "Hard bounce" in t2, "soft-retry" in t2, "WiFi.disconnect(false)" in t2)
