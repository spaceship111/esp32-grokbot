// meeting13: IMA ADPCM (4-bit) encoder for meeting chunks. 4x less Wi-Fi uplink than 16-bit PCM.
// Output layout (LE): "IMA1" | u32 rate | u32 nSamples | i16 predictor | u8 index | u8 0 | nibbles (low first).
// Worker 1.5.9 decodes it back to 16-bit WAV (wav.ts imaToWav) before storing the chunk.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
static const int16_t IMA_STEP_T[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060,
    1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484,
    7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
static const int8_t IMA_INDEX_T[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};
static const size_t IMA_HDR = 16;
static inline size_t imaEncodedSize(size_t n) { return IMA_HDR + (n + 1) / 2; }
// pcm: n mono samples. out must hold imaEncodedSize(n) bytes. Returns bytes written.
static size_t imaEncode(const int16_t *pcm, size_t n, uint32_t rate, uint8_t *out) {
  int32_t pred = n ? pcm[0] : 0;
  int idx = 0;
  memcpy(out, "IMA1", 4);
  for (int i = 0; i < 4; i++) out[4 + i] = (uint8_t)(rate >> (8 * i));
  for (int i = 0; i < 4; i++) out[8 + i] = (uint8_t)((uint32_t)n >> (8 * i));
  out[12] = (uint8_t)(pred & 0xff);
  out[13] = (uint8_t)((pred >> 8) & 0xff);
  out[14] = 0;
  out[15] = 0;
  uint8_t *d = out + IMA_HDR;
  memset(d, 0, (n + 1) / 2);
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
    else if (pred < -32768) pred = -32768;
    idx += IMA_INDEX_T[code];
    if (idx < 0) idx = 0;
    else if (idx > 88) idx = 88;
    if (i & 1) d[i >> 1] |= (uint8_t)(code << 4);
    else d[i >> 1] |= code;
  }
  return imaEncodedSize(n);
}
