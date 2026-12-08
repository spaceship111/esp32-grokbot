# meeting18 = meeting17 with Bluetooth and Wi-Fi made mutually exclusive (meeting17 aborted ~7 s after boot: 'Should enable WiFi modem sleep'
# when both WiFi and Bluetooth are enabled; BLE+Wi-Fi also left ~27 KB internal heap). Wi-Fi mode at boot exactly like meeting16:
# no BLE init, no NimBLE heap. Settings -> 'Bluetooth mode: off' switches Wi-Fi OFF then starts NimBLE ('PocketGrok', same GATT,
# heartbeat, Just Works bonding); same entry, lock, sleep, or 10 min without a phone -> NimBLEDevice::deinit(true) + Wi-Fi back.
# Keeps meeting17 Meeting-bot start-state fix. net.cpp untouched (MD5 70d9e061...). Worker unchanged (1.5.10).
# DIO, no erase: app NVS keys untouched (NimBLE bond store only, on bonding).
# (was) # meeting17 = meeting16 + Meeting-bot start-state fix (boot/wake/unlock sync meeting mode, 'BOOT = start' without a bot swap)
# + Bluetooth phase 1 (NimBLE-Arduino 1.4.3: 'PocketGrok' advertises service 6e700001-..., Just Works LE SC bonding,
# stub GATT, CTRL_TX heartbeat; BLE deinit during light sleep). Wi-Fi/HTTPS path unchanged; net.cpp untouched (MD5 70d9e061...).
# Worker unchanged (pair with 1.5.10). DIO, no erase: app NVS keys untouched (NimBLE bond store only, on bonding).
# (was) # meeting16 = meeting15 + 25 s meeting chunks (IMA ~200 KB each; double-buffered 30 s PSRAM, mic never pauses),
# no mailbox polls while meeting chunks are uploading/pending, 'Uploading n left' after stop with a 3 min
# drain limit (then gives up cleanly: partial transcript + 'Upload timed out' notice), per-chunk upload
# timing on serial (up_ms, KB/s, since_enqueue_ms). Keeps meeting15 'No connection' BOOT gate, meeting14
# join fix, offline stop. net.cpp untouched (MD5 70d9e061...). espressif32@7.1.3. Pair with Worker 1.5.10
# (deploy Worker FIRST). DIO, no erase: NVS not touched.
# (was) meeting15 = meeting14 + BOOT connectivity gate: no mic/meeting start/send unless the link icon is green
# (verified HTTPS); shows 'No connection' / 'No connection yet' + error beep. Stopping a running meeting
# still works offline (uploads keep retrying). Pattern/PIN unlock and Wi-Fi setup unaffected.
import esptool, hashlib, sys
from pathlib import Path
# meeting14 = meeting13 + Wi-Fi join deadlock fix (stop stale auto-reconnect before scan, join backoff), E_WIFI not user activity (screen can sleep), no polls while join paused. Worker 1.5.9 unchanged.
# meeting13 = meeting12 + first-chunk fix (BOOT release no longer stops the meeting mic), IMA ADPCM
# meeting uplink (4x smaller; needs Worker 1.5.9), FIFO chunk order, per-meeting-id event isolation,
# /end retry + take_ms, polls throttled to 20 s during a take, no Wi-Fi heal mid-take below streak 6.
# (was) meeting12 = meeting11 + verified-link Wi-Fi icon (grey "connecting" until first HTTPS ok, amber only
# after a real failure window, settle window before heal), gapless meeting capture (double-buffer cut,
# no silence trim, mic never pauses for uploads), chunk retry/requeue (audio kept), start retry,
# early-stop take kept, silent uploads (no "Uploading..." mid-meeting).
# net.cpp untouched (MD5 70d9e061...). espressif32@7.1.3. Pair with Worker 1.5.9.
# DIO, no erase: NVS not touched.
# Optional POCKET_FLASH_OUT (default: repo flash-out/). COM6 is the fallback serial port.
import os
HERE = Path(os.environ.get("POCKET_FLASH_OUT", str(Path(__file__).resolve().parent / "flash-out")))
fw = HERE / "firmware-meeting18.bin"
FW_SHA256 = os.environ.get("MEETING18_SHA256", "5745ad485afddb7d87153eeacc4079609ce7482ca56b4aeb503862ba29e541b9")
FW_SIZE = int(os.environ.get("MEETING18_SIZE", "3422816") or "0")
parts = [
    (0x0, HERE / "bootloader.bin"),
    (0x8000, HERE / "partitions.bin"),
    (0xe000, HERE / "boot_app0.bin"),
    (0x10000, fw),
]
for off, p in parts:
    print(p.name, p.stat().st_size if p.exists() else -1, hex(off), "exists" if p.exists() else "MISSING")
    if not p.exists():
        raise SystemExit(f"missing {p}")
got = hashlib.sha256(fw.read_bytes()).hexdigest()
gsz = fw.stat().st_size
print("sha256", got, "size", gsz)
if got != FW_SHA256 or gsz != FW_SIZE:
    raise SystemExit(f"firmware-meeting18.bin hash/size mismatch: {got} {gsz} want {FW_SHA256} {FW_SIZE}")

def pick_port():
    if len(sys.argv) > 1 and sys.argv[1].upper().startswith("COM"):
        return sys.argv[1].upper()
    env = os.environ.get("POCKET_COM")
    if env:
        return env
    # Prefer Espressif USB Serial (VID 303A) when present.
    try:
        import serial.tools.list_ports as lp
        ports = list(lp.comports())
        for p in ports:
            blob = f"{p.device} {p.description} {p.hwid}".upper()
            if "303A" in blob or "ESPRESSIF" in blob or "USB JTAG" in blob or "USB SERIAL DEVICE" in blob:
                print("auto-picked", p.device, p.description)
                return p.device
    except Exception as e:
        print("port auto-detect skipped:", e)
    return "COM6"  # fallback serial port

port = pick_port()
print("Badge must be in download mode (hold BOOT while plugging USB).")
print("Using port", port)
cmd = ["--chip", "esp32s3", "--port", port, "--baud", "921600",
       "--before", "default_reset", "--after", "hard_reset",
       "write_flash", "-z",
       "--flash_mode", "dio", "--flash_freq", "80m", "--flash_size", "16MB"]
for off, p in parts:
    cmd += [hex(off), str(p)]
esptool.main(cmd)
print("FLASH_OK meeting18", gsz)
print(">>> RELEASE BOOT NOW <<<")
