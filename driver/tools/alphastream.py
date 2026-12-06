#!/usr/bin/env python3
"""A call stream for the check of the window without alpha (tools/alphatest.sh, driver 0.5.61, SPEC
D51), as a saved `apitrace pickle` stream that canon_log.py (the model) and trace_to_calls.py
(pndreplay, the C driver) read:

    alphastream.py ALPHA.pickle
    alphastream.py --fbo FBO.pickle     the C driver's alone (the model has no render targets)

Over a background cleared to alpha 0, white rectangles blended by every factor that reads the
destination's alpha (GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_SRC_ALPHA_SATURATE, as a source and a
destination factor where GL takes it) and, for comparison, by factors that do not; frame 1 the
same inside a display list and with the blend state pushed and popped. Both drivers must give the
same packets, with the window's alpha and without it (--no-alpha).

--fbo: a texture of 64 x 64 bound as a framebuffer object's color buffer and blended into by
(GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA), then the window, then the object again: a render target keeps
its alpha, so without the window's the blend register changes at the window and back at the object.
"""
import os
import pickle
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "model"))
from pinedra.gl.glconst import *    # noqa: E402,F401,F403
from pinedra.gl.trace import CALL_FLAG_END_FRAME   # noqa: E402

W, H = 160, 120
GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT = 0x8D40, 0x8CE0     # not in the model's constants (no render targets)
PAIRS = [(GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA), (GL_ONE_MINUS_DST_ALPHA, GL_DST_ALPHA),
         (GL_SRC_ALPHA_SATURATE, GL_ONE), (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA), (GL_ONE, GL_DST_ALPHA),
         (GL_DST_COLOR, GL_ZERO)]


class Stream:
    def __init__(self, f):
        self.f = f
        self.no = 0

    def call(self, name, *args, flags=0):
        pickle.dump((self.no, 0, name, [("a%d" % i, v) for i, v in enumerate(args)], None, flags), self.f)
        self.no += 1

    def swap(self):
        self.call("eglSwapBuffers", 0, 0, flags=CALL_FLAG_END_FRAME)


def rects(c):
    for i, (s, d) in enumerate(PAIRS):
        c("glBlendFunc", s, d)
        c("glColor4f", 1.0, 0.75, 0.5, 0.5)
        c("glRectf", float(i * 25 + 2), 10.0, float(i * 25 + 22), 110.0)


def fbo_main(path):
    S = Stream(open(path, "wb"))
    c = S.call
    c("glViewport", 0, 0, W, H)
    c("glMatrixMode", GL_PROJECTION)
    c("glLoadIdentity")
    c("glOrtho", 0.0, float(W), 0.0, float(H), -1.0, 1.0)
    c("glBindTexture", GL_TEXTURE_2D, 7)
    c("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR)
    c("glTexImage2D", GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, bytes(64 * 64 * 4))
    c("glGenFramebuffersEXT", 1, [1])
    c("glClearColor", 0.25, 0.25, 0.25, 0.0)
    c("glClear", GL_COLOR_BUFFER_BIT)
    c("glEnable", GL_BLEND)
    c("glBlendFunc", GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA)
    c("glColor4f", 1.0, 1.0, 1.0, 1.0)
    for fb in (1, 0, 1):
        c("glBindFramebufferEXT", GL_FRAMEBUFFER_EXT, fb)
        if fb:
            c("glFramebufferTexture2DEXT", GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, 7, 0)
        c("glRectf", 2.0, 2.0, 40.0, 40.0)
    c("glBindFramebufferEXT", GL_FRAMEBUFFER_EXT, 0)
    S.swap()
    S.f.close()


def main():
    if sys.argv[1] == "--fbo":
        return fbo_main(sys.argv[2])
    S = Stream(open(sys.argv[1], "wb"))
    c = S.call
    c("glViewport", 0, 0, W, H)
    c("glMatrixMode", GL_PROJECTION)
    c("glLoadIdentity")
    c("glOrtho", 0.0, float(W), 0.0, float(H), -1.0, 1.0)
    c("glMatrixMode", GL_MODELVIEW)
    c("glLoadIdentity")
    c("glClearColor", 0.25, 0.25, 0.25, 0.0)
    # frame 0: each pair straight
    c("glClear", GL_COLOR_BUFFER_BIT)
    c("glEnable", GL_BLEND)
    rects(c)
    S.swap()
    # frame 1: from a display list, the blend state pushed and popped around a pair of its own
    c("glClear", GL_COLOR_BUFFER_BIT)
    c("glNewList", 1, GL_COMPILE)
    rects(c)
    c("glEndList")
    c("glPushAttrib", GL_COLOR_BUFFER_BIT)
    c("glBlendFunc", GL_ONE_MINUS_DST_ALPHA, GL_ONE)
    c("glRectf", 0.0, 0.0, float(W), 8.0)
    c("glPopAttrib")
    c("glCallList", 1)
    S.swap()
    S.f.close()


if __name__ == "__main__":
    main()
