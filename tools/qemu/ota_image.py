#!/usr/bin/env python3
"""Make test images for the update scenario (tools/qemu/scenarios.py "update") from a build.

usage: tools/qemu/ota_image.py IN.bin OUT.bin VERSION [--damage]
Copies an app image (build-qemu/abs_reader_t5.bin) with another version in its app
description and another ELF hash (so the reader sees a different build), then fixes the
image's checksum and appended SHA-256 so it still verifies. --damage flips one byte in the
middle afterwards: the header still reads, the download completes, the check at the end
fails. Test use only: a real release is a real build with PROJECT_VER raised.
"""
import hashlib
import struct
import sys

APP_DESC_MAGIC = 0xABCD5432


def fix(img):
    """Recompute the checksum byte and the appended SHA-256 of an ESP app image."""
    if img[0] != 0xE9:
        raise SystemExit("not an ESP image (no 0xE9 magic)")
    nseg = img[1]
    hash_appended = img[23] == 1
    off = 24
    csum = 0xEF
    for _ in range(nseg):
        _addr, size = struct.unpack_from("<II", img, off)
        off += 8
        for b in img[off:off + size]:
            csum ^= b
        off += size
    off += 15 - (off % 16)  # padding up to the checksum byte (the last of a 16-byte block)
    img[off] = csum
    off += 1
    if hash_appended:
        img[off:off + 32] = hashlib.sha256(bytes(img[:off])).digest()
        off += 32
    return off


def main():
    a = sys.argv[1:]
    if len(a) < 3:
        raise SystemExit(__doc__)
    src, dst, version = a[0], a[1], a[2]
    img = bytearray(open(src, "rb").read())
    # The app description opens the first segment: magic, secure_version, 2 reserved words,
    # version[32], project_name[32], time[16], date[16], idf_ver[32], app_elf_sha256[32].
    d = 24 + 8
    if struct.unpack_from("<I", img, d)[0] != APP_DESC_MAGIC:
        raise SystemExit("no app description at the start of the first segment")
    v = version.encode()[:31]
    img[d + 16:d + 48] = v + bytes(32 - len(v))
    sha_at = d + 16 + 32 + 32 + 16 + 16 + 32
    img[sha_at:sha_at + 32] = hashlib.sha256(img[sha_at:sha_at + 32] + v).digest()
    end = fix(img)
    if "--damage" in a:
        img[end // 2] ^= 0xFF
    open(dst, "wb").write(bytes(img))
    print(f"{dst}: version {version}{', damaged' if '--damage' in a else ''}")


if __name__ == "__main__":
    main()
