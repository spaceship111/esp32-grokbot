import esptool, hashlib
from pathlib import Path
# meeting8 = Working... while summary/STT; Meeting-bot-only UI/BOOT; transcript on phone mailbox (Worker 1.5.4).
# net.cpp untouched (MD5 70d9e061...). espressif32@7.1.3.
# DIO, no erase: NVS not touched.
import os
HERE = Path(os.environ.get("POCKET_FLASH_OUT", str(Path(__file__).resolve().parent / "flash-out")))
fw = HERE / "firmware-meeting8.bin"
FW_SHA256 = os.environ.get("MEETING8_SHA256", "3649c6e995244109b96d187e71ce16ba8f0e14d66668be5a5f2acc9b245b7f12")
FW_SIZE = int(os.environ.get("MEETING8_SIZE", "3239056") or "0")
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
    raise SystemExit(f"firmware-meeting8.bin hash/size mismatch: {got} {gsz} want {FW_SHA256} {FW_SIZE}")
print("Badge must be in download mode (hold BOOT while plugging USB).")
port = os.environ.get("POCKET_COM", "COM6")  # fallback serial port
cmd = ["--chip", "esp32s3", "--port", port, "--baud", "921600",
       "--before", "default_reset", "--after", "hard_reset",
       "write_flash", "-z",
       "--flash_mode", "dio", "--flash_freq", "80m", "--flash_size", "16MB"]
for off, p in parts:
    cmd += [hex(off), str(p)]
esptool.main(cmd)
print("FLASH_OK meeting8", gsz)
print(">>> RELEASE BOOT NOW <<<")
