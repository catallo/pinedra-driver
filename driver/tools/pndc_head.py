#!/usr/bin/env python3
"""The first frames of a call stream (driver/tools/trace_to_calls.py's format): a prefix of the file,
cut after the Nth frame's end, for replays where the whole stream does not fit (the MiSTer's /tmp).

    pndc_head.py IN.pndc OUT.pndc N
"""
import struct
import sys


def main():
    src, dst, n = sys.argv[1], sys.argv[2], int(sys.argv[3])
    with open(src, "rb") as f:
        data = f.read(16)
        if data[:4] != b"PNDC":
            sys.exit("not a call stream")
        f.seek(12)
        names = struct.unpack("<I", data[8:12])[0]
        for _ in range(names):
            k = f.read(1)[0]
            f.seek(f.tell() + k)
        pos = f.tell()
        pos += (8 - pos % 8) % 8
        f.seek(pos)
        frames = 0

        def pad():
            p = f.tell()
            if p % 8:
                f.seek(p + 8 - p % 8)
        while frames < n:
            h = f.read(2)
            if len(h) < 2:
                break
            fi = struct.unpack("<H", h)[0]
            if fi == 0xFFFF:
                frames += 1
                continue
            for _ in range(f.read(1)[0]):
                tag = f.read(1)
                if tag in (b"i", b"f"):
                    f.seek(f.tell() + 8)
                elif tag == b"r":
                    f.seek(f.tell() + 8)
                elif tag in (b"b", b"l"):
                    k = struct.unpack("<I", f.read(4))[0]
                    pad()
                    f.seek(f.tell() + (k if tag == b"b" else 8 * k))
                    pad()
                elif tag != b"n":
                    sys.exit("bad tag %r at %d" % (tag, f.tell()))
        end = f.tell()
    with open(src, "rb") as f, open(dst, "wb") as o:
        left = end
        while left:
            chunk = f.read(min(left, 1 << 24))
            o.write(chunk)
            left -= len(chunk)
    print("%s: %d frames, %.1f MB" % (dst, frames, end / 1e6))


if __name__ == "__main__":
    main()
