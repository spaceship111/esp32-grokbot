import os
import esptool
from pathlib import Path
HERE = Path(os.environ.get("POCKET_FLASH_OUT", str(Path(__file__).resolve().parent.parent / "flash-out")))
fw = HERE / "firmware-pattern.bin"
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
# COM6 is the fallback serial port. Override with POCKET_COM.
cmd = ["--chip", "esp32s3", "--port", os.environ.get("POCKET_COM", "COM6"), "--baud", "921600",
       "--before", "default_reset", "--after", "hard_reset",
       "write_flash", "-z",
       "--flash_mode", "dio", "--flash_freq", "80m", "--flash_size", "16MB"]
for off, p in parts:
    cmd += [hex(off), str(p)]
esptool.main(cmd)
print("FLASH_OK pattern", fw.stat().st_size)
