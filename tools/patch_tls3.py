# -*- coding: utf-8 -*-
"""tls3: chunked WAV POST + keep radio awake + IPv4 (no deferred WiFi bootstrap)."""
from pathlib import Path

NET = Path(__file__).resolve().parent.parent / "src" / "net.cpp"
MAIN = Path(__file__).resolve().parent.parent / "src" / "main.cpp"
text = NET.read_text(encoding="utf-8")

# --- 1) Insert WavMemStream + postWavPayload before apiPostWav ---
marker = "ApiResult apiPostWav(const char *path, const uint8_t *wav, size_t len, const String &bot, const String &lang) {"
if "class WavMemStream" not in text:
    helper = r'''
// Cap available() so HTTPClient never feeds TLS a whole WAV in one write (-3).
class WavMemStream : public Stream {
 public:
  WavMemStream(const uint8_t *data, size_t n) : _p(data), _n(n), _off(0) {}
  int available() override {
    size_t left = _n - _off;
    if (!left) return 0;
    return (int)(left > 1024 ? 1024 : left);
  }
  int read() override {
    if (_off >= _n) return -1;
    return _p[_off++];
  }
  int peek() override { return _off < _n ? _p[_off] : -1; }
  void flush() override {}
  size_t write(uint8_t) override { return 0; }
  size_t write(const uint8_t *, size_t) override { return 0; }
 private:
  const uint8_t *_p;
  size_t _n;
  size_t _off;
};

static int postWavPayload(HTTPClient &http, const uint8_t *wav, size_t len) {
  WavMemStream stream(wav, len);
  // Stream path writes HTTP_TCP_TX_BUFFER_SIZE-sized blocks; available() caps further.
  int code = http.sendRequest("POST", &stream, len);
  Serial.printf("postWavPayload len=%u -> %d\n", (unsigned)len, code);
  return code;
}

'''
    if marker not in text:
        raise SystemExit("apiPostWav marker missing")
    text = text.replace(marker, helper + marker, 1)
    print("inserted WavMemStream helper")
else:
    print("WavMemStream already present")

# --- 2) Replace both http.POST(wav) with postWavPayload ---
old_post = "r.status = http.POST(const_cast<uint8_t *>(wav), len);"
new_post = "r.status = postWavPayload(http, wav, len);"
count = text.count(old_post)
if count < 1:
    if "postWavPayload(http, wav, len)" in text:
        print("postWavPayload already wired")
    else:
        raise SystemExit("http.POST wav not found")
else:
    text = text.replace(old_post, new_post)
    print(f"replaced http.POST wav x{count}")

# --- 3) Ensure sleep stays off: bump comment near wifiRadioForUpload ---
# already correct via wifiRadioForUpload(true) around POST

NET.write_text(text, encoding="utf-8", newline="\n")
print("wrote", NET)

# --- 4) main.cpp: immediate non-blocking WiFi join; remove deferred 2s bootstrap ---
main = MAIN.read_text(encoding="utf-8")
old_defer_setup = '''    // Non-blocking join: blocking wifiConnect(8000) starved BOOT before loop().
    Serial.println("wifi: will join in background (deferred 2s so PTT wins race)");
    // Actual enqueue happens in loop after 2s'''
# tolerate encoding variants in comment
import re
main2, n1 = re.subn(
    r'// Non-blocking join:.*?see deferredNetBootstrap\.\s*',
    'Serial.println("wifi: background join (non-blocking, immediate)");\n'
    '    enqueue(J_LOCK_STATE);  // IPv4/TLS ready sooner; LCD already up — no deferred bootstrap\n    ',
    main,
    count=1,
    flags=re.S,
)
if n1:
    main = main2
    print("setup: immediate WiFi enqueue")
else:
    if 'wifi: background join (non-blocking, immediate)' in main:
        print("setup wifi enqueue already patched")
    else:
        # try exact current lines from file
        if 'wifi: will join in background (deferred 2s so PTT wins race)' in main:
            main = main.replace(
                'Serial.println("wifi: will join in background (deferred 2s so PTT wins race)");',
                'Serial.println("wifi: background join (non-blocking, immediate)");\n'
                '    enqueue(J_LOCK_STATE);  // LCD already up; no deferred bootstrap',
                1,
            )
            print("setup: replaced defer println")
        else:
            print("WARN: setup defer string not found")

# Remove loop deferredNetBootstrap block
main3, n2 = re.subn(
    r'\s*// One-shot Wi-Fi join ~2s after boot.*?\n\s*static bool deferredNetBootstrapDone = false;\n'
    r'\s*if \(!deferredNetBootstrapDone && !portalActive\(\) && wifiSavedCount\(\) > 0 && now > 2000\) \{\n'
    r'\s*deferredNetBootstrapDone = true;\n'
    r'\s*Serial\.println\("wifi: deferred bootstrap enqueue J_LOCK_STATE"\);\n'
    r'\s*enqueue\(J_LOCK_STATE\);\n'
    r'\s*\}\n',
    '\n',
    main,
    count=1,
    flags=re.S,
)
if n2:
    main = main3
    print("loop: removed deferredNetBootstrap")
else:
    if 'deferredNetBootstrapDone' not in main:
        print("loop deferred already gone")
    else:
        print("WARN: could not remove deferredNetBootstrap block")
        # show context
        i = main.find('deferredNetBootstrap')
        print(repr(main[i-80:i+200]))

MAIN.write_text(main, encoding="utf-8", newline="\n")
print("wrote", MAIN)
