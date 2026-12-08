// Audio: ES7210 (dual mic ADC) + ES8311 (DAC/speaker) on a shared I2S bus.
// Codec register sequences follow Espressif esp-adf/esp_codec_dev defaults for
// MCLK = 256 x fs, 16-bit I2S slave. UNTESTED ON HARDWARE.
#include "audio.h"
#include "config.h"
#include "hal.h"
#include <driver/i2s.h>
#include <MP3DecoderHelix.h>
#include <math.h>

static const i2s_port_t I2S_PORT = I2S_NUM_0;
static uint32_t curRate = 0;
static uint8_t volume = 100;
static SemaphoreHandle_t i2sMutex;

static void es8311Write(uint8_t r, uint8_t v) { i2cWrite(I2C_ADDR_ES8311, r, v); }
static void es7210Write(uint8_t r, uint8_t v) { i2cWrite(I2C_ADDR_ES7210, r, v); }

static void es8311Init() {
  es8311Write(0x00, 0x1F);  // reset
  delay(20);
  es8311Write(0x00, 0x00);
  es8311Write(0x00, 0x80);  // CSM on, slave
  es8311Write(0x01, 0x3F);  // MCLK on from pin, all clocks
  es8311Write(0x02, 0x00);
  es8311Write(0x03, 0x10);
  es8311Write(0x04, 0x10);
  es8311Write(0x05, 0x00);
  es8311Write(0x06, 0x03);
  es8311Write(0x07, 0x00);
  es8311Write(0x08, 0xFF);
  es8311Write(0x09, 0x0C);  // SDP IN I2S 16-bit
  es8311Write(0x0A, 0x0C);  // SDP OUT I2S 16-bit
  es8311Write(0x0B, 0x00);
  es8311Write(0x0C, 0x00);
  es8311Write(0x0D, 0x01);  // analog power up
  es8311Write(0x0E, 0x02);
  es8311Write(0x10, 0x1F);
  es8311Write(0x11, 0x7F);
  es8311Write(0x12, 0x00);  // DAC power up
  es8311Write(0x13, 0x10);  // output enable (HP/driver)
  es8311Write(0x1C, 0x6A);
  es8311Write(0x37, 0x08);
  es8311Write(0x44, 0x08);  // ADC_DAC_IS=0 normal; keep DAC path
  es8311Write(0x45, 0x00);  // GPIO / DMIC off
  es8311Write(0x31, 0x00);  // DAC unmute
  es8311Write(0x32, 0xBF);  // DAC vol 0 dB until audioSetVolume
}

static void es7210Init() {
  es7210Write(0x00, 0xFF);  // reset
  delay(10);
  es7210Write(0x00, 0x41);
  es7210Write(0x01, 0x3F);  // clocks off during config
  es7210Write(0x09, 0x30);  // chip state cycle
  es7210Write(0x0A, 0x30);  // power-up state cycle
  es7210Write(0x23, 0x2A);  // HPF ADC1/2
  es7210Write(0x22, 0x0A);
  es7210Write(0x21, 0x2A);  // HPF ADC3/4
  es7210Write(0x20, 0x0A);
  es7210Write(0x08, 0x10);  // slave mode
  es7210Write(0x11, 0x60);  // I2S, 16-bit
  es7210Write(0x12, 0x00);  // TDM off: MIC1/MIC2 on L/R
  es7210Write(0x40, 0x42);  // analog power
  es7210Write(0x41, 0x70);  // MIC1/2 bias 2.87 V
  es7210Write(0x42, 0x70);
  // Clock coefficients for MCLK = 256 x fs
  es7210Write(0x02, 0xC1);  // adc_div 1, doubler, dll
  es7210Write(0x07, 0x20);  // OSR
  es7210Write(0x04, 0x01);  // LRCK divider high
  es7210Write(0x05, 0x00);  // LRCK divider low
  es7210Write(0x43, 0x1E);  // MIC1 gain (~33 dB) + enable
  es7210Write(0x44, 0x1E);  // MIC2 gain
  es7210Write(0x45, 0x00);
  es7210Write(0x46, 0x00);
  es7210Write(0x47, 0x08);  // MIC1/2 power on
  es7210Write(0x48, 0x08);
  es7210Write(0x49, 0xFF);  // MIC3/4 off
  es7210Write(0x4A, 0xFF);
  es7210Write(0x4B, 0x00);  // MIC1/2 power
  es7210Write(0x4C, 0xFF);  // MIC3/4 power down
  es7210Write(0x06, 0x00);  // power on
  es7210Write(0x01, 0x14);  // clocks on (ADC3/4 clocks off)
  es7210Write(0x00, 0x71);
  es7210Write(0x00, 0x41);
}

static bool i2sSetRate(uint32_t rate) {
  if (rate == curRate) return true;
  esp_err_t e = i2s_set_clk(I2S_PORT, rate, I2S_BITS_PER_SAMPLE_16BIT, I2S_CHANNEL_STEREO);
  if (e == ESP_OK) curRate = rate;
  return e == ESP_OK;
}

bool audioInit() {
  i2sMutex = xSemaphoreCreateMutex();
  pinMode(PIN_PA_EN, OUTPUT);
  digitalWrite(PIN_PA_EN, LOW);

  i2s_config_t cfg = {};
  cfg.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX | I2S_MODE_RX);
  cfg.sample_rate = SAMPLE_RATE;
  cfg.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
  cfg.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
  cfg.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  cfg.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
  cfg.dma_buf_count = 8;
  cfg.dma_buf_len = 256;
  cfg.use_apll = false;
  cfg.tx_desc_auto_clear = true;
  cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
  if (i2s_driver_install(I2S_PORT, &cfg, 0, nullptr) != ESP_OK) return false;
  i2s_pin_config_t pins = {};
  pins.mck_io_num = PIN_I2S_MCLK;
  pins.bck_io_num = PIN_I2S_BCLK;
  pins.ws_io_num = PIN_I2S_WS;
  pins.data_out_num = PIN_I2S_DOUT;
  pins.data_in_num = PIN_I2S_DIN;
  if (i2s_set_pin(I2S_PORT, &pins) != ESP_OK) return false;
  curRate = SAMPLE_RATE;
  delay(10);  // MCLK running before codec config

  bool ok8311 = i2cProbe(I2C_ADDR_ES8311), ok7210 = i2cProbe(I2C_ADDR_ES7210);
  log_i("ES8311 %s, ES7210 %s", ok8311 ? "found" : "MISSING", ok7210 ? "found" : "MISSING");
  if (ok8311) es8311Init();
  if (ok7210) es7210Init();
  audioSetVolume(volume);
  return ok8311 && ok7210;
}

void audioSetVolume(uint8_t percent) {
  volume = percent > 100 ? 100 : percent;
  // 0xBF = 0 dB. High floor so TTS is loud enough on this small speaker.
  uint8_t reg = percent == 0 ? 0 : 0xA0 + (uint16_t)(0xBF - 0xA0) * volume / 100;
  es8311Write(0x32, reg);
}

// ---------------- recording ----------------
static int16_t *recBuf = nullptr;  // PSRAM, mono samples, with 44-byte WAV header room
static int16_t *recAlt = nullptr;  // meeting12: second buffer for gapless recordCut()
static volatile size_t recSamples = 0;
static volatile bool recRunning = false;
static volatile bool recContinuous = false;
static volatile uint32_t recDropped = 0;
static volatile int recLvl = 0;
static TaskHandle_t recTask = nullptr;
static portMUX_TYPE recMux = portMUX_INITIALIZER_UNLOCKED;  // guards recBuf/recSamples swap
static const size_t REC_MAX_SAMPLES = SAMPLE_RATE * MAX_RECORD_SEC;
static const int MIC_GAIN = 4;  // software gain on top of the ES7210 PGA [U: tune]

static void recordTask(void *) {
  int16_t frame[512];  // 256 stereo frames
  int16_t mono[256];
  while (recRunning) {
    size_t got = 0;
    i2s_read(I2S_PORT, frame, sizeof(frame), &got, pdMS_TO_TICKS(100));
    size_t n = got / 4;
    if (n > 256) n = 256;
    int peak = 0;
    for (size_t i = 0; i < n; i++) {
      int32_t s = ((int32_t)frame[2 * i] + frame[2 * i + 1]) / 2 * MIC_GAIN;
      if (s > 32767) s = 32767;
      if (s < -32768) s = -32768;
      mono[i] = (int16_t)s;
      if (abs(s) > peak) peak = abs(s);
    }
    recLvl = peak * 100 / 32768;
    // meeting12: append under the mux so recordCut() can swap buffers between frames (no gap).
    portENTER_CRITICAL(&recMux);
    size_t idx = recSamples;
    size_t room = idx < REC_MAX_SAMPLES ? REC_MAX_SAMPLES - idx : 0;
    size_t k = n < room ? n : room;
    if (k) memcpy(recBuf + 22 + idx, mono, k * 2);  // 22 samples = 44-byte header
    recSamples = idx + k;
    if (k < n) recDropped += (uint32_t)(n - k);
    bool full = recSamples >= REC_MAX_SAMPLES;
    portEXIT_CRITICAL(&recMux);
    if (full && !recContinuous) break;
  }
  recRunning = false;
  recTask = nullptr;
  vTaskDelete(nullptr);
}

bool recordStart(bool continuous) {
  if (recRunning) return true;
  playStop();
  if (!recBuf) recBuf = (int16_t *)ps_malloc((REC_MAX_SAMPLES + 22) * 2);
  if (!recBuf) return false;
  if (continuous && !recAlt) recAlt = (int16_t *)ps_malloc((REC_MAX_SAMPLES + 22) * 2);
  if (continuous && !recAlt) log_w("recordStart: no PSRAM for gapless cut buffer");
  xSemaphoreTake(i2sMutex, portMAX_DELAY);
  i2sSetRate(SAMPLE_RATE);
  xSemaphoreGive(i2sMutex);
  i2s_zero_dma_buffer(I2S_PORT);
  recSamples = 0;
  recDropped = 0;
  recContinuous = continuous;
  recRunning = true;
  xTaskCreatePinnedToCore(recordTask, "rec", 4096, nullptr, 5, &recTask, 0);
  return true;
}

bool recordActive() { return recRunning; }
int recordLevel() { return recLvl; }
size_t recordBufferedSamples() { return recSamples; }
uint32_t recordDroppedSamples() { return recDropped; }

size_t recordDrainPcm(int16_t *out, size_t maxN) {
  if (!out || !maxN) return 0;
  portENTER_CRITICAL(&recMux);
  size_t n = recSamples;
  if (n > maxN) n = maxN;
  if (n) {
    memcpy(out, recBuf + 22, n * 2);
    size_t left = recSamples - n;
    if (left) memmove(recBuf + 22, recBuf + 22 + n, left * 2);
    recSamples = left;
  }
  portEXIT_CRITICAL(&recMux);
  return n;
}

static void putLE32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void putLE16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }

static uint8_t *makeWav(const int16_t *pcm, size_t n, size_t *wavLen, uint32_t *durationMs) {
  *durationMs = n * 1000 / SAMPLE_RATE;
  size_t dataBytes = n * 2;
  uint8_t *out = (uint8_t *)ps_malloc(44 + dataBytes);
  if (!out) return nullptr;
  uint8_t *h = out;
  memcpy(h, "RIFF", 4); putLE32(h + 4, 36 + dataBytes); memcpy(h + 8, "WAVEfmt ", 8);
  putLE32(h + 16, 16); putLE16(h + 20, 1); putLE16(h + 22, 1); putLE32(h + 24, SAMPLE_RATE);
  putLE32(h + 28, SAMPLE_RATE * 2); putLE16(h + 32, 2); putLE16(h + 34, 16);
  memcpy(h + 36, "data", 4); putLE32(h + 40, dataBytes);
  memcpy(out + 44, pcm, dataBytes);
  *wavLen = 44 + dataBytes;
  return out;
}

uint8_t *recordStop(size_t *wavLen, uint32_t *durationMs, bool trim) {
  recRunning = false;
  while (recTask) delay(5);
  recContinuous = false;
  size_t n = recSamples;
  *wavLen = 0;
  *durationMs = 0;
  if (!trim) {
    if (!n) return nullptr;
    return makeWav(recBuf + 22, n, wavLen, durationMs);
  }
  if (n < SAMPLE_RATE / 4) return nullptr;  // < 250 ms: treat as accidental press

  // Trim leading/trailing near-silence to shrink upload + Whisper time (PTT turns only).
  const int16_t thr = 450;
  size_t start = 0, end = n;
  while (start + SAMPLE_RATE / 5 < end && abs((int)recBuf[22 + start]) < thr) start++;
  while (end > start + SAMPLE_RATE / 5 && abs((int)recBuf[22 + end - 1]) < thr) end--;
  const size_t pad = SAMPLE_RATE / 12;  // ~80 ms pad
  if (start > pad) start -= pad; else start = 0;
  if (end + pad < n) end += pad; else end = n;
  n = end - start;
  return makeWav(recBuf + 22 + start, n, wavLen, durationMs);
}

uint8_t *recordCut(size_t *wavLen, uint32_t *durationMs) {
  *wavLen = 0;
  *durationMs = 0;
  if (!recRunning || !recContinuous || !recAlt) return nullptr;
  size_t n0 = recSamples;
  if (!n0) return nullptr;
  // Allocate BEFORE the swap (room for frames that land meanwhile) so a PSRAM miss loses nothing.
  const size_t cap = n0 + SAMPLE_RATE;  // +1 s margin
  uint8_t *out = (uint8_t *)ps_malloc(44 + cap * 2);
  if (!out) { log_w("recordCut: PSRAM short (%u samples kept buffered)", (unsigned)n0); return nullptr; }
  // Swap buffers between two task frames: the task keeps appending to the fresh buffer.
  portENTER_CRITICAL(&recMux);
  int16_t *full = recBuf;
  size_t n = recSamples;
  if (n > cap) n = cap;  // cannot happen (<=1 frame lands between the reads), but never overflow
  recBuf = recAlt;
  recAlt = full;
  recSamples = 0;
  portEXIT_CRITICAL(&recMux);
  // `full` is not written again until the NEXT cut swaps it back (>= one chunk away).
  size_t dataBytes = n * 2;
  uint8_t *h = out;
  memcpy(h, "RIFF", 4); putLE32(h + 4, 36 + dataBytes); memcpy(h + 8, "WAVEfmt ", 8);
  putLE32(h + 16, 16); putLE16(h + 20, 1); putLE16(h + 22, 1); putLE32(h + 24, SAMPLE_RATE);
  putLE32(h + 28, SAMPLE_RATE * 2); putLE16(h + 32, 2); putLE16(h + 34, 16);
  memcpy(h + 36, "data", 4); putLE32(h + 40, dataBytes);
  memcpy(out + 44, full + 22, dataBytes);
  *wavLen = 44 + dataBytes;
  *durationMs = n * 1000 / SAMPLE_RATE;
  return out;
}

// ---------------- playback ----------------
static volatile bool playing = false;
static volatile bool stopReq = false;

static void pcmOut(MP3FrameInfo &info, short *pcm, size_t len, void *) {
  if (stopReq) return;
  i2sSetRate(info.samprate);
  int16_t buf[512];
  size_t frames = info.nChans == 2 ? len / 2 : len;
  for (size_t i = 0; i < frames && !stopReq;) {
    size_t n = 0;
    for (; n < 256 && i < frames; n++, i++) {
      int16_t l = info.nChans == 2 ? pcm[2 * i] : pcm[i];
      int16_t r = info.nChans == 2 ? pcm[2 * i + 1] : pcm[i];
      buf[2 * n] = l;
      buf[2 * n + 1] = r;
    }
    size_t w;
    i2s_write(I2S_PORT, buf, n * 4, &w, portMAX_DELAY);
  }
}

static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t rd16(const uint8_t *p) { return p[0] | (p[1] << 8); }

// 16-bit PCM WAV (MeloTTS via the Worker: 22.05 kHz mono)
static bool playWav(const uint8_t *data, size_t len) {
  size_t o = 12;
  uint32_t rate = 0;
  uint16_t ch = 0, bits = 0;
  while (o + 8 <= len) {
    uint32_t cl = rd32(data + o + 4);
    if (!memcmp(data + o, "fmt ", 4)) { ch = rd16(data + o + 10); rate = rd32(data + o + 12); bits = rd16(data + o + 22); }
    if (!memcmp(data + o, "data", 4)) {
      if (bits != 16 || !ch || !rate) return false;
      size_t n = min((size_t)cl, len - o - 8) / (2 * ch);
      MP3FrameInfo fi = {};
      fi.samprate = rate;
      fi.nChans = ch;
      const short *pcm = (const short *)(data + o + 8);
      for (size_t i = 0; i < n && !stopReq; i += 1024) {
        size_t k = min((size_t)1024, n - i);
        pcmOut(fi, (short *)(pcm + i * ch), k * ch, nullptr);
      }
      return true;
    }
    o += 8 + cl + (cl & 1);
  }
  return false;
}

bool playAudio(const uint8_t *data, size_t len) {
  if (recRunning || !data || !len) return false;
  xSemaphoreTake(i2sMutex, portMAX_DELAY);
  playing = true;
  stopReq = false;
  digitalWrite(PIN_PA_EN, HIGH);
  if (len > 12 && !memcmp(data, "RIFF", 4)) {
    playWav(data, len);
  } else {
    libhelix::MP3DecoderHelix *mp3 = new libhelix::MP3DecoderHelix(pcmOut);
    mp3->begin();
    const size_t step = 1024;
    for (size_t off = 0; off < len && !stopReq; off += step) mp3->write(data + off, min(step, len - off));
    mp3->end();
    delete mp3;
  }
  i2s_zero_dma_buffer(I2S_PORT);
  delay(50);
  digitalWrite(PIN_PA_EN, LOW);
  i2sSetRate(SAMPLE_RATE);
  playing = false;
  xSemaphoreGive(i2sMutex);
  return !stopReq;
}

void playStop() { stopReq = true; }
bool playActive() { return playing; }

void beep(int freq, int ms) {
  if (recRunning) {
    Serial.printf("beep skip rec=1\n");
    return;
  }
  if (playing) {
    Serial.printf("beep preempt play\n");
    playStop();
    for (int i = 0; i < 40 && playing; i++) delay(5);
  }
  if (freq < 200) freq = 200;
  if (freq > 2000) freq = 2000;
  if (ms < 80) ms = 80;
  if (ms > 400) ms = 400;
  uint32_t t0 = millis();
  Serial.printf("beep soft %d Hz %d ms vol=%u\n", freq, ms, (unsigned)volume);
  if (xSemaphoreTake(i2sMutex, pdMS_TO_TICKS(150)) != pdTRUE) {
    Serial.printf("beep mutex timeout after %u ms\n", (unsigned)(millis() - t0));
    playStop();
    if (xSemaphoreTake(i2sMutex, pdMS_TO_TICKS(200)) != pdTRUE) {
      Serial.println("beep abort: no i2sMutex");
      return;
    }
  }
  Serial.printf("beep got mutex +%u ms\n", (unsigned)(millis() - t0));
  uint8_t savedVol = volume;
  // Audible soft beep: track user volume, never whisper-quiet
  // PTT must be clearly audible: drive near 0 dB for the tone only
  es8311Write(0x31, 0x00);  // unmute
  audioSetVolume(100);
  i2sSetRate(SAMPLE_RATE);
  i2s_zero_dma_buffer(I2S_PORT);
  digitalWrite(PIN_PA_EN, HIGH);
  delay(45);  // PA soft-start
  int16_t buf[256];
  int total = SAMPLE_RATE * ms / 1000;
  const float twoPiF = 2.0f * 3.14159265f * (float)freq / (float)SAMPLE_RATE;
  int tick = 0;
  const int16_t peak = 22000;  // clearly audible soft sine (old square was 25000)
  while (tick < total) {
    int n = 0;
    for (; n < 128 && tick < total; n++, tick++) {
      float env = 1.0f;
      if (tick < 128) env = (float)tick / 128.0f;
      else if (tick > total - 128) env = (float)(total - tick) / 128.0f;
      int16_t s = (int16_t)(sinf(twoPiF * tick) * peak * env);
      buf[2 * n] = buf[2 * n + 1] = s;
    }
    size_t w = 0;
    if (i2s_write(I2S_PORT, buf, n * 4, &w, pdMS_TO_TICKS(100)) != ESP_OK) break;
  }
  delay(ms < 80 ? 80 : ms / 2);
  i2s_zero_dma_buffer(I2S_PORT);
  digitalWrite(PIN_PA_EN, LOW);
  volume = savedVol;
  audioSetVolume(savedVol);
  xSemaphoreGive(i2sMutex);
  Serial.printf("beep done +%u ms\n", (unsigned)(millis() - t0));
}

void audioBootChirp() {
  beep(523, 120);
  delay(40);
  beep(659, 140);
}

