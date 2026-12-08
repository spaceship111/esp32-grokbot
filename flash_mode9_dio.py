"""Flash mode9 production DIO no-NVS."""
import os
import hashlib, sys, time
from pathlib import Path
try:
    import esptool
except ImportError:
    import subprocess
    subprocess.check_call([sys.executable, "-m", "pip", "install", "esptool", "-q"])
    import esptool

PORT = sys.argv[1] if len(sys.argv) > 1 else os.environ.get("POCKET_COM", "COM6")  # fallback serial port
BAUD = int(sys.argv[2]) if len(sys.argv) > 2 else 921600
HERE = Path(os.environ.get("POCKET_FLASH_OUT", str(Path(__file__).resolve().parent / "flash-out")))
parts = [
    (0x0, HERE / "bootloader.bin"),
    (0x8000, HERE / "partitions.bin"),
    (0xe000, HERE / "boot_app0.bin"),
    (0x10000, HERE / "firmware.bin"),
]
for off, p in parts:
    h = hashlib.sha256(p.read_bytes()).hexdigest()
    print(f"{p.name:16s} @ {off:#x}  {p.stat().st_size:8d} B  sha256={h[:16]}...")
cmd = ["--chip", "esp32s3", "--port", PORT, "--baud", str(BAUD),
       "--before", "default_reset", "--after", "hard_reset",
       "write_flash", "-z",
       "--flash_mode", "dio", "--flash_freq", "80m", "--flash_size", "16MB"]
for off, p in parts:
    cmd += [f"{off:#x}", str(p)]
print("esptool", " ".join(cmd))
esptool.main(cmd)
print("FLASH_OK mode9 dio no_nvs baud", BAUD)
