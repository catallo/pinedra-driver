#!/usr/bin/env python3
"""A call stream for the check of GL_MULTISAMPLE switched while a program runs (tools/mstest.sh,
driver 0.5.49, SPEC D49), as a saved `apitrace pickle` stream that canon_log.py (the model) and
trace_to_calls.py (pndreplay, the C driver) read:

    msstream.py MS.pickle

Frame 0 switches multisampling off before its first draw, frame 1 draws without it and switches
it on halfway, frame 2 draws with it and switches it off and on again (no change at the swap),
frame 3 goes through the attribute stack and ends with it off, frame 4 draws lines and points
without it and switches it on through glPopAttrib, frame 5 draws with it. The framebuffer's
setting changes at the swaps only: FB_CONFIG at the start of frames 1, 2, 4 and 5 with
multisampling, none without it. Both drivers must give the same packets.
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


def triangles(c, k):
    c("glBegin", GL_TRIANGLES)
    c("glColor4f", 1.0, 0.2 * k, 0.1, 1.0)
    c("glVertex2f", 5.0 + k, 5.0)
    c("glVertex2f", 150.0, 20.0 + 3 * k)
    c("glVertex2f", 30.0, 110.0 - k)
    c("glColor4f", 0.1, 1.0, 0.3, 1.0)
    c("glVertex2f", 100.0, 100.0)
    c("glVertex2f", 155.0, 115.0)
    c("glVertex2f", 60.0 + 2 * k, 70.0)
    c("glEnd")


def lines_points(c):
    c("glBegin", GL_LINES)
    c("glVertex2f", 10.5, 20.5)
    c("glVertex2f", 150.5, 61.5)
    c("glEnd")
    c("glPointSize", 3.0)
    c("glBegin", GL_POINTS)
    c("glVertex2f", 40.5, 40.5)
    c("glVertex2f", 80.25, 60.75)
    c("glEnd")
    c("glPointSize", 1.0)


def main():
    S = Stream(open(sys.argv[1], "wb"))
    c = S.call
    c("glMatrixMode", GL_PROJECTION)
    c("glLoadIdentity")
    c("glOrtho", 0.0, float(W), 0.0, float(H), -1.0, 1.0)
    c("glMatrixMode", GL_MODELVIEW)
    c("glLoadIdentity")
    # 0: off before the first draw (the frame keeps the context's setting)
    c("glDisable", GL_MULTISAMPLE)
    c("glClear", GL_COLOR_BUFFER_BIT)
    triangles(c, 0)
    S.swap()
    # 1: drawn without; on halfway (from the next frame)
    c("glClear", GL_COLOR_BUFFER_BIT)
    triangles(c, 1)
    c("glEnable", GL_MULTISAMPLE)
    triangles(c, 2)
    S.swap()
    # 2: with; off and on again within the frame (nothing changes at the swap)
    c("glClear", GL_COLOR_BUFFER_BIT)
    triangles(c, 3)
    c("glDisable", GL_MULTISAMPLE)
    triangles(c, 4)
    c("glEnable", GL_MULTISAMPLE)
    S.swap()
    # 3: with; off through the attribute stack
    c("glPushAttrib", GL_MULTISAMPLE_BIT)
    c("glPushAttrib", GL_MULTISAMPLE_BIT)
    c("glDisable", GL_MULTISAMPLE)
    c("glPushAttrib", GL_ENABLE_BIT)
    c("glClear", GL_COLOR_BUFFER_BIT)
    triangles(c, 5)
    c("glPopAttrib")
    c("glPopAttrib")
    c("glDisable", GL_MULTISAMPLE)
    S.swap()
    # 4: without, lines and points too; on through the stack
    c("glClear", GL_COLOR_BUFFER_BIT)
    triangles(c, 6)
    lines_points(c)
    c("glPopAttrib")
    S.swap()
    # 5: with
    c("glClear", GL_COLOR_BUFFER_BIT)
    triangles(c, 7)
    lines_points(c)
    S.swap()


if __name__ == "__main__":
    main()
