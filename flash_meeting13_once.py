import esptool, hashlib, sys
from pathlib import Path
# meeting13 = meeting12 + first-chunk fix (BOOT release no longer stops the meeting mic), IMA ADPCM
# meeting uplink (4x smaller; needs Worker 1.5.9), FIFO chunk order, per-meeting-id event isolation,
# /end retry + take_ms, polls throttled to 20 s during a take, no Wi-Fi heal mid-take below streak 6.
# (was) meeting12 = meeting11 + verified-link Wi-Fi icon (grey "connecting" until first HTTPS ok, amber only
# after a real failure window, settle window before heal), gapless meeting capture (double-buffer cut,
# no silence trim, mic never pauses for uploads), chunk retry/requeue (audio kept), start retry,
# early-stop take kept, silent uploads (no "Uploading..." mid-meeting).
# net.cpp untouched (MD5 70d9e061...). espressif32@7.1.3. Pair with Worker 1.5.8.
# DIO, no erase: NVS not touched.
# Optional POCKET_FLASH_OUT (default: repo flash-out/). COM6 is the fallback serial port.
import os
HERE = Path(os.environ.get("POCKET_FLASH_OUT", str(Path(__file__).resolve().parent / "flash-out")))
fw = HERE / "firmware-meeting13.bin"
FW_SHA256 = os.environ.get("MEETING13_SHA256", "00f42ff172321e2f5fa837fb795ff7d72ba4010fe4a5f46e60323006006f97f0")
FW_SIZE = int(os.environ.get("MEETING13_SIZE", "3247760") or "0")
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
    raise SystemExit(f"firmware-meeting13.bin hash/size mismatch: {got} {gsz} want {FW_SHA256} {FW_SIZE}")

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
print("FLASH_OK meeting12", gsz)
print(">>> RELEASE BOOT NOW <<<")
