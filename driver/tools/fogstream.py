#!/usr/bin/env python3
"""A call stream for the check of fog at vertices made by clipping (tools/fogtest.sh, driver 0.5.50,
SPEC D50), as a saved `apitrace pickle` stream that canon_log.py (the model) and trace_to_calls.py
(pndreplay, the C driver) read:

    fogstream.py FOG.pickle

A floor and a ceiling that run from behind the eye far into the distance, as a fog-based light
mode draws a room's flats (PrBoom+'s, black GL_EXP fog by the sector's light), a wall beside the
eye and a line through the near plane, in black fog: frame 0 GL_EXP, frame 1 GL_EXP2, frame 2
GL_LINEAR, frame 3 GL_EXP by the fog coordinate (GL_FOG_COORDINATE_SOURCE), frame 4 GL_EXP with
flat shading, frame 5 the floor from arrays (the C driver's fast path takes array draws), frame 6
the same without fog, frame 7 the floor and the ceiling lit, from arrays (normals, one light,
GL_COLOR_MATERIAL: the fast path's fast lighting, which takes fog since driver 0.5.70), in GL_EXP
fog, frame 8 that lit draw without fog. The vertices that clipping makes at the near plane take their fog from their
own distance, as a GPU that fogs every pixel by its depth gives: the floor in front of the eye is
lit, not darkened by its corners behind the eye. Both drivers must give the same packets.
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


# the room: x across, y up (eye at 0), z into the screen negative; the far end at z = -90
FLOOR = [(-30.0, -1.5, 40.0), (30.0, -1.5, 40.0), (30.0, -1.5, -90.0), (-30.0, -1.5, -90.0)]
CEIL = [(-30.0, 3.0, -90.0), (30.0, 3.0, -90.0), (30.0, 3.0, 25.0), (-30.0, 3.0, 25.0)]
WALL = [(6.0, -1.5, 30.0), (6.0, -1.5, -70.0), (6.0, 3.0, -70.0), (6.0, 3.0, 30.0)]


def quad(c, pts, color, fogc=None):
    c("glColor4f", *color)
    c("glBegin", GL_QUADS)
    for i, p in enumerate(pts):
        if fogc is not None:
            c("glFogCoordf", fogc[i])
        c("glVertex3f", *p)
    c("glEnd")


def scene(c, fogc=False):
    c("glClear", GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)
    # the fog coordinate: the corners' distances along z (signed: behind the eye negative)
    fc = (lambda pts: [-p[2] for p in pts]) if fogc else (lambda pts: None)
    quad(c, FLOOR, (0.9, 0.8, 0.7, 1.0), fc(FLOOR))
    quad(c, CEIL, (0.7, 0.7, 0.9, 1.0), fc(CEIL))
    quad(c, WALL, (0.8, 0.5, 0.4, 1.0), fc(WALL))
    c("glColor4f", 1.0, 1.0, 0.2, 1.0)
    c("glBegin", GL_LINES)
    if fogc:
        c("glFogCoordf", -20.0)
    c("glVertex3f", -2.0, -1.0, 20.0)
    if fogc:
        c("glFogCoordf", 60.0)
    c("glVertex3f", -4.0, 0.5, -60.0)
    c("glEnd")


def main():
    S = Stream(open(sys.argv[1], "wb"))
    c = S.call
    c("glViewport", 0, 0, W, H)
    c("glMatrixMode", GL_PROJECTION)
    c("glLoadIdentity")
    c("glFrustum", -0.8, 0.8, -0.6, 0.6, 0.5, 200.0)
    c("glMatrixMode", GL_MODELVIEW)
    c("glLoadIdentity")
    c("glRotatef", 10.0, 0.0, 1.0, 0.0)
    c("glEnable", GL_DEPTH_TEST)
    c("glClearColor", 0.0, 0.0, 0.2, 1.0)
    c("glEnable", GL_FOG)
    c("glFogfv", GL_FOG_COLOR, [0.0, 0.0, 0.0, 1.0])
    # 0: GL_EXP
    c("glFogi", GL_FOG_MODE, GL_EXP)
    c("glFogf", GL_FOG_DENSITY, 0.03)
    scene(c)
    S.swap()
    # 1: GL_EXP2
    c("glFogi", GL_FOG_MODE, GL_EXP2)
    c("glFogf", GL_FOG_DENSITY, 0.025)
    scene(c)
    S.swap()
    # 2: GL_LINEAR
    c("glFogi", GL_FOG_MODE, GL_LINEAR)
    c("glFogf", GL_FOG_START, 2.0)
    c("glFogf", GL_FOG_END, 80.0)
    scene(c)
    S.swap()
    # 3: GL_EXP by the fog coordinate
    c("glFogi", GL_FOG_MODE, GL_EXP)
    c("glFogf", GL_FOG_DENSITY, 0.03)
    c("glFogi", GL_FOG_COORDINATE_SOURCE, GL_FOG_COORDINATE)
    scene(c, fogc=True)
    c("glFogi", GL_FOG_COORDINATE_SOURCE, GL_FRAGMENT_DEPTH)
    S.swap()
    # 4: flat shading (every corner the provoking vertex's fog)
    c("glShadeModel", GL_FLAT)
    scene(c)
    c("glShadeModel", GL_SMOOTH)
    S.swap()
    # 5: the floor and the ceiling from arrays, indexed (the fast path's draws)
    c("glClear", GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)
    verts = FLOOR + CEIL
    blob = b"".join(struct.pack("<3f", *p) for p in verts)
    c("glEnableClientState", GL_VERTEX_ARRAY)
    c("glVertexPointer", 3, GL_FLOAT, 12, blob)
    c("glColor4f", 0.9, 0.8, 0.7, 1.0)
    idx = struct.pack("<12H", 0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7)
    c("glDrawElements", GL_TRIANGLES, 12, GL_UNSIGNED_SHORT, idx)
    c("glDisableClientState", GL_VERTEX_ARRAY)
    S.swap()
    # 6: without fog
    c("glDisable", GL_FOG)
    scene(c)
    S.swap()
    # 7: the floor and the ceiling lit, as grids from arrays, in GL_EXP fog (the fast lighting with fog)
    pts, nrm, idx = [], [], []
    for y, z0, z1, up in ((-1.5, 40.0, -90.0, 1.0), (3.0, -90.0, 25.0, -1.0)):
        n, base = 8, len(pts)
        for i in range(n + 1):
            for j in range(n + 1):
                pts.append((-30.0 + 60.0 * j / n, y, z0 + (z1 - z0) * i / n))
                nrm.append((0.0, up, 0.0))
        for i in range(n):
            for j in range(n):
                a = base + i * (n + 1) + j
                idx += [a, a + 1, a + n + 2, a, a + n + 2, a + n + 1]
    vblob = b"".join(struct.pack("<3f", *p) for p in pts)
    nblob = b"".join(struct.pack("<3f", *p) for p in nrm)
    iblob = struct.pack("<%dH" % len(idx), *idx)

    def lit_draw():
        c("glClear", GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)
        c("glEnable", GL_LIGHTING)
        c("glEnable", GL_LIGHT0)
        c("glLightfv", GL_LIGHT0, GL_POSITION, [0.3, 1.0, 0.5, 0.0])
        c("glLightfv", GL_LIGHT0, GL_DIFFUSE, [0.9, 0.9, 0.9, 1.0])
        c("glLightModelfv", GL_LIGHT_MODEL_AMBIENT, [0.2, 0.2, 0.2, 1.0])
        c("glEnable", GL_COLOR_MATERIAL)
        c("glEnableClientState", GL_VERTEX_ARRAY)
        c("glEnableClientState", GL_NORMAL_ARRAY)
        c("glVertexPointer", 3, GL_FLOAT, 12, vblob)
        c("glNormalPointer", GL_FLOAT, 12, nblob)
        c("glColor4f", 0.9, 0.8, 0.7, 1.0)
        c("glDrawElements", GL_TRIANGLES, len(idx), GL_UNSIGNED_SHORT, iblob)
        c("glDisableClientState", GL_NORMAL_ARRAY)
        c("glDisableClientState", GL_VERTEX_ARRAY)
        c("glDisable", GL_COLOR_MATERIAL)
        c("glDisable", GL_LIGHTING)

    c("glEnable", GL_FOG)
    c("glFogi", GL_FOG_MODE, GL_EXP)
    c("glFogf", GL_FOG_DENSITY, 0.03)
    lit_draw()
    S.swap()
    # 8: that lit draw without fog
    c("glDisable", GL_FOG)
    lit_draw()
    S.swap()


if __name__ == "__main__":
    main()
