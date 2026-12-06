/* t16test.c - PND_TEX16 (gl_tex.c, tex16_format): mipmapped textures the application left at 32
 * bits stored in 16, emulated. Six textures, a rectangle each, drawn small so that the levels
 * below the first show:
 *
 *     A  GL_RGB with its own levels                         RGB565
 *     B  GL_RGBA, every alpha 255, its own levels           RGB565
 *     C  GL_RGBA, every alpha 0 or 255, its own levels      RGBA5551
 *     D  GL_RGBA with a ramp of alpha, its own levels       as it is (PND_TEX16=1), RGBA4444 (2)
 *     E  GL_RGBA without mipmaps                            as it is
 *     F  GL_RGBA, alpha 0 or 255, the levels generated      as D: the box filter's alpha is neither
 *
 * Frames 0 and 1 draw them (the second with their levels released). Frame 2 changes a part of A
 * (other colors: still RGB565, and the texels left alone come back from the image as the same
 * bits) and of B (an alpha of 128: no longer RGB565). Frame 3 switches A's mipmaps off (32 bits),
 * frame 4 on again (RGB565, the image of frame 2 to the bit). Frame 5 changes a part of both a
 * second time (a texture changed twice keeps its image on the CPU when that image is in the
 * texture's own format, and must not when it is in 16 bits for 32).
 *
 *     t16test [t][f] [FRAME DIR]     t: with the driver thread, f: the fast path;
 *                                    FRAME DIR: that frame captured into DIR (render_capture.py)
 *
 * Writes the canonical packet log to stdout; tools/t16test.sh reads the formats from it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../include/pinedra_gl.h"
#include "../src/dev.h"
int pnd_thread_start(int core);
void pnd_thread_stop(void);

#define N 64

/* kind: 0 no alpha, 1 alpha 0 or 255 in blocks, 2 a ramp of alpha */
static void texel(uint8_t *p, int x, int y, int n, int kind, int seed)
{
    int s = N / n;                              /* the level's texel in level 0's */
    int X = x * s, Y = y * s;
    p[0] = (uint8_t)(X * 4 + seed * 37), p[1] = (uint8_t)(Y * 4 + seed * 11), p[2] = (uint8_t)((X ^ Y) * 3 + seed * 5);
    p[3] = kind == 0 ? 255 : kind == 1 ? (((X >> 4) + (Y >> 4)) & 1 ? 255 : 0) : (uint8_t)(X * 4 + 3);
}

/* a texture with every level from the same function (so the alpha keeps its kind in all of them) */
static void define(GLuint id, GLenum internal, int kind, int seed, int mips)
{
    static uint8_t buf[N * N * 4];
    glBindTexture(GL_TEXTURE_2D, id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mips ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    if (mips == 2)
        glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_TRUE);
    int lvl = 0;
    for (int n = N; n >= 1; n /= 2, lvl++) {
        for (int y = 0; y < n; y++)
            for (int x = 0; x < n; x++)
                texel(buf + (y * n + x) * 4, x, y, n, kind, seed);
        glTexImage2D(GL_TEXTURE_2D, lvl, (GLint)internal, n, n, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
        if (mips != 1)
            break;
    }
}

static void quad(GLuint id, float x0, float y0, float x1, float y1)
{
    glBindTexture(GL_TEXTURE_2D, id);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0), glVertex2f(x0, y0);
    glTexCoord2f(1, 0), glVertex2f(x1, y0);
    glTexCoord2f(1, 1), glVertex2f(x1, y1);
    glTexCoord2f(0, 1), glVertex2f(x0, y1);
    glEnd();
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";
    int threaded = strchr(mode, 't') != NULL, fast = strchr(mode, 'f') != NULL;
    pnd_dev *dev = dev_open(1, 0);
    pnd_gl_config cfg = { 160, 120, 1, 1, 2, { 1.0, 1.0 }, stdout, NULL, 0, fast, 0, 0, 0, 0, 0 };
    if (argc > 3)
        cfg.capture_frame = (unsigned)atoi(argv[2]), cfg.capture_dir = argv[3];
    pnd_gl_create(dev, &cfg);
    if (threaded && !pnd_thread_start(-1))
        return 2;
    static uint8_t part[16 * 16 * 4];
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1, 1, 1, 1);
    for (int f = 0; f < 6; f++) {
        if (f == 0) {
            define(1, GL_RGB, 0, 1, 1);
            define(2, GL_RGBA, 0, 2, 1);
            define(3, GL_RGBA, 1, 3, 1);
            define(4, GL_RGBA, 2, 4, 1);
            define(5, GL_RGBA, 2, 5, 0);
            define(6, GL_RGBA, 1, 6, 2);
        }
        if (f == 2) {
            for (int i = 0; i < 16 * 16; i++)
                part[4 * i] = (uint8_t)(i * 3), part[4 * i + 1] = 200, part[4 * i + 2] = (uint8_t)(255 - i), part[4 * i + 3] = 255;
            glBindTexture(GL_TEXTURE_2D, 1);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 8, 8, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, part);
            for (int i = 0; i < 16 * 16; i++)
                part[4 * i + 3] = 128;
            glBindTexture(GL_TEXTURE_2D, 2);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 24, 24, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, part);
        }
        if (f == 5) {
            for (int i = 0; i < 16 * 16; i++)
                part[4 * i] = 30, part[4 * i + 1] = (uint8_t)(i * 5), part[4 * i + 2] = (uint8_t)i, part[4 * i + 3] = 200;
            glBindTexture(GL_TEXTURE_2D, 1);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 32, 32, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, part);
            glBindTexture(GL_TEXTURE_2D, 2);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, part);
        }
        if (f == 3 || f == 4) {
            glBindTexture(GL_TEXTURE_2D, 1);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f == 3 ? GL_LINEAR : GL_LINEAR_MIPMAP_LINEAR);
        }
        glClearColor(0.2f, 0.3f, 0.4f, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        /* 40 pixels of the screen for 64 texels: between the first two levels */
        for (int i = 0; i < 6; i++) {
            float x = -0.95f + 0.65f * (float)(i % 3), y = -0.9f + 0.95f * (float)(i / 3);
            quad((GLuint)(i + 1), x, y, x + 0.5f, y + 0.67f);
        }
        pnd_gl_swap();
    }
    if (threaded)
        pnd_thread_stop();
    return 0;
}
