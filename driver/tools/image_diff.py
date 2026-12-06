#!/usr/bin/env python3
"""How far two framebuffers apart are (expect.txt of a capture or a game frame, or raw dumps).

    image_diff.py A B [--png DIFF.png]

Prints the pixels that differ, the largest channel difference and a histogram of it; with
--png, the differing pixels in white on the image dimmed."""
import argparse
import collections
import gzip
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "model"))
from pinedra.image import write_png               # noqa: E402


def load(path):
    """pixels as a list of 32-bit words, row by row"""
    if path.endswith("expect.txt"):
        words = sorted((int(l[:7], 16), int(l[8:24], 16)) for l in open(path))
        out = []
        for _, v in words:
            out += [v & 0xFFFFFFFF, v >> 32]
        return out
    data = gzip.open(path).read() if path.endswith(".gz") else open(path, "rb").read()
    return list(struct.unpack("<%dI" % (len(data) // 4), data))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--png", default=None)
    ap.add_argument("--width", type=int, default=1024)
    a = ap.parse_args()
    pa, pb = load(a.a), load(a.b)
    assert len(pa) == len(pb), (len(pa), len(pb))
    hist = collections.Counter()
    bad = 0
    for x, y in zip(pa, pb):
        if x != y:
            bad += 1
            d = max(abs(((x >> s) & 255) - ((y >> s) & 255)) for s in (0, 8, 16))
            hist[d] += 1
    worst = max(hist) if hist else 0
    print("%d of %d pixels differ (%.3f %%), largest channel difference %d" % (bad, len(pa), 100.0 * bad / len(pa), worst))
    if hist:
        buckets = [(1, 1), (2, 3), (4, 15), (16, 63), (64, 255)]
        print("  " + ", ".join("%d-%d: %d" % (lo, hi, sum(v for k, v in hist.items() if lo <= k <= hi)) for lo, hi in buckets))
    if a.png:
        w = a.width
        rows = []
        for r in range(len(pa) // w):
            row = []
            for c in range(w):
                x, y = pa[r * w + c], pb[r * w + c]
                row.append(0xFFFFFFFF if x != y else (x >> 2) & 0x3F3F3F)
            rows.append(row)
        write_png(a.png, rows)


if __name__ == "__main__":
    main()
