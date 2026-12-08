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
out = open(Path(__file__).resolve().parent / "serial_m12diag.log", "w", encoding="utf-8", errors="replace")
while time.time() - t0 < 240:
    b = s.readline()
    if b:
        line = b.decode("utf-8", "replace").rstrip()
        if line.startswith("hb "):
            continue
        out.write(f"{time.time()-t0:7.1f} {line}\n")
        out.flush()
s.close()
out.close()
print("done")
