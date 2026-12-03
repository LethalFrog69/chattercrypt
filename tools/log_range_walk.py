import csv
import datetime
import os
import sys
import time
import serial

port = sys.argv[1] if len(sys.argv) > 1 else "COM16"
stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
out_path = os.path.abspath(f"range_walk_{stamp}.csv")

ser = serial.Serial()
ser.port = port
ser.baudrate = 115200
ser.timeout = 0.2
ser.dtr = False
ser.rts = False

buf = ""

print(f"Logging {port} -> {out_path}")
print("Press Ctrl+C to stop logging.\n")

try:
    ser.open()
    with open(out_path, "w", newline="", encoding="utf-8") as f:
        writer = csv.writer(f)
        writer.writerow([
            "timestamp", "mode", "seq", "sf", "tx_dbm",
            "local_rssi", "local_snr", "peer_rssi", "peer_snr", "rtt_ms"
        ])
        f.flush()

        while True:
            chunk = ser.read(512).decode("utf-8", errors="replace")
            if not chunk:
                continue
            buf += chunk
            while "\n" in buf:
                line, buf = buf.split("\n", 1)
                line = line.strip()
                if not line:
                    continue
                now_str = datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S")
                print(f"[{now_str}] {line}", flush=True)
                if line.startswith("RX,") or line.startswith("TX,"):
                    parts = [p.strip() for p in line.split(",")]
                    writer.writerow([now_str] + parts)
                    f.flush()
except KeyboardInterrupt:
    print(f"\nStopped. Saved log to: {out_path}")
finally:
    if ser.is_open:
        ser.close()
