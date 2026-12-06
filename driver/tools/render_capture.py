#!/usr/bin/env python3
"""Render a frame the C driver captured (`pndreplay --emulate --capture F:DIR`) through the
reference model: DIR/expect.txt and DIR/bins.pickle beside its mem.txt, ring.txt and info.txt,
the files of sim/core_ring/gen_trace_ring.py. So tb_core_ring runs the frame, and
tools/core/pack_ring_frame.py packs it for the device; both compare with the model's image.

    render_capture.py DIR [--png FILE]

The capture's addresses are those of the device map (doc/CORE.md §5); the model's memory is
the window from 0x3000_0000.
"""
import argparse
import os
import pickle
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
sys.path.insert(0, os.path.join(ROOT, "model"))
sys.path.insert(0, os.path.join(ROOT, "sim", "core_ring"))
from pinedra import Gpu, Memory                   # noqa: E402
from pinedra.image import write_png               # noqa: E402
import ring_scene as R                            # noqa: E402
from check import bin_keys                        # noqa: E402

WINDOW = 0x3000_0000
WINDOW_SIZE = 0x1000_0000


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dir")
    ap.add_argument("--png", default=None)
    a = ap.parse_args()

    mem = Memory(WINDOW_SIZE)
    for line in open(os.path.join(a.dir, "mem.txt")):
        addr = int(line[:7], 16) * 8 - WINDOW
        struct.pack_into("<Q", mem.data, addr, int(line[8:24], 16))
    ring = [int(l, 16) for l in open(os.path.join(a.dir, "ring.txt"))]
    n, fa, fv = open(os.path.join(a.dir, "info.txt")).read().split()
    assert int(n) == len(ring)
    fa, fv = int(fa, 16), int(fv, 16)
    mem.write32(fa - WINDOW, 0)

    gpu = Gpu(mem)
    cap = {}

    def capture(bins, fb):
        cap["bins"] = {k: list(v) for k, v in bins.items()}

    gpu.capture = capture
    gpu.execute(R.relocate(ring, -WINDOW))
    assert mem.read32(fa - WINDOW) == fv, "the frame's fence was not written"

    fb = gpu.fb
    with open(os.path.join(a.dir, "expect.txt"), "w") as f:
        for y in range(fb.height):
            for x in range(0, fb.width, 2):
                ad = fb.base + y * fb.stride + 4 * x
                f.write("%07x %016x\n" % ((ad + WINDOW) // 8, struct.unpack_from("<Q", mem.data, ad)[0]))
    with open(os.path.join(a.dir, "bins.pickle"), "wb") as f:
        pickle.dump(bin_keys(cap["bins"], lambda ad: ad + WINDOW), f)
    if a.png:
        rows = [list(struct.unpack_from("<%dI" % fb.width, mem.data, fb.base + y * fb.stride)) for y in range(fb.height)]
        write_png(a.png, rows)
    print("%s: %dx%d at %08x, %d ring words, %d tiles with records" % (
        a.dir, fb.width, fb.height, fb.base + WINDOW, len(ring), len(cap["bins"])))


if __name__ == "__main__":
    main()
