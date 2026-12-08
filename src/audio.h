#pragma once
#include <Arduino.h>

bool audioInit();
void audioSetVolume(uint8_t percent);  // 0..100

// Recording (16 kHz mono 16-bit). Runs in its own task between start/stop.
// meeting12: continuous=true never auto-stops at MAX_RECORD_SEC (samples past a full buffer are
// dropped and counted) and enables recordCut() — a gapless double-buffer swap.
bool recordStart(bool continuous = false);
// Stops and returns a WAV file in PSRAM (caller frees with free()). len=0 if too short.
// trim=false (meeting12): no silence trim and no 250 ms minimum — keep every sample.
uint8_t *recordStop(size_t *wavLen, uint32_t *durationMs, bool trim = true);
// meeting12: while a continuous take runs, hand back everything captured so far as a WAV and keep
// recording into the other buffer with no gap (no task restart, no DMA zeroing, no trim).
// Returns nullptr (len 0) if nothing was captured or PSRAM is short; the samples stay buffered then.
uint8_t *recordCut(size_t *wavLen, uint32_t *durationMs);
size_t recordBufferedSamples();
// meeting20: copy+consume up to maxN samples from the active buffer (BLE live stream).
size_t recordDrainPcm(int16_t *out, size_t maxN);   // samples waiting in the active buffer
uint32_t recordDroppedSamples();  // samples lost because the buffer was full (since recordStart)
bool recordActive();
int recordLevel();  // 0..100 rough mic level for the UI

// Playback of a WAV (16-bit PCM) or MP3 buffer (blocking, call from a worker task).
bool playAudio(const uint8_t *data, size_t len);
void playStop();
bool playActive();
// Short beep feedback.
void beep(int freq, int ms);
void audioBootChirp();  // two tones after audioInit
