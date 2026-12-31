#!/usr/bin/env python3
"""Build a patched BCM4356 A3 image. Checks the input hash and all old bytes first.

usage: patch.py 2 STOCK OUT
       patch.py 3|4|5 STOCK OUT PATCH_BIN PATCH_END
"""
import hashlib, struct, sys

SHA = "32a16e7b4391ccd248d3677c17cde940f398aaaaa6163571fcbff2bbee026ade"
RAM = 0x180000
IMAGE_END = 0x20E7D9      # stock image ends here (odd length)
PATCH_BASE = 0x20E7E0
HEAP_START_PTR = 0x1E0110 # literal passed to the heap init at 0x1DFB9C
IOCTL_PTR = 0x1E89D8      # literal passed to ROM 0x275F0 as the ioctl function
VERSION = 0x1D6E08
OLD_VER = b"7.35.252.108 (c216b7c)\0"


def w(v):
    return struct.pack("<I", v)


def main():
    phase, stock, out = int(sys.argv[1]), sys.argv[2], sys.argv[3]
    img = bytearray(open(stock, "rb").read())
    if hashlib.sha256(img).hexdigest() != SHA:
        sys.exit("input is not the supported 7.35.252.108 image, refusing")
    assert RAM + len(img) == IMAGE_END

    edits = [(VERSION, OLD_VER, b"7.35.252.108 (fpv-ph%d)\0" % phase)]
    if phase >= 3:
        code, end = open(sys.argv[4], "rb").read(), int(sys.argv[5], 0)
        assert end % 16 == 0 and 0 < len(code) <= end - PATCH_BASE, "patch does not fit"
        img += bytes(end - IMAGE_END)
        edits += [(HEAP_START_PTR, w(0x20E670), w(end)),
                  (IOCTL_PTR, w(0x14009), w(PATCH_BASE | 1)),
                  (PATCH_BASE, bytes(len(code)), code)]
    for addr, old, new in edits:
        o = addr - RAM
        assert len(old) == len(new)
        if img[o:o + len(old)] != old:
            sys.exit("unexpected bytes at %#x, refusing" % addr)
        img[o:o + len(new)] = new
    open(out, "wb").write(img)
    print("%s  %s  %d bytes" % (hashlib.sha256(img).hexdigest(), out, len(img)))


main()
