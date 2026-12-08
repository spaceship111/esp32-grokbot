import os
import esptool
from pathlib import Path
# lock4 = lock3 + local PIN (salted SHA-256 in NVS ns "sec" keys pin_salt/pin_hash; PIN never sent to Worker). lock3 = lock2 + PIN unlock fix (stay on PIN pad, no bounce to pattern). lock2 = sendfix net path (Arduino 2.0.17 / espressif32@7.1.3) + pattern lock, double-tap lock, lock anime.
# DIO, no erase: NVS (0x9000, pattern hash in ns "sec" + settings) is NOT touched.
# Same bootloader/partitions/boot_app0 that just re-flashed sendfix OK.
HERE = Path(os.environ.get("POCKET_FLASH_OUT", str(Path(__file__).resolve().parent / "flash-out")))
fw = HERE / "firmware-lock4.bin"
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
print("Badge must be in download mode (hold BOOT while plugging in). POCKET_COM overrides the fallback serial port.")
cmd = ["--chip", "esp32s3", "--port", os.environ.get("POCKET_COM", "COM6"), "--baud", "921600",
       "--before", "default_reset", "--after", "hard_reset",
       "write_flash", "-z",
       "--flash_mode", "dio", "--flash_freq", "80m", "--flash_size", "16MB"]
for off, p in parts:
    cmd += [hex(off), str(p)]
esptool.main(cmd)
print("FLASH_OK lock4", fw.stat().st_size)
print(">>> RELEASE BOOT NOW <<<")
