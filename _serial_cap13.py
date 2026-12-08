import os, serial, time
from pathlib import Path
# COM6 is the fallback serial port. Override with POCKET_COM.
s = serial.Serial()
s.port = os.environ.get("POCKET_COM", "COM6")
s.baudrate = 115200
s.timeout = 0.5
s.dtr = False
s.rts = False
s.open()
t0 = time.time()
out = open(Path(__file__).resolve().parent / "serial_m13diag.log", "w", encoding="utf-8", errors="replace")
hb = 0
last_hb = ""
while time.time() - t0 < 75:
    b = s.readline()
    if b:
        line = b.decode("utf-8", "replace").rstrip()
        if line.startswith("hb "):
            hb += 1
            last_hb = line
            continue
        out.write(f"{time.time()-t0:7.1f} {line}\n")
        out.flush()
out.write(f"HB count {hb} last: {last_hb}\n")
s.close()
out.close()
print("done")
