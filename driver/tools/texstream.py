#!/usr/bin/env python3
"""A call stream for the check of textures uploaded straight into the core's memory
(tools/textest.sh, driver 0.5.30), as a saved `apitrace pickle` stream that canon_log.py (the model)
and trace_to_calls.py (pndreplay, the C driver) read:

    texstream.py TEX.pickle

Textures of powers of two whose filter takes no mipmaps, defined by glTexImage2D in every pixel
format and type the drivers decode (RGBA and BGRA bytes, RGB with rows padded by the unpack
alignment, a row length, 16-bit packings, luminance, alpha, intensity), sizes from 1 x 1 to
256 x 128, data shorter than the picture; then what may follow such an upload: parameters that
leave the image (wrap modes, filters) and one that needs mipmaps, a sub-image, a mipmap level, the
level defined again before a draw, a copy from the framebuffer, a texture deleted and its name used
again; and textures the other way (a 16-bit internal format, the default mipmap filter set after the
level). Both drivers must give the same packets.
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


def pixels(n, seed):
    """n pseudo-random bytes"""
    out, s = bytearray(n), seed * 2654435761 & 0xFFFFFFFF
    for i in range(n):
        s = (s * 1103515245 + 12345) & 0xFFFFFFFF
        out[i] = s >> 16 & 255
    return bytes(out)


def main():
    S = Stream(open(sys.argv[1], "wb"))
    c = S.call
    c("glMatrixMode", GL_PROJECTION)
    c("glLoadIdentity")
    c("glOrtho", 0.0, float(W), 0.0, float(H), -1.0, 1.0)
    c("glMatrixMode", GL_MODELVIEW)
    c("glEnable", GL_TEXTURE_2D)
    c("glEnable", GL_BLEND)
    c("glBlendFunc", GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)
    x = [0]

    def draw(name, s1=1.0):
        c("glBindTexture", GL_TEXTURE_2D, name)
        x0, y0 = float(x[0] % 8) * 20.0, float(x[0] // 8 % 6) * 20.0
        x[0] += 1
        c("glBegin", GL_QUADS)
        for (u, v) in ((0, 0), (1, 0), (1, 1), (0, 1)):
            c("glTexCoord2f", u * s1, v * s1)
            c("glVertex2f", x0 + 18.0 * u, y0 + 18.0 * v)
        c("glEnd")

    def params(name, minf=GL_LINEAR, magf=GL_NEAREST, wrap=GL_REPEAT):
        c("glBindTexture", GL_TEXTURE_2D, name)
        c("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minf)
        c("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, magf)
        c("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap)
        c("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap)

    def image(name, internal, w, h, fmt, type_, data, level=0):
        c("glBindTexture", GL_TEXTURE_2D, name)
        c("glTexImage2D", GL_TEXTURE_2D, level, internal, w, h, 0, fmt, type_, data)

    bpp = {(GL_RGBA, GL_UNSIGNED_BYTE): 4, (GL_BGRA, GL_UNSIGNED_BYTE): 4, (GL_RGB, GL_UNSIGNED_BYTE): 3,
           (GL_BGR, GL_UNSIGNED_BYTE): 3, (GL_LUMINANCE, GL_UNSIGNED_BYTE): 1, (GL_ALPHA, GL_UNSIGNED_BYTE): 1,
           (GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE): 2, (GL_RGBA, GL_UNSIGNED_INT_8_8_8_8_REV): 4,
           (GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV): 4, (GL_RGBA, GL_UNSIGNED_INT_8_8_8_8): 4,
           (GL_RGB, GL_UNSIGNED_SHORT_5_6_5): 2, (GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4): 2,
           (GL_BGRA, GL_UNSIGNED_SHORT_4_4_4_4_REV): 2, (GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV): 2,
           (GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1): 2}

    def data_for(w, h, fmt, type_, seed, align=4, row_length=0):
        rb = (row_length or w) * bpp[(fmt, type_)]
        rb = (rb + align - 1) // align * align
        return pixels((h - 1) * rb + w * bpp[(fmt, type_)], seed)

    # ---- frame 0: every format and type, straight into the core's memory
    cases = [
        (GL_RGBA, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE),
        (GL_RGBA, 16, 16, GL_BGRA, GL_UNSIGNED_BYTE),
        (GL_RGBA8, 64, 16, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV),
        (GL_RGBA, 16, 8, GL_RGBA, GL_UNSIGNED_INT_8_8_8_8_REV),
        (GL_RGBA, 8, 8, GL_RGBA, GL_UNSIGNED_INT_8_8_8_8),
        (GL_RGB, 16, 16, GL_RGB, GL_UNSIGNED_BYTE),
        (GL_RGB, 8, 4, GL_BGR, GL_UNSIGNED_BYTE),
        (GL_RGB, 32, 32, GL_RGB, GL_UNSIGNED_SHORT_5_6_5),
        (GL_RGBA, 16, 16, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4),
        (GL_RGBA, 16, 16, GL_BGRA, GL_UNSIGNED_SHORT_4_4_4_4_REV),
        (GL_RGBA, 16, 16, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV),
        (GL_RGBA, 8, 8, GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1),
        (GL_LUMINANCE, 16, 16, GL_LUMINANCE, GL_UNSIGNED_BYTE),
        (GL_LUMINANCE8, 16, 8, GL_RGBA, GL_UNSIGNED_BYTE),
        (GL_ALPHA, 16, 16, GL_ALPHA, GL_UNSIGNED_BYTE),
        (GL_ALPHA8, 8, 16, GL_BGRA, GL_UNSIGNED_BYTE),
        (GL_LUMINANCE_ALPHA, 16, 16, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE),
        (GL_INTENSITY, 16, 16, GL_LUMINANCE, GL_UNSIGNED_BYTE),
        (GL_INTENSITY8, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE),
        (GL_RGBA, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE),
        (GL_RGBA, 2, 2, GL_RGB, GL_UNSIGNED_BYTE),
        (GL_RGBA, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE),
        (GL_RGBA, 1, 8, GL_BGRA, GL_UNSIGNED_BYTE),
        (GL_LUMINANCE, 2, 4, GL_LUMINANCE, GL_UNSIGNED_BYTE),
        (GL_RGBA, 256, 128, GL_RGBA, GL_UNSIGNED_BYTE),
        (GL_RGBA4, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE),           # a 16-bit image: not straight
        (GL_RGB5_A1, 16, 16, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV),
    ]
    names = []
    for i, (internal, w, h, fmt, type_) in enumerate(cases):
        name = 100 + i
        names.append(name)
        params(name, GL_LINEAR if i % 2 else GL_NEAREST, GL_LINEAR, GL_REPEAT if i % 3 else GL_CLAMP_TO_EDGE)
        image(name, internal, w, h, fmt, type_, data_for(w, h, fmt, type_, i))
    # the unpack alignment and a row length
    c("glPixelStorei", GL_UNPACK_ALIGNMENT, 1)
    params(140)
    image(140, GL_RGB, 4, 4, GL_RGB, GL_UNSIGNED_BYTE, data_for(4, 4, GL_RGB, GL_UNSIGNED_BYTE, 40, 1))
    c("glPixelStorei", GL_UNPACK_ALIGNMENT, 8)
    params(141)
    image(141, GL_RGBA, 2, 4, GL_RGB, GL_UNSIGNED_BYTE, data_for(2, 4, GL_RGB, GL_UNSIGNED_BYTE, 41, 8))
    c("glPixelStorei", GL_UNPACK_ALIGNMENT, 4)
    c("glPixelStorei", GL_UNPACK_ROW_LENGTH, 40)
    params(142)
    image(142, GL_RGBA, 32, 16, GL_RGBA, GL_UNSIGNED_BYTE, data_for(32, 16, GL_RGBA, GL_UNSIGNED_BYTE, 42, 4, 40))
    params(143)
    image(143, GL_LUMINANCE, 16, 16, GL_LUMINANCE, GL_UNSIGNED_BYTE,
          data_for(16, 16, GL_LUMINANCE, GL_UNSIGNED_BYTE, 43, 4, 40))
    c("glPixelStorei", GL_UNPACK_ROW_LENGTH, 0)
    # data shorter than the picture
    params(144)
    image(144, GL_RGBA, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, pixels(100, 44))
    params(145)
    image(145, GL_RGB, 8, 8, GL_RGB, GL_UNSIGNED_BYTE, pixels(70, 45))
    # the default filter (mipmaps), set after the level: not straight
    c("glBindTexture", GL_TEXTURE_2D, 146)
    image(146, GL_RGBA, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, pixels(32 * 32 * 4, 46))
    c("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR)
    names += list(range(140, 147))
    for n in names:
        draw(n)
    S.swap()

    # ---- frame 1: what follows an upload straight into the core's memory
    t = names[0]                        # parameters that leave the image
    c("glBindTexture", GL_TEXTURE_2D, t)
    c("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE)
    draw(t)
    c("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST)
    c("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR)
    c("glTexParameterf", GL_TEXTURE_2D, GL_TEXTURE_LOD_BIAS, 0.5)
    draw(t)
    c("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR)     # mipmaps now
    draw(t, 0.25)
    c("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST)
    draw(t)
    t = names[1]                        # a sub-image, the image straight before
    c("glBindTexture", GL_TEXTURE_2D, t)
    c("glTexSubImage2D", GL_TEXTURE_2D, 0, 4, 2, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, pixels(8 * 8 * 4, 50))
    draw(t)
    image(t, GL_RGBA, 16, 16, GL_BGRA, GL_UNSIGNED_BYTE, pixels(16 * 16 * 4, 51))     # kept now: not straight
    draw(t)
    t = names[2]                        # a mipmap level after it, then a filter that takes it
    image(t, GL_RGBA8, 32, 8, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, pixels(32 * 8 * 4, 52), level=1)
    c("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST)
    draw(t, 0.5)
    t = names[3]                        # defined again before a draw, twice
    image(t, GL_RGBA, 16, 8, GL_RGBA, GL_UNSIGNED_BYTE, pixels(16 * 8 * 4, 53))
    image(t, GL_RGBA, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, pixels(32 * 32 * 4, 54))
    draw(t)
    t = names[5]                        # a copy from the framebuffer into it
    c("glBindTexture", GL_TEXTURE_2D, t)
    c("glCopyTexSubImage2D", GL_TEXTURE_2D, 0, 2, 2, 10, 10, 8, 8)
    draw(t)
    t = names[6]                        # deleted, the name used again
    c("glDeleteTextures", 1, [t])
    params(t)
    image(t, GL_LUMINANCE_ALPHA, 8, 8, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, pixels(8 * 8 * 2, 55))
    draw(t)
    S.swap()

    # ---- frames 2 to 5: textures defined anew every frame before their draw (an emulator's tiles)
    for f in range(4):
        for k in range(6):
            name = 200 + k
            if f == 0:
                params(name, GL_LINEAR, GL_LINEAR, GL_CLAMP_TO_EDGE)
            fmt = GL_BGRA if k & 1 else GL_RGBA
            image(name, GL_RGBA, 64, 64, fmt, GL_UNSIGNED_BYTE, pixels(64 * 64 * 4, 60 + f * 8 + k))
            draw(name)
            draw(names[(f * 6 + k) % len(names)])
        S.swap()


if __name__ == "__main__":
    main()
