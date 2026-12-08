# meeting16 = meeting15 + 25 s meeting chunks, no mailbox polls while meeting chunks are pending,
# "Uploading n left" after stop with a 3 min post-stop upload limit, per-chunk upload timing on serial.
# main.cpp only. net.cpp untouched.
import sys
from pathlib import Path
p = Path(sys.argv[1] if len(sys.argv) > 1 else "src/main.cpp")
s = p.read_text(encoding="utf-8")
def rep(old, new, count=1):
    global s
    n = s.count(old)
    assert n == count, (n, old[:90])
    s = s.replace(old, new)

# A. Job enqueue time + abort id (net task drops chunks of a take whose post-stop upload timed out)
rep("""  uint8_t tries;  // meeting12: meeting chunk upload attempts so far (requeue with backoff)
};""", """  uint8_t tries;  // meeting12: meeting chunk upload attempts so far (requeue with backoff)
  uint32_t enqMs; // meeting16: millis() at first enqueue (queue wait in the per-chunk log)
};
// meeting16: meeting_id whose post-stop upload hit MEETING_DRAIN_LIMIT_MS. Written by the UI loop before
// it enqueues /end (queue = barrier); the net task drops still-queued chunks of that take.
static char meetingAbortId[64] = "";""")

# B. handleJob: drop aborted take's queued chunks before any network work
rep("""  if (j.type == J_POLL) pollQueued = false;
  netSelfHeal(jobName(j.type));  // lock5c""", """  if (j.type == J_POLL) pollQueued = false;
  if (j.type == J_MEET_CHUNK && meetingAbortId[0] && strcmp(j.arg, meetingAbortId) == 0) {  // meeting16
    Serial.printf("meeting chunk seq=%d DROPPED (post-stop upload limit hit) bytes=%u queued_ms=%lu\\n", j.id,
                  (unsigned)j.len, (unsigned long)(millis() - j.enqMs));
    free(j.data);
    return;
  }
  netSelfHeal(jobName(j.type));  // lock5c""")

# requeue: never requeue an aborted take
rep("""  if (j.type != J_MEET_CHUNK) return false;
  bool retryable""", """  if (j.type != J_MEET_CHUNK) return false;
  if (meetingAbortId[0] && strcmp(j.arg, meetingAbortId) == 0) return false;  // meeting16
  bool retryable""")

# chunk MEET_FAIL posts carry c=1 so late results of an aborted take can be told from an /end failure
rep("""      post(E_MEET, MEET_FAIL, j.type == J_MEET_CHUNK ? j.id : 0, 0, new String("No Wi-Fi"),""",
    """      post(E_MEET, MEET_FAIL, j.type == J_MEET_CHUNK ? j.id : 0, j.type == J_MEET_CHUNK ? 1 : 0, new String("No Wi-Fi"),""")

# D. per-chunk upload timing
rep("""      ApiResult r = dPostWav("meet_chunk", path.c_str(), j.data, j.len, BOTS[botIdx].id, sttLang);
      meetingNetHoldKick();  // apiPostWav re-enables sleep on exit
      Serial.printf("meeting chunk seq=%d try=%d HTTP %d bytes=%u\\n", j.id, j.tries + 1, r.status, (unsigned)j.len);""",
"""      uint32_t upT0 = millis();
      uint32_t waitedMs = upT0 - j.enqMs;
      ApiResult r = dPostWav("meet_chunk", path.c_str(), j.data, j.len, BOTS[botIdx].id, sttLang);
      uint32_t upMs = millis() - upT0;
      meetingNetHoldKick();  // apiPostWav re-enables sleep on exit
      // meeting16: time per chunk upload (includes TLS handshake + apiPostWav's own one retry).
      Serial.printf("meeting chunk seq=%d try=%d HTTP %d bytes=%u up_ms=%lu rate=%.1fKB/s since_enqueue_ms=%lu\\n",
                    j.id, j.tries + 1, r.status, (unsigned)j.len, (unsigned long)upMs,
                    upMs ? (double)j.len / 1.024 / (double)upMs : 0.0, (unsigned long)waitedMs);""")
rep("""      post(E_MEET, MEET_FAIL, j.id, 0, new String(r.status < 0 ? String("Chunk ") + httpFailMsg(r.status) : String("Chunk fail (") + r.status + ")"),""",
    """      post(E_MEET, MEET_FAIL, j.id, 1, new String(r.status < 0 ? String("Chunk ") + httpFailMsg(r.status) : String("Chunk fail (") + r.status + ")"),""")

# enqueue stamps time
rep("""  Job j{t, data, len, id, {0}, 0};
  strlcpy(j.arg, arg ? arg : "", sizeof j.arg);""", """  Job j{t, data, len, id, {0}, 0, millis()};
  strlcpy(j.arg, arg ? arg : "", sizeof j.arg);""")

# B2. constants
rep("""static const uint32_t MEETING_CHUNK_MS = 8000;  // ~8 s WAV @ 16 kHz ≈ 256 KB""",
"""// meeting16: 25 s chunks (was 8 s). Every chunk is a fresh TLS handshake on the badge (frozen net.cpp),
// so fewer, bigger chunks cut the per-chunk overhead ~3x. IMA ADPCM: 25 s ≈ 200 KB on the wire
// (Worker decodes to an 800 KB WAV; per-chunk cap 1.2 MB). Must stay below the 30 s capture buffer.
static const uint32_t MEETING_CHUNK_MS = 25000;""")
rep("""static const int MEETING_MAX_PENDING = 4;
static const int MEETING_HARD_PENDING = 8;
static const size_t MEETING_FORCE_CUT_SAMPLES = 16000u * 26u;  // 26 s of the 30 s buffer""",
"""static const int MEETING_MAX_PENDING = 3;   // meeting16: 3 x ~200 KB queued (was 4 x 8 s)
static const int MEETING_HARD_PENDING = 6;
static const size_t MEETING_FORCE_CUT_SAMPLES = 16000u * 28u;  // meeting16: 28 s of the 30 s buffer (was 26 s)
// meeting16: after BOOT=stop, give the remaining uploads at most this long, then /end with what arrived.
static const uint32_t MEETING_DRAIN_LIMIT_MS = 180000;
static uint32_t meetingStopSinceMs = 0;     // when meetingStopping became true (0 = not stopping)
static int meetingDrainDropped = 0;         // chunks given up by the drain limit (for the end notice)""")

# G. Uploading n left
rep("""  if (meetingPendingUploads > 0)
    uiSetStatus(meetingPendingUploads == 1 ? "Uploading..." : "Uploading...");
  else
    uiSetStatus("Uploading...");
}""", """  char buf[48];
  meetingUploadLine(buf, sizeof buf);
  uiSetStatus(buf);
}""")
rep("""static void meetingPaintUploading() {""", """static void meetingUploadLine(char *buf, size_t n) {
  // meeting16: "Uploading 3 left" (chunks queued or in flight after stop).
  if (meetingPendingUploads > 0) snprintf(buf, n, "Uploading %d left", meetingPendingUploads);
  else snprintf(buf, n, "Uploading...");
}

static void meetingPaintUploading() {""")
rep("""          uiSetMicLevel(0);
          uiSetStatus("Uploading...");
        } else if (meetingBusy) {""", """          uiSetMicLevel(0);
          char ub[48];
          meetingUploadLine(ub, sizeof ub);  // meeting16
          uiSetStatus(ub);
        } else if (meetingBusy) {""")
# forward decl so renderTurn (above) can use it
rep("""static void meetingRecLine(char *buf, size_t n);  // meeting12: shared Recording status line""",
"""static void meetingRecLine(char *buf, size_t n);  // meeting12: shared Recording status line
static void meetingUploadLine(char *buf, size_t n);  // meeting16: "Uploading n left\"""")

# F. drain limit in meetingTick
rep("""static void meetingTick() {
  // meeting6: also tick while provisional mic is open (start pending, id not yet known).
  if (!meetingActive && !(meetingStartPending && meetingRec)) return;""",
"""static void meetingTick() {
  // meeting16: post-stop upload clock (covers every path that sets meetingStopping).
  if (meetingStopping && meetingActive) {
    if (!meetingStopSinceMs) {
      meetingStopSinceMs = millis();
      if (!meetingStopSinceMs) meetingStopSinceMs = 1;
      Serial.printf("meeting stop: draining %d chunk(s), limit %lus\\n", meetingPendingUploads,
                    (unsigned long)(MEETING_DRAIN_LIMIT_MS / 1000));
    }
  } else if (!meetingStopping) {
    meetingStopSinceMs = 0;
  }
  // meeting6: also tick while provisional mic is open (start pending, id not yet known).
  if (!meetingActive && !(meetingStartPending && meetingRec)) return;
  if (meetingStopping && !meetingRec) {  // meeting16: keep "Uploading n left" fresh
    static uint32_t lastUpPaint = 0;
    if (millis() - lastUpPaint >= 1000) { lastUpPaint = millis(); meetingPaintUploading(); }
  }
  if (meetingActive && meetingStopping && !meetingRec && meetingPendingUploads > 0 && meetingStopSinceMs &&
      millis() - meetingStopSinceMs >= MEETING_DRAIN_LIMIT_MS) {
    // meeting16: give up cleanly. Chunk in flight (if any) still finishes before /end (FIFO); the
    // still-queued ones are dropped by the net task. Worker transcribes what arrived (partial).
    meetingDrainDropped = meetingPendingUploads;
    strlcpy(meetingAbortId, meetingId, sizeof meetingAbortId);
    Serial.printf("meeting post-stop upload limit %lus hit after %lums: %d chunk(s) not sent -> /end with what arrived\\n",
                  (unsigned long)(MEETING_DRAIN_LIMIT_MS / 1000), (unsigned long)(millis() - meetingStopSinceMs),
                  meetingDrainDropped);
    meetingLostChunks += meetingDrainDropped;
    meetingPendingUploads = 0;
    beep(280, 100);
    showNotice("Upload timed out", 3000, T_IDLE, "meet drain limit", MOOD_ERROR);
  }""")
rep("""    Serial.printf("meeting end id=%s chunks_sent=%d lost=%d\\n", meetingId, meetingSeq, meetingLostChunks);""",
"""    Serial.printf("meeting end id=%s chunks=%d lost=%d drain_ms=%lu\\n", meetingId, meetingSeq, meetingLostChunks,
                  (unsigned long)(meetingStopSinceMs ? millis() - meetingStopSinceMs : 0));""")

# E. ignore late chunk results of an aborted take
rep("""        if (live && strcmp(evId, meetingId) != 0) {""",
"""        bool abortedChunk = meetingAbortId[0] && strcmp(evId, meetingAbortId) == 0 &&
                            (e.a == MEET_CHUNK_OK || e.a == MEET_RETRY || (e.a == MEET_FAIL && e.c == 1));  // meeting16
        if (abortedChunk || (live && strcmp(evId, meetingId) != 0)) {""")

# MEET_ENDED notice: partial
rep("""        showNotice(meetingUiLive() ? "Working..." : "Meeting done",
                   2500, T_IDLE, "meet ended", MOOD_WORK);""",
"""        if (meetingDrainDropped > 0) {  // meeting16: clear message after the post-stop limit
          char pb[64];
          snprintf(pb, sizeof pb, "Partial transcript: %d part%s not sent", meetingDrainDropped,
                   meetingDrainDropped == 1 ? "" : "s");
          meetingDrainDropped = 0;
          showNotice(pb, 4500, T_IDLE, "meet ended partial", MOOD_WORK);
        } else {
          showNotice(meetingUiLive() ? "Working..." : "Meeting done",
                     2500, T_IDLE, "meet ended", MOOD_WORK);
        }""")
# reset drop count at a new take
rep("""  meetingLostChunks = 0;
  meetingNetWeak = false;
  free(meetingEarlyWav);""", """  meetingLostChunks = 0;
  meetingDrainDropped = 0;  // meeting16
  meetingNetWeak = false;
  free(meetingEarlyWav);""")

# H. no mailbox polls while meeting chunks are pending / post-stop drain
rep("""  if (meetingTakeLive() || meetingPendingUploads > 0) pollEvery = 20000u;
  bool joinPaused = !wifiUp() && netNextJoinMs && (int32_t)(now - netNextJoinMs) < 0;  // meeting14
  if (!locked && !pollQueued && !portalActive() && !joinPaused && now - lastPoll >= pollEvery) {""",
"""  if (meetingTakeLive() || meetingPendingUploads > 0) pollEvery = 20000u;
  // meeting16: no mailbox poll at all while this take has chunks queued/in flight or is draining after
  // stop (each poll is a full TLS handshake ahead of the next chunk). MEET_ENDED enqueues one poll.
  bool meetUplinkBusy = meetingTakeLive() && (meetingPendingUploads > 0 || meetingStopping);
  bool joinPaused = !wifiUp() && netNextJoinMs && (int32_t)(now - netNextJoinMs) < 0;  // meeting14
  if (!locked && !pollQueued && !portalActive() && !joinPaused && !meetUplinkBusy && now - lastPoll >= pollEvery) {""")

p.write_text(s, encoding="utf-8")
print("meeting16 patch OK", p)

# keep the "Upload timed out" notice visible (Working shows once it expires; meetingBusy is set)
s = p.read_text(encoding="utf-8")
old = """    if (meetingUiLive()) {
      meetingBusy = true;
      uiSetMood(MOOD_WORK);
      uiSetBusy("Working");
    }"""
new = """    if (meetingUiLive()) {
      meetingBusy = true;
      if (!meetingDrainDropped) {  // meeting16: else the "Upload timed out" notice stays up
        uiSetMood(MOOD_WORK);
        uiSetBusy("Working");
      }
    }"""
assert s.count(old) == 1
s = s.replace(old, new)
p.write_text(s, encoding="utf-8")
print("meeting16 patch part 2 OK")
