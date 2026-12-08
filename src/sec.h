// Pattern lock secrets in NVS ns "sec" — never store plain pattern.
#pragma once
#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

#define SEC_PATTERN_MIN 5
#define SEC_PATTERN_MAX 9
#define SEC_FAIL_MAX 5
#define SEC_LOCKOUT_MS (10UL * 60UL * 1000UL)
#define SEC_ELEVATED_TTL_MS (15UL * 60UL * 1000UL)  // stub for gated bots

bool secPatternConfigured();
bool secPatternSet(const uint8_t *cells, size_t n);   // salt+SHA256; n in [5,9]
bool secPatternClear();
bool secPatternVerify(const uint8_t *cells, size_t n); // constant-time compare of hash

bool secCanAttempt();                 // false during lockout
uint32_t secLockoutRemainingMs();
void secRecordFail();                 // 5 fails -> 10 min
void secClearFails();
void secLockoutFor(uint32_t ms);      // lock5: mirror a server lockout (429 retry_after) locally

// lock4: local PIN (4-8 digits). Salted SHA-256 in ns "sec" keys "pin_salt"/"pin_hash".
// Never stored in plaintext. Shares the fail counter / lockout with the pattern.
#define SEC_PIN_MIN 4
#define SEC_PIN_MAX 8
bool secPinConfigured();
bool secPinSet(const char *digits);     // false if not 4-8 digits
bool secPinClear();
bool secPinVerify(const char *digits);  // constant-time compare of hash

// Proof for Worker: HMAC-SHA256(DEVICE_TOKEN, "pattern|" DEVICE_ID "|" ts_hex)
// Does not include the pattern. Returns lowercase hex (64 chars) or empty on error.
String secPatternUnlockHmac(uint32_t tsUnix);

// meeting23: per-device phone credential = HMAC-SHA256(DEVICE_TOKEN, "phone|" DEVICE_ID), lowercase hex.
// Sent to the app only over the bonded/encrypted BLE link; Worker 1.6.1 accepts it bound to DEVICE_ID.
String secPhoneToken();

// Elevated session stub (local only for MVP)
void secElevateNow();
bool secElevatedActive();
uint32_t secElevatedRemainingMs();
void secElevateClear();               // lock5: Worker said elevation expired -> ask for pattern/PIN again
