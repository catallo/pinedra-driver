#!/usr/bin/env python3
"""A call stream for the check of single-sampled lines (tools/linetest.sh, driver 0.5.39, SPEC D40),
as a saved `apitrace pickle` stream that canon_log.py (the model) and trace_to_calls.py (pndreplay,
the C driver) read:

    linestream.py LINES.pickle

Lines in all eight directions and along both axes, from pixel centres and from points between
them, widths 1, 2 and 3, strips and loops, a color at each end (smooth) and flat, the cull state
mirrored; one frame with GL_MULTISAMPLE off (the rule applies there with multisampling too); four
frames of dashed lines (driver 0.5.41, SPEC D42). Both drivers must give the same packets, with and
without multisampling.
"""
import os
import pickle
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


ENDS = [(10, 20, 150, 61), (150, 61, 10, 20), (20, 10, 61, 110), (61, 110, 20, 10),
        (10, 110, 150, 80), (150, 80, 10, 110), (90, 10, 131, 115), (131, 115, 90, 10),
        (5, 60, 155, 60), (155, 60, 5, 60), (80, 5, 80, 115), (80, 115, 80, 5), (12, 12, 100, 100)]


def lines(c, off):
    for k, (x0, y0, x1, y1) in enumerate(ENDS):
        c("glBegin", GL_LINES)
        c("glColor4f", 1.0, 0.1 * (k % 10), 0.2, 1.0)
        c("glVertex2f", x0 + off, y0 + off)
        c("glColor4f", 0.1, 1.0, 0.05 * k, 1.0)
        c("glVertex2f", x1 + off, y1 + off)
        c("glEnd")


def main():
    S = Stream(open(sys.argv[1], "wb"))
    c = S.call
    c("glMatrixMode", GL_PROJECTION)
    c("glLoadIdentity")
    c("glOrtho", 0.0, float(W), 0.0, float(H), -1.0, 1.0)
    c("glMatrixMode", GL_MODELVIEW)
    c("glLoadIdentity")
    for width in (1.0, 2.0, 3.0):
        for off in (0.5, 0.0, 0.25):
            c("glClear", GL_COLOR_BUFFER_BIT)
            c("glLineWidth", width)
            c("glShadeModel", GL_SMOOTH)
            lines(c, off)
            c("glShadeModel", GL_FLAT)
            c("glBegin", GL_LINE_STRIP)
            for x, y in ((15.5, 15.5), (60.5, 30.5), (75.5, 90.5), (140.5, 100.5), (140.5, 20.5)):
                c("glVertex2f", x, y)
            c("glEnd")
            c("glBegin", GL_LINE_LOOP)
            for x, y in ((30.5 + off, 40.5), (70.5, 50.5 + off), (50.5, 95.5)):
                c("glVertex2f", x, y)
            c("glEnd")
            S.swap()
    # the cull state that mirrors a line's quad (SPEC D31), and GL_MULTISAMPLE off
    c("glClear", GL_COLOR_BUFFER_BIT)
    c("glEnable", GL_CULL_FACE)
    c("glFrontFace", GL_CW)
    c("glLineWidth", 1.0)
    lines(c, 0.5)
    c("glDisable", GL_CULL_FACE)
    c("glFrontFace", GL_CCW)
    S.swap()
    c("glClear", GL_COLOR_BUFFER_BIT)
    c("glDisable", GL_MULTISAMPLE)
    lines(c, 0.5)
    c("glEnable", GL_MULTISAMPLE)
    lines(c, 0.0)
    S.swap()
    # dashed lines (driver 0.5.41, SPEC D42): patterns and factors, independent lines (the counter
    # anew at each), strips and loops (on from segment to segment), widths 1 and 3, a polygon's
    # edges, smooth colors; a line in perspective (its ends at different w)
    for factor, pattern in ((1, 0x00FF), (1, 0xAAAA), (3, 0x0F0F), (2, 0x1C47)):
        c("glClear", GL_COLOR_BUFFER_BIT)
        c("glEnable", GL_LINE_STIPPLE)
        c("glLineStipple", factor, pattern)
        for width in (1.0, 3.0):
            c("glLineWidth", width)
            c("glShadeModel", GL_SMOOTH)
            lines(c, 0.5)
            c("glBegin", GL_LINE_STRIP)
            for x, y in ((15.5, 15.5), (60.5, 30.5), (75.5, 90.5), (140.5, 100.5), (140.5, 20.5)):
                c("glVertex2f", x, y)
            c("glEnd")
            c("glBegin", GL_LINE_LOOP)
            for x, y in ((30.25, 40.5), (70.5, 50.75), (50.5, 95.5)):
                c("glVertex2f", x, y)
            c("glEnd")
        c("glLineWidth", 1.0)
        c("glPolygonMode", GL_FRONT_AND_BACK, GL_LINE)
        c("glBegin", GL_QUADS)
        for x, y in ((100.5, 10.5), (150.5, 12.5), (148.5, 50.5), (102.5, 48.5)):
            c("glVertex2f", x, y)
        c("glEnd")
        c("glPolygonMode", GL_FRONT_AND_BACK, GL_FILL)
        c("glMatrixMode", GL_PROJECTION)
        c("glPushMatrix")
        c("glLoadIdentity")
        c("glFrustum", -1.0, 1.0, -0.75, 0.75, 1.0, 10.0)
        c("glBegin", GL_LINES)
        c("glVertex3f", -0.8, -0.5, -1.5)
        c("glVertex3f", 0.9, 0.6, -6.0)
        c("glEnd")
        c("glPopMatrix")
        c("glMatrixMode", GL_MODELVIEW)
        c("glDisable", GL_LINE_STIPPLE)
        S.swap()


if __name__ == "__main__":
    main()
