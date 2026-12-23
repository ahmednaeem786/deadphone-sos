"""Sync exact UTC Unix timestamp to the Waveshare ESP32-S3 over USB Serial
for accurate offline 2FA / TOTP code generation.

Usage:
  python tools/sync_time.py [COM8]
"""

import sys
import time
import serial

port = sys.argv[1] if len(sys.argv) > 1 else "COM8"
now_utc = int(time.time())

with serial.Serial(port, 115200, timeout=1) as s:
    time.sleep(0.4)
    s.reset_input_buffer()
    cmd = f"U{now_utc}\n".encode("ascii")
    s.write(cmd)
    time.sleep(0.5)
    reply = s.read(s.in_waiting or 512).decode("utf-8", "replace").strip()
    print(f"Sent UTC={now_utc} to {port}")
    if reply:
        print(reply)
