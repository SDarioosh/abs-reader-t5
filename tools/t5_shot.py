#!/usr/bin/env python3
"""Send console commands to a connected T5 (debug build) and save a screenshot.

usage: t5_shot.py PORT OUT.png [cmd ...]     e.g. t5_shot.py COM105 a.png "screen status" "tap 100 900"
Each command is sent, then the screen is dumped with `fb` and saved after the last one.
"""
import base64, binascii, sys, time
import serial
from PIL import Image

def main():
    port, out, cmds = sys.argv[1], sys.argv[2], sys.argv[3:]
    s = serial.Serial(port, 115200, timeout=0.5)
    s.dtr = s.rts = False
    time.sleep(float(__import__('os').environ.get('T5_BOOT_WAIT', '0')))  # opening the port can reset the board
    def send(c, wait=2.5):
        s.reset_input_buffer()
        s.write(c.encode() + b"\n")
        time.sleep(wait)
    for c in cmds:
        send(c)
    s.reset_input_buffer()
    s.write(b"fb\n")
    buf, t0 = b"", time.time()
    while b"FB END" not in buf and time.time() - t0 < 30:
        buf += s.read(4096)
    lines = buf.decode(errors="replace").splitlines()
    i = next(k for k, l in enumerate(lines) if l.startswith("FB BEGIN"))
    _, _, w, h, crc, rot = lines[i].split()
    w, h, rot = int(w), int(h), int(rot)
    import re
    body = []
    for l in lines[i + 1:]:
        if l.startswith("FB END"):
            break
        l = l.strip()
        if re.fullmatch(r"[A-Za-z0-9+/=]+", l):
            body.append(l)
    raw = base64.b64decode("".join(body))
    if len(raw) != w // 2 * h:
        sys.exit(f"incomplete dump: {len(raw)} of {w // 2 * h} bytes (retry)")
    img = Image.new("L", (w, h))
    px = img.load()
    stride = w // 2
    for y in range(h):
        for x in range(w):
            b = raw[y * stride + x // 2]
            n = (b >> 4) if x & 1 else (b & 15)
            px[x, y] = n * 17
    img = img.rotate({0: 0, 90: 90, 180: 180, 270: 270}.get(rot, 0), expand=True)
    img.save(out)
    print("saved", out, img.size, "rot", rot)

main()
