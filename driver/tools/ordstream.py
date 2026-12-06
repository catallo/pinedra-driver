#!/usr/bin/env python3
"""A call stream for the check of ordered translucency and window-space vertices (tools/ordtest.sh,
driver 0.5.44, SPEC 4.6, 4.7), as a saved `apitrace pickle` stream that canon_log.py (the model)
and trace_to_calls.py (pndreplay, the C driver) read:

    ordstream.py ORD.pickle
    ordstream.py --rt RT.pickle


Ordered sets from clip coordinates (flat translucent quads in groups, triangles deep in depth cut
at them, immediate mode and arrays, strips, fans, quads), keys of the program's own (a key array
with NaN, 0, negative and too large keys among them, glOrderKeyfPND), window-space vertices with
both origins, BGRA color arrays, the minimum area, flat shading, two texture units and culling in
one set, a set ended by glFinish, by a read (glCopyTexSubImage2D), by glPopAttrib and by the swap,
display lists, the parameters (no cuts, one cut at most, other thresholds), the parts' budget and
GL_ORDER_PARTS_PND (driver 0.5.47, D48), triangles and parts wholly beyond the surface (D48), cuts
thinned by 1.001, points, lines and polygons as lines drawn at once, dashed window-space lines,
window-space array draws of every kind the C driver's short ways take (win_short), window-space
triangles with corners outside the guard band, cut at it (driver 0.5.46, D47: far_plain, far_ordered;
the render target's stream has them too).
Every draw has a capability on (or BGRA colors), so the fast path hands all of them to the exact
path: both C paths and the model must give the same packets.

With --rt the stream draws window-space vertices into a texture (100x60, padded to 128x64) and from
it, its coordinates scaled to the padded size: render targets are the C driver's alone, so its
paths are compared with each other only.
"""
import math
import os
import pickle
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "model"))
from pinedra.gl.glconst import *    # noqa: E402,F401,F403
from pinedra.gl.trace import CALL_FLAG_END_FRAME   # noqa: E402

W, H = 160, 120
GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT = 0x8D40, 0x8CE0    # (the model has no render targets)


class Stream:
    def __init__(self, f):
        self.f = f
        self.no = 0

    def call(self, name, *args, flags=0):
        pickle.dump((self.no, 0, name, [("a%d" % i, v) for i, v in enumerate(args)], None, flags), self.f)
        self.no += 1

    def swap(self):
        self.call("eglSwapBuffers", 0, 0, flags=CALL_FLAG_END_FRAME)


def f32s(vals):
    return struct.pack("<%df" % len(vals), *vals)


def texture(c, tid, w, h, seed):
    px = bytearray()
    for y in range(h):
        for x in range(w):
            px += bytes(((x * 37 + seed * 11) & 255, (y * 53 + seed * 7) & 255, ((x ^ y) * 29) & 255, 128 + ((x + y) & 127)))
    c("glBindTexture", GL_TEXTURE_2D, tid)
    c("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR)
    c("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR)
    c("glTexImage2D", GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, bytes(px))


def frustum(c):
    c("glMatrixMode", GL_PROJECTION)
    c("glLoadIdentity")
    c("glFrustum", -1.0, 1.0, -0.75, 0.75, 1.0, 40.0)
    c("glMatrixMode", GL_MODELVIEW)
    c("glLoadIdentity")


def ortho(c):
    c("glMatrixMode", GL_PROJECTION)
    c("glLoadIdentity")
    c("glOrtho", 0.0, float(W), 0.0, float(H), -1.0, 1.0)
    c("glMatrixMode", GL_MODELVIEW)
    c("glLoadIdentity")


def quad(c, x0, y0, x1, y1, z, col, tc=True):
    c("glColor4f", *col)
    c("glBegin", GL_QUADS)
    for (x, y, s, t) in ((x0, y0, 0.0, 0.0), (x1, y0, 1.0, 0.0), (x1, y1, 1.0, 1.0), (x0, y1, 0.0, 1.0)):
        if tc:
            c("glTexCoord2f", s, t)
        c("glVertex3f", x, y, z)
    c("glEnd")


def deep_tri(c, a, b, cc, cols):
    c("glBegin", GL_TRIANGLES)
    for p, col in zip((a, b, cc), cols):
        c("glColor4f", *col)
        c("glTexCoord2f", p[0] * 0.25 + 0.5, p[1] * 0.25 + 0.5)
        c("glVertex3f", *p)
    c("glEnd")


def blend_on(c):
    c("glEnable", GL_BLEND)
    c("glBlendFunc", GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)
    c("glEnable", GL_DEPTH_TEST)
    c("glDepthMask", 0)


def clip_set(c):
    """An ordered set of clip-space triangles: flat quads at several depths (two of them a group),
    deep triangles across them, a strip and a fan, immediate and arrays."""
    frustum(c)
    blend_on(c)
    c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
    c("glEnable", GL_TEXTURE_2D)
    c("glBindTexture", GL_TEXTURE_2D, 1)
    for z, col in ((-2.0, (1.0, 0.2, 0.2, 0.5)), (-2.002, (0.2, 1.0, 0.2, 0.5)), (-3.0, (0.2, 0.2, 1.0, 0.5)),
                   (-5.0, (1.0, 1.0, 0.2, 0.5)), (-8.0, (0.2, 1.0, 1.0, 0.5))):
        quad(c, -1.2 * -z / 4, -0.9 * -z / 4, 0.4 * -z / 4, 0.5 * -z / 4, z, col)
    c("glBindTexture", GL_TEXTURE_2D, 2)           # a state change inside the set
    deep_tri(c, (-1.0, -0.6, -1.5), (0.8, 0.1, -12.0), (-0.2, 0.7, -1.6),
             ((1, 0, 0, 0.6), (0, 1, 0, 0.6), (0, 0, 1, 0.6)))
    deep_tri(c, (0.9, -0.7, -1.2), (-0.9, 0.5, -9.0), (0.6, 0.6, -20.0),
             ((1, 1, 0, 0.7), (0, 1, 1, 0.7), (1, 0, 1, 0.7)))
    c("glBlendFunc", GL_ONE, GL_ONE)
    # a strip deep in depth from arrays, crossing the near plane (clipped: keys of new vertices)
    pos = [-1.0, -0.4, 0.5, 1.0, -0.3, -0.2, -0.5, 0.2, -6.0, 1.0, 0.1, -3.0, 0.0, 0.6, -15.0]
    col = [255, 40, 40, 160, 40, 255, 40, 160, 40, 40, 255, 160, 255, 255, 40, 160, 255, 40, 255, 160]
    c("glEnableClientState", GL_VERTEX_ARRAY)
    c("glEnableClientState", GL_COLOR_ARRAY)
    c("glVertexPointer", 3, GL_FLOAT, 0, f32s(pos))
    c("glColorPointer", 4, GL_UNSIGNED_BYTE, 0, bytes(col))
    c("glDrawArrays", GL_TRIANGLE_STRIP, 0, 5)
    c("glDisableClientState", GL_COLOR_ARRAY)
    c("glColor4f", 0.5, 0.5, 1.0, 0.5)
    c("glBegin", GL_TRIANGLE_FAN)
    for p in ((0.0, 0.0, -2.5), (-0.6, -0.5, -1.8), (0.6, -0.5, -4.0), (0.7, 0.4, -7.0), (-0.5, 0.5, -2.2)):
        c("glVertex3f", *p)
    c("glEnd")
    c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)    # the set drawn here
    c("glDisableClientState", GL_VERTEX_ARRAY)


def key_set(c):
    """Keys of the program's own: a key array (glDrawElements, glDrawArrays) with unusable keys
    among them, glOrderKeyfPND in immediate mode, a 1/w key again after glPopAttrib."""
    frustum(c)
    blend_on(c)
    c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
    c("glDisable", GL_TEXTURE_2D)
    pos, keys, col = [], [], []
    for i in range(16):
        x, y = -0.9 + (i % 4) * 0.5, -0.7 + (i // 4) * 0.4
        z = -2.0 - (i % 5) * 1.5
        pos += [x, y, z]
        keys.append(1.0 / -z)
        col += [(i * 40) & 255, (i * 90) & 255, (i * 15) & 255, 140]
    keys[3] = math.nan
    keys[6] = 0.0
    keys[9] = -0.25
    keys[12] = 2e30
    keys[13] = 0.5000001
    c("glEnableClientState", GL_VERTEX_ARRAY)
    c("glEnableClientState", GL_COLOR_ARRAY)
    c("glEnableClientState", GL_ORDER_KEY_ARRAY_PND)
    c("glVertexPointer", 3, GL_FLOAT, 0, f32s(pos))
    c("glColorPointer", 4, GL_UNSIGNED_BYTE, 0, bytes(col))
    c("glOrderKeyPointerPND", GL_FLOAT, 0, f32s(keys))
    idx = [0, 1, 4, 1, 5, 4, 2, 3, 6, 6, 7, 3, 8, 9, 12, 9, 13, 12, 10, 11, 14, 11, 15, 14, 0, 5, 15, 2, 9, 14]
    c("glDrawElements", GL_TRIANGLES, len(idx), GL_UNSIGNED_SHORT, struct.pack("<%dH" % len(idx), *idx))
    c("glDrawArrays", GL_TRIANGLE_STRIP, 2, 9)
    c("glDisableClientState", GL_ORDER_KEY_ARRAY_PND)
    c("glDisableClientState", GL_COLOR_ARRAY)
    c("glPushAttrib", GL_CURRENT_BIT)
    c("glColor4f", 1.0, 0.8, 0.2, 0.5)
    c("glBegin", GL_TRIANGLES)
    for k, p in ((0.5, (-0.8, -0.6, -2.0)), (0.0625, (0.8, -0.2, -16.0)), (0.45, (0.0, 0.7, -2.2)),
                 (0.3, (-0.5, 0.0, -3.3)), (0.3, (0.5, 0.0, -3.3)), (0.3, (0.0, 0.4, -3.3))):
        c("glOrderKeyfPND", k)
        c("glVertex3f", *p)
    c("glEnd")
    # a triangle across the near plane with keys of its own: the new vertices' keys interpolated
    c("glBegin", GL_TRIANGLES)
    for k, p in ((0.4, (-0.5, -0.5, -2.5)), (3.0, (0.5, -0.4, 0.5)), (0.4, (0.0, 0.5, -2.5))):
        c("glOrderKeyfPND", k)
        c("glVertex3f", *p)
    c("glEnd")
    c("glPopAttrib")                               # the current key unset again: 1/w
    c("glDrawArrays", GL_TRIANGLES, 4, 6)
    c("glDisableClientState", GL_VERTEX_ARRAY)
    c("glFinish")                                  # the set drawn here
    c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)


def win_arrays(c, verts, mode, bgra=True, tex=True):
    """Window-space vertices from arrays: x, y, z, rhw, a BGRA color (0xAARRGGBB words), s, t."""
    pos, col, tc = [], bytearray(), []
    for (x, y, z, w, argb, s, t) in verts:
        pos += [x, y, z, w]
        if bgra:
            col += struct.pack("<I", argb)
        else:
            col += bytes(((argb >> 16) & 255, (argb >> 8) & 255, argb & 255, argb >> 24))
        tc += [s, t]
    c("glEnableClientState", GL_VERTEX_ARRAY)
    c("glEnableClientState", GL_COLOR_ARRAY)
    c("glVertexPointer", 4, GL_FLOAT, 0, f32s(pos))
    c("glColorPointer", GL_BGRA if bgra else 4, GL_UNSIGNED_BYTE, 0, bytes(col))
    if tex:
        c("glEnableClientState", GL_TEXTURE_COORD_ARRAY)
        c("glTexCoordPointer", 2, GL_FLOAT, 0, f32s(tc))
    c("glDrawArrays", mode, 0, len(verts))
    c("glDisableClientState", GL_TEXTURE_COORD_ARRAY)
    c("glDisableClientState", GL_COLOR_ARRAY)
    c("glDisableClientState", GL_VERTEX_ARRAY)


def wquad(x0, y0, x1, y1, z, w, argb):
    return [(x0, y0, z, w, argb, 0.0, 0.0), (x1, y0, z, w, argb, 1.0, 0.0), (x1, y1, z, w, argb, 1.0, 1.0),
            (x0, y0, z, w, argb, 0.0, 0.0), (x1, y1, z, w, argb, 1.0, 1.0), (x0, y1, z, w, argb, 0.0, 1.0)]


def window_set(c, origin):
    """Window-space vertices (both origins), BGRA arrays, ordered: flat quads at several rhw, deep
    triangles across them, invalid corners (rhw 0 and 2e30, outside the guard band, NaN)."""
    c("glEnable", GL_WINDOW_VERTICES_PND)
    c("glWindowOriginPND", origin)
    blend_on(c)
    c("glEnable", GL_TEXTURE_2D)
    c("glBindTexture", GL_TEXTURE_2D, 1)
    c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
    v = []
    for i, (w, argb) in enumerate(((0.5, 0x80FF4020), (0.5004, 0x8020FF40), (0.25, 0x804020FF), (0.125, 0x80FFFF20),
                                   (0.0625, 0x8020FFFF))):
        v += wquad(10.25 + 12 * i, 8.5 + 6 * i, 110.75 - 3 * i, 90.5 - 2 * i, 0.9 - 0.1 * i, w, argb)
    win_arrays(c, v, GL_TRIANGLES)
    deep = [(5.5, 10.25, 0.95, 0.75, 0xA0FF0000, 0.0, 0.0), (150.75, 40.5, 0.2, 0.03125, 0xA000FF00, 1.0, 0.0),
            (30.0, 110.0, 0.9, 0.6, 0xA00000FF, 0.5, 1.0),
            (140.0, 100.0, 0.8, 0.9, 0xC0FFFF00, 0.0, 1.0), (20.0, 20.0, 0.1, 0.0390625, 0xC000FFFF, 1.0, 1.0),
            (70.25, 5.75, 0.5, 0.25, 0xC0FF00FF, 0.5, 0.0)]
    win_arrays(c, deep, GL_TRIANGLES)
    bad = [(10.0, 10.0, 0.5, 0.0, 0xFFFFFFFF, 0, 0), (50.0, 10.0, 0.5, 0.5, 0xFFFFFFFF, 0, 0), (30.0, 50.0, 0.5, 0.5, 0xFFFFFFFF, 0, 0),
           (10.0, 10.0, 0.5, 2e30, 0xFFFFFFFF, 0, 0), (50.0, 10.0, 0.5, 0.5, 0xFFFFFFFF, 0, 0), (30.0, 50.0, 0.5, 0.5, 0xFFFFFFFF, 0, 0),
           (9000.0, 10.0, 0.5, 0.5, 0xFFFFFFFF, 0, 0), (50.0, 10.0, 0.5, 0.5, 0xFFFFFFFF, 0, 0), (30.0, 50.0, 0.5, 0.5, 0xFFFFFFFF, 0, 0),
           (math.nan, 10.0, 0.5, 0.5, 0xFFFFFFFF, 0, 0), (50.0, 10.0, 0.5, 0.5, 0xFFFFFFFF, 0, 0), (30.0, 50.0, 0.5, 0.5, 0xFFFFFFFF, 0, 0),
           (8191.5, 10.0, 0.5, 0.5, 0xFFFFFFFF, 0, 0), (50.0, 10.0, 0.5, 0.5, 0xFFFFFFFF, 0, 0), (30.0, 50.0, 0.5, 0.5, 0xFFFFFFFF, 0, 0)]
    win_arrays(c, bad, GL_TRIANGLES)
    # immediate mode, a quad and a polygon deep in depth
    c("glColor4ub", 200, 100, 50, 150)
    c("glBegin", GL_QUADS)
    for (x, y, z, w) in ((20.0, 30.0, 0.3, 0.9), (120.0, 25.0, 0.6, 0.05), (130.0, 80.0, 0.6, 0.05), (25.0, 90.0, 0.3, 0.9)):
        c("glTexCoord2f", x / 160.0, y / 120.0)
        c("glVertex4f", x, y, z, w)
    c("glEnd")
    c("glDisable", GL_TEXTURE_2D)
    c("glShadeModel", GL_FLAT)                     # flat shading: the provoking vertex's color on the parts
    c("glBegin", GL_POLYGON)
    for (x, y, w, col) in ((60.0, 10.0, 0.8, (1, 0, 0, 0.5)), (100.0, 30.0, 0.04, (0, 1, 0, 0.5)),
                           (90.0, 100.0, 0.04, (0, 0, 1, 0.5)), (40.0, 70.0, 0.8, (1, 1, 1, 0.5))):
        c("glColor4f", *col)
        c("glVertex4f", x, y, 0.5, w)
    c("glEnd")
    c("glShadeModel", GL_SMOOTH)
    c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)


def mixed_set(c):
    """One set of window-space triangles in mixed states: one and two texture units, culling, the
    minimum area (thin triangles dropped), a set ended by glFinish, one by a read, one by the swap."""
    c("glEnable", GL_WINDOW_VERTICES_PND)
    c("glWindowOriginPND", GL_UPPER_LEFT)
    blend_on(c)
    c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
    c("glCullMinAreaPND", 6.0)
    c("glEnable", GL_TEXTURE_2D)
    c("glBindTexture", GL_TEXTURE_2D, 2)
    flat = []
    for i in range(6):
        flat += wquad(20.0 + 10 * i, 15.0 + 5 * i, 100.0 + 5 * i, 70.0 + 6 * i, 0.5, 0.25 + 0.0001 * i, 0x60FFFFFF - i * 0x10203)
    win_arrays(c, flat, GL_TRIANGLES)
    # thin ones: cross products 4 (dropped) and 8 (kept)
    win_arrays(c, [(10.0, 10.0, 0.5, 0.5, 0xFF00FF00, 0, 0), (12.0, 10.0, 0.5, 0.5, 0xFF00FF00, 0, 0),
                   (10.0, 12.0, 0.5, 0.5, 0xFF00FF00, 0, 0),
                   (10.0, 20.0, 0.5, 0.5, 0xFF00FF00, 0, 0), (14.0, 20.0, 0.5, 0.5, 0xFF00FF00, 0, 0),
                   (10.0, 22.0, 0.5, 0.5, 0xFF00FF00, 0, 0)], GL_TRIANGLES)
    c("glActiveTexture", GL_TEXTURE1)
    c("glEnable", GL_TEXTURE_2D)
    c("glBindTexture", GL_TEXTURE_2D, 1)
    c("glActiveTexture", GL_TEXTURE0)
    c("glEnable", GL_CULL_FACE)
    c("glCullFace", GL_BACK)
    c("glBegin", GL_TRIANGLES)
    for (x, y, w) in ((5.0, 5.0, 0.9), (150.0, 60.0, 0.04), (40.0, 115.0, 0.9),       # one face
                      (150.0, 5.0, 0.9), (10.0, 60.0, 0.04), (120.0, 115.0, 0.9)):    # the other
        c("glMultiTexCoord2f", GL_TEXTURE1, x / 40.0, y / 30.0)
        c("glTexCoord2f", y / 120.0, x / 160.0)
        c("glColor4f", x / 160.0, y / 120.0, w, 0.5)
        c("glVertex4f", x, y, 0.3, w)
    c("glEnd")
    c("glDisable", GL_CULL_FACE)
    c("glActiveTexture", GL_TEXTURE1)
    c("glDisable", GL_TEXTURE_2D)
    c("glActiveTexture", GL_TEXTURE0)
    c("glFinish")                                  # a set ends, the capability stays on
    win_arrays(c, wquad(30.0, 30.0, 130.0, 100.0, 0.4, 0.3, 0x80808080) +
               [(0.0, 0.0, 0.9, 0.95, 0xFFFF0000, 0, 0), (160.0, 60.0, 0.1, 0.03, 0xFF00FF00, 1, 0),
                (0.0, 120.0, 0.9, 0.95, 0xFF0000FF, 0, 1)], GL_TRIANGLES)
    c("glCopyTexSubImage2D", GL_TEXTURE_2D, 0, 0, 0, 0, 0, 8, 8)    # a read: the set first
    win_arrays(c, wquad(50.0, 20.0, 90.0, 110.0, 0.4, 0.5, 0x80F0F000) +
               [(45.0, 10.0, 0.9, 0.95, 0xFFFF00FF, 0, 0), (100.0, 60.0, 0.1, 0.03, 0xFF00FFFF, 1, 0),
                (45.0, 115.0, 0.9, 0.95, 0xFFFFFF00, 0, 1)], GL_TRIANGLES)
    c("glCullMinAreaPND", 0.0)
    # the swap ends the last set


def list_set(c):
    """Display lists: one that turns ordering on, sets keys, draws immediate and array triangles
    (the key array copied into the list) and turns it off, called twice; a set ended by glPopAttrib."""
    frustum(c)
    blend_on(c)
    c("glDisable", GL_TEXTURE_2D)
    c("glNewList", 5, GL_COMPILE)
    c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
    c("glOrderParameterfPND", GL_ORDER_DEEP_PND, 1.02)
    c("glColor4f", 0.9, 0.3, 0.3, 0.5)
    quad(c, -0.8, -0.6, 0.6, 0.5, -3.0, (0.9, 0.3, 0.3, 0.5), tc=False)
    pos = [-1.0, -0.5, -1.5, 0.9, 0.0, -12.0, 0.0, 0.7, -2.0, 0.5, -0.6, -6.0]
    keys = [1 / 1.5, 1 / 12.0, 1 / 2.0, 1 / 6.0]
    c("glEnableClientState", GL_VERTEX_ARRAY)
    c("glEnableClientState", GL_ORDER_KEY_ARRAY_PND)
    c("glVertexPointer", 3, GL_FLOAT, 0, f32s(pos))
    c("glOrderKeyPointerPND", GL_FLOAT, 0, f32s(keys))
    c("glColor4f", 0.3, 0.9, 0.3, 0.6)
    c("glDrawArrays", GL_TRIANGLE_STRIP, 0, 4)
    c("glDrawElements", GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, struct.pack("<3H", 3, 1, 0))
    c("glDisableClientState", GL_ORDER_KEY_ARRAY_PND)
    c("glDisableClientState", GL_VERTEX_ARRAY)
    c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)
    c("glEndList")
    c("glCallList", 5)
    c("glTranslatef", 0.2, 0.1, -0.5)
    c("glCallList", 5)
    c("glLoadIdentity")
    c("glOrderParameterfPND", GL_ORDER_DEEP_PND, 1.05)
    c("glPushAttrib", GL_ENABLE_BIT)
    c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
    quad(c, -0.7, -0.5, 0.5, 0.6, -2.5, (0.4, 0.4, 1.0, 0.5), tc=False)
    deep_tri(c, (-0.9, -0.4, -1.4), (0.7, 0.2, -10.0), (0.0, 0.8, -1.5),
             ((1, 0, 0, 0.5), (0, 1, 0, 0.5), (0, 0, 1, 0.5)))
    c("glPopAttrib")                               # the capability goes off: the set drawn here


def params_set(c):
    """The parameters: no cuts, one cut at most, other thresholds; the parts' budget (few triangles,
    many deep ones with many cuts each); cuts thinned by 1.001."""
    c("glEnable", GL_WINDOW_VERTICES_PND)
    c("glWindowOriginPND", GL_LOWER_LEFT)
    blend_on(c)
    c("glDisable", GL_TEXTURE_2D)
    flat = []
    for i in range(12):
        # groups whose kmin lie 1.0005 apart (their cuts thinned), each with one corner nearer so
        # that the kmax lie far enough apart for groups of their own
        w = 0.1 * 1.0005 ** i
        q = wquad(5.0 + i, 5.0 + i, 150.0 - i, 110.0 - i, 0.5, w, 0x40FFFFFF)
        for j in (2, 4):                            # the corner both triangles share
            x, y, z, _, argb, s0, t0 = q[j]
            q[j] = (x, y, z, w * (1.002 + 0.004 * i), argb, s0, t0)
        flat += q
    deep = []
    for i in range(30):
        deep += [(2.0 + i, 3.0, 0.9, 0.9, 0x80FF0000, 0, 0), (158.0 - i, 60.0 + i, 0.1, 0.0009765625, 0x8000FF00, 0, 0),
                 (2.0, 117.0 - i, 0.9, 0.85, 0x800000FF, 0, 0)]
    for cuts, shallow, deep_k in ((32.0, 1.25, 1.05), (0.0, 1.25, 1.05), (1.0, 1.25, 1.05), (32.0, 2.0, 3.0)):
        c("glOrderParameterfPND", GL_ORDER_CUTS_PND, cuts)
        c("glOrderParameterfPND", GL_ORDER_SHALLOW_PND, shallow)
        c("glOrderParameterfPND", GL_ORDER_DEEP_PND, deep_k)
        c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
        win_arrays(c, flat, GL_TRIANGLES, tex=False)
        win_arrays(c, deep, GL_TRIANGLES, tex=False)
        c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)
    # the budget: 12 flat groups of distinct depth, 80 deep triangles across all of them
    flat = []
    for i in range(12):
        w = 0.5 / 1.3 ** i
        flat += wquad(4.0, 4.0, 156.0, 116.0, 0.5, w, 0x30FFFFFF)
    deep = []
    for i in range(80):
        deep += [(1.0 + i, 2.0, 0.9, 0.95, 0x80FF0000, 0, 0), (159.0 - i * 0.5, 60.0, 0.1, 0.01, 0x8000FF00, 0, 0),
                 (1.0, 118.0 - i, 0.9, 0.9, 0x800000FF, 0, 0)]
    c("glOrderParameterfPND", GL_ORDER_CUTS_PND, 32.0)
    c("glOrderParameterfPND", GL_ORDER_SHALLOW_PND, 1.25)
    c("glOrderParameterfPND", GL_ORDER_DEEP_PND, 1.05)
    # GL_ORDER_PARTS_PND (D48): the default 1024, then below n / 2 + 256 = 308 (0, a NaN, 300.5:
    # 308 stays), above it (the parts come in 25s: 349.5 cuts to 325, as floor(L) does, 500 to 500
    # at the edge), and back to 1024
    for parts in (None, 0.0, float("nan"), 300.5, 349.5, 500.0, 1024.0):
        if parts is not None:
            c("glOrderParameterfPND", GL_ORDER_PARTS_PND, parts)
        c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
        win_arrays(c, flat, GL_TRIANGLES, tex=False)
        win_arrays(c, deep, GL_TRIANGLES, tex=False)
        c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)
    # the most cuts a set of n can bring: n - 1 groups and the deep triangle's range across all
    flat = []
    for i in range(5):
        w = 0.4 / 1.2 ** i
        flat += [(10.0, 10.0, 0.5, w, 0x40FFFFFF, 0, 0), (150.0, 10.0, 0.5, w * 1.1, 0x40FFFFFF, 0, 0),
                 (80.0, 110.0, 0.5, w, 0x40FFFFFF, 0, 0)]
    c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
    win_arrays(c, flat + [(5.0, 5.0, 0.9, 0.9, 0xFFFF0000, 0, 0), (155.0, 60.0, 0.1, 0.05, 0xFF00FF00, 0, 0),
                          (5.0, 115.0, 0.9, 0.9, 0xFF0000FF, 0, 0)], GL_TRIANGLES, tex=False)
    c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)


def r32(x):
    return struct.unpack("<f", struct.pack("<f", x))[0]


def edges(c):
    """The order's edges, exactly: a group joined at kmin = the group's kmin x 1.001 (and one just
    above: a group of its own), a cut thinned at exactly 1.001 times the last one kept, and the
    parts' budget at its last triangle (n = 67, n + 512 = 579: 57 deep triangles cut into 5)."""
    c("glEnable", GL_WINDOW_VERTICES_PND)
    c("glWindowOriginPND", GL_UPPER_LEFT)
    blend_on(c)
    c("glDisable", GL_TEXTURE_2D)
    lim = r32(0.5 * r32(1.001))
    above = struct.unpack("<f", struct.pack("<I", struct.unpack("<I", struct.pack("<f", lim))[0] + 1))[0]
    for k in (lim, above):
        c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
        # A over (2..30), B over (90..118): one group (its box both) or two; the deep triangle
        # meets B's box alone
        win_arrays(c, [(2.0, 2.0, 0.5, 0.5, 0x40FF0000, 0, 0), (30.0, 2.0, 0.5, 0.5, 0x40FF0000, 0, 0),
                       (2.0, 30.0, 0.5, 0.6, 0x40FF0000, 0, 0),
                       (90.0, 90.0, 0.5, k, 0x4000FF00, 0, 0), (118.0, 90.0, 0.5, k, 0x4000FF00, 0, 0),
                       (90.0, 118.0, 0.5, 0.6, 0x4000FF00, 0, 0),
                       (95.0, 95.0, 0.9, 0.45, 0xC00000FF, 0, 0), (115.0, 100.0, 0.1, 0.9, 0xC0FFFFFF, 0, 0),
                       (100.0, 115.0, 0.9, 0.45, 0xC0FF00FF, 0, 0)], GL_TRIANGLES, tex=False)
        c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)
    for k in (lim, above):
        c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
        # groups at 0.5 and at k (kmax 0.55: a group of its own): the cut at k thinned or kept
        win_arrays(c, [(2.0, 2.0, 0.5, 0.5, 0x40FF0000, 0, 0), (150.0, 2.0, 0.5, 0.5, 0x40FF0000, 0, 0),
                       (2.0, 110.0, 0.5, 0.5, 0x40FF0000, 0, 0),
                       (5.0, 5.0, 0.5, k, 0x4000FF00, 0, 0), (155.0, 5.0, 0.5, k, 0x4000FF00, 0, 0),
                       (5.0, 115.0, 0.5, 0.55, 0x4000FF00, 0, 0),
                       (10.0, 10.0, 0.9, 0.45, 0xC00000FF, 0, 0), (150.0, 50.0, 0.1, 0.9, 0xC0FFFFFF, 0, 0),
                       (20.0, 110.0, 0.9, 0.45, 0xC0FF00FF, 0, 0)], GL_TRIANGLES, tex=False)
        c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)
    v = []
    for k in (0.3, 0.3, 0.5, 0.5):
        v += [(1.0, 1.0, 0.5, k, 0x30FFFFFF, 0, 0), (159.0, 1.0, 0.5, k, 0x30FFFFFF, 0, 0),
              (1.0, 119.0, 0.5, k, 0x30FFFFFF, 0, 0)]
    for i in range(63):
        v += [(10.0 + i * 0.25, 10.0, 0.9, 0.2, 0x80FF0000, 0, 0), (150.0, 20.0, 0.1, 0.9, 0x8000FF00, 0, 0),
              (20.0, 110.0, 0.9, 0.2, 0x800000FF, 0, 0)]
    c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
    win_arrays(c, v, GL_TRIANGLES, tex=False)
    c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)


def tex_changes(c):
    """Textures changed while a set is collected, as a program that keeps its tiles in a pool does
    between its draws: a tile of texture 1 replaced (glTexSubImage2D) after triangles drew with it,
    texture 2 defined anew (glTexImage2D) after triangles drew with it, more triangles with each
    after. GL's order: each triangle shows the texture as it was when it was drawn, so the set binds
    the older images for the earlier ones (and the driver keeps them: PND_TEX_CHECK)."""
    c("glEnable", GL_WINDOW_VERTICES_PND)
    c("glWindowOriginPND", GL_UPPER_LEFT)
    blend_on(c)
    c("glEnable", GL_TEXTURE_2D)
    c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
    tile = bytes(v for k in range(16) for v in (200, 30 * k & 255, 90, 255))
    for rnd in range(3):
        c("glBindTexture", GL_TEXTURE_2D, 1)
        win_arrays(c, wquad(10.0 + rnd * 20, 10.0, 90.0 + rnd * 20, 70.0, 0.5, 0.2 + 0.1 * rnd, 0x80FFFFFF), GL_TRIANGLES)
        c("glTexSubImage2D", GL_TEXTURE_2D, 0, 4 * rnd, 4, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE,
          bytes((b + 40 * rnd) & 255 for b in tile))
        c("glBindTexture", GL_TEXTURE_2D, 2)
        win_arrays(c, wquad(40.0, 20.0 + rnd * 15, 140.0, 100.0, 0.5, 0.15 + 0.1 * rnd, 0x80C0C0FF), GL_TRIANGLES)
        px = bytes(v for y in range(32) for x in range(8) for v in ((x * 9 + rnd * 70) & 255, (y * 5) & 255, 128, 200))
        c("glTexImage2D", GL_TEXTURE_2D, 0, GL_RGBA, 8, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, px)
    # a deep triangle across them, drawn with the last images, cut among the older ones
    c("glBindTexture", GL_TEXTURE_2D, 1)
    win_arrays(c, [(5.0, 5.0, 0.9, 0.9, 0xC0FF0000, 0, 0), (150.0, 60.0, 0.1, 0.05, 0xC000FF00, 1, 0),
                   (20.0, 115.0, 0.9, 0.9, 0xC00000FF, 0, 1)], GL_TRIANGLES)
    c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)


def at_once(c):
    """Points, lines, polygons as lines and dashed lines while a set is collected: drawn at once;
    window-space points and lines with both origins; BGRA colors without any capability."""
    c("glEnable", GL_WINDOW_VERTICES_PND)
    c("glDisable", GL_DEPTH_TEST)
    c("glDisable", GL_TEXTURE_2D)
    c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
    for origin in (GL_LOWER_LEFT, GL_UPPER_LEFT):
        c("glWindowOriginPND", origin)
        c("glPointSize", 3.0)
        c("glBegin", GL_POINTS)
        for (x, y, w) in ((10.5, 10.5, 0.5), (20.5, 100.5, 0.1), (150.5, 60.5, 0.9), (9000.0, 5.0, 0.5)):
            c("glVertex4f", x, y, 0.5, w)
        c("glEnd")
        c("glLineWidth", 2.0)
        c("glBegin", GL_LINE_STRIP)
        for (x, y, w) in ((5.5, 5.5, 0.5), (80.25, 30.5, 0.25), (150.5, 110.5, 0.5)):
            c("glColor4f", x / 160.0, y / 120.0, 0.5, 1.0)
            c("glVertex4f", x, y, 0.5, w)
        c("glEnd")
        c("glEnable", GL_LINE_STIPPLE)
        c("glLineStipple", 2, 0x0F0F)
        c("glBegin", GL_LINES)
        c("glVertex4f", 10.0, 50.5, 0.5, 0.5)
        c("glVertex4f", 140.0, 80.5, 0.5, 0.125)
        c("glEnd")
        c("glDisable", GL_LINE_STIPPLE)
        c("glPolygonMode", GL_FRONT_AND_BACK, GL_LINE)
        win_arrays(c, [(20.0, 20.0, 0.5, 0.5, 0xFFFF8000, 0, 0), (100.0, 30.0, 0.5, 0.2, 0xFF00FF80, 0, 0),
                       (60.0, 100.0, 0.5, 0.5, 0xFF8000FF, 0, 0)], GL_TRIANGLES, tex=False)
        c("glPolygonMode", GL_FRONT_AND_BACK, GL_FILL)
        win_arrays(c, [(30.0, 30.0, 0.5, 0.5, 0x80FF8000, 0, 0), (110.0, 40.0, 0.5, 0.05, 0x8000FF80, 0, 0),
                       (70.0, 110.0, 0.5, 0.5, 0x808000FF, 0, 0)], GL_TRIANGLES, tex=False)
    c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)
    c("glDisable", GL_WINDOW_VERTICES_PND)
    # BGRA colors in clip coordinates, without any capability (the fast path leaves them to the exact)
    ortho(c)
    pos = [10.0, 10.0, 150.0, 20.0, 80.0, 110.0]
    c("glEnableClientState", GL_VERTEX_ARRAY)
    c("glEnableClientState", GL_COLOR_ARRAY)
    c("glVertexPointer", 2, GL_FLOAT, 0, f32s(pos))
    c("glColorPointer", GL_BGRA, GL_UNSIGNED_BYTE, 0, struct.pack("<3I", 0xFFFF0000, 0x8000FF00, 0x400000FF))
    c("glDrawArrays", GL_TRIANGLES, 0, 3)
    c("glDisableClientState", GL_COLOR_ARRAY)
    c("glDisableClientState", GL_VERTEX_ARRAY)


def warr(c, mode, pos, size, col=None, ctype=None, tc0=None, tc1=None, keys=None, idx=None, itype=None):
    """An array draw of window-space vertices: POS (SIZE floats each), colors COL of CTYPE
    ("bgra" and "rgba" words 0xAARRGGBB, "f4" and "f3" float tuples), texture coordinates of the two
    units, keys; glDrawElements with IDX as ITYPE where given"""
    c("glEnableClientState", GL_VERTEX_ARRAY)
    c("glVertexPointer", size, GL_FLOAT, 0, f32s(pos))
    if col is not None:
        c("glEnableClientState", GL_COLOR_ARRAY)
        if ctype == "bgra":
            c("glColorPointer", GL_BGRA, GL_UNSIGNED_BYTE, 0, struct.pack("<%dI" % len(col), *col))
        elif ctype == "rgba":
            c("glColorPointer", 4, GL_UNSIGNED_BYTE, 0,
              b"".join(bytes(((a >> 16) & 255, (a >> 8) & 255, a & 255, a >> 24)) for a in col))
        else:
            c("glColorPointer", 4 if ctype == "f4" else 3, GL_FLOAT, 0, f32s([x for t in col for x in t]))
    for unit, tc in ((GL_TEXTURE0, tc0), (GL_TEXTURE1, tc1)):
        if tc is not None:
            c("glClientActiveTexture", unit)
            c("glEnableClientState", GL_TEXTURE_COORD_ARRAY)
            c("glTexCoordPointer", 2, GL_FLOAT, 0, f32s(tc))
    if keys is not None:
        c("glEnableClientState", GL_ORDER_KEY_ARRAY_PND)
        c("glOrderKeyPointerPND", GL_FLOAT, 0, f32s(keys))
    if idx is None:
        c("glDrawArrays", mode, 0, len(pos) // size)
    else:
        fmt = {GL_UNSIGNED_BYTE: "B", GL_UNSIGNED_SHORT: "H", GL_UNSIGNED_INT: "I"}[itype]
        c("glDrawElements", mode, len(idx), itype, struct.pack("<%d%s" % (len(idx), fmt), *idx))
    c("glDisableClientState", GL_ORDER_KEY_ARRAY_PND)
    for unit in (GL_TEXTURE1, GL_TEXTURE0):
        c("glClientActiveTexture", unit)
        c("glDisableClientState", GL_TEXTURE_COORD_ARRAY)
    c("glDisableClientState", GL_COLOR_ARRAY)
    c("glDisableClientState", GL_VERTEX_ARRAY)


def winter(c, mode, verts, idx=None, fog=True):
    """An interleaved array of window-space vertices as some programs give it: x, y, z, rhw, unit 0's
    s, t, RGBA bytes and (fog) unit 1's s, t, 36 bytes a vertex (28 without), both units' coordinate
    arrays enabled (unit 1's on unit 0's without fog); glDrawElements of int indices where given"""
    stride = 36 if fog else 28
    blob = bytearray()
    for (x, y, z, w, s0, t0, argb, s1, t1) in verts:
        blob += f32s([x, y, z, w, s0, t0]) + bytes(((argb >> 16) & 255, (argb >> 8) & 255, argb & 255, argb >> 24))
        if fog:
            blob += f32s([s1, t1])
    blob = bytes(blob)
    c("glEnableClientState", GL_VERTEX_ARRAY)
    c("glEnableClientState", GL_COLOR_ARRAY)
    c("glVertexPointer", 4, GL_FLOAT, stride, blob)
    c("glColorPointer", 4, GL_UNSIGNED_BYTE, stride, blob[24:])
    for unit, off in ((GL_TEXTURE0, 16), (GL_TEXTURE1, 28 if fog else 16)):
        c("glClientActiveTexture", unit)
        c("glEnableClientState", GL_TEXTURE_COORD_ARRAY)
        c("glTexCoordPointer", 2, GL_FLOAT, stride, blob[off:])
    if idx is None:
        c("glDrawArrays", mode, 0, len(verts))
    else:
        c("glDrawElements", mode, len(idx), GL_UNSIGNED_INT, struct.pack("<%dI" % len(idx), *idx))
    for unit in (GL_TEXTURE1, GL_TEXTURE0):
        c("glClientActiveTexture", unit)
        c("glDisableClientState", GL_TEXTURE_COORD_ARRAY)
    c("glDisableClientState", GL_COLOR_ARRAY)
    c("glDisableClientState", GL_VERTEX_ARRAY)


def win_short(c, origin):
    """Window-space array draws as the C driver's short ways take them (gl_draw.c, win_arrays_f and
    win_arrays), unordered and ordered: every primitive mode, glDrawElements with byte, short and int
    indices, byte, BGRA and float colors, flat shading, positions of 2, 3 and 4 components, depths
    outside 0..1, a padded texture (24x20: its coordinates scaled) on unit 0 and a second unit, the
    current texture coordinates where an array is off, a key array, corners at the guard band's
    edge and tiny y, the minimum area."""
    c("glEnable", GL_WINDOW_VERTICES_PND)
    c("glWindowOriginPND", origin)
    c("glEnable", GL_TEXTURE_2D)
    c("glBindTexture", GL_TEXTURE_2D, 3)
    c("glActiveTexture", GL_TEXTURE1)
    c("glEnable", GL_TEXTURE_2D)
    c("glBindTexture", GL_TEXTURE_2D, 2)
    c("glActiveTexture", GL_TEXTURE0)
    c("glTexCoord2f", 0.7, 0.3)
    c("glMultiTexCoord2f", GL_TEXTURE1, 0.35, 1.1)
    c("glColor4f", 0.9, 0.4, 0.2, 0.6)
    for ordered in (False, True):
        if ordered:
            blend_on(c)
            c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
        for shade in (GL_SMOOTH, GL_FLAT):            # (flat: the provoking corners' colors)
            c("glShadeModel", shade)
            strip = [8.25, 10.5, 0.25, 0.5, 60.5, 12.0, 0.5, 0.25, 12.0, 70.75, 0.75, 0.5,
                     70.0, 60.0, 0.5, 0.125, 20.0, 110.0, 0.9, 0.5, 120.0, 100.0, 0.1, 0.0625]
            warr(c, GL_TRIANGLE_STRIP, strip, 4, [0xC0FF2040, 0x8020FF40, 0x804020FF, 0xFF102030, 0x60FFFFFF, 0x80808080], "bgra",
                 tc0=[0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 1.0, 1.0, 0.5, 1.5, 2.0, -0.5], tc1=[0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 1.0, 1.1, 1.2])
            fan = [80.0, 60.0, 0.5, 130.0, 20.0, -0.25, 150.0, 70.0, 1.5, 120.0, 115.0, 0.75, 70.0, 110.0, -0.0]
            warr(c, GL_TRIANGLE_FAN, fan, 3, [0x80FF0000, 0x8000FF00, 0x800000FF, 0x80FFFF00, 0x8000FFFF], "rgba")
            quads = [10.0, 10.0, 0.5, 0.5, 50.0, 10.0, 0.5, 0.25, 50.0, 50.0, 0.5, 0.25, 10.0, 50.0, 0.5, 0.5,
                     60.0, 60.0, 0.3, 0.2, 100.0, 62.0, 0.3, 0.2, 98.0, 100.0, 0.3, 0.2, 62.0, 98.0, 0.3, 0.2]
            warr(c, GL_QUADS, quads, 4, [(1.0, 0.0, 0.0, 0.5), (-0.5, 1.5, 0.25, 0.75), (0.0, 0.0, 1.0, 0.5), (0.2, 0.4, 0.6, 0.8),
                                         (0.5, 0.5, 0.5, 0.5), (1.0, 1.0, 0.0, 1.0), (0.0, 1.0, 1.0, 0.25), (0.3, 0.3, 0.3, 2.0)], "f4",
                 tc0=[0.0, 0.0, 1.0, 0.0, 1.0, 1.0, 0.0, 1.0] * 2)
            warr(c, GL_QUAD_STRIP, [100.0, 10.0, 140.0, 12.0, 102.0, 40.0, 138.0, 44.0, 104.0, 80.0, 150.0, 85.0], 2,
                 [(1.0, 0.5, 0.25), (0.25, 0.5, 1.0), (0.0, 1.0, 0.0), (1.0, 0.0, 1.0), (0.5, 0.5, 0.5), (0.9, 0.1, 0.1)], "f3",
                 tc1=[0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 1.0, 1.0, 0.0, 2.0, 1.0, 2.0])
            poly = [30.0, 30.0, 0.2, 0.9, 90.0, 25.0, 1e-40, 0.3, 110.0, 70.0, 0.6, 0.05, 60.0, 100.0, 0.4, 0.3, 20.0, 80.0, 0.5, 0.9]
            warr(c, GL_POLYGON, poly, 4, [0x80FF8000, 0x80808080, 0x8000FF80, 0x808000FF, 0x80FFFFFF], "bgra",
                 tc0=[0.25, 0.25, 0.75, 0.2, 0.9, 0.7, 0.5, 0.95, 0.1, 0.6])
            warr(c, GL_TRIANGLES, [5.0, 60.0, 0.5, 0.5, 70.0, 64.0, 0.5, 0.4, 30.0, 118.0, 0.5, 0.3,
                                   90.0, 5.0, 0.6, 0.2, 155.0, 30.0, 0.6, 0.6, 100.0, 50.0, 0.6, 0.2], 4,
                 [0x80FF0000, 0x8000FF00, 0x800000FF, 0x80FFFF00, 0x8000FFFF, 0x80FF00FF], "bgra")
        c("glShadeModel", GL_SMOOTH)
        # indexed: repeated corners, three index sizes; a key array in the ordered round
        grid = []
        for j in range(3):
            for i in range(4):
                grid += [10.0 + 45.0 * i, 8.0 + 50.0 * j, 0.5, 0.25 + 0.0625 * (i + j)]
        cols = [0x80000000 | (i * 0x153F7) & 0xFFFFFF for i in range(12)]
        tcs = [x for i in range(12) for x in ((i % 4) / 3.0, (i // 4) / 2.0)]
        idx = [0, 1, 5, 0, 5, 4, 1, 2, 6, 1, 6, 5, 2, 3, 7, 2, 7, 6, 4, 5, 9, 4, 9, 8, 6, 7, 11, 6, 11, 10, 5, 6, 10]
        for itype, part in ((GL_UNSIGNED_BYTE, idx[:12]), (GL_UNSIGNED_SHORT, idx[12:24]), (GL_UNSIGNED_INT, idx[24:])):
            warr(c, GL_TRIANGLES, grid, 4, cols, "bgra", tc0=tcs, tc1=tcs[::-1],
                 keys=[0.5 - 0.03 * i for i in range(12)] if ordered and itype != GL_UNSIGNED_SHORT else None,
                 idx=part, itype=itype)
        # an interleaved array, with and without unit 1's coordinates, indexed with shared corners
        iv = [(10.0 + 30.0 * (i % 4), 10.0 + 35.0 * (i // 4), 0.5, 0.2 + 0.05 * i, 0.1 * i, 1.0 - 0.07 * i,
               0x80000000 | (i * 0x2F1B3), 0.3 + 0.01 * i, 0.6 - 0.02 * i) for i in range(12)]
        ix = [0, 1, 5, 0, 5, 4, 1, 2, 6, 1, 6, 5, 5, 6, 10, 5, 10, 9]
        winter(c, GL_TRIANGLES, iv, ix, fog=True)
        winter(c, GL_TRIANGLES, iv, [i + 2 for i in ix], fog=False)
        winter(c, GL_TRIANGLE_STRIP, iv[:8], fog=True)
        # arrays shorter than the positions: the elements past them take the current values
        short = [5.0, 5.0, 0.5, 0.5, 60.0, 8.0, 0.5, 0.3, 20.0, 50.0, 0.5, 0.7, 70.0, 10.0, 0.4, 0.2, 150.0, 40.0, 0.4, 0.6,
                 90.0, 100.0, 0.4, 0.4]
        warr(c, GL_TRIANGLES, short, 4, [0x80FFFFFF, 0x80FF8080, 0x808080FF, 0x8080FF80, 0x80FFFF80, 0x8080FFFF], "bgra",
             tc0=[0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 1.0, 1.1, 1.2], tc1=[0.9, 0.8, 0.7, 0.6])
        warr(c, GL_TRIANGLES, short, 4, [0x80FFFFFF, 0x80FF8080, 0x808080FF, 0x8080FF80, 0x80FFFF80, 0x8080FFFF], "bgra",
             tc0=[0.1, 0.2, 0.3, 0.4], tc1=[0.9, 0.8, 0.7, 0.6, 0.5, 0.4, 0.3, 0.2, 0.1, 0.0, 0.5, 0.5],
             idx=[0, 1, 2, 3, 4, 5], itype=GL_UNSIGNED_INT)
        # the guard band's edge (8191.3: drawn; 8191.999: rounds out), y the same on the framebuffer,
        # tiny y; the current color
        ey = [-8071.4, -8071.999] if origin == GL_LOWER_LEFT else [8191.4, 8191.999]
        edge = []
        for (x, y, z) in ((8191.3, 10.0, 0.5), (8191.999, 10.0, 0.5), (10.0, ey[0], 0.5), (10.0, ey[1], 0.5),
                          (-8191.7, 1e-30, 0.5), (10.0, 10.0, math.inf), (10.0, 10.0, math.nan)):
            edge += [x, y, z, 0.5, 40.0, 20.0, 0.5, 0.5, 30.0, 90.0, 0.5, 0.5]
        warr(c, GL_TRIANGLES, edge, 4)
        warr(c, GL_TRIANGLES, edge, 4, [0x80FFFFFF, 0x80FF00FF, 0x8000FFFF] * 7, "bgra")
        # the minimum area: cross products 4 (dropped) and 8 (kept)
        c("glCullMinAreaPND", 6.0)
        warr(c, GL_TRIANGLES, [10.0, 10.0, 0.5, 0.5, 12.0, 10.0, 0.5, 0.5, 10.0, 12.0, 0.5, 0.5,
                               10.0, 20.0, 0.5, 0.5, 14.0, 20.0, 0.5, 0.5, 10.0, 22.0, 0.5, 0.5], 4, [0xFF00FF00] * 6, "bgra")
        c("glCullMinAreaPND", 0.0)
        if ordered:
            c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)
    if origin == GL_UPPER_LEFT:
        # the current key for every corner (set from here on: the stream's last scene)
        c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
        c("glOrderKeyfPND", 0.3)
        warr(c, GL_TRIANGLES, [10.0, 10.0, 0.5, 0.5, 90.0, 20.0, 0.5, 0.05, 40.0, 100.0, 0.5, 0.9,
                               60.0, 15.0, 0.4, 0.25, 150.0, 60.0, 0.4, 0.25, 80.0, 110.0, 0.4, 0.25], 4,
             [0x80FF0000, 0x8000FF00, 0x800000FF, 0x80FFFF00, 0x8000FFFF, 0x80FF00FF], "bgra",
             tc0=[0.0, 0.0, 1.0, 0.0, 0.5, 1.0, 0.0, 0.0, 1.0, 0.5, 0.5, 1.0])
        c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)
    c("glActiveTexture", GL_TEXTURE1)
    c("glDisable", GL_TEXTURE_2D)
    c("glActiveTexture", GL_TEXTURE0)


def ties(c):
    """Equal order values from flat triangles and from triangles that are not (a deep one in the set,
    so that the groups are made: the C driver merges the flat shallow ones, in its groups' sort, with
    the rest), in both index orders; then flat triangles that are deep too (GL_ORDER_DEEP_PND 0.5);
    boxes that only touch."""
    c("glEnable", GL_WINDOW_VERTICES_PND)
    c("glWindowOriginPND", GL_UPPER_LEFT)
    blend_on(c)
    c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
    lo, hi = 0.49609375, 0.50390625                # (lo + hi) / 2 = 0.5 exactly; not deep
    for deep in (None, 0.5):
        if deep:
            c("glOrderParameterfPND", GL_ORDER_DEEP_PND, deep)
        v = [(5.0, 5.0, 0.5, 0.9, 0x80FF0000, 0, 0), (150.0, 20.0, 0.5, 0.1, 0x80FF0000, 0, 0), (40.0, 115.0, 0.5, 0.9, 0x80FF0000, 0, 0)]
        for k, (x, y) in enumerate(((20.0, 10.0), (50.0, 30.0), (80.0, 15.0), (30.0, 60.0), (90.0, 70.0))):
            if k % 2:
                keys = (lo, hi, 0.5)
            else:
                keys = (0.5, 0.5, 0.5)
            col = 0x80000000 | (0x3F << (8 * (k % 3))) | k
            v += [(x, y, 0.4, keys[0], col, 0, 0), (x + 40.0, y + 5.0, 0.4, keys[1], col, 0, 0), (x + 10.0, y + 40.0, 0.4, keys[2], col, 0, 0)]
        win_arrays(c, v, GL_TRIANGLES, tex=False)
        c("glFinish")
    c("glOrderParameterfPND", GL_ORDER_DEEP_PND, 1.05)
    # boxes that only touch (closed intervals): a flat quad from x 10 to 50, y 20 to 60; deep
    # triangles whose boxes begin at x 50 and at y 60 exactly, across its depth: cut at it
    win_arrays(c, wquad(10.0, 20.0, 50.0, 60.0, 0.5, 0.25, 0x80FFFFFF) +
               [(50.0, 10.0, 0.5, 0.9, 0xC0FF0000, 0, 0), (120.0, 30.0, 0.5, 0.05, 0xC0FF0000, 0, 0), (60.0, 90.0, 0.5, 0.9, 0xC0FF0000, 0, 0),
                (20.0, 60.0, 0.5, 0.9, 0xC000FF00, 0, 0), (70.0, 110.0, 0.5, 0.05, 0xC000FF00, 0, 0), (5.0, 115.0, 0.5, 0.9, 0xC000FF00, 0, 0)],
               GL_TRIANGLES, tex=False)
    c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)


def far_plain(c, origin):
    """Window-space triangles with corners outside the guard band (driver 0.5.46, SPEC 4.7, D47),
    drawn at once: cut at the band in their homogeneous points. Corners millions of pixels off and
    just past the band, on both sides, a backdrop quad with every corner far, a triangle wholly
    outside, strips, fans, polygons and quads with far corners, flat shading, an indexed draw with
    a far corner shared, two texture units, projective coordinates (q), fog, culling, polygons as
    lines and points (a far vertex's edges and points not drawn), the minimum area on the triangle
    as given, and corners that still drop their triangle (rhw 0, beyond 2^127, a subnormal rhw)."""
    c("glEnable", GL_WINDOW_VERTICES_PND)
    c("glWindowOriginPND", origin)
    c("glEnable", GL_TEXTURE_2D)
    c("glBindTexture", GL_TEXTURE_2D, 1)
    # arrays (the short ways hand these draws to the exact path)
    win_arrays(c, [(20.0, 20.0, 0.3, 0.8, 0xC0FF0000, 0.0, 0.0), (3.5e6, 60.0, 0.7, 0.002, 0xC000FF00, 1.0, 0.0),
                   (30.0, 110.0, 0.4, 0.6, 0xC00000FF, 0.0, 1.0),
                   (10.0, 10.0, 0.5, 0.5, 0xFFFF8000, 0.25, 0.25), (8200.0, 40.0, 0.5, 0.25, 0xFF00FF80, 0.75, 0.25),
                   (60.0, 110.0, 0.5, 0.5, 0xFF8000FF, 0.5, 0.75),
                   (140.0, 5.0, 0.2, 0.5, 0xFFFFFF00, 0.0, 0.0), (-8193.0, 70.0, 0.2, 0.5, 0xFF00FFFF, 1.0, 0.0),
                   (150.0, 100.0, 0.2, 0.5, 0xFFFF00FF, 1.0, 1.0),
                   (-2e6, 30.0, 0.9, 0.01, 0x80FF0000, 0.0, 0.0), (2.5e6, 50.0, 0.1, 0.004, 0x8000FF00, 1.0, 0.0),
                   (80.0, 115.0, 0.5, 0.9, 0x800000FF, 0.5, 1.0),
                   (9000.0, 10.0, 0.5, 0.5, 0xFFFFFFFF, 0, 0), (9500.0, 50.0, 0.5, 0.5, 0xFFFFFFFF, 0, 0),
                   (12000.0, 100.0, 0.5, 0.5, 0xFFFFFFFF, 0, 0),
                   (70.0, -4e6, 0.3, 0.03, 0xFF80FF80, 0.5, 0.0), (5.0, 3e6, 0.6, 0.05, 0xFF8080FF, 0.0, 1.0),
                   (155.0, 3e6, 0.6, 0.05, 0xFFFF8080, 1.0, 1.0)], GL_TRIANGLES)
    win_arrays(c, [(5.0, 5.0, 0.5, 0.9, 0xFF102030, 0.0, 0.0), (1e7, -1e7, 0.5, 0.001, 0xFF405060, 1.0, 0.0),
                   (15.0, 60.0, 0.5, 0.8, 0xFF708090, 0.0, 0.5), (1e7, 1e7, 0.5, 0.001, 0xFFA0B0C0, 1.0, 1.0),
                   (25.0, 115.0, 0.5, 0.7, 0xFFD0E0F0, 0.0, 1.0)], GL_TRIANGLE_STRIP, bgra=False)
    # a backdrop: one quad with every corner far, perspective in its rhw, in immediate mode
    c("glBegin", GL_QUADS)
    for (x, y, w, s, t, col) in ((-1e6, -1e6, 0.001, 0.0, 0.0, (1.0, 0.2, 0.2, 1.0)), (1e6, -1.2e6, 0.002, 4.0, 0.0, (0.2, 1.0, 0.2, 1.0)),
                                 (1.1e6, 1e6, 0.004, 4.0, 4.0, (0.2, 0.2, 1.0, 1.0)), (-1e6, 9e5, 0.003, 0.0, 4.0, (1.0, 1.0, 0.2, 1.0))):
        c("glColor4f", *col)
        c("glTexCoord2f", s, t)
        c("glVertex4f", x, y, 0.99, w)
    c("glEnd")
    # a polygon and a fan with far corners, flat shading (the provoking corner's colors on the fan)
    c("glShadeModel", GL_FLAT)
    c("glBegin", GL_POLYGON)
    for (x, y, w, col) in ((60.0, 10.0, 0.8, (1, 0, 0, 0.5)), (5e5, 30.0, 0.01, (0, 1, 0, 0.5)), (6e5, 4e5, 0.02, (0, 0, 1, 0.5)),
                           (90.0, 100.0, 0.6, (1, 1, 1, 0.5)), (40.0, 70.0, 0.8, (0.5, 0.5, 0.5, 0.5))):
        c("glColor4f", *col)
        c("glTexCoord2f", x / 160.0, y / 120.0)
        c("glVertex4f", x, y, 0.5, w)
    c("glEnd")
    c("glBegin", GL_TRIANGLE_FAN)
    for (x, y, w, col) in ((80.0, 60.0, 0.5, (1, 0.5, 0, 1)), (-3e5, -1e5, 0.05, (0, 1, 0.5, 1)), (3e5, -1e5, 0.05, (0.5, 0, 1, 1)),
                           (3e5, 2e5, 0.05, (1, 1, 0, 1))):
        c("glColor4f", *col)
        c("glVertex4f", x, y, 0.4, w)
    c("glEnd")
    c("glShadeModel", GL_SMOOTH)
    # indexed: a far corner shared by four triangles, int indices; the current color and coordinates
    pos = [80.0, 60.0, 0.5, 0.5, 2e6, 60.0, 0.5, 0.01, 10.0, 10.0, 0.5, 0.6, 150.0, 10.0, 0.5, 0.6,
           150.0, 110.0, 0.5, 0.6, 10.0, 110.0, 0.5, 0.6]
    warr(c, GL_TRIANGLES, pos, 4, idx=[2, 3, 1, 3, 4, 1, 4, 5, 1, 0, 2, 5], itype=GL_UNSIGNED_INT)
    warr(c, GL_TRIANGLE_FAN, pos, 4, [0x80FF0000, 0x8000FF00, 0x800000FF, 0x80FFFF00, 0x8000FFFF, 0x80FF00FF], "rgba",
         idx=[1, 2, 3, 4, 5, 2], itype=GL_UNSIGNED_SHORT)
    # two texture units and projective coordinates (q), fog by the distance 1/rhw
    c("glActiveTexture", GL_TEXTURE1)
    c("glEnable", GL_TEXTURE_2D)
    c("glBindTexture", GL_TEXTURE_2D, 2)
    c("glActiveTexture", GL_TEXTURE0)
    c("glEnable", GL_FOG)
    c("glFogi", GL_FOG_MODE, GL_LINEAR)
    c("glFogf", GL_FOG_START, 1.0)
    c("glFogf", GL_FOG_END, 200.0)
    c("glBegin", GL_TRIANGLES)
    for (x, y, w, q) in ((15.0, 15.0, 0.9, 1.0), (4e6, 70.0, 0.006, 2.5), (40.0, 105.0, 0.7, 0.5),
                         (150.0, 20.0, 0.8, 1.5), (100.0, -6e6, 0.003, 3.0), (-6e6, 90.0, 0.004, 0.75)):
        c("glColor4f", x / 4e6 + 0.5, 0.3, w, 0.8)
        c("glTexCoord4f", r32(0.1 * q), r32(0.9 * q), 0.0, q)      # (binary32 values: pndreplay calls the float function)
        c("glMultiTexCoord2f", GL_TEXTURE1, 0.3, 0.6)
        c("glVertex4f", x, y, 0.5, w)
    c("glEnd")
    c("glDisable", GL_FOG)
    c("glActiveTexture", GL_TEXTURE1)
    c("glDisable", GL_TEXTURE_2D)
    c("glActiveTexture", GL_TEXTURE0)
    # culling: one face of each pair culled (the GPU culls each triangle of the cut fan)
    c("glEnable", GL_CULL_FACE)
    c("glCullFace", GL_BACK)
    win_arrays(c, [(10.0, 50.0, 0.5, 0.5, 0xFFFF0000, 0, 0), (2e6, 40.0, 0.5, 0.01, 0xFFFF0000, 0, 0),
                   (20.0, 90.0, 0.5, 0.5, 0xFFFF0000, 0, 0),
                   (10.0, 50.0, 0.5, 0.5, 0xFF00FF00, 0, 0), (20.0, 90.0, 0.5, 0.5, 0xFF00FF00, 0, 0),
                   (2e6, 40.0, 0.5, 0.01, 0xFF00FF00, 0, 0)], GL_TRIANGLES)
    c("glDisable", GL_CULL_FACE)
    # polygons as lines and points: the edges and points of a far vertex are not drawn
    c("glDisable", GL_TEXTURE_2D)
    for mode in (GL_LINE, GL_POINT):
        c("glPolygonMode", GL_FRONT_AND_BACK, mode)
        win_arrays(c, [(20.0, 20.0, 0.5, 0.5, 0xFFFF8000, 0, 0), (1e6, 30.0, 0.5, 0.2, 0xFF00FF80, 0, 0),
                       (60.0, 100.0, 0.5, 0.5, 0xFF8000FF, 0, 0)], GL_TRIANGLES, tex=False)
    c("glPolygonMode", GL_FRONT_AND_BACK, GL_FILL)
    # the minimum area on the triangle as given: cross products about 5.7 (dropped) and 11.4 (kept,
    # though the part inside the band has less)
    c("glCullMinAreaPND", 6.0)
    win_arrays(c, [(10.0, 10.0, 0.5, 0.5, 0xFF00FF00, 0, 0), (3e6, 12.0, 0.5, 0.5, 0xFF00FF00, 0, 0),
                   (10.0, 10.000002, 0.5, 0.5, 0xFF00FF00, 0, 0),
                   (10.0, 20.0, 0.5, 0.5, 0xFFFF00FF, 0, 0), (3e6, 22.0, 0.5, 0.5, 0xFFFF00FF, 0, 0),
                   (10.0, 20.000004, 0.5, 0.5, 0xFFFF00FF, 0, 0)], GL_TRIANGLES, tex=False)
    c("glCullMinAreaPND", 0.0)
    # still dropped: a far triangle with an rhw of 0, a corner beyond 2^127, a subnormal rhw far
    # off; drawn: a corner at 10^38 (within 2^127), a subnormal rhw inside the band
    win_arrays(c, [(10.0, 10.0, 0.5, 0.0, 0xFFFFFFFF, 0, 0), (2e6, 50.0, 0.5, 0.5, 0xFFFFFFFF, 0, 0),
                   (30.0, 90.0, 0.5, 0.5, 0xFFFFFFFF, 0, 0),
                   (10.0, 10.0, 0.5, 0.5, 0xFFFF0000, 0, 0), (2e38, 50.0, 0.5, 0.5, 0xFFFF0000, 0, 0),
                   (30.0, 90.0, 0.5, 0.5, 0xFFFF0000, 0, 0),
                   (10.0, 10.0, 0.5, 0.5, 0xFF00FF00, 0, 0), (2e6, 50.0, 0.5, 1e-39, 0xFF00FF00, 0, 0),
                   (30.0, 90.0, 0.5, 0.5, 0xFF00FF00, 0, 0),
                   (100.0, 10.0, 0.5, 0.5, 0xFF0000FF, 0, 0), (1e38, 50.0, 0.5, 0.5, 0xFF0000FF, 0, 0),
                   (120.0, 90.0, 0.5, 0.5, 0xFF0000FF, 0, 0),
                   (100.0, 60.0, 0.5, 0.5, 0xFFFFFF00, 0, 0), (140.0, 60.0, 0.5, 1e-39, 0xFFFFFF00, 0, 0),
                   (120.0, 110.0, 0.5, 0.5, 0xFFFFFF00, 0, 0)], GL_TRIANGLES, tex=False)


def far_ordered(c, origin):
    """Window-space triangles with corners outside the guard band in ordered sets (D47): ordered
    with their corners as given, deep ones cut at the depths of the flat ones in front of them, the
    parts with a corner outside the band cut at it as they are drawn (one far triangle's nearer part
    inside the band: drawn as it is); keys of the program's own, a far triangle that draws nothing
    (zero area, culled) left whole, flat shading, two units, the sets ended by glFinish and the
    capability going off."""
    c("glEnable", GL_WINDOW_VERTICES_PND)
    c("glWindowOriginPND", origin)
    blend_on(c)
    c("glEnable", GL_TEXTURE_2D)
    c("glBindTexture", GL_TEXTURE_2D, 1)
    c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
    v = []
    for i, (w, argb) in enumerate(((0.8999, 0x80FF4020), (0.5, 0x8020FF40), (0.25, 0x804020FF), (0.125, 0x80FFFF20),
                                   (0.0625, 0x8020FFFF))):
        v += wquad(4.0 + 3 * i, 3.0 + 2 * i, 156.0 - 3 * i, 117.0 - 2 * i, 0.9 - 0.1 * i, w, argb)
    win_arrays(c, v, GL_TRIANGLES)
    # deep, a corner millions of pixels off: its parts far; one whose part above 0.8999 lies inside
    # the band; one just past the band; two far corners
    win_arrays(c, [(10.0, 10.0, 0.95, 0.9, 0xA0FF0000, 0.0, 0.0), (3e6, 50.0, 0.2, 0.01, 0xA000FF00, 1.0, 0.0),
                   (20.0, 110.0, 0.9, 0.9, 0xA00000FF, 0.5, 1.0),
                   (12.0, 15.0, 0.9, 0.9, 0xC0FFFF00, 0.0, 0.0), (5e6, 60.0, 0.2, 0.1, 0xC000FFFF, 1.0, 1.0),
                   (30.0, 112.0, 0.9, 0.9, 0xC0FF00FF, 0.0, 1.0),
                   (140.0, 100.0, 0.8, 0.9, 0x80FFFFFF, 0.0, 1.0), (8300.0, -50.0, 0.2, 0.05, 0x80808080, 1.0, 0.0),
                   (60.0, 5.0, 0.5, 0.3, 0x80404040, 0.5, 0.0),
                   (-2e6, -3e6, 0.3, 0.004, 0x60FF8000, 0.0, 0.0), (80.0, 60.0, 0.6, 0.7, 0x6000FF80, 0.5, 0.5),
                   (3e6, 4e6, 0.3, 0.003, 0x608000FF, 1.0, 1.0),
                   # not deep, two edges cut at the band halfway (t = 0.5): red 126.5, rounded up
                   (0.0, 20.0, 0.5, 0.5, 0x80000000, 0.0, 0.0), (16000.0, 20.0, 0.5, 0.5, 0x80FD0000, 1.0, 0.0),
                   (0.0, 100.0, 0.5, 0.5, 0x80000000, 0.0, 1.0),
                   # deep, on a line (from the upper left): no area, not cut, where a binary64 sum
                   # of the area's products comes out positive
                   (49.28455352783203, 49.28455352783203, 0.9, 0.9, 0xC0FF00FF, 0.0, 0.0),
                   (3260912.0, 3260912.0, 0.1, 0.05, 0xC0FF00FF, 1.0, 0.0),
                   (421899141120.0, 421899141120.0, 0.1, 0.05, 0xC0FF00FF, 0.0, 1.0)], GL_TRIANGLES)
    # immediate mode, flat shading and a second unit
    c("glActiveTexture", GL_TEXTURE1)
    c("glEnable", GL_TEXTURE_2D)
    c("glBindTexture", GL_TEXTURE_2D, 2)
    c("glActiveTexture", GL_TEXTURE0)
    c("glShadeModel", GL_FLAT)
    c("glBegin", GL_TRIANGLES)
    for (x, y, w, col) in ((150.0, 10.0, 0.95, (1, 0, 0, 0.6)), (-1e6, 40.0, 0.02, (0, 1, 0, 0.6)), (140.0, 115.0, 0.6, (0, 0, 1, 0.6))):
        c("glColor4f", *col)
        c("glTexCoord2f", x / 160.0, y / 120.0)
        c("glMultiTexCoord2f", GL_TEXTURE1, y / 120.0, x / 160.0)
        c("glVertex4f", x, y, 0.5, w)
    c("glEnd")
    c("glShadeModel", GL_SMOOTH)
    c("glActiveTexture", GL_TEXTURE1)
    c("glDisable", GL_TEXTURE_2D)
    c("glActiveTexture", GL_TEXTURE0)
    c("glFinish")                                  # a set ends
    # keys of the program's own on far triangles; one far triangle without area and one culled: both
    # deep, neither cut (their corners far: the area's sign from positions of more than 64 bits)
    c("glDisable", GL_TEXTURE_2D)
    c("glEnable", GL_CULL_FACE)
    c("glCullFace", GL_BACK)
    v = wquad(5.0, 5.0, 155.0, 115.0, 0.5, 0.4, 0x40FFFFFF) + wquad(5.0, 5.0, 155.0, 115.0, 0.5, 0.2, 0x40FFFFFF)
    keys = [0.4] * 6 + [0.2] * 6
    for tri, k in (([(10.0, 10.0, 0.9, 0.9, 0xC0FF0000, 0, 0), (2e6, 2e6, 0.1, 0.05, 0xC0FF0000, 0, 0),
                     (4e6, 4e6, 0.1, 0.05, 0xC0FF0000, 0, 0)], [0.9, 0.05, 0.05]),       # no area (on a line)
                   ([(10.0, 10.0, 0.9, 0.9, 0xC000FF00, 0, 0), (20.0, 110.0, 0.9, 0.9, 0xC000FF00, 0, 0),
                     (3e7, 40.0, 0.1, 0.05, 0xC000FF00, 0, 0)], [0.9, 0.9, 0.05]),       # one face
                   ([(10.0, 10.0, 0.9, 0.9, 0xC00000FF, 0, 0), (3e7, 40.0, 0.1, 0.05, 0xC00000FF, 0, 0),
                     (20.0, 110.0, 0.9, 0.9, 0xC00000FF, 0, 0)], [0.9, 0.05, 0.9]),      # the other
                   ([(150.0, 10.0, 0.9, 0.9, 0xC0FFFF00, 0, 0), (-1.5e38, 60.0, 0.1, 0.05, 0xC0FFFF00, 0, 0),
                     (140.0, 110.0, 0.9, 0.9, 0xC0FFFF00, 0, 0)], [0.9, 0.04, 0.9]),     # near 2^127
                   # every corner billions of pixels off, both faces (from the upper left the first
                   # culled), positions on the grid whose products pass 2^63
                   ([(-1105343872.0, -7699752448.0, 0.9, 0.9, 0xC080FF80, 0, 0),
                     (3074832128.0, -2874647808.0, 0.1, 0.05, 0xC080FF80, 0, 0),
                     (991289664.0, 4762107904.0, 0.1, 0.1, 0xC080FF80, 0, 0)], [0.9, 0.05, 0.1]),
                   ([(-1105343872.0, -7699752448.0, 0.9, 0.9, 0xC08080FF, 0, 0),
                     (991289664.0, 4762107904.0, 0.1, 0.1, 0xC08080FF, 0, 0),
                     (3074832128.0, -2874647808.0, 0.1, 0.05, 0xC08080FF, 0, 0)], [0.9, 0.1, 0.05])):
        v += tri
        keys += k
    pos, cols = [], []
    for (x, y, z, w, argb, _, _) in v:
        pos += [x, y, z, w]
        cols.append(argb)
    warr(c, GL_TRIANGLES, pos, 4, cols, "bgra", keys=keys)
    c("glDisable", GL_CULL_FACE)
    c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)


def beyond_set(c, origin):
    """Triangles and parts wholly beyond an edge of the surface (D48): taking part in the order,
    not drawn. Whole ones beyond each edge (shallow, deep, one with unusable keys), one whose
    corners lie on the right edge (not beyond), deep ones reaching out of the surface whose parts
    lie beyond in part, and a deep one wholly beyond whose cuts use the budget."""
    c("glEnable", GL_WINDOW_VERTICES_PND)
    c("glWindowOriginPND", origin)
    blend_on(c)
    c("glDisable", GL_TEXTURE_2D)
    c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
    v = []
    for i, w in enumerate((0.8, 0.4, 0.2, 0.1)):
        v += wquad(-20.0 + 2 * i, -15.0 + 2 * i, 180.0 - 2 * i, 135.0 - 2 * i, 0.5, w, 0x40FFFFFF - 0x10000 * 40 * i)
    v += [(-30.0, 10.0, 0.5, 0.3, 0x80FF0000, 0, 0), (-0.25, 60.0, 0.5, 0.3, 0x80FF0000, 0, 0),   # left
          (-10.0, 110.0, 0.5, 0.3, 0x80FF0000, 0, 0),
          (160.5, 10.0, 0.5, 0.3, 0x8000FF00, 0, 0), (300.0, 60.0, 0.5, 0.9, 0x8000FF00, 0, 0),   # right, deep
          (161.0, 110.0, 0.5, 0.05, 0x8000FF00, 0, 0),
          (10.0, -0.5, 0.5, 0.3, 0x800000FF, 0, 0), (150.0, -40.0, 0.5, 0.3, 0x800000FF, 0, 0),   # above
          (80.0, -1e5, 0.5, 0.3, 0x800000FF, 0, 0),
          (10.0, 120.25, 0.5, 0.3, 0x80FFFF00, 0, 0), (150.0, 400.0, 0.5, 0.3, 0x80FFFF00, 0, 0),  # below
          (80.0, 121.0, 0.5, 0.3, 0x80FFFF00, 0, 0),
          (160.0, 10.0, 0.5, 0.3, 0x80FF00FF, 0, 0), (170.0, 60.0, 0.5, 0.3, 0x80FF00FF, 0, 0),   # on the edge
          (160.0, 110.0, 0.5, 0.3, 0x80FF00FF, 0, 0),
          # deep, out of the surface on the right and below: parts beyond in part
          (20.0, 20.0, 0.5, 0.95, 0xA0FF8000, 0, 0), (400.0, 60.0, 0.5, 0.05, 0xA0FF8000, 0, 0),
          (40.0, 100.0, 0.5, 0.9, 0xA0FF8000, 0, 0),
          (30.0, 30.0, 0.5, 0.95, 0xA00080FF, 0, 0), (60.0, 90.0, 0.5, 0.9, 0xA00080FF, 0, 0),
          (90.0, 2000.0, 0.5, 0.02, 0xA00080FF, 0, 0),
          # deep, two corners on the right edge: its parts there have corners on it (not beyond)
          (160.0, 10.0, 0.5, 0.95, 0xA080FF00, 0, 0), (160.0, 110.0, 0.5, 0.05, 0xA080FF00, 0, 0),
          (300.0, 60.0, 0.5, 0.5, 0xA080FF00, 0, 0)]
    keys = [None] * len(v)
    # beyond the left edge with an unusable key (it takes part in no group)
    v += [(-50.0, 10.0, 0.5, 0.3, 0x80808080, 0, 0), (-20.0, 60.0, 0.5, 0.3, 0x80808080, 0, 0),
          (-40.0, 110.0, 0.5, 0.3, 0x80808080, 0, 0)]
    keys += [0.0, 0.3, 0.3]
    pos, cols, ks = [], [], []
    for (x, y, z, w, argb, _, _), k in zip(v, keys):
        pos += [x, y, z, w]
        cols.append(argb)
        ks.append(w if k is None else k)
    warr(c, GL_TRIANGLES, pos, 4, cols, "bgra", keys=ks)
    c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)


def reset(c):
    c("glDisable", GL_BLEND)
    c("glDisable", GL_DEPTH_TEST)
    c("glDepthMask", 1)
    c("glDisable", GL_WINDOW_VERTICES_PND)
    c("glDisable", GL_TEXTURE_2D)
    c("glShadeModel", GL_SMOOTH)


def rt_frames(S):
    """Window-space vertices into a texture and from it, both origins, unordered and ordered"""
    c = S.call
    c("glGenTextures", 2, [1, 2])
    texture(c, 1, 16, 16, 1)
    texture(c, 2, 100, 60, 2)
    c("glGenFramebuffersEXT", 1, [1])
    for origin in (GL_LOWER_LEFT, GL_UPPER_LEFT):
        c("glBindFramebufferEXT", GL_FRAMEBUFFER_EXT, 1)
        c("glFramebufferTexture2DEXT", GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, 2, 0)
        c("glViewport", 0, 0, 100, 60)
        c("glClearColor", 0.3, 0.1, 0.1, 1.0)
        c("glClear", GL_COLOR_BUFFER_BIT)
        c("glEnable", GL_WINDOW_VERTICES_PND)
        c("glWindowOriginPND", origin)
        c("glEnable", GL_TEXTURE_2D)
        c("glBindTexture", GL_TEXTURE_2D, 1)
        for ordered in (False, True):
            if ordered:
                blend_on(c)
                c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
            win_arrays(c, wquad(5.25, 4.5, 90.75, 50.5, 0.5, 0.5, 0xC0FF8040) + wquad(20.0, 10.0, 70.0, 58.0, 0.4, 0.25, 0x8040FF80)
                       + [(2.0, 2.0, 0.9, 0.9, 0xFF0000FF, 0.0, 0.0), (98.0, 30.0, 0.1, 0.05, 0xFF00FF00, 1.0, 0.0),
                          (10.0, 58.0, 0.9, 0.9, 0xFFFF0000, 0.0, 1.0)]
                       # a corner far outside the guard band (D47): cut at it
                       + [(5.0, 40.0, 0.7, 0.8, 0xC0FFFF00, 0.0, 0.0), (2e6, 20.0, 0.3, 0.01, 0xC000FFFF, 1.0, 0.0),
                          (40.0, 55.0, 0.7, 0.6, 0xC0FF00FF, 0.0, 1.0)], GL_TRIANGLES)
            if ordered:
                c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)
                c("glDisable", GL_BLEND)
        c("glBindFramebufferEXT", GL_FRAMEBUFFER_EXT, 0)
        c("glViewport", 0, 0, W, H)
        c("glClearColor", 0.1, 0.1, 0.2, 1.0)
        c("glClear", GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)
        c("glBindTexture", GL_TEXTURE_2D, 2)
        c("glActiveTexture", GL_TEXTURE1)
        c("glEnable", GL_TEXTURE_2D)
        c("glBindTexture", GL_TEXTURE_2D, 1)
        c("glActiveTexture", GL_TEXTURE0)
        c("glTexCoord2f", 0.3, 0.413)                 # (scaled in binary64 and rounded: not as binary32 first)
        c("glMultiTexCoord2f", GL_TEXTURE1, 0.35, 1.1)
        for ordered in (False, True):
            if ordered:
                blend_on(c)
                c("glEnable", GL_ORDERED_TRANSLUCENCY_PND)
            quad = [10.0, 10.0, 0.5, 0.5, 150.0, 12.0, 0.5, 0.25, 140.0, 110.0, 0.5, 0.25, 12.0, 100.0, 0.5, 0.5]
            warr(c, GL_QUADS, quad, 4, [0xC0FFFFFF] * 4, "bgra", tc0=[0.0, 0.0, 1.0, 0.0, 1.0, 1.0, 0.0, 1.0],
                 tc1=[0.1, 0.2, 0.9, 0.2, 0.9, 0.8, 0.1, 0.8])
            warr(c, GL_TRIANGLE_FAN, [80.0, 60.0, 0.4, 0.75, 150.0, 20.0, 0.4, 0.125, 150.0, 100.0, 0.4, 0.125,
                                      -3e6, 90.0, 0.4, 0.01], 4,
                 [0x80FF8000, 0x8000FF80, 0x808000FF, 0x80FFFFFF], "bgra", tc1=[0.3, 0.3, 0.6, 0.3, 0.6, 0.6, 0.0, 0.9])
            warr(c, GL_TRIANGLES, [5.0, 5.0, 0.6, 0.5, 60.0, 8.0, 0.6, 0.3, 20.0, 50.0, 0.6, 0.7], 4,
                 [0x80FFFFFF, 0x80FF8080, 0x808080FF], "bgra")         # the current coordinates, scaled
            # the texture drawn into on the second unit too, its coordinates from an array (scaled)
            c("glActiveTexture", GL_TEXTURE1)
            c("glBindTexture", GL_TEXTURE_2D, 2)
            c("glActiveTexture", GL_TEXTURE0)
            warr(c, GL_TRIANGLES, [100.0, 5.0, 0.6, 0.5, 150.0, 30.0, 0.6, 0.3, 120.0, 80.0, 0.6, 0.7], 4,
                 [0x80FFFFFF, 0x80FF8080, 0x808080FF], "bgra", tc1=[0.3, 0.1, 0.9, 0.2, 0.5, 0.95],
                 idx=[0, 1, 2], itype=GL_UNSIGNED_INT)
            c("glActiveTexture", GL_TEXTURE1)
            c("glBindTexture", GL_TEXTURE_2D, 1)
            c("glActiveTexture", GL_TEXTURE0)
            if ordered:
                c("glDisable", GL_ORDERED_TRANSLUCENCY_PND)
        c("glActiveTexture", GL_TEXTURE1)
        c("glDisable", GL_TEXTURE_2D)
        c("glActiveTexture", GL_TEXTURE0)
        reset(c)
        S.swap()


def main():
    if sys.argv[1] == "--rt":
        rt_frames(Stream(open(sys.argv[2], "wb")))
        return
    S = Stream(open(sys.argv[1], "wb"))
    c = S.call
    c("glGenTextures", 2, [1, 2])
    texture(c, 1, 16, 16, 1)
    texture(c, 2, 8, 32, 2)
    c("glGenTextures", 1, [3])
    texture(c, 3, 24, 20, 3)
    c("glBindTexture", GL_TEXTURE_2D, 2)
    scenes = (clip_set, key_set, lambda c: window_set(c, GL_LOWER_LEFT), lambda c: window_set(c, GL_UPPER_LEFT),
              mixed_set, list_set, params_set, edges, tex_changes, at_once,
              ties, lambda c: far_plain(c, GL_LOWER_LEFT), lambda c: far_plain(c, GL_UPPER_LEFT),
              lambda c: far_ordered(c, GL_LOWER_LEFT), lambda c: far_ordered(c, GL_UPPER_LEFT),
              lambda c: beyond_set(c, GL_LOWER_LEFT), lambda c: beyond_set(c, GL_UPPER_LEFT),
              lambda c: win_short(c, GL_LOWER_LEFT), lambda c: win_short(c, GL_UPPER_LEFT))   # (it sets a current key)
    for scene in scenes:
        c("glClearColor", 0.1, 0.1, 0.2, 1.0)
        c("glClear", GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)
        scene(c)
        reset(c)
        S.swap()


if __name__ == "__main__":
    main()
