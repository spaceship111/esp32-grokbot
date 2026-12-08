// meeting20: Bluetooth phase 2. See ble_link.h. Does not touch Wi-Fi, net.cpp or any app NVS keys.
// The only NVS use is NimBLE's own bond store (approved), written only when a phone bonds.
#include "ble_link.h"
#include "ima.h"
#include <NimBLEDevice.h>
#include <esp_heap_caps.h>

static const char *BLE_NAME = "PocketGrok";
static const uint32_t FAST_ADV_MS = 30000;

static bool up = false;
static volatile bool connected = false;
static volatile bool encrypted = false;
static volatile bool phoneOnline = false;
static volatile bool wantFastAdv = false;
static volatile uint16_t peerMtu = 23;
static bool fastAdv = false;
static uint32_t fastAdvSinceMs = 0;
static uint32_t lastHbMs = 0;
static uint32_t hbCount = 0;
static String gDeviceId, gFw;

static NimBLEServer *srv = nullptr;
static NimBLECharacteristic *chCtrlTx = nullptr;
static NimBLECharacteristic *chAudioUp = nullptr;
static NimBLECharacteristic *chCtrlRx = nullptr;
static NimBLECharacteristic *chAudioDown = nullptr;


// CTRL_RX line assembly + queue (phone -> badge).
// meeting22: 1536-byte lines in PSRAM so long replies (CJK JSON) are not
// truncated mid-UTF-8, and internal heap stays free for NimBLE.
static const size_t CTRL_LINE = 1536;
static const int CTRL_Q = 8;
static char *rxAcc = nullptr;
static char *ctrlQStore = nullptr;
static size_t rxAccLen = 0;
static volatile int ctrlQHead = 0, ctrlQTail = 0;

static char *ctrlSlot(int i) { return ctrlQStore + (size_t)i * CTRL_LINE; }

static void utf8CopyTrunc(char *dst, size_t dstSz, const char *src) {
  if (!dst || dstSz == 0) return;
  if (!src) { dst[0] = 0; return; }
  size_t n = 0;
  while (src[n] && n + 1 < dstSz) n++;
  size_t keep = n;
  if (keep) {
    size_t i = keep;
    while (i > 0 && (src[i - 1] & 0xC0) == 0x80) i--;
    if (i > 0 && (uint8_t)src[i - 1] >= 0x80) {
      uint8_t c = (uint8_t)src[i - 1];
      int need = ((c & 0xE0) == 0xC0) ? 2 : ((c & 0xF0) == 0xE0) ? 3 : ((c & 0xF8) == 0xF0) ? 4 : 1;
      if (keep - (i - 1) < (size_t)need) keep = i - 1;
    }
  }
  memcpy(dst, src, keep);
  dst[keep] = 0;
}

static void ctrlBufsEnsure() {
  if (rxAcc && ctrlQStore) return;
  rxAcc = (char *)heap_caps_malloc(CTRL_LINE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  ctrlQStore = (char *)heap_caps_malloc(CTRL_Q * CTRL_LINE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!rxAcc) rxAcc = (char *)malloc(CTRL_LINE);
  if (!ctrlQStore) ctrlQStore = (char *)malloc(CTRL_Q * CTRL_LINE);
  if (!rxAcc || !ctrlQStore) {
    Serial.printf("BLE CTRL buffers alloc failed\n");
    return;
  }
  memset(rxAcc, 0, CTRL_LINE);
  memset(ctrlQStore, 0, CTRL_Q * CTRL_LINE);
  rxAccLen = 0;
}

// AUDIO_DOWN (TTS) reassembly into PSRAM PCM.
struct ImaStreamState { int32_t pred; int idx; };
static int16_t *ttsPcm = nullptr;
static size_t ttsCap = 0, ttsLen = 0;
static uint16_t ttsStreamId = 0;
static bool ttsActive = false;
static bool ttsPlayPending = false;
static ImaStreamState ttsSt = {0, 0};

static void imaStreamEncode(ImaStreamState *st, const int16_t *pcm, size_t n, uint8_t *out) {
  int32_t pred = st->pred;
  int idx = st->idx;
  memset(out, 0, (n + 1) / 2);
  for (size_t i = 0; i < n; i++) {
    int step = IMA_STEP_T[idx];
    int diff = (int)pcm[i] - (int)pred;
    uint8_t code = 0;
    if (diff < 0) { code = 8; diff = -diff; }
    int vq = step >> 3;
    if (diff >= step) { code |= 4; diff -= step; vq += step; }
    step >>= 1;
    if (diff >= step) { code |= 2; diff -= step; vq += step; }
    step >>= 1;
    if (diff >= step) { code |= 1; vq += step; }
    pred += (code & 8) ? -vq : vq;
    if (pred > 32767) pred = 32767;
    if (pred < -32768) pred = -32768;
    idx += IMA_INDEX_T[code];
    if (idx < 0) idx = 0;
    if (idx > 88) idx = 88;
    size_t j = i >> 1;
    if (i & 1) out[j] |= (uint8_t)(code << 4);
    else out[j] |= code;
  }
  st->pred = pred;
  st->idx = idx;
}

static void imaStreamDecode(ImaStreamState *st, const uint8_t *src, size_t nSamples, int16_t *out) {
  int32_t pred = st->pred;
  int idx = st->idx;
  for (size_t i = 0; i < nSamples; i++) {
    uint8_t b = src[i >> 1];
    uint8_t code = (i & 1) ? (b >> 4) : (b & 0x0f);
    int step = IMA_STEP_T[idx];
    int diff = step >> 3;
    if (code & 4) diff += step;
    if (code & 2) diff += step >> 1;
    if (code & 1) diff += step >> 2;
    pred += (code & 8) ? -diff : diff;
    if (pred > 32767) pred = 32767;
    if (pred < -32768) pred = -32768;
    idx += IMA_INDEX_T[code];
    if (idx < 0) idx = 0;
    if (idx > 88) idx = 88;
    out[i] = (int16_t)pred;
  }
  st->pred = pred;
  st->idx = idx;
}

void bleLogMem(const char *tag) {
  Serial.printf("BLE %s, heap=%u largest=%u min=%u psram=%u stack=%u\n", tag,
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                (unsigned)uxTaskGetStackHighWaterMark(nullptr));
}

static void ctrlEnqueue(const char *line) {
  if (!ctrlQStore || !line) return;
  int next = (ctrlQHead + 1) % CTRL_Q;
  if (next == ctrlQTail) ctrlQTail = (ctrlQTail + 1) % CTRL_Q;
  utf8CopyTrunc(ctrlSlot(ctrlQHead), CTRL_LINE, line);
  ctrlQHead = next;
}

static void onCtrlRxBytes(const uint8_t *data, size_t len) {
  ctrlBufsEnsure();
  if (!rxAcc) return;
  for (size_t i = 0; i < len; i++) {
    char c = (char)data[i];
    if (c == '\n' || c == '\r') {
      if (rxAccLen > 0) {
        rxAcc[rxAccLen] = 0;
        if (strstr(rxAcc, "\"t\":\"hello\"") || strstr(rxAcc, "\"t\": \"hello\"")) {
          phoneOnline = strstr(rxAcc, "\"online\":true") || strstr(rxAcc, "\"online\": true");
          Serial.printf("BLE hello online=%d\n", (int)phoneOnline);
        }
        ctrlEnqueue(rxAcc);
        rxAccLen = 0;
      }
      continue;
    }
    if (rxAcc && rxAccLen + 1 < CTRL_LINE) rxAcc[rxAccLen++] = c;
    else rxAccLen = 0;
  }
}

// meeting24: TTS downlink stats (serial log only).
static uint32_t ttsFrames = 0, ttsGaps = 0, ttsT0 = 0;
static uint16_t ttsNextSeq = 0;
static volatile bool ttsCancelled = false;

static void onAudioDown(const uint8_t *data, size_t len) {
  if (len < sizeof(PgFrameHdr)) return;
  PgFrameHdr hdr;
  memcpy(&hdr, data, sizeof(hdr));
  size_t off = sizeof(PgFrameHdr);
  if (hdr.flags & PG_F_START) {
    if (len < off + sizeof(PgStartExtra)) return;
    PgStartExtra ex;
    memcpy(&ex, data + off, sizeof(ex));
    off += sizeof(ex);
    ttsSt.pred = ex.predictor;
    ttsSt.idx = ex.index;
    ttsStreamId = hdr.stream_id;
    ttsLen = 0;
    ttsActive = true;
    ttsCancelled = false;
    ttsPlayPending = false;
    ttsFrames = 0; ttsGaps = 0; ttsT0 = millis(); ttsNextSeq = hdr.seq;
    if (!ttsPcm) {
      // meeting24: 120 s of 16 kHz PCM in PSRAM (3.84 MB); fall back to 60 s if PSRAM is short.
      ttsCap = 16000UL * 120UL;
      ttsPcm = (int16_t *)heap_caps_malloc(ttsCap * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (!ttsPcm) {
        ttsCap = 16000UL * 60UL;
        ttsPcm = (int16_t *)heap_caps_malloc(ttsCap * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      }
      Serial.printf("BLE TTS buffer %s cap=%us\n", ttsPcm ? "ok" : "FAILED", (unsigned)(ttsCap / 16000UL));
    }
    Serial.printf("BLE TTS rx start sid=%u\n", (unsigned)hdr.stream_id);
  }
  if (!ttsActive || !ttsPcm) return;
  if (hdr.stream_id != ttsStreamId) return;
  if (hdr.seq != ttsNextSeq) {
    uint16_t miss = (uint16_t)(hdr.seq - ttsNextSeq);
    ttsGaps += miss;
    Serial.printf("BLE TTS seq gap: want %u got %u (+%u)\n", (unsigned)ttsNextSeq, (unsigned)hdr.seq, (unsigned)miss);
  }
  ttsNextSeq = (uint16_t)(hdr.seq + 1);
  ttsFrames++;
  size_t n = hdr.n_samples;
  if (off + (n + 1) / 2 > len) return;
  if (ttsLen + n > ttsCap) n = ttsCap - ttsLen;
  if (n) {  // meeting24: zero-sample END/ABORT frames (or a full buffer) must still close the stream
    imaStreamDecode(&ttsSt, data + off, n, ttsPcm + ttsLen);
    ttsLen += n;
  }
  if (hdr.flags & (PG_F_END | PG_F_ABORT)) {
    ttsActive = false;
    Serial.printf("BLE TTS rx %s frames=%u samples=%u (%u ms audio) gaps=%u rx_ms=%u%s\n",
                  (hdr.flags & PG_F_END) ? "end" : "ABORT", (unsigned)ttsFrames, (unsigned)ttsLen,
                  (unsigned)(ttsLen / 16), (unsigned)ttsGaps, (unsigned)(millis() - ttsT0),
                  ttsLen >= ttsCap ? " (TRUNCATED at buffer cap)" : "");
    if ((hdr.flags & PG_F_END) && !ttsCancelled) {
      ttsPlayPending = true;
    } else {
      ttsLen = 0;
    }
  }
}

class SrvCb : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer *s, ble_gap_conn_desc *d) override {
    connected = true;
    encrypted = false;
    phoneOnline = false;
    Serial.printf("BLE connect %s\n", NimBLEAddress(d->peer_ota_addr).toString().c_str());
    NimBLEDevice::startSecurity(d->conn_handle);
  }
  void onDisconnect(NimBLEServer *s, ble_gap_conn_desc *d) override {
    connected = false;
    encrypted = false;
    phoneOnline = false;
    peerMtu = 23;
    wantFastAdv = true;
    Serial.println("BLE disconnect");
  }
  void onMTUChange(uint16_t mtu, ble_gap_conn_desc *d) override {
    peerMtu = mtu;
    Serial.printf("BLE mtu=%u\n", (unsigned)mtu);
  }
  uint32_t onPassKeyRequest() override { return 0; }
  bool onConfirmPIN(uint32_t pin) override { return true; }
  void onAuthenticationComplete(ble_gap_conn_desc *d) override {
    encrypted = d->sec_state.encrypted;
    Serial.printf("BLE auth enc=%d bonded=%d\n", (int)d->sec_state.encrypted, (int)d->sec_state.bonded);
  }
};

class CtrlRxCb : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic *c) override {
    std::string v = c->getValue();
    if (!v.empty()) onCtrlRxBytes((const uint8_t *)v.data(), v.size());
  }
};

class AudioDownCb : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic *c) override {
    std::string v = c->getValue();
    if (!v.empty()) onAudioDown((const uint8_t *)v.data(), v.size());
  }
};

static void advSet(bool fast) {
  NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
  bool was = adv->isAdvertising();
  if (was) adv->stop();
  adv->setMinInterval(fast ? 160 : 1600);
  adv->setMaxInterval(fast ? 240 : 1760);
  fastAdv = fast;
  if (fast) fastAdvSinceMs = millis();
  if (!connected) adv->start();
}

bool bleInit(const char *deviceId, const char *fw) {
  ctrlBufsEnsure();
  if (up) return true;
  gDeviceId = deviceId ? deviceId : "";
  gFw = fw ? fw : "";
  bleLogMem("pre-init");
  NimBLEDevice::init(BLE_NAME);
  NimBLEDevice::setMTU(247);
  NimBLEDevice::setSecurityAuth(true, false, true);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);

  srv = NimBLEDevice::createServer();
  srv->setCallbacks(new SrvCb());
  NimBLEService *svc = srv->createService(PG_SVC_UUID);
  chCtrlTx = svc->createCharacteristic(PG_CTRL_TX_UUID, NIMBLE_PROPERTY::NOTIFY);
  chCtrlRx = svc->createCharacteristic(PG_CTRL_RX_UUID, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_ENC);
  chCtrlRx->setCallbacks(new CtrlRxCb());
  chAudioUp = svc->createCharacteristic(PG_AUDIO_UP_UUID, NIMBLE_PROPERTY::NOTIFY);
  chAudioDown = svc->createCharacteristic(PG_AUDIO_DOWN_UUID, NIMBLE_PROPERTY::WRITE_NR | NIMBLE_PROPERTY::WRITE_ENC);
  chAudioDown->setCallbacks(new AudioDownCb());
  NimBLECharacteristic *info = svc->createCharacteristic(PG_INFO_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::READ_ENC);
  char js[160];
  snprintf(js, sizeof js, "{\"fw\":\"%s\",\"proto\":%d,\"device_id\":\"%s\",\"batt\":-1,\"caps\":[\"ima16k\"]}",
           gFw.c_str(), PG_BLE_PROTO, gDeviceId.c_str());
  info->setValue((const uint8_t *)js, strlen(js));
  svc->start();

  NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
  NimBLEAdvertisementData ad;
  ad.setFlags(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP);
  ad.setCompleteServices(NimBLEUUID(PG_SVC_UUID));
  adv->setAdvertisementData(ad);
  NimBLEAdvertisementData sr;
  sr.setName(BLE_NAME);
  adv->setScanResponseData(sr);
  connected = false;
  encrypted = false;
  phoneOnline = false;
  up = true;
  advSet(true);
  bleLogMem("up");
  uint32_t heap = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  if (heap < 60 * 1024) Serial.printf("BLE WARN internal heap low after init: %u B (< 60 KB)\n", (unsigned)heap);
  return true;
}

void bleLoop() {
  if (!up) return;
  uint32_t now = millis();
  if (wantFastAdv) { wantFastAdv = false; advSet(true); }
  else if (fastAdv && !connected && now - fastAdvSinceMs > FAST_ADV_MS) advSet(false);
  if (now - lastHbMs >= 1000) {
    lastHbMs = now;
    hbCount++;
    if (connected && encrypted && chCtrlTx) {
      char hb[48];
      int n = snprintf(hb, sizeof hb, "{\"t\":\"hb\",\"n\":%u}\n", (unsigned)(hbCount % 1000));
      chCtrlTx->setValue((const uint8_t *)hb, n);
      chCtrlTx->notify();
    }
  }
}

void bleSuspend() {
  if (!up) return;
  up = false;
  connected = false;
  encrypted = false;
  phoneOnline = false;
  chCtrlTx = chAudioUp = chCtrlRx = chAudioDown = nullptr;
  srv = nullptr;
  NimBLEDevice::deinit(true);
  Serial.println("BLE deinit done (NimBLEDevice::deinit(true))");
}

void bleResume() {
  if (up) return;
  bleInit(gDeviceId.c_str(), gFw.c_str());
}

bool bleUp() { return up; }
bool bleConnected() { return connected; }
bool bleEncrypted() { return encrypted; }
bool blePhoneOnline() { return phoneOnline; }
uint16_t bleMtu() { return peerMtu; }

bool bleSendCtrl(const char *jsonLine) {
  if (!up || !connected || !encrypted || !chCtrlTx || !jsonLine) return false;
  size_t n = strlen(jsonLine);
  char tmp[400];
  if (n >= sizeof(tmp) - 2) return false;
  memcpy(tmp, jsonLine, n);
  if (n == 0 || tmp[n - 1] != '\n') { tmp[n++] = '\n'; tmp[n] = 0; }
  chCtrlTx->setValue((const uint8_t *)tmp, n);
  chCtrlTx->notify();
  return true;
}

bool bleSendAudio(uint8_t type, uint8_t flags, uint16_t streamId, uint16_t seq,
                  uint16_t nSamples, int16_t startPred, uint8_t startIdx,
                  const uint8_t *payload, size_t payloadLen) {
  if (!up || !connected || !encrypted || !chAudioUp || !payload) return false;
  uint8_t buf[244];
  size_t off = 0;
  PgFrameHdr hdr{type, flags, streamId, seq, nSamples};
  memcpy(buf + off, &hdr, sizeof(hdr)); off += sizeof(hdr);
  if (flags & PG_F_START) {
    PgStartExtra ex{startPred, startIdx};
    memcpy(buf + off, &ex, sizeof(ex)); off += sizeof(ex);
  }
  if (off + payloadLen > sizeof(buf)) return false;
  memcpy(buf + off, payload, payloadLen); off += payloadLen;
  chAudioUp->setValue(buf, off);
  chAudioUp->notify();
  return true;
}

uint16_t bleSendPcmAdpcm(uint8_t type, uint16_t streamId, uint16_t *seqInOut,
                         const int16_t *pcm, size_t nSamples, bool isStart, bool isEnd,
                         int32_t *predInOut, int *idxInOut) {
  if (!pcm || !nSamples || !seqInOut || !predInOut || !idxInOut) return 0;
  ImaStreamState st{*predInOut, *idxInOut};
  uint16_t mtu = peerMtu < 23 ? 23 : peerMtu;
  uint16_t frames = 0;
  size_t off = 0;
  while (off < nSamples) {
    bool start = isStart && off == 0;
    bool end = false;
    uint16_t maxSamp = pgSamplesPerFrame(mtu, start);
    uint16_t n = (uint16_t)((nSamples - off) < maxSamp ? (nSamples - off) : maxSamp);
    if (off + n >= nSamples && isEnd) end = true;
    uint8_t flags = 0;
    if (start) flags |= PG_F_START;
    if (end) flags |= PG_F_END;
    int16_t startPred = (int16_t)st.pred;
    uint8_t startIdx = (uint8_t)st.idx;
    uint8_t payload[240];
    imaStreamEncode(&st, pcm + off, n, payload);
    size_t plen = (n + 1) / 2;
    if (!bleSendAudio(type, flags, streamId, *seqInOut, n, startPred, startIdx, payload, plen)) break;
    *seqInOut = (uint16_t)((*seqInOut + 1) & 0xffff);
    off += n;
    frames++;
    if ((frames & 3) == 0) delay(2);
  }
  *predInOut = st.pred;
  *idxInOut = st.idx;
  return frames;
}

bool blePollCtrl(char *buf, size_t buflen) {
  if (!buf || buflen < 2) return false;
  if (!ctrlQStore) return false;
  if (ctrlQTail == ctrlQHead) return false;
  utf8CopyTrunc(buf, buflen, ctrlSlot(ctrlQTail));
  ctrlQTail = (ctrlQTail + 1) % CTRL_Q;
  return true;
}

// Called from main.cpp to take completed TTS PCM (ownership stays with ble_link; copy or play soon).
bool bleTtsCancel() {
  bool live = ttsActive || ttsPlayPending;
  ttsCancelled = true;
  ttsActive = false;
  ttsPlayPending = false;
  if (live) Serial.printf("BLE TTS cancel (frames=%u samples=%u)\n", (unsigned)ttsFrames, (unsigned)ttsLen);
  return live;
}

bool bleTakeTtsPcm(const int16_t **pcmOut, size_t *nOut) {
  if (!ttsPlayPending || !ttsPcm || !ttsLen) return false;
  *pcmOut = ttsPcm;
  *nOut = ttsLen;
  ttsPlayPending = false;
  // Length stays until the next START frame resets it; caller must play/copy promptly.
  return true;
}
