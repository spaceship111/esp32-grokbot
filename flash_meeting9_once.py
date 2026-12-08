import esptool, hashlib
from pathlib import Path
# meeting9 = "Summary is coming..." until summary reply; Worker 1.5.5 transcript to bot webhook+phone.
# net.cpp untouched (MD5 70d9e061...). espressif32@7.1.3.
# DIO, no erase: NVS not touched.
import os
HERE = Path(os.environ.get("POCKET_FLASH_OUT", str(Path(__file__).resolve().parent / "flash-out")))
fw = HERE / "firmware-meeting9.bin"
FW_SHA256 = os.environ.get("MEETING9_SHA256", "3161cce4f15312cbd102bb7b67cf1412096e9e9b7bf304b1458bf7c86846eef6")
FW_SIZE = int(os.environ.get("MEETING9_SIZE", "3239248") or "0")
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
    raise SystemExit(f"firmware-meeting9.bin hash/size mismatch: {got} {gsz} want {FW_SHA256} {FW_SIZE}")
print("Badge must be in download mode (hold BOOT while plugging USB).")
port = os.environ.get("POCKET_COM", "COM6")  # fallback serial port
cmd = ["--chip", "esp32s3", "--port", port, "--baud", "921600",
       "--before", "default_reset", "--after", "hard_reset",
       "write_flash", "-z",
       "--flash_mode", "dio", "--flash_freq", "80m", "--flash_size", "16MB"]
for off, p in parts:
    cmd += [hex(off), str(p)]
esptool.main(cmd)
print("FLASH_OK meeting9", gsz)
print(">>> RELEASE BOOT NOW <<<")
