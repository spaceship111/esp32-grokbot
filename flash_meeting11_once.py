import esptool, hashlib, sys
from pathlib import Path
# meeting11 = meeting10 + stale meetingNetHold auto-clear (heal no longer blocked forever), dropped meeting jobs settle state, heal cap + idle reboot after 3 failed heals.
# net.cpp untouched (MD5 70d9e061...). espressif32@7.1.3. Worker stays 1.5.7.
# DIO, no erase: NVS not touched.
# Optional POCKET_FLASH_OUT (default: repo flash-out/). COM6 is the fallback serial port.
import os
HERE = Path(os.environ.get("POCKET_FLASH_OUT", str(Path(__file__).resolve().parent / "flash-out")))
fw = HERE / "firmware-meeting11.bin"
FW_SHA256 = os.environ.get("MEETING11_SHA256", "7259d13433b9be4b6133b1086a0650835bb38da30b7c7c9a18a3f9431f64f143")
FW_SIZE = int(os.environ.get("MEETING11_SIZE", "3241888") or "0")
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
    raise SystemExit(f"firmware-meeting11.bin hash/size mismatch: {got} {gsz} want {FW_SHA256} {FW_SIZE}")

def pick_port():
    if len(sys.argv) > 1 and sys.argv[1].upper().startswith("COM"):
        return sys.argv[1].upper()
    env = os.environ.get("POCKET_COM")
    if env:
        return env
    # Prefer Espressif USB Serial (VID 303A) when present and OK-looking via mode listing.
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
print("FLASH_OK meeting11", gsz)
print(">>> RELEASE BOOT NOW <<<")
