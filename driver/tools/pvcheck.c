/* pvcheck.c - The back buffer kept across the swap on the device (driver 0.5.38, SPEC D39): a
 * picture drawn once, then frames that draw nothing or a small rectangle each; every frame read
 * back must be the first one with those rectangles, every byte of color and alpha. On a Pinedra
 * core, no game running:
 *
 *     LD_LIBRARY_PATH=DIR/lib pvcheck [W H [FRAMES]]      (640 480 60)
 *
 * PND_SAFE and PND_240P apply as for any program (an area, halved lines). Status 0 when every
 * frame is as it should be; the first differing pixels are named. Built against the runtime's
 * libGL.so.1 in the pinedra-arm image (ports/runtime/build.sh WORK gl makes it):
 *
 *     arm-linux-gnueabihf-gcc -O2 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -I include \
 *         -o pvcheck tools/pvcheck.c -LWORK/runtime/lib -lGL */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../include/pinedra_gl.h"

int pnd_gl_open(int width, int height);
void pnd_gl_close(void);
int pnd_gl_preserve(int on);

static unsigned rnd = 12345;
static float frnd(void)
{
    rnd = rnd * 1103515245u + 12345u;
    return (float)(rnd >> 8 & 0xFFFF) / 65535.0f;
}

/* the first frame's picture: a background, triangles with slanted edges (multisampled), lines,
 * colors with every alpha, no blending, so the framebuffer's alpha is the colors' */
static void picture(int w, int h)
{
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION), glLoadIdentity(), glOrtho(0, w, 0, h, -1, 1);
    glMatrixMode(GL_MODELVIEW), glLoadIdentity();
    glClearColor(0.1f, 0.15f, 0.2f, 0.5f);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_TRIANGLES);
    for (int i = 0; i < 300; i++) {
        glColor4f(frnd(), frnd(), frnd(), frnd());
        for (int v = 0; v < 3; v++)
            glVertex2f(frnd() * w, frnd() * h);
    }
    glEnd();
    glBegin(GL_LINES);
    for (int i = 0; i < 200; i++) {
        glColor4f(frnd(), frnd(), frnd(), frnd());
        glVertex2f(frnd() * w, frnd() * h), glVertex2f(frnd() * w, frnd() * h);
    }
    glEnd();
}

/* frame k's rectangle (every third frame one), in the picture as the check expects it */
static int rect_of(int k, int w, int h, int *r)
{
    if (k % 3)
        return 0;
    r[0] = (k * 37) % (w - 20), r[1] = (k * 23) % (h - 20), r[2] = 8 + k % 11, r[3] = 6 + k % 7;
    return 1;
}

static void draw_rect(const int *r, int k)
{
    glColor4ub((unsigned char)(k * 40), (unsigned char)(255 - k * 3), (unsigned char)(k * 7), (unsigned char)(100 + k));
    glBegin(GL_QUADS);
    glVertex2f((float)r[0], (float)r[1]), glVertex2f((float)(r[0] + r[2]), (float)r[1]);
    glVertex2f((float)(r[0] + r[2]), (float)(r[1] + r[3])), glVertex2f((float)r[0], (float)(r[1] + r[3]));
    glEnd();
}

int main(int argc, char **argv)
{
    int w = argc > 2 ? atoi(argv[1]) : 640, h = argc > 2 ? atoi(argv[2]) : 480, frames = argc > 3 ? atoi(argv[3]) : 60;
    pnd_gl_preserve(1);
    if (!pnd_gl_open(w, h)) {
        fprintf(stderr, "pvcheck: no context\n");
        return 2;
    }
    if (!pnd_gl_preserve(1))
        fprintf(stderr, "pvcheck: %d x %d keeps no back buffer (expected only for rows wider than 1024 at more than 1024 lines)\n", w, h);
    size_t n = (size_t)w * h * 4;
    unsigned char *ref = malloc(n), *got = malloc(n);
    picture(w, h);
    pnd_gl_swap();
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, ref);
    int bad_frames = 0;
    for (int k = 1; k <= frames; k++) {
        int r[4];
        if (rect_of(k, w, h, r))
            draw_rect(r, k);
        pnd_gl_swap();
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, got);
        /* the expectation: last frame's, with this frame's rectangle where it was drawn (its
         * pixels are taken from what came back: the rectangle's own rasterization is not the
         * question here, its pixels' staying in later frames is) */
        if (rect_of(k, w, h, r)) {
            /* two pixels around it: where the window is scaled (an area, 240p) the rectangle's
             * edges land between the program's pixels */
            int x0 = r[0] - 2 < 0 ? 0 : r[0] - 2, x1 = r[0] + r[2] + 2 > w ? w : r[0] + r[2] + 2;
            int y0 = r[1] - 2 < 0 ? 0 : r[1] - 2, y1 = r[1] + r[3] + 2 > h ? h : r[1] + r[3] + 2;
            for (int y = y0; y < y1; y++)
                memcpy(ref + ((size_t)y * w + x0) * 4, got + ((size_t)y * w + x0) * 4, (size_t)(x1 - x0) * 4);
        }
        size_t diff = 0, first = 0;
        for (size_t i = 0; i < n; i++)
            if (ref[i] != got[i] && !diff++)
                first = i / 4;
        if (diff) {
            bad_frames++;
            if (bad_frames <= 5)
                fprintf(stderr, "pvcheck: frame %d: %zu bytes differ, the first at (%zu, %zu): %02x%02x%02x%02x, not %02x%02x%02x%02x\n",
                        k, diff, first % (size_t)w, first / (size_t)w, got[first * 4], got[first * 4 + 1], got[first * 4 + 2],
                        got[first * 4 + 3], ref[first * 4], ref[first * 4 + 1], ref[first * 4 + 2], ref[first * 4 + 3]);
            memcpy(ref, got, n);        /* the next frame against this one */
        }
    }
    pnd_gl_close();
    printf("pvcheck %d x %d: %d frames, %d not the frame before (with their rectangles)\n", w, h, frames, bad_frames);
    return bad_frames ? 1 : 0;
}
