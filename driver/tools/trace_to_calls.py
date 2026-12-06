#!/usr/bin/env python3
"""Convert an apitrace capture into a Pinedra call stream, the input of the C
replayer (driver/replay/pndreplay.c), which needs no Python and no apitrace.

    trace_to_calls.py TRACE OUT.pndc [--frames N]

TRACE is a .trace file (read with `apitrace pickle`) or that pickle stream saved
to a .pickle file. --frames stops after N frames (swaps).

Format, little-endian:
    "PNDC", u32 version (2), u32 function count, per function u8 length + name
    records: u16 function index, u8 argument count, per argument a tag byte:
        'i' int64            'f' float64            'n' a pointer without data
        'b' u32 length, zero padding to a multiple of 8 from the file start, the bytes,
            zero padding to a multiple of 8
        'l' u32 count, padding to 8, count float64 (a list of numbers)
        'r' u32 slot, u32 length: the first length bytes of the blob in that slot of the ring
            (version 2)
    function index 0xFFFF: the frame ends (a swap).

The ring (version 2): every blob of RING_MIN bytes or more takes the next of RING slots in turn,
and a blob that begins a blob still in the ring is written as its slot and length. apitrace
records a client array from its pointer to the draw's last index, again before every draw:
OpenLara's mesh (1.3 MB, four arrays into it) made 140 MB a frame.

The calls model/pinedra/gl/trace.py skips (window system, queries) are left out;
glGenTextures carries the names the trace returned, as the model's replayer reads them.
"""
import argparse
import hashlib
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "model"))
from pinedra.gl.trace import pickle_stream, SKIP, CALL_FLAG_END_FRAME   # noqa: E402

FRAME = 0xFFFF
RING = 32
RING_MIN = 4096


class Writer:
    def __init__(self, f):
        self.f = f
        self.pos = 0
        self.ring = [None] * RING     # each slot's blob
        self.where = {}               # digest of a blob's first RING_MIN bytes -> its slots
        self.next = 0

    def put(self, b):
        self.f.write(b)
        self.pos += len(b)

    def pad(self):
        if self.pos % 8:
            self.put(bytes(8 - self.pos % 8))


def encode(w, v):
    tn = type(v).__name__
    if tn == "Pointer" or v is None or isinstance(v, str):
        w.put(b"n")
    elif isinstance(v, bool):
        w.put(b"i" + struct.pack("<q", int(v)))
    elif isinstance(v, int):
        w.put(b"i" + struct.pack("<q", v))
    elif isinstance(v, float):
        w.put(b"f" + struct.pack("<d", v))
    elif isinstance(v, (bytes, bytearray)):
        if len(v) >= RING_MIN:
            v = bytes(v)
            h = hashlib.blake2b(v[:RING_MIN], digest_size=20).digest()
            for k in w.where.get(h, ()):
                b = w.ring[k]
                if len(b) >= len(v) and b.startswith(v):
                    w.put(b"r" + struct.pack("<II", k, len(v)))
                    return
            old = w.ring[w.next]
            if old is not None:
                w.where[hashlib.blake2b(old[:RING_MIN], digest_size=20).digest()].remove(w.next)
            w.ring[w.next] = v
            w.where.setdefault(h, []).insert(0, w.next)
            w.next = (w.next + 1) % RING
        w.put(b"b" + struct.pack("<I", len(v)))
        w.pad()
        w.put(bytes(v))
        w.pad()
    elif isinstance(v, (list, tuple)):
        vals = [x for x in v if isinstance(x, (int, float)) and type(x).__name__ != "Pointer"]
        w.put(b"l" + struct.pack("<I", len(vals)))
        w.pad()
        w.put(struct.pack("<%dd" % len(vals), *[float(x) for x in vals]))
    else:
        w.put(b"n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("trace")
    ap.add_argument("out")
    ap.add_argument("--frames", type=int, default=0)
    ap.add_argument("--apitrace", default="apitrace")
    a = ap.parse_args()

    names, index = [], {}
    body = a.out + ".body"
    frames = calls = 0
    with open(body, "wb") as fb:
        w = Writer(fb)
        for no, tid, name, args, ret, flags in pickle_stream(a.trace, a.apitrace):
            if name not in SKIP:
                if name not in index:
                    index[name] = len(names)
                    names.append(name)
                values = [v for _, v in args]
                if name == "glGenTextures":
                    values = [values[0], list(values[1]) if isinstance(values[1], (list, tuple)) else []]
                w.put(struct.pack("<HB", index[name], len(values)))
                for v in values:
                    encode(w, v)
                calls += 1
            if flags & CALL_FLAG_END_FRAME:
                w.put(struct.pack("<H", FRAME))
                frames += 1
                if a.frames and frames >= a.frames:
                    break
    # the header goes first; the body's padding is relative to the file start, so the
    # header is padded to a multiple of 8 as well
    hdr = b"PNDC" + struct.pack("<II", 2, len(names))
    for n in names:
        hdr += struct.pack("<B", len(n)) + n.encode()
    hdr += bytes((8 - len(hdr) % 8) % 8)
    with open(a.out, "wb") as f:
        f.write(hdr)
        with open(body, "rb") as fb:
            while True:
                chunk = fb.read(1 << 24)
                if not chunk:
                    break
                f.write(chunk)
    os.remove(body)
    print("%s: %d frames, %d calls, %d functions, %.1f MB" % (a.out, frames, calls, len(names), os.path.getsize(a.out) / 1e6))


if __name__ == "__main__":
    main()
