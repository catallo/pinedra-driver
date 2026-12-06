#!/usr/bin/env python3
"""The functions behind PND_PROF's samples (src/prof.c): each thread's CPU time by function.

    profsym.py FILE [-d DIR]... [-n N] [--callers FUNC] [--thread NAME] [--last S]

FILE and FILE.maps come from the device. Each sample's address is found in the memory map, and the
function containing it in the symbol table of an unstripped copy of that file: one of the same
name under a DIR (searched recursively), else the path itself. Prints, per thread (most samples
first), the share of its samples by module and by function (top N, 25); --callers FUNC lists the
functions whose return address the samples inside FUNC carried; --module M lists only M's functions (who called it, for leaf functions
and those that keep the return address in lr); --last S takes only the samples of the run's last S
seconds (by the marks prof.c writes at its flushes: a benchmark's play without its loading). Thumb
functions' odd addresses are taken as even.
A copy that is not the binary that ran gives wrong names: compare the build IDs (file(1)).
"""
import argparse
import bisect
import collections
import os
import struct
import subprocess
import sys


class Elf:
    """An ELF file's functions (value, size, name) and its loadable segments."""

    def __init__(self, path):
        self.path, self.funcs, self.segs = path, [], []
        with open(path, "rb") as f:
            d = f.read()
        if d[:4] != b"\x7fELF":
            raise ValueError("not ELF")
        cls64, le = d[4] == 2, d[5] == 1
        e = "<" if le else ">"
        if cls64:
            phoff, shoff = struct.unpack_from(e + "QQ", d, 0x20)
            phentsize, phnum, shentsize, shnum = struct.unpack_from(e + "HHHH", d, 0x36)
        else:
            phoff, shoff = struct.unpack_from(e + "II", d, 0x1C)
            phentsize, phnum, shentsize, shnum = struct.unpack_from(e + "HHHH", d, 0x2A)
        for i in range(phnum):
            o = phoff + i * phentsize
            if cls64:
                ptype, _, poff, pvaddr, _, pfilesz = struct.unpack_from(e + "IIQQQQ", d, o)
            else:
                ptype, poff, pvaddr, _, pfilesz = struct.unpack_from(e + "IIIII", d, o)
            if ptype == 1:
                self.segs.append((poff, pfilesz, pvaddr))
        secs = []
        for i in range(shnum):
            o = shoff + i * shentsize
            if cls64:
                name, stype, _, _, soff, ssize, link, _, _, entsize = struct.unpack_from(e + "IIQQQQIIQQ", d, o)
            else:
                name, stype, _, _, soff, ssize, link, _, _, entsize = struct.unpack_from(e + "IIIIIIIIII", d, o)
            secs.append((stype, soff, ssize, link, entsize))
        tabs = [s for s in secs if s[0] == 2] or [s for s in secs if s[0] == 11]     # symtab, else dynsym
        seen = set()
        for stype, soff, ssize, link, entsize in tabs:
            stroff = secs[link][1]
            for j in range(ssize // entsize):
                o = soff + j * entsize
                if cls64:
                    nm, info, _, shndx, value, size = struct.unpack_from(e + "IBBHQQ", d, o)
                else:
                    nm, value, size, info, _, shndx = struct.unpack_from(e + "IIIBBH", d, o)
                if info & 15 != 2 or shndx == 0:            # functions that are defined here
                    continue
                end = d.index(b"\0", stroff + nm)
                name = d[stroff + nm:end].decode("latin-1")
                value &= ~1
                if (value, name) in seen:
                    continue
                seen.add((value, name))
                self.funcs.append((value, size, name))
        self.funcs.sort()
        self.values = [f[0] for f in self.funcs]

    def vaddr(self, off):
        for poff, pfilesz, pvaddr in self.segs:
            if poff <= off < poff + pfilesz:
                return off - poff + pvaddr
        return None

    def func(self, vaddr):
        i = bisect.bisect_right(self.values, vaddr) - 1
        if i < 0:
            return None
        value, size, name = self.funcs[i]
        if size and vaddr >= value + size:
            return None
        return name


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("file")
    ap.add_argument("-d", "--dir", action="append", default=[])
    ap.add_argument("-n", type=int, default=25)
    ap.add_argument("--callers")
    ap.add_argument("--thread")
    ap.add_argument("--last", type=float)
    ap.add_argument("--module", help="list only this module's functions (their share of the thread)")
    a = ap.parse_args()

    maps, threads, period = [], {}, 1000
    for line in open(a.file + ".maps"):
        if line.startswith("#thread "):
            _, tid, name = line.rstrip("\n").split(" ", 2)
            threads[int(tid)] = name
            continue
        if line.startswith("#period_us"):
            period = int(line.split()[1])
            continue
        if line.startswith("#"):
            continue
        p = line.split()
        if len(p) < 6 or "x" not in p[1]:
            continue
        lo, hi = (int(x, 16) for x in p[0].split("-"))
        path = " ".join(p[5:])
        if path.startswith("/dev/") or path.endswith("(deleted)"):
            path = "[jit]"              # code made at run time (a QVM compiler's, from /dev/zero)
        maps.append((lo, hi, int(p[2], 16), path))
    maps.sort()
    starts = [m[0] for m in maps]

    index = {}
    for d in a.dir:
        for root, _, files in os.walk(d):
            for f in files:
                index.setdefault(f, os.path.join(root, f))
    elfs = {}

    def elf_of(path):
        if path not in elfs:
            local = index.get(os.path.basename(path), path)
            try:
                if not os.path.isfile(local):   # (a device, "[vectors]": no file to read)
                    raise OSError(local)
                elfs[path] = Elf(local)
            except (OSError, ValueError, IndexError, struct.error):
                elfs[path] = None
        return elfs[path]

    cache = {}

    def where(pc):
        if pc in cache:
            return cache[pc]
        r = ("?", "?")
        i = bisect.bisect_right(starts, pc) - 1
        if i >= 0 and pc < maps[i][1]:
            lo, _, off, path = maps[i]
            mod = os.path.basename(path)
            el = elf_of(path)
            fn = None
            if el:
                va = el.vaddr(pc - lo + off)
                if va is not None:
                    fn = el.func(va)
            r = (mod, fn or "%s+0x%x" % (mod, pc - lo + off))
        cache[pc] = r
        return r

    data = open(a.file, "rb").read()
    recs = [struct.unpack_from("<III", data, i) for i in range(0, len(data) - 11, 12)]
    if a.last:                          # from the first mark within the last S seconds on
        marks = [(i, r[2]) for i, r in enumerate(recs) if r[0] == 0xFFFFFFFF]
        if marks:
            end = marks[-1][1]
            first = next((i for i, ms in marks if ms >= end - a.last * 1000), marks[-1][0])
            recs = recs[first:]
            print("the last %.1f s: from %.1f s to %.1f s" % ((end - recs[0][2]) / 1000 if recs else 0,
                                                             recs[0][2] / 1000, end / 1000))
    waits, nwaits = collections.Counter(), collections.Counter()
    tot_by_tid = collections.Counter()
    per = collections.defaultdict(collections.Counter)
    mods = collections.defaultdict(collections.Counter)
    callers = collections.defaultdict(collections.Counter)
    t_first = t_last = None
    for tid, pc, lr in recs:
        if tid == 0xFFFFFFFF:
            t_first = lr if t_first is None else t_first
            t_last = lr
            continue
        if tid == 0xFFFFFFFE:          # a wait of the game's thread (prof_wait): for whom, how long
            who = where(pc & ~1)[1]
            waits[who] += lr
            nwaits[who] += 1
            continue
        mod, fn = where(pc)
        tot_by_tid[tid] += 1
        mods[tid][mod] += 1
        if a.module and mod != a.module:
            continue
        per[tid][fn] += 1
        if a.callers and fn == a.callers:
            callers[tid][where(lr & ~1)[1] if lr else "?"] += 1

    names = sorted(set(tot_by_tid), key=lambda t: -tot_by_tid[t])
    demangle = {}
    allnames = sorted({f for t in names for f in per[t]} | {f for t in callers for f in callers[t]} | set(waits))
    try:
        r = subprocess.run(["c++filt"], input="\n".join(allnames), capture_output=True, text=True, check=True)
        demangle = dict(zip(allnames, r.stdout.split("\n")))
    except (OSError, subprocess.CalledProcessError):
        pass
    if waits:
        span = (t_last - t_first) / 1000.0 if t_first is not None and t_last != t_first else 0
        tot = sum(waits.values()) / 1e6
        print("== the game's thread waited for the driver thread %.2f s%s, for:" %
              (tot, " of %.1f s" % span if span else ""))
        for who, us in waits.most_common(15):
            print("   %8.1f ms  %6d times  %s" % (us / 1000.0, nwaits[who], demangle.get(who, who)[:90]))
    for tid in names:
        tname = threads.get(tid, "?")
        if a.thread and a.thread != tname:
            continue
        n = tot_by_tid[tid]
        print("== thread %d %s: %d samples (%.1f s of CPU time)" % (tid, tname, n, n * period / 1e6))
        print("   modules: " + ", ".join("%s %.1f%%" % (m, 100.0 * c / n) for m, c in mods[tid].most_common(6)))
        for fn, c in per[tid].most_common(a.n):
            print("   %5.1f%%  %s" % (100.0 * c / n, demangle.get(fn, fn)[:110]))
        if a.callers and callers[tid]:
            m = sum(callers[tid].values())
            print("   callers of %s:" % a.callers)
            for fn, c in callers[tid].most_common(10):
                print("     %5.1f%%  %s" % (100.0 * c / m, demangle.get(fn, fn)[:100]))


if __name__ == "__main__":
    sys.exit(main())
