import sys
import os
from pathlib import Path
HERE = Path(os.environ.get("POCKET_FLASH_OUT", str(Path(__file__).resolve().parent.parent / "flash-out")))
fw = HERE / "firmware-tls3.bin"
parts = [
    (0x0, HERE / "bootloader.bin"),
    (0x8000, HERE / "partitions.bin"),
    (0xe000, HERE / "boot_app0.bin"),
    (0x10000, fw),
]
for off, p in parts:
    print(p.name, p.stat().st_size if p.exists() else -1, hex(off), "OK" if p.exists() else "MISSING")
    if not p.exists():
        raise SystemExit(f"missing {p}")
try:
    import esptool
except ImportError:
    _pio = os.environ.get("PLATFORMIO_CORE_DIR")
    if not _pio:
        raise SystemExit("esptool is not installed. Install it, or set PLATFORMIO_CORE_DIR to a PlatformIO Core checkout.")
    sys.path.insert(0, str(Path(_pio) / "packages" / "tool-esptoolpy"))
    import esptool
# COM6 is the fallback serial port. Override with POCKET_COM.
cmd = ["--chip", "esp32s3", "--port", os.environ.get("POCKET_COM", "COM6"), "--baud", "921600",
       "--before", "default_reset", "--after", "hard_reset",
       "write_flash", "-z",
       "--flash_mode", "dio", "--flash_freq", "80m", "--flash_size", "16MB"]
for off, p in parts:
    cmd += [hex(off), str(p)]
print("esptool", " ".join(cmd[:8]), "...")
esptool.main(cmd)
print("FLASH_OK tls3", fw.stat().st_size)
print("")
print("*** RELEASE BOOT now (unhold GPIO0) — otherwise screen stays black in download mode ***")
print("*** If still black: unplug USB, release BOOT, plug again ***")

