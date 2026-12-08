# Flashing

Build with PlatformIO (`pio run -e waveshare_1_85b`), then upload from the IDE, or use one of the `flash_*_once.py` helpers. Those scripts check a known firmware hash and write the bootloader, partition table, `boot_app0`, and app image. They do not erase NVS.

## Paths

Put build binaries in `flash-out/` at the repo root (gitignored). Override that directory with `POCKET_FLASH_OUT` if you keep them somewhere else.

```powershell
$env:POCKET_FLASH_OUT = "flash-out"
$env:POCKET_COM = "COM6"   # fallback serial port if auto-detect misses the board
python flash_meeting18_once.py
# or: python flash_meeting18_once.py COM5
```

Scripts that auto-detect a port prefer an Espressif USB serial device (VID `303A`). `COM6` is only the fallback serial port. Set `POCKET_COM`, or pass a `COMx` argument when the script accepts one.

Serial capture helpers (`_serial_*.py`, `cap_m19.ps1`) use the same `POCKET_COM` fallback and write logs next to the script. Those logs are gitignored.

## PlatformIO Core

If Core is not on the default path, set `PLATFORMIO_CORE_DIR` before building, or before a script imports `esptool` from a local Core checkout:

```powershell
$env:PLATFORMIO_CORE_DIR = "$env:USERPROFILE\.platformio"
```

Do not commit `include/secrets.h`, `flash-out/`, `.env`, `.dev.vars`, or serial logs.

## Worker URL

The firmware and the Android app ship with the placeholder `https://YOUR_WORKER.example.workers.dev`. Put the real origin in `include/secrets.h` (`WORKER_BASE_URL`) and, for the app, in `bluetooth/android-app/local.properties` or `-PWORKER_BASE_URL`. One-off Worker source patches read `POCKET_WORKER_SRC` and do not assume a path on disk.
