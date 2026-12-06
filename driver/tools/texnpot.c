/* texnpot.c - Textures of other sizes than powers of two changed in a fixed random order,
 * emulated: clamped ones (kept padded, changed through sub_padded: gl_tex.c) and repeating ones
 * (stretched), sub-images as SDL2's renderer sends them (GL_BGRA as GL_UNSIGNED_INT_8_8_8_8_REV)
 * and as RGBA bytes, inside the level, along its right and lower edges, the whole level; filters
 * and wrap modes changed between them; draws that upload, swaps. Writes the canonical packet log
 * to stdout:
 *
 *     texnpot | sha1sum     the same with two builds of the driver when their textures are
 *
 * (2026-11-11: the driver that pads and encodes such a texture whole at every change and the one
 * that changes the kept padded image gave the same log, 6c56fa93a752. Since 0.5.1 a clamped
 * texture written whole is kept in rows, gl_tex.c rows_upload, and read back when it is changed in
 * part: the log is another, f065e8f92d15 (455a9614bdbf while the rule held for other sizes than
 * powers of two only).) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../include/pinedra_gl.h"
#include "../src/dev.h"

static unsigned seed = 4711;
static unsigned rnd(unsigned n) { seed = seed * 1103515245u + 12345u; return (seed >> 8) % n; }
static unsigned char pix[128 * 128 * 4 + 1024];

static void tri(void)
{
    glBegin(GL_TRIANGLES);
    glTexCoord2f(0, 0); glVertex3f(-0.5f, -0.5f, 0);
    glTexCoord2f(1, 0); glVertex3f(0.5f, -0.5f, 0);
    glTexCoord2f(0, 1); glVertex3f(0, 0.5f, 0);
    glEnd();
}

int main(void)
{
    for (size_t i = 0; i < sizeof pix; i++)
        pix[i] = (unsigned char)rnd(256);
    pnd_dev *dev = dev_open(1, 0);
    pnd_gl_config cfg = { 320, 240, 1, 1, 2, { 1.0, 1.0 }, stdout, NULL, 0, 1, 0, 0, 0, 0, 0 };
    pnd_gl_create(dev, &cfg);
    glEnable(GL_TEXTURE_2D);
    enum { N = 6 };
    GLuint id[N];
    glGenTextures(N, id);
    static const int W[N] = { 40, 100, 37, 64, 120, 5 }, H[N] = { 24, 60, 53, 20, 90, 3 };
    for (int k = 0; k < N; k++) {
        glBindTexture(GL_TEXTURE_2D, id[k]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, k & 1 ? GL_LINEAR : GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, k & 1 ? GL_LINEAR : GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W[k], H[k], 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, pix + k * 5);
        tri();
    }
    pnd_gl_swap();
    for (int it = 0; it < 8000; it++) {
        int k = (int)rnd(N), w = W[k], h = H[k];
        glBindTexture(GL_TEXTURE_2D, id[k]);
        int x = (int)rnd((unsigned)w), y = (int)rnd((unsigned)h), sw = 1 + (int)rnd((unsigned)(w - x)), sh = 1 + (int)rnd((unsigned)(h - y));
        const unsigned char *p = pix + rnd(1000);
        switch (rnd(14)) {
        case 0: case 1: case 2:             /* SDL's way, inside */
            glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, sw, sh, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, p);
            break;
        case 3: case 4:                     /* the whole level (a frame of a video) */
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, p);
            break;
        case 5:                             /* to the right edge */
            glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w - x, sh, GL_BGRA, GL_UNSIGNED_BYTE, p);
            break;
        case 6:                             /* to the lower edge */
            glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, sw, h - y, GL_RGBA, GL_UNSIGNED_BYTE, p);
            break;
        case 7:                             /* to the corner */
            glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w - x, h - y, GL_RGBA, GL_UNSIGNED_INT_8_8_8_8_REV, p);
            break;
        case 8:                             /* two before a draw */
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y, sw, sh, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, p);
            glTexSubImage2D(GL_TEXTURE_2D, 0, x, 0, sw, sh, GL_RGB, GL_UNSIGNED_BYTE, p + 3);
            break;
        case 9:                             /* the filter */
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, rnd(2) ? GL_LINEAR : GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, rnd(2) ? GL_LINEAR : GL_NEAREST);
            break;
        case 10:                            /* repeating (stretched) and back */
            if (rnd(3) == 0) {
                GLint m = rnd(2) ? GL_REPEAT : GL_CLAMP_TO_EDGE;
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, m);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, rnd(4) ? m : GL_CLAMP_TO_EDGE);
            }
            break;
        case 11:                            /* the level defined again */
            if (rnd(4) == 0)
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, p);
            break;
        case 12:                            /* a row length */
            glPixelStorei(GL_UNPACK_ROW_LENGTH, w + 3);
            glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, sw, sh, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, pix);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            break;
        default:
            break;
        }
        if (rnd(3) == 0)
            tri();
        if (rnd(20) == 0)
            pnd_gl_swap();
    }
    pnd_gl_swap();
    return 0;
}
