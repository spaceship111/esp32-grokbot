// meeting20: Bluetooth phase 2 PTT over BLE (NimBLE-Arduino 1.4.x).
// GATT + ADPCM uplink/downlink + CTRL JSON. Wi-Fi / HTTPS path unchanged (net.cpp frozen).
// Wire protocol: ble_proto.h (= BleProtocol.kt).
#pragma once
#include <Arduino.h>
#include "ble_proto.h"

bool bleInit(const char *deviceId, const char *fw);
void bleLoop();
void bleSuspend();
void bleResume();
bool bleUp();
bool bleConnected();
bool bleEncrypted();
bool blePhoneOnline();
void bleLogMem(const char *tag);

bool bleSendCtrl(const char *jsonLine);
bool bleSendAudio(uint8_t type, uint8_t flags, uint16_t streamId, uint16_t seq,
                  uint16_t nSamples, int16_t startPred, uint8_t startIdx,
                  const uint8_t *payload, size_t payloadLen);
uint16_t bleSendPcmAdpcm(uint8_t type, uint16_t streamId, uint16_t *seqInOut,
                         const int16_t *pcm, size_t nSamples, bool isStart, bool isEnd,
                         int32_t *predInOut, int *idxInOut);
bool blePollCtrl(char *buf, size_t buflen);
uint16_t bleMtu();
// Non-owning pointer to completed TTS PCM; valid until next TTS stream starts.
bool bleTakeTtsPcm(const int16_t **pcmOut, size_t *nOut);
// meeting24: drop the TTS stream being received / waiting to play (BOOT interrupt). True if one was live.
bool bleTtsCancel();
