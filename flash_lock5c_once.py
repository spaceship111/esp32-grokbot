import esptool, hashlib
import os
from pathlib import Path
# lock5c = lock5b + net self-heal (Wi-Fi restart between jobs after 2 consecutive api* status<0 with Wi-Fi up), NET[...] serial diagnostics, passphrase set: front of queue, no sleep during setup, one retry, "Network error, try again".
# lock5 = lock4 + spoken passphrase backup unlock (Worker >= 1.4.0 routes /v1/passphrase/<id>/{unlock,set1,set2,clear}); Settings 8 set/change, 9 remove; lock5b: hold BOOT on the pattern/PIN lock screen = passphrase unlock (no Speak button).
# net.cpp unchanged (sendfix, MD5 70d9e061549cd7a6601aff7c830ed638). espressif32@7.1.3.
# DIO, no erase: NVS (0x9000, ns "sec" pattern/PIN + settings) is NOT touched.
HERE = Path(os.environ.get("POCKET_FLASH_OUT", str(Path(__file__).resolve().parent / "flash-out")))
fw = HERE / "firmware-lock5c.bin"
FW_SHA256 = "a02cd764884cb9e15502b5c84900bcfd7628969b5be2730318e899ee97dafe16"
FW_SIZE = 3224544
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
h = hashlib.sha256(fw.read_bytes()).hexdigest()
if h != FW_SHA256 or fw.stat().st_size != FW_SIZE:
    raise SystemExit(f"firmware-lock5c.bin hash/size mismatch: {h} {fw.stat().st_size}")
print("sha256 OK", h)
print("Badge must be in download mode (hold BOOT while plugging in). POCKET_COM overrides the fallback serial port.")
cmd = ["--chip", "esp32s3", "--port", os.environ.get("POCKET_COM", "COM6"), "--baud", "921600",
       "--before", "default_reset", "--after", "hard_reset",
       "write_flash", "-z",
       "--flash_mode", "dio", "--flash_freq", "80m", "--flash_size", "16MB"]
for off, p in parts:
    cmd += [hex(off), str(p)]
esptool.main(cmd)
print("FLASH_OK lock5c", fw.stat().st_size)
print(">>> RELEASE BOOT NOW <<<")