/* vbtest.c - A frame's vertex data beyond its 8 MB vertex buffer (gl_draw.c, vring_borrow; 0.5.26),
 * emulated: four frames of 15 to 17 MB each, in the buffers 0, 1, 2 and 0 again: the first and the
 * last take the buffers above their own, the second the one above it and then the one below, the
 * third (in the last buffer) wraps to the two below. Each frame draws untextured quads in immediate mode and a grid
 * from indexed arrays, then a textured triangle strip, so that the exact and the fast path (the
 * fast one writes its batches in place) both run out mid-frame.
 *
 *     vbtest [t][f]      t: with the driver thread, f: the fast path
 *
 * Prints the canonical packet log to stdout and, at the end, "borrows N dropped M" to stderr.
 * tools/vbtest.sh runs it with PND_VTX_CHECK=1 (the driver compares the bytes at every draw's
 * address with the draw's own): four borrowing frames, no dropped draw, no misplaced data, the
 * same log with and without the thread. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../include/pinedra_gl.h"
#include "../src/dev.h"
int pnd_thread_start(int core);
void pnd_thread_stop(void);

#define GRID 180                        /* a grid of GRID x GRID vertices a draw */

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";
    int threaded = strchr(mode, 't') != NULL, fast = strchr(mode, 'f') != NULL;
    pnd_dev *dev = dev_open(1, 0);
    pnd_gl_config cfg = { 640, 480, 1, 1, 2, { 1.0, 1.0 }, stdout, NULL, 0, fast, 0, 0, 0, 0, 0 };
    pnd_gl_create(dev, &cfg);
    if (threaded && !pnd_thread_start(-1))
        return 2;
    static GLfloat v[GRID * GRID * 3];
    static GLubyte c[GRID * GRID * 4];
    static GLushort idx[(GRID - 1) * (GRID - 1) * 6];
    int ni = 0;
    for (int y = 0; y < GRID; y++)
        for (int x = 0; x < GRID; x++) {
            GLfloat *p = &v[(y * GRID + x) * 3];
            p[0] = -1.0f + 2.0f * (GLfloat)x / (GRID - 1), p[1] = -1.0f + 2.0f * (GLfloat)y / (GRID - 1), p[2] = 0.0f;
            GLubyte *q = &c[(y * GRID + x) * 4];
            q[0] = (GLubyte)(x * 255 / GRID), q[1] = (GLubyte)(y * 255 / GRID), q[2] = 128, q[3] = 255;
            if (x < GRID - 1 && y < GRID - 1) {
                GLushort a = (GLushort)(y * GRID + x);
                idx[ni++] = a, idx[ni++] = (GLushort)(a + 1), idx[ni++] = (GLushort)(a + GRID);
                idx[ni++] = (GLushort)(a + 1), idx[ni++] = (GLushort)(a + GRID + 1), idx[ni++] = (GLushort)(a + GRID);
            }
        }
    static GLubyte tex[64 * 64 * 4];
    for (int i = 0; i < 64 * 64; i++)
        tex[i * 4] = (GLubyte)i, tex[i * 4 + 1] = (GLubyte)(i >> 4), tex[i * 4 + 2] = 200, tex[i * 4 + 3] = 255;
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex);
    for (int f = 0; f < 4; f++) {
        glClearColor(0.0f, 0.0f, 0.1f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        /* immediate quads: about 5 MB of vertices (4 a quad, 32 bytes each) */
        glBegin(GL_QUADS);
        for (int i = 0; i < 40000; i++) {
            float x = -1.0f + (float)(i % 200) * 0.01f, y = -1.0f + (float)(i / 200) * 0.01f;
            glColor3f((float)(i % 7) / 7.0f, (float)f / 4.0f, 0.5f);
            glVertex2f(x, y), glVertex2f(x + 0.008f, y), glVertex2f(x + 0.008f, y + 0.008f), glVertex2f(x, y + 0.008f);
        }
        glEnd();
        /* the grid from indexed arrays: about 1.4 MB a draw on the fast path, which keeps it indexed,
         * six of them; the exact path takes it apart into 6 MB of triangles, one */
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_COLOR_ARRAY);
        glVertexPointer(3, GL_FLOAT, 0, v);
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, c);
        for (int k = 0; k < (fast ? 6 : 1); k++) {
            glPushMatrix();
            glTranslatef(0.01f * (float)k, 0.0f, 0.0f);
            glDrawElements(GL_TRIANGLES, ni, GL_UNSIGNED_SHORT, idx);
            glPopMatrix();
        }
        glDisableClientState(GL_COLOR_ARRAY);
        glDisableClientState(GL_VERTEX_ARRAY);
        /* a textured strip: 40-byte vertices of the second format */
        glEnable(GL_TEXTURE_2D);
        glBegin(GL_TRIANGLE_STRIP);
        for (int i = 0; i < 20000; i++) {
            glTexCoord2f((float)(i % 2), (float)i / 20000.0f);
            glVertex2f(-1.0f + (float)(i % 2) * 0.1f, -1.0f + (float)i / 10000.0f);
        }
        glEnd();
        glDisable(GL_TEXTURE_2D);
        pnd_gl_swap();
    }
    if (threaded)
        pnd_thread_stop();
    const pnd_gl_stats *s = pnd_gl_get_stats();
    fprintf(stderr, "borrows %u dropped %llu most %.2f MB\n", s->vtx_borrows, (unsigned long long)s->vtx_dropped,
            s->vtx_frame_max / 1048576.0);
    return 0;
}
