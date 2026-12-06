#!/usr/bin/env python3
"""A call stream that takes textures through the rows form (gl_tex.c rows_upload; the model's
_upload_rows), as a .pickle the model's replayer and tools/trace_to_calls.py read:

    rows_trace.py OUT.pickle
    trace_to_calls.py OUT.pickle OUT.pndc
    canon_log.py OUT.pickle py.txt --trace-size 640x480
    pndreplay --emulate --canon c.txt --trace-size 640x480 OUT.pndc
    cmp py.txt c.txt

Textures of sizes that are powers of two and others (odd widths, narrower than 16), written whole
as RGBA and as BGRA (bytes and 8_8_8_8_REV), drawn, written whole again, changed in part (an
ordinary texture from then on), written whole after that, their filter and wrap mode changed
while they are in rows, a second level defined, the level defined anew."""
import pickle
import sys

GL_TEXTURE_2D, GL_RGBA, GL_BGRA = 0x0DE1, 0x1908, 0x80E1
GL_UNSIGNED_BYTE, GL_REV = 0x1401, 0x8367
GL_MIN, GL_MAG, GL_WRAP_S, GL_WRAP_T = 0x2801, 0x2800, 0x2802, 0x2803
GL_NEAREST, GL_LINEAR, GL_LINEAR_MIPMAP_LINEAR, GL_CLAMP_TO_EDGE, GL_REPEAT = 0x2600, 0x2601, 0x2703, 0x812F, 0x2901
END_FRAME = 0x20

out = open(sys.argv[1], "wb")
no = [0]
seed = [4711]


def call(name, *args, flags=0):
    pickle.dump((no[0], 0, name, [("a%d" % i, v) for i, v in enumerate(args)], None, flags), out)
    no[0] += 1


def rnd(n):
    seed[0] = (seed[0] * 1103515245 + 12345) & 0xFFFFFFFF
    return (seed[0] >> 8) % n


def pixels(w, h):
    return bytes(rnd(256) for _ in range(w * h * 4))


def tri():
    call("glBegin", 4)
    for s, t, x, y in ((0.0, 0.0, -0.5, -0.5), (1.0, 0.0, 0.5, -0.5), (0.0, 1.0, 0.0, 0.5)):
        call("glTexCoord2f", s, t)
        call("glVertex3f", x, y, 0.0)
    call("glEnd")


def swap():
    call("glXSwapBuffers", 0, 0, flags=END_FRAME)


call("glViewport", 0, 0, 640, 480)
call("glEnable", GL_TEXTURE_2D)
tid = 100
for w, h in ((256, 256), (512, 256), (320, 240), (15, 9), (16, 16), (100, 30), (8, 8), (33, 64)):
    for fmt, typ in ((GL_RGBA, GL_UNSIGNED_BYTE), (GL_BGRA, GL_REV), (GL_BGRA, GL_UNSIGNED_BYTE)):
        tid += 1
        call("glGenTextures", 1, [tid])
        call("glBindTexture", GL_TEXTURE_2D, tid)
        call("glTexImage2D", GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, None)
        tri()                                   # mipmap filter and repeat still: an ordinary upload
        call("glTexSubImage2D", GL_TEXTURE_2D, 0, 0, 0, w, h, fmt, typ, pixels(w, h))   # does not fit yet
        tri()
        call("glTexParameteri", GL_TEXTURE_2D, GL_MIN, GL_LINEAR)
        call("glTexParameteri", GL_TEXTURE_2D, GL_MAG, GL_LINEAR)
        call("glTexParameteri", GL_TEXTURE_2D, GL_WRAP_S, GL_CLAMP_TO_EDGE)
        call("glTexParameteri", GL_TEXTURE_2D, GL_WRAP_T, GL_CLAMP_TO_EDGE)
        tri()
        for _ in range(2):                      # whole: in rows
            call("glTexSubImage2D", GL_TEXTURE_2D, 0, 0, 0, w, h, fmt, typ, pixels(w, h))
            tri()
        call("glTexSubImage2D", GL_TEXTURE_2D, 0, 0, 0, w, h, fmt, typ, pixels(w, h))    # twice before a draw
        call("glTexSubImage2D", GL_TEXTURE_2D, 0, 0, 0, w, h, fmt, typ, pixels(w, h))
        call("glTexParameteri", GL_TEXTURE_2D, GL_MAG, GL_NEAREST)                        # parameters, in rows
        tri()
        swap()
        k = tid % 4
        if k == 0:                              # changed in part: ordinary for good
            pw, ph = max(1, w // 2), max(1, h // 2)
            call("glTexSubImage2D", GL_TEXTURE_2D, 0, 1 if w > 2 else 0, 0, pw, ph, fmt, typ, pixels(pw, ph))
            tri()
        elif k == 1:                            # repeating: out of rows
            call("glTexParameteri", GL_TEXTURE_2D, GL_WRAP_S, GL_REPEAT)
            tri()
            call("glTexParameteri", GL_TEXTURE_2D, GL_WRAP_S, GL_CLAMP_TO_EDGE)
        elif k == 2:                            # a mipmap filter: out of rows
            call("glTexParameteri", GL_TEXTURE_2D, GL_MIN, GL_LINEAR_MIPMAP_LINEAR)
            tri()
            call("glTexParameteri", GL_TEXTURE_2D, GL_MIN, GL_LINEAR)
        else:                                   # defined anew: may go into rows again
            call("glTexImage2D", GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels(w, h))
            tri()
        call("glTexSubImage2D", GL_TEXTURE_2D, 0, 0, 0, w, h, fmt, typ, pixels(w, h))
        tri()
        call("glTexSubImage2D", GL_TEXTURE_2D, 0, 0, 0, w, h, fmt, typ, pixels(w, h))
        tri()
        swap()
out.close()
