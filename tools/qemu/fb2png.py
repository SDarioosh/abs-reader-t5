#!/usr/bin/env python3
"""Framebuffer dumps from the emulator's console log to PNGs (docs/TESTING.md "Emulator run").

usage: fb2png.py LOG OUT_DIR [--last]     every QEMU-FB block (or only the last) as
                                          OUT_DIR/fb-<seq>-<tag>.png

The firmware's emulator build (main/qemu/rd_epd_qemu.c) writes each e-paper update as
  QEMU-FB BEGIN <seq> <tag> <w> <h> <rotation> <crc32> <encoded bytes>
  QFB <base64 of the PackBits-style run-length encoded 4-bit framebuffer> ...
  QEMU-FB END <seq>
The framebuffer is the physical 960 x 540 landscape panel, two pixels a byte (even x in the
low nibble, 0xF = white); the PNG is the portrait screen as the reader holds it (rotation
270: screen (x, y) is panel (y, 539 - x); 90: panel (959 - y, x)). Needs Pillow.
"""
import base64
import binascii
import os
import sys

from PIL import Image


def unrle(data):
    out = bytearray()
    i = 0
    while i < len(data):
        c = data[i]
        if c < 128:
            out += data[i + 1:i + 2 + c]
            i += c + 2
        else:
            out += bytes([data[i + 1]]) * (c - 126)
            i += 2
    return bytes(out)


def frames(lines):
    """Yields dicts (seq, tag, w, h, rot, raw) for every complete, CRC-checked block."""
    cur = None
    for line in lines:
        k = line.find("QEMU-FB BEGIN ")
        if k >= 0:
            f = line[k:].split()
            cur = {"seq": int(f[2]), "tag": f[3], "w": int(f[4]), "h": int(f[5]), "rot": int(f[6]),
                   "crc": int(f[7], 16), "n": int(f[8]), "b64": []}
            continue
        if cur is None:
            continue
        if line.startswith("QFB "):
            cur["b64"].append(line[4:].strip())
        elif "QEMU-FB END" in line:
            enc = base64.b64decode("".join(cur["b64"]))
            raw = unrle(enc)
            ok = len(enc) == cur["n"] and len(raw) == cur["w"] // 2 * cur["h"] and \
                binascii.crc32(raw) == cur["crc"]
            if ok:
                cur["raw"] = raw
                yield cur
            else:
                print(f"frame {cur['seq']}: damaged, skipped", file=sys.stderr)
            cur = None


def to_image(fr):
    w, h, raw = fr["w"], fr["h"], fr["raw"]
    panel = bytearray(w * h)
    for i, b in enumerate(raw):
        panel[2 * i] = (b & 0x0F) * 17
        panel[2 * i + 1] = (b >> 4) * 17
    img = Image.frombytes("L", (w, h), bytes(panel))
    # portrait: rotation 270 puts panel (y, h-1-x) at screen (x, y): turn the landscape image
    # 90 degrees clockwise; rotation 90 is the other way round
    return img.transpose(Image.Transpose.ROTATE_270 if fr["rot"] == 270 else Image.Transpose.ROTATE_90)


def main():
    if len(sys.argv) < 3:
        print(__doc__, file=sys.stderr)
        sys.exit(2)
    with open(sys.argv[1], encoding="utf-8", errors="replace") as f:
        lines = f.read().splitlines()
    os.makedirs(sys.argv[2], exist_ok=True)
    got = list(frames(lines))
    if "--last" in sys.argv:
        got = got[-1:]
    for fr in got:
        path = os.path.join(sys.argv[2], f"fb-{fr['seq']:04d}-{fr['tag']}.png")
        to_image(fr).save(path)
        print(path)


if __name__ == "__main__":
    main()
