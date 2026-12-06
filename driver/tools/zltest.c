/* zltest.c - Clears of the depth alone, held back and as depth layers (gl_draw.c, clear_defer and
 * zl_clear), emulated: a scene whose picture shows whether every clear did what it is for. Flat
 * rectangles at depths far apart; after each clear of the whole depth a rectangle that lies
 * behind what was drawn before and must show all the same, and rectangles in order among
 * themselves; a depth range of the application's inside a layer; a clear of a part (the scissor),
 * which stays a clear; register changes between a clear and the next draw (Descent 3's depth test
 * off and on); more clears than layers in the odd frames; two clears with nothing drawn after
 * them before the swap.
 *
 *     zltest [t][f] [FRAME DIR]      t: with the driver thread, f: the fast path;
 *                                    FRAME DIR: that frame captured into DIR (render_capture.py)
 *
 * Writes the canonical packet log to stdout. tools/zltest.sh renders the captures with the
 * model: the pictures with PND_CLEAR_TAIL=0 PND_ZLAYERS=0, with the defaults and with
 * PND_ZLAYERS=2 must be the same, the logs the same with and without the thread, and the defaults
 * must have fewer CLEAR packets (or nothing was tested). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../include/pinedra_gl.h"
#include "../src/dev.h"
int pnd_thread_start(int core);
void pnd_thread_stop(void);

/* a rectangle in normalized device coordinates at z (depth (z + 1) / 2), immediate mode */
static void quad(float x0, float y0, float x1, float y1, float z, float r, float g, float b)
{
    glColor3f(r, g, b);
    glBegin(GL_QUADS);
    glVertex3f(x0, y0, z), glVertex3f(x1, y0, z), glVertex3f(x1, y1, z), glVertex3f(x0, y1, z);
    glEnd();
}

/* the same from a vertex array */
static void quad_a(float x0, float y0, float x1, float y1, float z, float r, float g, float b)
{
    GLfloat v[12] = { x0, y0, z, x1, y0, z, x1, y1, z, x0, y1, z };
    static const GLushort idx[6] = { 0, 1, 2, 0, 2, 3 };
    glColor3f(r, g, b);
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(3, GL_FLOAT, 0, v);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    glDisableClientState(GL_VERTEX_ARRAY);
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
    glDepthFunc(GL_LEQUAL);
    for (int f = 0; f < 6; f++) {
        float d = 0.02f * (float)f;
        glClearColor(0.1f, 0.1f, 0.1f, 1);
        glClear(GL_DEPTH_BUFFER_BIT);                   /* Descent 3 opens its frames like this */
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glClear(GL_DEPTH_BUFFER_BIT);
        glEnable(GL_DEPTH_TEST);
        quad(-0.9f, -0.9f, 0.2f + d, 0.6f, -0.5f, 1, 0, 0);       /* A, near */
        quad_a(-0.5f, -0.5f, 0.8f, 0.9f, 0.5f, 0, 1, 0);           /* B, behind A */

        /* the world is done: everything from here in front of it, whatever its depth */
        glDepthMask(GL_TRUE);
        glClear(GL_DEPTH_BUFFER_BIT);
        glDisable(GL_DEPTH_TEST);
        glEnable(GL_DEPTH_TEST);
        quad(-0.7f, -0.2f, 0.5f, 0.3f + d, 0.9f, 0, 0, 1);         /* C, far: over A and B */
        quad_a(-0.3f, -0.8f, 0.1f, 0.8f, 0.0f, 1, 1, 0);           /* D, over C */
        quad(-0.6f, 0.0f, 0.6f, 0.2f, 0.6f, 0, 1, 1);              /* E, behind D, over C */
        glDepthRange(0.0, 0.3);
        quad_a(0.3f, -0.9f, 0.9f, -0.1f, 0.99f, 1, 0, 1);          /* G, the near part of the range: over E */
        glDepthRange(0.0, 1.0);
        quad(0.2f, -0.6f, 0.7f, 0.1f, -0.2f, 0.5f, 0.5f, 0.5f);    /* K, behind G, over the rest */

        /* a clear of a part to a depth of its own: what lies behind that depth stays hidden there */
        glEnable(GL_SCISSOR_TEST);
        glScissor(10, 10, 60, 40);
        glClearDepth(0.4);
        glClear(GL_DEPTH_BUFFER_BIT);
        glClearDepth(1.0);
        glDisable(GL_SCISSOR_TEST);
        quad(-1.0f, -1.0f, 0.0f, 0.0f, 0.2f, 0.3f, 0.3f, 0.9f);    /* M, depth 0.6: not where the part was cleared */
        quad_a(-0.9f, -0.9f, -0.5f, -0.5f, -0.6f, 0.9f, 0.3f, 0.3f);   /* N, depth 0.2: there too */

        /* a clear of a part: a far rectangle shows there and where nothing lay */
        glEnable(GL_SCISSOR_TEST);
        glScissor(90, 50, 50, 50);
        glClear(GL_DEPTH_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);
        glDepthFunc(GL_LESS);
        quad_a(-1.0f, -1.0f, 1.0f, 1.0f, 0.95f, 1, 1, 1);          /* H */
        glDepthFunc(GL_LEQUAL);

        if (f & 1) {
            /* two more: with the cockpit's clear more than two layers hold */
            glClear(GL_DEPTH_BUFFER_BIT);
            quad(-0.95f, 0.3f, -0.1f, 0.95f, 0.7f, 1, 0.5f, 0);    /* I, over everything */
            quad_a(-0.8f, 0.5f, 0.3f, 0.8f, 0.8f, 0, 0.5f, 1);     /* J, behind I */
            glClear(GL_DEPTH_BUFFER_BIT);
            quad(-0.2f, 0.4f, 0.6f, 0.7f, 0.85f, 0.5f, 0, 0.5f);   /* L, over I and J */
            /* a clear, a clear of a part behind it, nothing drawn between: both count */
            glClear(GL_DEPTH_BUFFER_BIT);
            glEnable(GL_SCISSOR_TEST);
            glScissor(0, 0, 30, 30);
            glClear(GL_DEPTH_BUFFER_BIT);
            glDisable(GL_SCISSOR_TEST);
            quad_a(-1.0f, -0.4f, 1.0f, -0.3f, 0.9f, 0.7f, 0.7f, 0.2f); /* O, a far stripe over everything */
        } else {
            /* a clear of a part to a near depth and the whole one right behind it: the second
             * takes the first's values away, so a rectangle behind that depth shows */
            glClear(GL_DEPTH_BUFFER_BIT);
            glEnable(GL_SCISSOR_TEST);
            glScissor(100, 0, 60, 40);
            glClearDepth(0.3);
            glClear(GL_DEPTH_BUFFER_BIT);
            glClearDepth(1.0);
            glDisable(GL_SCISSOR_TEST);
            glClear(GL_DEPTH_BUFFER_BIT);
            quad(0.1f, -1.0f, 1.0f, -0.5f, 0.3f, 0.2f, 0.6f, 0.6f);    /* P, depth 0.65 */
        }

        /* the cockpit's displays without the depth test, between two clears; then the frame's end
         * as Descent 3 has it: two clears, the depth test off and on between, nothing drawn */
        glClear(GL_DEPTH_BUFFER_BIT);
        glDisable(GL_DEPTH_TEST);
        quad(0.6f, 0.6f, 0.95f, 0.95f, 0.0f, 1, 1, 0.5f);
        glEnable(GL_DEPTH_TEST);
        glClear(GL_DEPTH_BUFFER_BIT);
        quad_a(0.5f, 0.5f, 0.8f, 0.8f, 0.9f, 0.2f, 0.8f, 0.2f);    /* over the display */
        glClear(GL_DEPTH_BUFFER_BIT);
        glDisable(GL_DEPTH_TEST);
        glEnable(GL_DEPTH_TEST);
        glClear(GL_DEPTH_BUFFER_BIT);
        glDisable(GL_DEPTH_TEST);
        pnd_gl_swap();
    }
    if (threaded)
        pnd_thread_stop();
    return 0;
}
