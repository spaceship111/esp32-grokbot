#include "sec.h"
#include "config.h"
#include <Preferences.h>
#include <mbedtls/md.h>
#include <mbedtls/sha256.h>
#include <esp_random.h>
#include <string.h>

static Preferences secPrefs;
static uint32_t elevatedUntil = 0;

static void openRw() { secPrefs.begin("sec", false); }
static void openRo() { secPrefs.begin("sec", true); }
static void closeP() { secPrefs.end(); }

bool secPatternConfigured() {
  openRo();
  size_t n = secPrefs.getBytesLength("phash");
  closeP();
  return n == 32;
}

bool secPatternSet(const uint8_t *cells, size_t n) {
  if (!cells || n < SEC_PATTERN_MIN || n > SEC_PATTERN_MAX) return false;
  for (size_t i = 0; i < n; i++) if (cells[i] > 8) return false;
  uint8_t salt[16];
  esp_fill_random(salt, sizeof salt);
  uint8_t hash[32];
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  mbedtls_sha256_starts(&ctx, 0);
  mbedtls_sha256_update(&ctx, salt, sizeof salt);
  mbedtls_sha256_update(&ctx, cells, n);
  mbedtls_sha256_finish(&ctx, hash);
  mbedtls_sha256_free(&ctx);
  openRw();
  secPrefs.putBytes("salt", salt, sizeof salt);
  secPrefs.putBytes("phash", hash, sizeof hash);
  secPrefs.putUChar("plen", (uint8_t)n);
  secPrefs.putUChar("fails", 0);
  secPrefs.putULong("lockout", 0);
  closeP();
  memset(hash, 0, sizeof hash);
  return true;
}

bool secPatternClear() {
  openRw();
  secPrefs.remove("salt");
  secPrefs.remove("phash");
  secPrefs.remove("plen");
  secPrefs.putUChar("fails", 0);
  secPrefs.putULong("lockout", 0);
  closeP();
  return true;
}

bool secPatternVerify(const uint8_t *cells, size_t n) {
  if (!cells || n < SEC_PATTERN_MIN || n > SEC_PATTERN_MAX) return false;
  for (size_t i = 0; i < n; i++) if (cells[i] > 8) return false;
  openRo();
  uint8_t salt[16], stored[32];
  size_t sn = secPrefs.getBytes("salt", salt, sizeof salt);
  size_t hn = secPrefs.getBytes("phash", stored, sizeof stored);
  closeP();
  if (sn != 16 || hn != 32) return false;
  uint8_t hash[32];
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  mbedtls_sha256_starts(&ctx, 0);
  mbedtls_sha256_update(&ctx, salt, sizeof salt);
  mbedtls_sha256_update(&ctx, cells, n);
  mbedtls_sha256_finish(&ctx, hash);
  mbedtls_sha256_free(&ctx);
  uint8_t diff = 0;
  for (int i = 0; i < 32; i++) diff |= hash[i] ^ stored[i];
  memset(hash, 0, sizeof hash);
  memset(stored, 0, sizeof stored);
  return diff == 0;
}

// ---- lock4: local PIN ----
static bool pinDigitsOk(const char *d, size_t *nOut) {
  if (!d) return false;
  size_t n = strnlen(d, SEC_PIN_MAX + 1);
  if (n < SEC_PIN_MIN || n > SEC_PIN_MAX) return false;
  for (size_t i = 0; i < n; i++) if (d[i] < '0' || d[i] > '9') return false;
  *nOut = n;
  return true;
}

static void pinHash(const uint8_t *salt, const char *d, size_t n, uint8_t *out) {
  static const char dom[] = "pin|";  // domain-separate from the pattern hash
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  mbedtls_sha256_starts(&ctx, 0);
  mbedtls_sha256_update(&ctx, salt, 16);
  mbedtls_sha256_update(&ctx, (const uint8_t *)dom, sizeof dom - 1);
  mbedtls_sha256_update(&ctx, (const uint8_t *)d, n);
  mbedtls_sha256_finish(&ctx, out);
  mbedtls_sha256_free(&ctx);
}

bool secPinConfigured() {
  openRo();
  size_t h = secPrefs.getBytesLength("pin_hash");
  size_t s = secPrefs.getBytesLength("pin_salt");
  closeP();
  return h == 32 && s == 16;
}

bool secPinSet(const char *digits) {
  size_t n = 0;
  if (!pinDigitsOk(digits, &n)) return false;
  uint8_t salt[16], hash[32];
  esp_fill_random(salt, sizeof salt);
  pinHash(salt, digits, n, hash);
  openRw();
  size_t a = secPrefs.putBytes("pin_salt", salt, sizeof salt);
  size_t b = secPrefs.putBytes("pin_hash", hash, sizeof hash);
  closeP();
  memset(hash, 0, sizeof hash);
  return a == sizeof salt && b == sizeof hash;
}

bool secPinClear() {
  openRw();
  secPrefs.remove("pin_salt");
  secPrefs.remove("pin_hash");
  closeP();
  return true;
}

bool secPinVerify(const char *digits) {
  size_t n = 0;
  if (!pinDigitsOk(digits, &n)) return false;
  openRo();
  uint8_t salt[16], stored[32];
  size_t sn = secPrefs.getBytes("pin_salt", salt, sizeof salt);
  size_t hn = secPrefs.getBytes("pin_hash", stored, sizeof stored);
  closeP();
  if (sn != 16 || hn != 32) return false;  // no PIN set -> never matches
  uint8_t hash[32];
  pinHash(salt, digits, n, hash);
  uint8_t diff = 0;
  for (int i = 0; i < 32; i++) diff |= hash[i] ^ stored[i];
  memset(hash, 0, sizeof hash);
  memset(stored, 0, sizeof stored);
  return diff == 0;
}

bool secCanAttempt() {
  openRo();
  uint32_t until = secPrefs.getULong("lockout", 0);
  closeP();
  return millis() >= until;
}

uint32_t secLockoutRemainingMs() {
  openRo();
  uint32_t until = secPrefs.getULong("lockout", 0);
  closeP();
  uint32_t now = millis();
  return until > now ? until - now : 0;
}

void secRecordFail() {
  openRw();
  uint8_t fails = secPrefs.getUChar("fails", 0);
  fails = (fails < 255) ? fails + 1 : 255;
  secPrefs.putUChar("fails", fails);
  if (fails >= SEC_FAIL_MAX) {
    secPrefs.putULong("lockout", millis() + SEC_LOCKOUT_MS);
    secPrefs.putUChar("fails", 0);
  }
  closeP();
}

void secLockoutFor(uint32_t ms) {
  if (ms > SEC_LOCKOUT_MS) ms = SEC_LOCKOUT_MS;
  openRw();
  secPrefs.putUChar("fails", 0);
  secPrefs.putULong("lockout", millis() + ms);
  closeP();
}

void secClearFails() {
  openRw();
  secPrefs.putUChar("fails", 0);
  secPrefs.putULong("lockout", 0);
  closeP();
}

static void toHex(const uint8_t *in, size_t n, char *out) {
  static const char *h = "0123456789abcdef";
  for (size_t i = 0; i < n; i++) {
    out[i * 2] = h[in[i] >> 4];
    out[i * 2 + 1] = h[in[i] & 0xf];
  }
  out[n * 2] = 0;
}

String secPatternUnlockHmac(uint32_t tsUnix) {
  char msg[96];
  snprintf(msg, sizeof msg, "pattern|%s|%lu", DEVICE_ID, (unsigned long)tsUnix);
  const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (!info) return String();
  uint8_t mac[32];
  const char *key = DEVICE_TOKEN;
  if (mbedtls_md_hmac(info, (const uint8_t *)key, strlen(key),
                      (const uint8_t *)msg, strlen(msg), mac) != 0) {
    return String();
  }
  char hex[65];
  toHex(mac, 32, hex);
  memset(mac, 0, sizeof mac);
  return String(hex);
}

String secPhoneToken() {
  char msg[80];
  snprintf(msg, sizeof msg, "phone|%s", DEVICE_ID);
  const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (!info) return String();
  uint8_t mac[32];
  const char *key = DEVICE_TOKEN;
  if (mbedtls_md_hmac(info, (const uint8_t *)key, strlen(key),
                      (const uint8_t *)msg, strlen(msg), mac) != 0) {
    return String();
  }
  char hex[65];
  toHex(mac, 32, hex);
  memset(mac, 0, sizeof mac);
  return String(hex);
}

void secElevateNow() { elevatedUntil = millis() + SEC_ELEVATED_TTL_MS; }
bool secElevatedActive() { return elevatedUntil && millis() < elevatedUntil; }
void secElevateClear() { elevatedUntil = 0; }
uint32_t secElevatedRemainingMs() {
  if (!secElevatedActive()) return 0;
  return elevatedUntil - millis();
}
