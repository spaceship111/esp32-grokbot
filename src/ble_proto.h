// pocket-grok BLE wire protocol v1 (badge side). meeting17: used by src/ble_link.cpp.
// Must match android-app/.../ble/BleProtocol.kt.
#pragma once
#include <stdint.h>

#define PG_BLE_PROTO 1
#define PG_UUID(s) "6e70" s "-7067-4b31-8000-706f636b6574"
#define PG_SVC_UUID        PG_UUID("0001")
#define PG_CTRL_TX_UUID    PG_UUID("0002")  // notify  badge->phone JSON lines
#define PG_CTRL_RX_UUID    PG_UUID("0003")  // write   phone->badge JSON lines
#define PG_AUDIO_UP_UUID   PG_UUID("0004")  // notify  badge->phone audio frames
#define PG_AUDIO_DOWN_UUID PG_UUID("0005")  // write-without-response phone->badge
#define PG_INFO_UUID       PG_UUID("0006")  // read    JSON

enum PgStream : uint8_t { PG_PTT = 1, PG_MEETING = 2, PG_TTS = 3, PG_UNLOCK = 4 };
enum PgFlag : uint8_t { PG_F_START = 1, PG_F_END = 2, PG_F_ABORT = 4 };

#pragma pack(push, 1)
struct PgFrameHdr {      // 8 bytes, little-endian
  uint8_t type;          // PgStream
  uint8_t flags;         // PgFlag
  uint16_t stream_id;
  uint16_t seq;
  uint16_t n_samples;
};
struct PgStartExtra {    // follows the header when flags & PG_F_START
  int16_t predictor;
  uint8_t index;
};
#pragma pack(pop)

// samples per notification at a negotiated ATT MTU (payload = MTU-3)
static inline uint16_t pgSamplesPerFrame(uint16_t mtu, bool start) {
  int b = (int)mtu - 3 - (int)sizeof(PgFrameHdr) - (start ? (int)sizeof(PgStartExtra) : 0);
  return b < 1 ? 2 : (uint16_t)(b * 2);
}
