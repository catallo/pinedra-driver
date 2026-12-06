/* texbench.c - The driver's cost of a texture's change: glTexSubImage2D, then a draw that binds the
 * texture (its upload), in the cases the games' traces show. Runs on the MiSTer:
 *
 *     texbench [core] [CASE]   core: on the Pinedra core (loaded, no game running), else emulated;
 *                              CASE: only that one (0 ..), for perf
 *
 * Each case first draws without changes, then with one before every draw; the difference of the
 * two (the swaps every 8 draws left out) is the change's cost. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../include/pinedra_gl.h"
#include "../src/dev.h"

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

static void tri(void)
{
    glBegin(GL_TRIANGLES);
    glTexCoord2f(0, 0); glVertex3f(-0.5f, -0.5f, 0);
    glTexCoord2f(1, 0); glVertex3f(0.5f, -0.5f, 0);
    glTexCoord2f(0, 1); glVertex3f(0, 0.5f, 0);
    glEnd();
}

static unsigned char *pix;

/* a texture of w x h (levels: all of them, else level 0 only), internal format ifmt; each iteration
 * changes a rectangle sw x sh of level 0 (or every level, all) and draws with it */
static void run(const char *name, int w, int h, int ifmt, int mips, int sw, int sh, int all, int iters)
{
    GLuint id;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mips ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    int l = 0;
    for (int lw = w, lh = h;; l++) {
        glTexImage2D(GL_TEXTURE_2D, l, ifmt, lw, lh, 0, GL_RGBA, GL_UNSIGNED_BYTE, pix);
        if (!mips || (lw == 1 && lh == 1))
            break;
        lw = lw > 1 ? lw / 2 : 1, lh = lh > 1 ? lh / 2 : 1;
    }
    tri();
    pnd_gl_swap();
    double t[2], t_sub = 0;
    for (int pass = 0; pass < 2; pass++) {
        double acc = 0, acc_sub = 0;
        for (int i = 0; i < iters; i++) {
            double t0 = now();
            if (pass) {
                if (all)
                    for (int k = 0, lw = w, lh = h; k <= l; k++, lw = lw > 1 ? lw / 2 : 1, lh = lh > 1 ? lh / 2 : 1)
                        glTexSubImage2D(GL_TEXTURE_2D, k, 0, 0, lw, lh, GL_RGBA, GL_UNSIGNED_BYTE, pix + (i % 64) * 64);
                else
                    glTexSubImage2D(GL_TEXTURE_2D, 0, (i * 7) % (w - sw + 1), (i * 3) % (h - sh + 1), sw, sh,
                                    GL_RGBA, GL_UNSIGNED_BYTE, pix + (i % 64) * 64);
            }
            acc_sub += now() - t0;
            tri();
            acc += now() - t0;
            if (i % 8 == 7)
                pnd_gl_swap();
        }
        t[pass] = acc / iters;
        if (pass)
            t_sub = acc_sub / iters;
    }
    printf("%-38s %8.1f us a change (%.1f of it in glTexSubImage2D)\n", name, (t[1] - t[0]) * 1e6, t_sub * 1e6);
    glDeleteTextures(1, &id);
    pnd_gl_swap();
}

int main(int argc, char **argv)
{
    int core = argc > 1 && !strcmp(argv[1], "core");
    int only = argc > 1 + core ? atoi(argv[1 + core]) : -1, k = 0;
    pix = malloc(2048 * 2048 * 4);
    for (int i = 0; i < 2048 * 2048 * 4; i++)
        pix[i] = (unsigned char)(i * 31 + (i >> 9));
    pnd_dev *dev = dev_open(!core, 0);
    pnd_gl_config cfg = { 640, 480, 1, 1, 2, { 1.0, 1.0 }, NULL, NULL, 0, 1, 0, 0, 0 };
    pnd_gl_create(dev, &cfg);
    glEnable(GL_TEXTURE_2D);
    if (only < 0 || only == k++) run("128x128 RGBA, 4x4 (HL, Q2 lightmap)", 128, 128, GL_RGBA, 0, 4, 4, 0, 400);
    if (only < 0 || only == k++) run("128x128 RGBA, 126x39 (Q2)", 128, 128, GL_RGBA, 0, 126, 39, 0, 400);
    if (only < 0 || only == k++) run("128x128 RGB, 16x16", 128, 128, GL_RGB, 0, 16, 16, 0, 400);
    if (only < 0 || only == k++) run("512x512 RGBA, whole (JK2, JKA)", 512, 512, GL_RGBA, 0, 512, 512, 0, 60);
    if (only < 0 || only == k++) run("256x256 RGBA mipmapped, all (SS)", 256, 256, GL_RGBA, 1, 0, 0, 1, 100);
    if (only < 0 || only == k++) run("128x128 RGBA4 mipmapped, all (SS)", 128, 128, GL_RGBA4, 1, 0, 0, 1, 200);
    if (only < 0 || only == k++) run("256x256 RGBA mipmapped, 16x16 lvl 0", 256, 256, GL_RGBA, 1, 16, 16, 0, 100);
    return 0;
}
