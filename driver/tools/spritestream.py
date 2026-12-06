#!/usr/bin/env python3
"""A call stream for the check of point sprites and point size arrays (tools/spritetest.sh, driver
0.5.62, SPEC 4.9, D52), as a saved `apitrace pickle` stream that canon_log.py (the model) and
trace_to_calls.py (pndreplay, the C driver) read:

    spritestream.py SPRITE.pickle

Frame 0: points of sizes 1 to 24 in immediate mode, sprites on with GL_COORD_REPLACE_OES, a texture
of 6 x 5 texels (padded to 8 x 8: the coordinates scaled) and the same points without sprites.
Frame 1: glDrawArrays of 40 points with a size array (interleaved with the positions, a stride),
distance attenuation and limits, colors from an array. Frame 2: glDrawElements of them, both units
textured, only the second replacing. Frame 3: face culling that flips the points' squares (D31),
sprites with GL_COORD_REPLACE_OES on unit 0. Frame 4: a display list's compiled array draw and
glArrayElement, which take glPointSize's size; glPushAttrib(GL_POINT_BIT) around a change of
the sprite state; GL_COORD_REPLACE_OES on with sprites off. Frame 5: points of 12 pixels around the
window's edges and beyond them, whose centres outside the view volume are not drawn (D53), from
arrays and in immediate mode. Frame 6: 120 lit points (a directional and a positional light, normals
from an array) with distance attenuation in a perspective view, from arrays with and without a size
array (the C driver's fast lighting gives them their eye distance, 0.5.63). Frame 7: the same with a
specular term (GL's full lighting) and the points spread past the window's sides (the C driver's
fast path lights none of those it does not draw, 0.5.63). Both drivers must give the same packets.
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
GL_TEXTURE0, GL_TEXTURE1 = 0x84C0, 0x84C1


class Stream:
    def __init__(self, f):
        self.f = f
        self.no = 0

    def call(self, name, *args, flags=0):
        pickle.dump((self.no, 0, name, [("a%d" % i, v) for i, v in enumerate(args)], None, flags), self.f)
        self.no += 1

    def swap(self):
        self.call("eglSwapBuffers", 0, 0, flags=CALL_FLAG_END_FRAME)


def texture(c, name, w, h, seed):
    px = bytearray()
    for y in range(h):
        for x in range(w):
            px += bytes(((x * 40 + seed) & 255, (y * 50 + 2 * seed) & 255, ((x ^ y) * 30) & 255, 255))
    c("glBindTexture", GL_TEXTURE_2D, name)
    c("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST)
    c("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST)
    c("glTexImage2D", GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, bytes(px))


def main():
    S = Stream(open(sys.argv[1], "wb"))
    c = S.call
    c("glViewport", 0, 0, W, H)
    c("glMatrixMode", GL_PROJECTION)
    c("glLoadIdentity")
    c("glOrtho", 0.0, float(W), 0.0, float(H), -10.0, 10.0)
    c("glMatrixMode", GL_MODELVIEW)
    c("glLoadIdentity")
    c("glClearColor", 0.1, 0.1, 0.2, 1.0)
    c("glActiveTexture", GL_TEXTURE1)
    texture(c, 8, 4, 4, 90)
    c("glTexEnvi", GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE)
    c("glActiveTexture", GL_TEXTURE0)
    texture(c, 7, 6, 5, 0)
    c("glTexEnvi", GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE)
    c("glEnable", GL_TEXTURE_2D)

    # frame 0: immediate points, sprites on (unit 0 replacing) and off
    c("glClear", GL_COLOR_BUFFER_BIT)
    c("glEnable", GL_POINT_SPRITE_OES)
    c("glTexEnvi", GL_POINT_SPRITE_OES, GL_COORD_REPLACE_OES, 1)
    for row, sprite in ((0, True), (1, False)):
        if not sprite:
            c("glDisable", GL_POINT_SPRITE_OES)
        x = 6.0
        for size in (1.0, 2.0, 3.0, 4.5, 7.0, 10.0, 16.0, 24.0):
            c("glPointSize", size)
            c("glColor4f", 1.0, 0.9, 0.8, 1.0)
            c("glTexCoord2f", 0.3, 0.6)
            c("glBegin", GL_POINTS)
            c("glVertex3f", x + 0.37, 30.0 + 50.0 * row + 0.21, 0.0)
            c("glEnd")
            x += size + 6.0
    S.swap()

    # frame 1: glDrawArrays with a size array (interleaved: x, y, z, size), attenuation, limits
    c("glClear", GL_COLOR_BUFFER_BIT)
    c("glEnable", GL_POINT_SPRITE_OES)
    data, cols = bytearray(), bytearray()
    for i in range(40):
        x, y = 8.0 + (i % 10) * 15.3, 12.0 + (i // 10) * 27.7
        data += struct.pack("<4f", x, y, -float(i % 7), 2.0 + (i * 7 % 23))
        cols += bytes((255 - i * 5, 80 + i * 4, 120, 255))
    c("glPointSize", 3.0)
    c("glPointParameterfv", GL_POINT_DISTANCE_ATTENUATION, [1.0, 0.05, 0.0])
    c("glPointParameterf", GL_POINT_SIZE_MIN, 2.0)
    c("glPointParameterf", GL_POINT_SIZE_MAX, 20.0)
    c("glEnableClientState", GL_VERTEX_ARRAY)
    c("glVertexPointer", 3, GL_FLOAT, 16, bytes(data))
    c("glEnableClientState", GL_POINT_SIZE_ARRAY_OES)
    c("glPointSizePointerOES", GL_FLOAT, 16, bytes(data[12:]))
    c("glEnableClientState", GL_COLOR_ARRAY)
    c("glColorPointer", 4, GL_UNSIGNED_BYTE, 0, bytes(cols))
    c("glDrawArrays", GL_POINTS, 0, 40)
    S.swap()

    # frame 2: glDrawElements, both units textured, only unit 1 replacing
    c("glClear", GL_COLOR_BUFFER_BIT)
    c("glTexEnvi", GL_POINT_SPRITE_OES, GL_COORD_REPLACE_OES, 0)
    c("glActiveTexture", GL_TEXTURE1)
    c("glEnable", GL_TEXTURE_2D)
    c("glTexEnvi", GL_POINT_SPRITE_OES, GL_COORD_REPLACE_OES, 1)
    c("glActiveTexture", GL_TEXTURE0)
    c("glPointParameterfv", GL_POINT_DISTANCE_ATTENUATION, [1.0, 0.0, 0.0])
    c("glMultiTexCoord2f", GL_TEXTURE0, 0.7, 0.2)
    idx = struct.pack("<20H", *[(i * 3) % 40 for i in range(20)])
    c("glDrawElements", GL_POINTS, 20, GL_UNSIGNED_SHORT, idx)
    c("glActiveTexture", GL_TEXTURE1)
    c("glDisable", GL_TEXTURE_2D)
    c("glActiveTexture", GL_TEXTURE0)
    S.swap()

    # frame 3: culling that flips the squares (D31), unit 0 replacing
    c("glClear", GL_COLOR_BUFFER_BIT)
    c("glDisableClientState", GL_COLOR_ARRAY)
    c("glTexEnvi", GL_POINT_SPRITE_OES, GL_COORD_REPLACE_OES, 1)
    c("glEnable", GL_CULL_FACE)
    c("glCullFace", GL_FRONT)
    c("glDrawArrays", GL_POINTS, 5, 30)
    c("glDisable", GL_CULL_FACE)
    S.swap()

    # frame 4: a display list's array draw and glArrayElement take glPointSize's size; the point
    # attribute group; GL_COORD_REPLACE_OES with sprites off
    c("glClear", GL_COLOR_BUFFER_BIT)
    c("glPointSize", 5.0)
    c("glNewList", 1, GL_COMPILE)
    c("glDrawArrays", GL_POINTS, 0, 12)
    c("glEndList")
    c("glCallList", 1)
    c("glBegin", GL_POINTS)
    for i in (20, 25, 30):
        c("glArrayElement", i)
    c("glEnd")
    c("glPushAttrib", GL_POINT_BIT)
    c("glDisable", GL_POINT_SPRITE_OES)
    c("glTexEnvi", GL_POINT_SPRITE_OES, GL_COORD_REPLACE_OES, 0)
    c("glPopAttrib")
    c("glDrawArrays", GL_POINTS, 33, 4)              # sprites and replacing again, from the group
    c("glDisable", GL_POINT_SPRITE_OES)
    c("glDrawArrays", GL_POINTS, 36, 4)              # replacing set, sprites off: the vertex's coordinates
    S.swap()

    # frame 5: around and beyond the window's edges (D53: centres outside the view volume not drawn)
    c("glClear", GL_COLOR_BUFFER_BIT)
    c("glEnable", GL_POINT_SPRITE_OES)
    c("glDisableClientState", GL_POINT_SIZE_ARRAY_OES)
    c("glPointSize", 12.0)
    edge = bytearray()
    for x, y in ((-5.0, 60.0), (-0.4, 30.0), (0.3, 90.0), (159.6, 60.0), (160.4, 20.0), (166.0, 100.0),
                 (80.0, -3.0), (40.0, 119.7), (120.0, 120.2), (80.0, 60.0)):
        edge += struct.pack("<4f", x, y, 0.0, 12.0)
    c("glVertexPointer", 3, GL_FLOAT, 16, bytes(edge))
    c("glDrawArrays", GL_POINTS, 0, 10)
    c("glBegin", GL_POINTS)
    c("glVertex3f", -2.0, 10.0, 0.0)
    c("glVertex3f", 2.0, 10.0, 0.0)
    c("glVertex3f", 70.0, 60.0, 11.0)                # beyond the far plane (z of -10 to 10)
    c("glEnd")
    S.swap()

    # frame 6: lit points with distance attenuation in a perspective view
    c("glClear", GL_COLOR_BUFFER_BIT)
    c("glMatrixMode", GL_PROJECTION)
    c("glLoadIdentity")
    c("glFrustum", -1.0, 1.0, -0.75, 0.75, 1.0, 100.0)
    c("glMatrixMode", GL_MODELVIEW)
    c("glLoadIdentity")
    c("glEnable", GL_LIGHTING)
    c("glEnable", GL_LIGHT0)
    c("glLightfv", GL_LIGHT0, GL_POSITION, [0.3, 0.8, 1.0, 0.0])
    c("glEnable", GL_LIGHT0 + 1)
    c("glLightfv", GL_LIGHT0 + 1, GL_POSITION, [2.0, -1.0, -8.0, 1.0])
    c("glLightfv", GL_LIGHT0 + 1, GL_DIFFUSE, [0.9, 0.4, 0.2, 1.0])
    c("glPointParameterfv", GL_POINT_DISTANCE_ATTENUATION, [0.0, 0.0, 0.01])
    c("glPointParameterf", GL_POINT_SIZE_MIN, 1.0)
    c("glPointParameterf", GL_POINT_SIZE_MAX, 40.0)
    c("glPointSize", 9.0)
    lit, nrm = bytearray(), bytearray()
    for i in range(120):
        lit += struct.pack("<4f", -6.0 + (i % 12) * 1.1, -4.0 + (i // 12) * 0.9, -4.0 - (i * 7 % 30), 4.0 + i % 9)
        a = i * 0.37
        nrm += struct.pack("<3f", math.cos(a), math.sin(a), 0.6)
    c("glEnableClientState", GL_NORMAL_ARRAY)
    c("glNormalPointer", GL_FLOAT, 0, bytes(nrm))
    c("glVertexPointer", 3, GL_FLOAT, 16, bytes(lit))
    c("glDrawArrays", GL_POINTS, 0, 60)               # glPointSize's size, attenuated
    c("glEnableClientState", GL_POINT_SIZE_ARRAY_OES)
    c("glPointSizePointerOES", GL_FLOAT, 16, bytes(lit[12:]))
    c("glDrawArrays", GL_POINTS, 60, 60)              # the size array's, attenuated
    S.swap()

    # frame 7: full lighting (a specular term), points past the window's sides
    c("glClear", GL_COLOR_BUFFER_BIT)
    c("glMaterialfv", GL_FRONT_AND_BACK, GL_SPECULAR, [0.8, 0.8, 0.8, 1.0])
    c("glMaterialf", GL_FRONT_AND_BACK, GL_SHININESS, 20.0)
    c("glLightfv", GL_LIGHT0, GL_SPECULAR, [1.0, 1.0, 1.0, 1.0])
    wide = bytearray()
    for i in range(120):
        wide += struct.pack("<4f", -30.0 + (i % 12) * 5.5, -12.0 + (i // 12) * 2.6, -6.0 - (i * 7 % 20), 4.0 + i % 9)
    c("glVertexPointer", 3, GL_FLOAT, 16, bytes(wide))
    c("glPointSizePointerOES", GL_FLOAT, 16, bytes(wide[12:]))
    c("glDrawArrays", GL_POINTS, 0, 120)
    S.swap()
    S.f.close()


if __name__ == "__main__":
    main()
