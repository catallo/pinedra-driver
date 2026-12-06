#!/usr/bin/env python3
"""Two call streams for the paletted textures' check (tools/paltest.sh, SPEC D35), as saved
`apitrace pickle` streams that canon_log.py (the model) and trace_to_calls.py (pndreplay, the C
driver) read:

    palstream.py PAL.pickle RGBA.pickle

PAL draws paletted textures: indices of 8, 4 and 1 bits, palettes of their own in several
formats and widths (glColorTableEXT, glColorSubTableEXT), OES_compressed_paletted_texture's
formats, mipmap levels given as indices, sizes that are no powers of two, a texture whose palette
was never set (the initial one: one white entry), a sub-table into a texture's initial palette, the shared palette (EXT_shared_texture_palette), a palette chosen anew before draw after
draw (the C driver binds the images made with a palette before again), indices changed in part,
a parameter changed, a paletted texture defined anew with colors, palettes of 16 entries and
fewer in every texel size (the C driver's NEON lookups). RGBA makes the same frames
with ordinary textures: before every draw whose texture would show other texels, the texture is
defined anew with the texels the palette gives, in the palette's internal format. Both give the
same packets, in either driver: the canonical log names an image by its bytes.
"""
import os
import pickle
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "model"))
from pinedra.gl.glconst import *    # noqa: E402,F401,F403
from pinedra.gl.trace import CALL_FLAG_END_FRAME   # noqa: E402

W, H = 160, 120


class Stream:
    def __init__(self, f):
        self.f = f
        self.no = 0

    def call(self, name, *args, flags=0):
        pickle.dump((self.no, 0, name, [("a%d" % i, v) for i, v in enumerate(args)], None, flags), self.f)
        self.no += 1

    def swap(self):
        self.call("eglSwapBuffers", 0, 0, flags=CALL_FLAG_END_FRAME)


def decode(fmt, type_, data, n):
    """Palette entries as the drivers decode them (decode_pixels for the formats used here)."""
    out = []
    for i in range(n):
        if type_ in (GL_UNSIGNED_SHORT_4_4_4_4_REV, GL_UNSIGNED_SHORT_1_5_5_5_REV):
            # GL's packed layouts: the format's components from the least significant bits up
            v = struct.unpack_from("<H", data, 2 * i)[0]
            if type_ == GL_UNSIGNED_SHORT_4_4_4_4_REV:
                c = [(v >> s) & 15 for s in (0, 4, 8, 12)]
                c = [x * 17 for x in c]
            else:
                c = [(v >> s) & 31 for s in (0, 5, 10)]
                c = [(x << 3) | (x >> 2) for x in c] + [255 if v & 0x8000 else 0]
            if fmt == GL_BGRA:
                c = [c[2], c[1], c[0], c[3]]
            out.append(tuple(c))
        elif type_ == GL_UNSIGNED_SHORT_5_6_5:
            v = struct.unpack_from("<H", data, 2 * i)[0]
            r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
            out.append(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2), 255))
        elif fmt == GL_RGBA:
            out.append(tuple(data[4 * i:4 * i + 4]))
        elif fmt == GL_RGB:
            out.append(tuple(data[3 * i:3 * i + 3]) + (255,))
        elif fmt == GL_LUMINANCE_ALPHA:
            out.append((data[2 * i], data[2 * i], data[2 * i], data[2 * i + 1]))
        elif fmt == GL_LUMINANCE:
            out.append((data[i], data[i], data[i], 255))
        else:
            raise ValueError(fmt)
    return out


class Palette:
    def __init__(self, internal, fmt, type_, data, n):
        self.internal, self.n = internal, n
        self.e = decode(fmt, type_, data, n)
        if internal == GL_INTENSITY:
            self.e = [(p[0],) * 4 for p in self.e]
        self.args = (internal, n, fmt, type_, data)

    def fresh(self):
        """the palette as glColorTableEXT gives it again (without the sub-tables since)"""
        internal, n, fmt, type_, data = self.args
        return Palette(internal, fmt, type_, data, n)

    def sub(self, start, count, fmt, type_, data):
        e = decode(fmt, type_, data, count)
        if self.internal == GL_INTENSITY:
            e = [(p[0],) * 4 for p in e]
        self.e[start:start + count] = e


class Tex:
    def __init__(self, name, bits):
        self.name, self.bits = name, bits
        self.levels = {}        # level -> (w, h, [indices])
        self.own = None
        self.shown = None       # RGBA: the texels last defined (by level), and their internal format


def pal_bytes(n, f):
    return bytes(b for i in range(n) for b in f(i))


def main():
    pal_f, rgba_f = open(sys.argv[1], "wb"), open(sys.argv[2], "wb")
    P, R = Stream(pal_f), Stream(rgba_f)
    both = (P, R)
    texs = {}
    shared = [None]
    shared_on = [False]

    def common(name, *args):
        for s in both:
            s.call(name, *args)

    common("glPixelStorei", GL_UNPACK_ALIGNMENT, 1)
    common("glMatrixMode", GL_PROJECTION)
    common("glLoadIdentity")
    common("glOrtho", 0.0, float(W), 0.0, float(H), -1.0, 1.0)
    common("glMatrixMode", GL_MODELVIEW)
    common("glEnable", GL_TEXTURE_2D)
    common("glEnable", GL_BLEND)
    common("glBlendFunc", GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)

    def new_tex(name, bits, minf=GL_NEAREST, magf=GL_NEAREST, wrap=GL_REPEAT):
        texs[name] = Tex(name, bits)
        common("glBindTexture", GL_TEXTURE_2D, name)
        common("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minf)
        common("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, magf)
        common("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap)
        common("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap)
        return texs[name]

    def own_palette(t, pal):
        P.call("glBindTexture", GL_TEXTURE_2D, t.name)
        P.call("glColorTableEXT", GL_TEXTURE_2D, *pal.args)
        t.own = pal

    def index_level(t, level, w, h, idx, internal, type_=GL_UNSIGNED_BYTE):
        size = {GL_UNSIGNED_BYTE: 1, GL_UNSIGNED_SHORT: 2}[type_]
        data = b"".join(struct.pack("<" + ("B" if size == 1 else "H"), v) for v in idx)
        P.call("glBindTexture", GL_TEXTURE_2D, t.name)
        P.call("glTexImage2D", GL_TEXTURE_2D, level, internal, w, h, 0, GL_COLOR_INDEX, type_, data)
        if level == 0:
            t.levels = {}
        t.levels[level] = (w, h, [v & ((1 << t.bits) - 1) for v in idx])

    def expand(t):
        pal = shared[0] if shared_on[0] else t.own
        out = {}
        for lvl, (w, h, idx) in sorted(t.levels.items()):
            if pal is None:             # the initial palette: one RGBA entry of 1.0
                px = [(255, 255, 255, 255)] * (w * h)
            else:
                px = [pal.e[i & (pal.n - 1)] for i in idx]
            out[lvl] = (w, h, px)
        return out, pal.internal if pal is not None else GL_RGBA

    x = [0]

    def draw(t, s1=1.0):
        common("glBindTexture", GL_TEXTURE_2D, t.name)
        if t.levels:
            levels, internal = expand(t)
            if t.shown != (levels, internal):
                for lvl, (w, h, px) in levels.items():
                    data = bytes(b for p in px for b in p)
                    R.call("glTexImage2D", GL_TEXTURE_2D, lvl, internal, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, data)
                t.shown = (levels, internal)
        x0, y0 = float(x[0] % 8) * 20.0, float(x[0] // 8 % 6) * 20.0
        x[0] += 1
        common("glBegin", GL_QUADS)
        for (u, v) in ((0, 0), (1, 0), (1, 1), (0, 1)):
            common("glTexCoord2f", u * s1, v * s1)
            common("glVertex2f", x0 + 18.0 * u, y0 + 18.0 * v)
        common("glEnd")

    palA = Palette(GL_RGBA, GL_RGBA, GL_UNSIGNED_BYTE,
                   pal_bytes(256, lambda i: (i, 255 - i, (i * 7) & 255, 255 if i % 3 else 128)), 256)
    palC = Palette(GL_RGBA, GL_RGBA, GL_UNSIGNED_BYTE,
                   pal_bytes(256, lambda i: ((i * 3) & 255, (i * 5) & 255, i, 255)), 256)
    palB = Palette(GL_RGB, GL_RGB, GL_UNSIGNED_SHORT_5_6_5,
                   b"".join(struct.pack("<H", (i * 4099) & 0xFFFF) for i in range(16)), 16)
    palD = Palette(GL_RGB5_A1, GL_RGBA, GL_UNSIGNED_BYTE,
                   pal_bytes(64, lambda i: ((i * 4) & 255, 255 - i * 4, 99, 255 if i & 1 else 0)), 64)
    palL = Palette(GL_LUMINANCE_ALPHA, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE,
                   pal_bytes(256, lambda i: (i, (i * 11) & 255)), 256)
    palI = Palette(GL_INTENSITY, GL_LUMINANCE, GL_UNSIGNED_BYTE, pal_bytes(128, lambda i: ((i * 2 + 1) & 255,)), 128)
    palS = Palette(GL_RGBA, GL_RGBA, GL_UNSIGNED_BYTE,
                   pal_bytes(256, lambda i: (255 - i, i, (i * 13) & 255, 200)), 256)
    pal1 = Palette(GL_RGB, GL_RGB, GL_UNSIGNED_BYTE, bytes((10, 20, 30, 250, 240, 230)), 2)

    # ---- frame 0
    t1 = new_tex(1, 8)
    own_palette(t1, palA)
    index_level(t1, 0, 16, 16, [(xx * 7 + yy * 13) & 255 for yy in range(16) for xx in range(16)], GL_COLOR_INDEX8_EXT)
    t2 = new_tex(2, 4, GL_LINEAR, GL_LINEAR)
    own_palette(t2, palB)
    index_level(t2, 0, 8, 8, [xx * 37 + yy * 11 for yy in range(8) for xx in range(8)], GL_COLOR_INDEX4_EXT,
                GL_UNSIGNED_SHORT)
    t4 = new_tex(4, 8)
    own_palette(t4, palD)
    index_level(t4, 0, 16, 16, [(xx * yy + 5) & 255 for yy in range(16) for xx in range(16)], GL_COLOR_INDEX8_EXT)
    t5 = new_tex(5, 8, GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR)
    own_palette(t5, palL)
    for lvl, n in enumerate((16, 8, 4, 2, 1)):
        index_level(t5, lvl, n, n, [(xx * 9 + yy * 3 + lvl * 40) & 255 for yy in range(n) for xx in range(n)],
                    GL_COLOR_INDEX8_EXT)
    t6 = new_tex(6, 8, GL_LINEAR, GL_LINEAR, GL_CLAMP_TO_EDGE)       # padded to 16 x 16
    own_palette(t6, palI)
    index_level(t6, 0, 12, 10, [(xx * 21 + yy * 5) & 255 for yy in range(10) for xx in range(12)],
                GL_COLOR_INDEX8_EXT)
    t7 = new_tex(7, 8, GL_LINEAR, GL_LINEAR)                         # resampled to 16 x 16
    own_palette(t7, palA)
    index_level(t7, 0, 12, 10, [(xx * 17 + yy * 29) & 255 for yy in range(10) for xx in range(12)],
                GL_COLOR_INDEX8_EXT)
    t8 = new_tex(8, 8)                                               # no palette: the initial one, white
    index_level(t8, 0, 8, 8, [(xx + yy * 8) & 255 for yy in range(8) for xx in range(8)], GL_COLOR_INDEX8_EXT)
    t12 = new_tex(12, 8)                                             # its initial palette, changed by a sub-table
    index_level(t12, 0, 4, 4, [i * 3 for i in range(16)], GL_COLOR_INDEX8_EXT)
    P.call("glColorSubTableEXT", GL_TEXTURE_2D, 0, 1, GL_RGBA, GL_UNSIGNED_BYTE, bytes((200, 100, 50, 255)))
    t12.own = Palette(GL_RGBA, GL_RGBA, GL_UNSIGNED_BYTE, bytes((200, 100, 50, 255)), 1)
    # PowerVR2-style banks (a Naomi port's case): 4-bit indices, one palette RAM of ARGB4444 entries
    # (GL_BGRA, 4_4_4_4_REV), a bank of 16 chosen per draw as the texture's palette
    palram = b"".join(struct.pack("<H", (i * 2741 + 0x1234) & 0xFFFF) for i in range(64))
    banks = [Palette(GL_RGBA4, GL_BGRA, GL_UNSIGNED_SHORT_4_4_4_4_REV, palram[32 * k:32 * k + 32], 16)
             for k in range(4)]
    t13 = new_tex(13, 4)
    own_palette(t13, banks[0])
    index_level(t13, 0, 16, 16, [(xx + 3 * yy) & 15 for yy in range(16) for xx in range(16)], GL_COLOR_INDEX4_EXT)
    t9 = new_tex(9, 1)                                               # one bit
    own_palette(t9, pal1)
    index_level(t9, 0, 8, 8, [(xx ^ yy) & 3 for yy in range(8) for xx in range(8)], GL_COLOR_INDEX1_EXT)

    # OES_compressed_paletted_texture
    def oes(name, internal, w, h, ents, esize, bits, pint, fmt, type_, minf=GL_NEAREST):
        t = new_tex(name, bits, minf, GL_LINEAR)
        n = 1 << bits
        pal_data = b"".join(ents[i] for i in range(n))
        idx = [((xx * 5 + yy * 3) * 7) & (n - 1) for yy in range(h) for xx in range(w)]
        if bits == 8:
            idata = bytes(idx)
        else:
            idata = bytes((idx[2 * i] << 4) | idx[2 * i + 1] for i in range(len(idx) // 2))
        P.call("glBindTexture", GL_TEXTURE_2D, name)
        P.call("glCompressedTexImage2D", GL_TEXTURE_2D, 0, internal, w, h, 0, len(pal_data) + len(idata),
               pal_data + idata)
        t.own = Palette(pint, fmt, type_, pal_data, n) if type_ != GL_UNSIGNED_SHORT_4_4_4_4 else None
        if t.own is None:       # RGBA4 entries
            p = Palette(GL_RGBA4, GL_RGBA, GL_UNSIGNED_BYTE, bytes(4 * n), n)
            for i in range(n):
                v = struct.unpack_from("<H", pal_data, 2 * i)[0]
                p.e[i] = ((v >> 12) * 17, ((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17)
            t.own = p
        t.levels = {0: (w, h, idx)}
        return t

    t3 = oes(3, GL_PALETTE8_R5_G6_B5_OES, 32, 32, [struct.pack("<H", (i * 2731) & 0xFFFF) for i in range(256)],
             2, 8, GL_RGB565, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, GL_LINEAR_MIPMAP_NEAREST)
    t10 = oes(10, GL_PALETTE4_RGBA4_OES, 8, 4, [struct.pack("<H", (i * 4369 + 7) & 0xFFFF) for i in range(16)],
              2, 4, GL_RGBA4, None, GL_UNSIGNED_SHORT_4_4_4_4)
    t11 = oes(11, GL_PALETTE8_RGBA8_OES, 16, 8, [bytes((i, i ^ 85, 255 - i, i | 15)) for i in range(256)],
              4, 8, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE)

    # a palette chosen anew before draw after draw
    draw(t1)
    own_palette(t1, palC)
    draw(t1)
    own_palette(t1, palA)
    draw(t1)
    own_palette(t1, palC)
    draw(t1)
    for t in (t2, t3, t10, t11, t4, t5, t6, t9, t12):
        draw(t)
    draw(t7, 2.0)
    draw(t8)
    for k in (0, 1, 2, 1, 3, 0, 2):     # a bank per draw
        own_palette(t13, banks[k])
        draw(t13)
    # an ordinary texture in ARGB1555 (GL_BGRA, 1_5_5_5_REV): the same in both streams, its
    # texels as GL's rule gives them in the other
    argb = b"".join(struct.pack("<H", (i * 7919) & 0xFFFF) for i in range(64))
    P.call("glBindTexture", GL_TEXTURE_2D, 14)
    P.call("glTexImage2D", GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, argb)
    R.call("glBindTexture", GL_TEXTURE_2D, 14)
    R.call("glTexImage2D", GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE,
           bytes(b for p in decode(GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, argb, 64) for b in p))
    common("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST)
    texs[14] = Tex(14, 8)
    draw(texs[14])
    # the shared palette
    P.call("glColorTableEXT", GL_SHARED_TEXTURE_PALETTE_EXT, *palS.args)
    shared[0] = palS
    common("glEnable", GL_SHARED_TEXTURE_PALETTE_EXT)
    shared_on[0] = True
    draw(t1)
    draw(t2)
    sub = bytes((1, 2, 3, 40, 50, 60, 70, 80, 90, 100, 110, 120, 130, 140, 150))
    P.call("glColorSubTableEXT", GL_SHARED_TEXTURE_PALETTE_EXT, 3, 5, GL_RGB, GL_UNSIGNED_BYTE, sub)
    palS.sub(3, 5, GL_RGB, GL_UNSIGNED_BYTE, sub)
    draw(t1)
    draw(t8)
    common("glDisable", GL_SHARED_TEXTURE_PALETTE_EXT)
    shared_on[0] = False
    draw(t1)
    # indices changed in part
    sidx = [(i * 31) & 255 for i in range(5 * 4)]
    P.call("glBindTexture", GL_TEXTURE_2D, 1)
    P.call("glTexSubImage2D", GL_TEXTURE_2D, 0, 2, 3, 5, 4, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, bytes(sidx))
    w, h, idx = t1.levels[0]
    idx = list(idx)
    for yy in range(4):
        for xx in range(5):
            idx[(3 + yy) * w + 2 + xx] = sidx[yy * 5 + xx]
    t1.levels[0] = (w, h, idx)
    draw(t1)
    for s in both:
        s.swap()

    # ---- frame 1: palettes in turn, a parameter, the shared palette per draw, a texture of colors again
    for k in range(6):
        own_palette(t1, palA if k % 2 == 0 else palC)
        draw(t1)
    common("glBindTexture", GL_TEXTURE_2D, 1)
    common("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR)
    draw(t1)
    own_palette(t1, palA)
    draw(t1)
    own_palette(t1, palC)
    draw(t1)
    common("glEnable", GL_SHARED_TEXTURE_PALETTE_EXT)
    shared_on[0] = True
    for pal in (palS, palC, palS, palC):
        P.call("glColorTableEXT", GL_SHARED_TEXTURE_PALETTE_EXT, *pal.args)
        shared[0] = pal.fresh()
        draw(t4)
        draw(t9)
    common("glDisable", GL_SHARED_TEXTURE_PALETTE_EXT)
    shared_on[0] = False
    rgba = bytes((xx * 30) & 255 for xx in range(8 * 8 * 4))
    common("glBindTexture", GL_TEXTURE_2D, 2)
    common("glTexImage2D", GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba)
    t2.levels = {}
    draw(t2)
    draw(t3)
    # palettes of 16 entries and fewer in each size of texel: the C driver's table lookups in NEON
    # (8-bit luminance and alpha, 16-bit with fewer entries than 16, 32-bit RGBA)
    small = [
        (15, 4, 16, 16, Palette(GL_LUMINANCE, GL_LUMINANCE, GL_UNSIGNED_BYTE, pal_bytes(16, lambda i: (i * 16 + 3,)), 16)),
        (16, 4, 32, 16, Palette(GL_ALPHA, GL_RGBA, GL_UNSIGNED_BYTE,
                                pal_bytes(8, lambda i: (i, 2 * i, 3 * i, 255 - 30 * i)), 8)),
        (17, 4, 16, 8, Palette(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE,
                               pal_bytes(16, lambda i: (i * 15, 255 - i * 9, (i * 77) & 255, 128 + i)), 16)),
        (18, 2, 16, 4, Palette(GL_RGB565, GL_RGB, GL_UNSIGNED_BYTE, pal_bytes(4, lambda i: (60 * i, 200 - 50 * i, 99)), 4)),
        (19, 4, 8, 16, Palette(GL_LUMINANCE_ALPHA, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE,
                               pal_bytes(16, lambda i: (i * 13, 255 - i * 13)), 16)),
    ]
    for name, bits, w, h, pal in small:
        t = new_tex(name, bits)
        own_palette(t, pal)
        index_level(t, 0, w, h, [(xx * 3 + yy * 5 + (xx >> 2)) & 255 for yy in range(h) for xx in range(w)],
                    {2: GL_COLOR_INDEX2_EXT, 4: GL_COLOR_INDEX4_EXT}[bits])
        draw(t)
    for s in both:
        s.swap()
    pal_f.close()
    rgba_f.close()


if __name__ == "__main__":
    main()
