import os, serial, time
from pathlib import Path
# COM6 is the fallback serial port. Override with POCKET_COM.
s = serial.Serial()
s.port = os.environ.get("POCKET_COM", "COM6")
s.baudrate = 115200
s.timeout = 0.3
s.dtr = False
s.rts = False
s.open()
s.dtr = False
s.rts = True
time.sleep(0.15)
s.rts = False
s.close()
time.sleep(0.8)
for i in range(20):
    try:
        s.open()
        break
    except Exception:
        time.sleep(0.3)
t0 = time.time()
out = open(Path(__file__).resolve().parent / "serial_m13boot.log", "w", encoding="utf-8", errors="replace")
while time.time() - t0 < 70:
    try:
        b = s.readline()
    except Exception as e:
        out.write(f"ERR {e}\n")
        break
    if b:
        line = b.decode("utf-8", "replace").rstrip()
        if "hb " in line:
            continue
        out.write(f"{time.time()-t0:7.1f} {line}\n")
        out.flush()
s.close()
out.close()
print("done")
