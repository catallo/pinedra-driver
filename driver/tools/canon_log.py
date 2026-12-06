#!/usr/bin/env python3
"""The Python driver model's packets as a canonical log, to compare with the C
driver's (`pndreplay --emulate --canon FILE`).

    canon_log.py TRACE OUT [--frames N] [--width 1024 --height 768] [--trace-size WxH]

Every packet is a line of hex words; addresses become the CRC-32 of what they
point to (DRAW: v<crc> of the vertex bytes; BIND_TEXTURE: t<crc> of every
level, p<crc> of the palette), SET_FB's and FENCE's address the words fb and
fence. "frame N" heads the packets of frame N. The model's GPU is not run.
"""
import argparse
import os
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
sys.path.insert(0, os.path.join(ROOT, "model"))
sys.path.insert(0, os.path.join(ROOT, "tools"))
from pinedra import Gpu, Memory                       # noqa: E402
from pinedra.commands import PACKET_WORDS             # noqa: E402
from pinedra.gl import Driver                         # noqa: E402
from pinedra.gl.trace import pickle_stream, Replayer  # noqa: E402
from pinedra.state import FMT_BPP                     # noqa: E402
from pinedra.texture import BLOCK_DIMS                # noqa: E402
import replay_trace as T                              # noqa: E402


def level_bytes(fmt, w, h):
    bw, bh = BLOCK_DIMS[FMT_BPP[fmt]]
    return (max(w, bw) // bw) * (max(h, bh) // bh) * 64


def canon(words, mem, out):
    i = 0
    while i < len(words):
        w = words[i:i + PACKET_WORDS[words[i] >> 24]]
        op = w[0] >> 24
        t = ["%08x" % v for v in w]
        if op == 2:                                     # DRAW
            stride = 40 if (w[0] >> 16) & 0xFF == 1 else 32
            t[1] = "v%08x" % zlib.crc32(mem.data[w[1]:w[1] + w[2] * stride])
            if w[3]:
                t[3] = "i%08x" % zlib.crc32(mem.data[w[3]:w[3] + 2 * w[2]])
        elif op == 6:                                   # BIND_TEXTURE
            d1 = w[2]
            fmt, levels = (d1 >> 12) & 0xF, ((d1 >> 8) & 0xF) + 1
            tw, th = 1 << (d1 & 0xF), 1 << ((d1 >> 4) & 0xF)
            n = sum(level_bytes(fmt, max(1, tw >> l), max(1, th >> l)) for l in range(levels))
            t[1] = "t%08x" % zlib.crc32(mem.data[w[1]:w[1] + n])
            if w[3]:
                t[3] = "p%08x" % zlib.crc32(mem.data[w[3]:w[3] + 1024])
        elif op == 7:                                   # SET_FB
            t[1] = "fb"
        elif op == 5:                                   # FENCE
            t[1] = "fence"
        out.write(" ".join(t) + "\n")
        i += len(w)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("trace")
    ap.add_argument("out")
    ap.add_argument("--frames", type=int, default=0)
    ap.add_argument("--width", type=int, default=1024)
    ap.add_argument("--height", type=int, default=768)
    ap.add_argument("--trace-size", default=None)
    ap.add_argument("--apitrace", default="apitrace")
    ap.add_argument("--tex16", type=int, default=0, help="mipmapped 32-bit textures stored in 16 bits: 1 where the alpha stays exact, 2 all (the C driver's PND_TEX16)")
    ap.add_argument("--no-msaa", action="store_true", help="no multisampling (pndreplay's --no-msaa)")
    ap.add_argument("--no-alpha", action="store_true", help="the window without alpha (pndreplay's --no-alpha, PND_ALPHA_BITS=0)")
    a = ap.parse_args()

    mem = Memory(T.THEAP[0] + T.THEAP[1])
    gpu = Gpu(mem)
    drv = Driver(gpu, a.width, a.height, T.FB_BASE, T.VRING, T.THEAP, T.FENCE, msaa=not a.no_msaa, tex16=a.tex16,
                 alpha_bits=0 if a.no_alpha else 8)
    if a.trace_size:
        tw, th = (int(v) for v in a.trace_size.lower().split("x"))
        drv.vp_scale = (a.width / tw, a.height / th)
    rep = Replayer(drv)
    out = open(a.out, "w")
    out.write("frame 0\n")
    frame = [0]

    def execute(words):
        canon(words, mem, out)
        frame[0] += 1
        out.write("frame %d\n" % frame[0])

    gpu.execute = execute
    for item in pickle_stream(a.trace, a.apitrace):
        if rep.feed(item, render=False) and a.frames and frame[0] >= a.frames:
            break
    out.close()
    if drv.unsupported:
        for k, v in sorted(drv.unsupported.items(), key=lambda kv: -kv[1]):
            print("  unsupported: %8d  %s" % (v, k))
    print("%s: %d frames" % (a.out, frame[0]))


if __name__ == "__main__":
    main()
