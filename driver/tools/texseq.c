/* texseq.c - Texture changes in a fixed random order, emulated: sub-images of every kind (inside
 * a level, whole levels, other formats, partly outside, with a row length), parameters that change
 * a texture's image, levels defined again, draws that upload, swaps; six textures (RGBA, RGBA4,
 * RGB5, with and without the game's mip levels). Writes the canonical packet log to stdout:
 *
 *     texseq | sha1sum      the same with two builds of the driver when their textures are
 *
 * (2026-11-10: the release's texture code and the one with upload_sub, its kept images and
 * levels taken back from them gave the same log, on the PC and the ARM build under QEMU.) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../include/pinedra_gl.h"
#include "../src/dev.h"

static unsigned seed = 12345;
static unsigned rnd(unsigned n) { seed = seed * 1103515245u + 12345u; return (seed >> 8) % n; }
static unsigned char pix[256 * 256 * 4];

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
    GLuint id[6];
    glGenTextures(6, id);
    int sz[6] = { 64, 32, 128, 16, 48, 64 }, mips[6] = { 0, 1, 0, 1, 0, 1 };
    GLint ifmt[6] = { GL_RGBA, GL_RGBA, GL_RGBA4, GL_RGBA, GL_RGBA, GL_RGB5 };
    for (int k = 0; k < 6; k++) {
        glBindTexture(GL_TEXTURE_2D, id[k]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mips[k] ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
        for (int l = 0, s = sz[k];; l++, s /= 2) {
            glTexImage2D(GL_TEXTURE_2D, l, ifmt[k], s, s, 0, GL_RGBA, GL_UNSIGNED_BYTE, pix + l * 7);
            if (!mips[k] || s == 1)
                break;
        }
        tri();
    }
    pnd_gl_swap();
    for (int it = 0; it < 6000; it++) {
        int k = rnd(6);
        glBindTexture(GL_TEXTURE_2D, id[k]);
        int nl = 0;
        for (int s = sz[k]; mips[k] && s > 1; s /= 2)
            nl++;
        int l = mips[k] ? rnd(nl + 1) : 0, s = sz[k] >> l;
        if (s < 1)
            s = 1;
        int x = rnd(s), y = rnd(s), w = 1 + rnd(s - x), h = 1 + rnd(s - y);
        switch (rnd(12)) {
        case 0: case 1: case 2: case 3:     /* RGBA bytes, inside */
            glTexSubImage2D(GL_TEXTURE_2D, l, x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pix + rnd(1000));
            break;
        case 4:                             /* the whole level */
            glTexSubImage2D(GL_TEXTURE_2D, l, 0, 0, s, s, GL_RGBA, GL_UNSIGNED_BYTE, pix + rnd(1000));
            break;
        case 5:                             /* another format */
            glTexSubImage2D(GL_TEXTURE_2D, l, x, y, w, h, GL_RGB, GL_UNSIGNED_BYTE, pix + rnd(1000));
            break;
        case 6:                             /* partly outside */
            glTexSubImage2D(GL_TEXTURE_2D, l, x - 2, y, w + 4, h, GL_RGBA, GL_UNSIGNED_BYTE, pix + rnd(1000));
            break;
        case 7:                             /* a parameter that changes the image */
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, rnd(2) ? GL_CLAMP_TO_EDGE : GL_REPEAT);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, rnd(2) ? GL_LINEAR : (mips[k] ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST));
            break;
        case 8:                             /* a level defined again */
            if (rnd(4) == 0)
                glTexImage2D(GL_TEXTURE_2D, l, ifmt[k], s, s, 0, GL_RGBA, GL_UNSIGNED_BYTE, pix + rnd(1000));
            break;
        case 9:                             /* row length and alignment */
            glPixelStorei(GL_UNPACK_ROW_LENGTH, s + 3);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 8);
            glTexSubImage2D(GL_TEXTURE_2D, l, x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pix + rnd(1000));
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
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
