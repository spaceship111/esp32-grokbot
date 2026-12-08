#pragma once
#include <Arduino.h>

// ---- Wi-Fi: saved networks in NVS, captive-portal setup ----
struct SavedNet { String ssid; String pass; };
int wifiSavedCount();
SavedNet wifiSaved(int i);
bool wifiSave(const String &ssid, const String &pass);  // newest first, max MAX_SAVED_NETWORKS
void wifiForget(const String &ssid);

bool wifiConnect(uint32_t timeoutMs);  // join the strongest saved network in range
bool wifiUp();
void wifiOff();

// Setup hotspot + captive portal. Returns AP name/password for the screen.
void portalStart(String &apName, String &apPass);
void portalLoop();     // call often while active
void portalStop();
bool portalActive();
bool portalGotNewNetwork();  // true once after the user saved a network

// ---- Worker API (HTTPS with pinned root CAs) ----
struct ApiResult {
  int status = -1;
  String body;
};
ApiResult apiPostWav(const char *path, const uint8_t *wav, size_t len, const String &bot, const String &lang);
ApiResult apiPostJson(const char *path, const String &json);
ApiResult apiGet(const String &path);
// Download binary (e.g. MP3) into a PSRAM buffer; caller frees.
uint8_t *apiDownload(const String &path, size_t *len, size_t maxLen = 1500000);

void timeSyncStart();  // NTP -> system time -> RTC
