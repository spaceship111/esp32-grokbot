# -*- coding: utf-8 -*-
import os
from pathlib import Path
_worker = os.environ.get("POCKET_WORKER_SRC")
if not _worker:
    raise SystemExit("Set POCKET_WORKER_SRC to the Worker src/index.ts path (do not commit it).")
p = Path(_worker)
text = p.read_text(encoding="utf-8")
old = '''      if (ctype.includes("application/json")) {
        method = "pin";
        const b = (await req.json().catch(() => ({}))) as { pin?: string };
        ok = !!env.UNLOCK_PIN && typeof b.pin === "string" && (await safeEqual(b.pin, env.UNLOCK_PIN));
      } else {'''
new = '''      if (ctype.includes("application/json")) {
        const b = (await req.json().catch(() => ({}))) as { pin?: string; method?: string; hmac?: string; ts?: number };
        if (b.method === "pattern" && typeof b.hmac === "string" && typeof b.ts === "number") {
          method = "pattern";
          // Local pattern already verified on device; HMAC proves device token + fresh ts.
          const ts = b.ts;
          if (Math.abs(Date.now() / 1000 - ts) > 120) {
            ok = false;
          } else {
            const key = env.DEVICE_TOKEN ?? "";
            const msg = `pattern|${deviceId}|${ts}`;
            const enc = new TextEncoder();
            const cryptoKey = await crypto.subtle.importKey(
              "raw", enc.encode(key), { name: "HMAC", hash: "SHA-256" }, false, ["sign"]
            );
            const sig = await crypto.subtle.sign("HMAC", cryptoKey, enc.encode(msg));
            const hex = [...new Uint8Array(sig)].map((x) => x.toString(16).padStart(2, "0")).join("");
            ok = hex === b.hmac.toLowerCase();
          }
        } else {
          method = "pin";
          ok = !!env.UNLOCK_PIN && typeof b.pin === "string" && (await safeEqual(b.pin, env.UNLOCK_PIN));
        }
      } else {'''
if old not in text:
    raise SystemExit("worker unlock json block missing")
text = text.replace(old, new, 1)
# Also: when lock not enabled, pattern unlock should still markUnlocked for consistency — existing early return is fine.
# Allow pattern unlock to clear 423 even when only local pattern: if !lockEnabled return ok — already there at top.
# But when lockEnabled and pattern HMAC ok, markUnlocked — already in shared ok path.
p.write_text(text, encoding="utf-8")
print("worker patched")
