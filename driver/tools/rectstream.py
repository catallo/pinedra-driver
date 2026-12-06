#!/usr/bin/env python3
"""A call stream for the check of window-filling rectangles drawn as clears (tools/recttest.sh,
driver 0.5.45, SPEC 4.8, D46), as a saved `apitrace pickle` stream that canon_log.py (the model)
and trace_to_calls.py (pndreplay, the C driver) read:

    rectstream.py RECT.pickle

Rectangles as SDL2's OpenGL renderer draws them (y down, glDrawArrays of triangles with a color
array, three in one draw), glRectf over the view volume, quads, strips, fans and polygons in
immediate mode, glDrawElements with byte and short indices, rectangles a pixel short, 1/32 px off
the corners and 1/8 px inside, a pair whose left-out corners are adjacent, two colors in a pair,
blending with alpha 255 and with alpha 200, the depth test, texturing, the color mask, a scissor
box, a viewport wider and one narrower than the window, display lists, rectangles in the middle of
a frame between other draws, colors that round differently in binary32 and binary64 left in sight
(the fast path's clear takes its bytes). Some become clears, the others are drawn: the model and the C
driver's paths must give the same packets.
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


def f32s(vals):
    return struct.pack("<%df" % len(vals), *vals)


def sdl_view(c, w=W, h=H):
    c("glMatrixMode", GL_PROJECTION)
    c("glLoadIdentity")
    c("glOrtho", 0.0, float(w), float(h), 0.0, 0.0, 1.0)
    c("glMatrixMode", GL_MODELVIEW)
    c("glLoadIdentity")


def gl_view(c):
    c("glMatrixMode", GL_PROJECTION)
    c("glLoadIdentity")
    c("glOrtho", 0.0, float(W), 0.0, float(H), -1.0, 1.0)
    c("glMatrixMode", GL_MODELVIEW)
    c("glLoadIdentity")


def arrays(c, mode, pts, cols, idx=None, itype=GL_UNSIGNED_SHORT):
    c("glEnableClientState", GL_VERTEX_ARRAY)
    c("glEnableClientState", GL_COLOR_ARRAY)
    c("glVertexPointer", 2, GL_FLOAT, 0, f32s([v for p in pts for v in p]))
    c("glColorPointer", 4, GL_UNSIGNED_BYTE, 0, bytes([v for col in cols for v in col]))
    if idx is None:
        c("glDrawArrays", mode, 0, len(pts))
    else:
        fmt = "B" if itype == GL_UNSIGNED_BYTE else "H"
        c("glDrawElements", mode, len(idx), itype, struct.pack("<%d%s" % (len(idx), fmt), *idx))
    c("glDisableClientState", GL_COLOR_ARRAY)


def rects(c, rs, mode=GL_TRIANGLES):
    """SDL's order: corners top-left, top-right, bottom-right, bottom-left; triangles 0 1 3, 1 2 3"""
    pts, cols = [], []
    for (x0, y0, x1, y1, rgba) in rs:
        q = [(x0, y0), (x1, y0), (x1, y1), (x0, y1)]
        order = {GL_TRIANGLES: (0, 1, 3, 1, 2, 3), GL_TRIANGLE_STRIP: (0, 1, 3, 2)}.get(mode, (0, 1, 2, 3))
        for k in order:
            pts.append(q[k])
            cols.append(rgba)
    arrays(c, mode, pts, cols)


def imm(c, mode, pts, col):
    c("glColor4ub", *col)
    c("glBegin", mode)
    for (x, y) in pts:
        c("glVertex2f", x, y)
    c("glEnd")


def sprite(c, x, y, s, col):
    """something drawn between the rectangles: a small triangle, y up"""
    c("glColor4ub", *col)
    c("glBegin", GL_TRIANGLES)
    c("glVertex2f", x, y)
    c("glVertex2f", x + s, y + 0.3)
    c("glVertex2f", x + 0.6, y + s)
    c("glEnd")


def full(rgba):
    return (0.0, 0.0, float(W), float(H), rgba)


def sdl_frame(c):
    """three window-filling rectangles in one draw, then sprites, then one in the middle of the frame"""
    sdl_view(c)
    rects(c, [full((0, 0, 0, 255)), full((10, 20, 30, 255)), full((200, 100, 50, 255))])
    gl_view(c)
    sprite(c, 10.2, 12.7, 30.5, (250, 250, 0, 255))
    sdl_view(c)
    rects(c, [full((5, 6, 7, 255))])
    gl_view(c)
    sprite(c, 50.1, 40.3, 20.5, (0, 250, 250, 255))


def immediate_frame(c):
    c("glMatrixMode", GL_PROJECTION)
    c("glLoadIdentity")
    c("glMatrixMode", GL_MODELVIEW)
    c("glLoadIdentity")
    c("glColor4f", 0.3, 0.5, 0.7, 1.0)
    c("glRectf", -1.0, -1.0, 1.0, 1.0)
    gl_view(c)
    sprite(c, 3.3, 4.4, 40.0, (255, 0, 0, 255))
    imm(c, GL_QUADS, [(0, 0), (W, 0), (W, H), (0, H), (0, 0), (W, 0), (W, H), (0, H)], (9, 99, 199, 255))
    sprite(c, 60.3, 30.4, 40.0, (0, 255, 0, 255))
    imm(c, GL_TRIANGLE_STRIP, [(0, 0), (W, 0), (0, H), (W, H)], (77, 88, 99, 255))
    sprite(c, 80.3, 70.4, 30.0, (0, 0, 255, 255))
    imm(c, GL_TRIANGLE_FAN, [(0, 0), (W, 0), (W, H), (0, H)], (11, 22, 33, 255))
    imm(c, GL_POLYGON, [(0, 0), (W, 0), (W, H), (0, H)], (44, 55, 66, 255))
    imm(c, GL_QUAD_STRIP, [(0, 0), (W, 0), (0, H), (W, H)], (12, 34, 56, 255))
    sprite(c, 20.3, 90.4, 25.0, (255, 0, 255, 255))
    # with per-vertex colors, one of them different: drawn
    c("glBegin", GL_QUADS)
    for (x, y), col in zip([(0, 0), (W, 0), (W, H), (0, H)], [(1, 2, 3, 255), (1, 2, 3, 255), (1, 2, 4, 255), (1, 2, 3, 255)]):
        c("glColor4ub", *col)
        c("glVertex2f", x, y)
    c("glEnd")


def elements_frame(c):
    gl_view(c)
    q = [(0.0, 0.0), (float(W), 0.0), (float(W), float(H)), (0.0, float(H))]
    arrays(c, GL_TRIANGLES, q, [(100, 110, 120, 255)] * 4, idx=[0, 1, 2, 0, 2, 3], itype=GL_UNSIGNED_BYTE)
    sprite(c, 30.3, 20.4, 50.0, (255, 128, 0, 255))
    arrays(c, GL_TRIANGLES, q, [(130, 140, 150, 255)] * 4, idx=[0, 1, 3, 1, 2, 3])
    sprite(c, 70.3, 50.4, 30.0, (128, 255, 0, 255))
    # the left-out corners adjacent (0 1 2 and 0 1 3): drawn
    arrays(c, GL_TRIANGLES, q, [(160, 170, 180, 255)] * 4, idx=[0, 1, 2, 0, 1, 3])


def edge_frame(c):
    sdl_view(c)
    rects(c, [(-1 / 32, 1 / 32, W + 1 / 32, H - 1 / 32, (33, 66, 99, 255))])      # a clear
    gl_view(c)
    sprite(c, 5.3, 6.4, 40.0, (255, 255, 255, 255))
    sdl_view(c)
    rects(c, [(0.125, 0.0, float(W), float(H), (66, 99, 33, 255))])              # drawn
    rects(c, [(0.0, 0.0, float(W - 1), float(H), (99, 33, 66, 255))])            # drawn
    rects(c, [full((3, 2, 1, 255))], GL_TRIANGLE_STRIP)                          # a clear
    gl_view(c)
    sprite(c, 75.3, 26.4, 40.0, (255, 255, 255, 255))


def state_frame(c):
    sdl_view(c)
    c("glEnable", GL_BLEND)
    c("glBlendFunc", GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)
    rects(c, [full((70, 80, 90, 255))])                                         # a clear
    gl_view(c)
    sprite(c, 15.3, 16.4, 40.0, (255, 0, 0, 128))
    sdl_view(c)
    rects(c, [full((70, 80, 90, 200))])                                         # drawn
    c("glBlendFunc", GL_ONE, GL_ONE)
    rects(c, [full((7, 8, 9, 255))])                                            # drawn
    c("glDisable", GL_BLEND)
    c("glEnable", GL_DEPTH_TEST)
    rects(c, [full((1, 2, 3, 255))])                                            # drawn
    c("glDisable", GL_DEPTH_TEST)
    c("glColorMask", 1, 0, 1, 1)
    rects(c, [full((4, 5, 6, 255))])                                            # drawn
    c("glColorMask", 1, 1, 1, 1)
    c("glEnable", GL_TEXTURE_2D)
    rects(c, [full((7, 8, 9, 255))])                                            # drawn
    c("glDisable", GL_TEXTURE_2D)
    c("glEnable", GL_SCISSOR_TEST)
    c("glScissor", 20, 10, 90, 70)
    rects(c, [full((150, 160, 170, 255))])                                      # a clear in the box
    c("glDisable", GL_SCISSOR_TEST)
    c("glViewport", -10, -6, W + 20, H + 12)
    sdl_view(c)
    c("glMatrixMode", GL_PROJECTION)
    c("glLoadIdentity")
    c("glOrtho", -10.0, float(W + 10), float(H + 6), -6.0, 0.0, 1.0)
    rects(c, [full((40, 50, 60, 255))])                                         # a clear
    c("glViewport", 0, 0, W // 2, H)
    sdl_view(c)
    rects(c, [full((60, 50, 40, 255))])                                         # drawn (the viewport's half)
    c("glViewport", 0, 0, W, H)
    c("glEnable", GL_CULL_FACE)
    rects(c, [full((60, 70, 80, 255))])                                         # drawn (culled or not)
    c("glDisable", GL_CULL_FACE)


def list_frame(c):
    c("glNewList", 5, GL_COMPILE)
    c("glMatrixMode", GL_PROJECTION)
    c("glLoadIdentity")
    c("glMatrixMode", GL_MODELVIEW)
    c("glLoadIdentity")
    c("glColor4f", 0.6, 0.2, 0.4, 1.0)
    c("glRectf", -1.0, -1.0, 1.0, 1.0)
    c("glEndList")
    c("glCallList", 5)
    gl_view(c)
    sprite(c, 25.3, 36.4, 40.0, (255, 255, 0, 255))
    c("glNewList", 6, GL_COMPILE_AND_EXECUTE)
    sdl_view(c)
    rects(c, [full((21, 43, 65, 255))])
    c("glEndList")
    gl_view(c)
    sprite(c, 95.3, 66.4, 30.0, (0, 255, 255, 255))
    c("glCallList", 6)
    gl_view(c)
    sprite(c, 5.3, 86.4, 30.0, (255, 0, 255, 255))


def color_frames():
    """one rectangle a frame with its color left in sight, colors that round differently in binary32
    and binary64 (0.3 * 255 = 76.5): glRectf, a float color array, the current color with no array"""
    def rectf(c):
        c("glMatrixMode", GL_PROJECTION)
        c("glLoadIdentity")
        c("glMatrixMode", GL_MODELVIEW)
        c("glLoadIdentity")
        c("glColor4f", 0.3, 0.5, 0.7, 1.0)
        c("glRectf", -1.0, -1.0, 1.0, 1.0)
        gl_view(c)
        sprite(c, 25.3, 36.4, 40.0, (255, 255, 0, 255))

    def float_array(c):
        sdl_view(c)
        q = [(0.0, 0.0), (float(W), 0.0), (float(W), float(H)), (0.0, float(H))]
        c("glEnableClientState", GL_VERTEX_ARRAY)
        c("glEnableClientState", GL_COLOR_ARRAY)
        c("glVertexPointer", 2, GL_FLOAT, 0, f32s([v for i in (0, 1, 3, 1, 2, 3) for v in q[i]]))
        c("glColorPointer", 4, GL_FLOAT, 0, f32s([0.3, 0.7, 0.1, 1.0] * 6))
        c("glDrawArrays", GL_TRIANGLES, 0, 6)
        c("glDisableClientState", GL_COLOR_ARRAY)
        gl_view(c)
        sprite(c, 45.3, 26.4, 40.0, (0, 255, 255, 255))

    def current_color(c):
        sdl_view(c)
        q = [(0.0, 0.0), (float(W), 0.0), (float(W), float(H)), (0.0, float(H))]
        c("glColor4f", 0.7, 0.3, 0.5, 1.0)
        c("glEnableClientState", GL_VERTEX_ARRAY)
        c("glVertexPointer", 2, GL_FLOAT, 0, f32s([v for i in (0, 1, 2, 3) for v in q[i]]))
        c("glDrawArrays", GL_TRIANGLE_FAN, 0, 4)
        gl_view(c)
        sprite(c, 65.3, 46.4, 40.0, (255, 0, 255, 255))
    return [rectf, float_array, current_color]


def reset(c):
    c("glDisable", GL_BLEND)
    c("glDisable", GL_DEPTH_TEST)
    c("glDisable", GL_SCISSOR_TEST)
    c("glViewport", 0, 0, W, H)
    c("glColorMask", 1, 1, 1, 1)


def main():
    S = Stream(open(sys.argv[1], "wb"))
    c = S.call
    for scene in [sdl_frame, immediate_frame, elements_frame, edge_frame, state_frame, list_frame] + color_frames():
        c("glClearColor", 0.1, 0.1, 0.2, 1.0)
        c("glClear", GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)
        scene(c)
        reset(c)
        S.swap()


if __name__ == "__main__":
    main()
