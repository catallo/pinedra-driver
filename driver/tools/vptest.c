/* vptest.c - Draws are cut to the viewport, clears go by the scissor alone (gl_state.c,
 * sync_scissor; SPEC D26), emulated: a letterbox viewport and a triangle that reaches far past
 * every edge of it, a clear with that viewport set, and both again with a scissor box.
 *
 *     vptest [t][f] [FRAME DIR]      t: with the driver thread, f: the fast path;
 *                                    FRAME DIR: that frame captured into DIR (render_capture.py)
 *
 * Writes the canonical packet log to stdout. tools/vptest.sh renders the capture with the model
 * and looks at the pixels. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../include/pinedra_gl.h"
#include "../src/dev.h"
int pnd_thread_start(int core);
void pnd_thread_stop(void);

static void tri(float r, float g, float b)
{
    GLfloat v[9] = { -9, -9, 0, 9, -9, 0, 0, 9, 0 };
    glColor3f(r, g, b);
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(3, GL_FLOAT, 0, v);
    glDrawArrays(GL_TRIANGLES, 0, 3);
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
    for (int f = 0; f < 3; f++) {
        glViewport(0, 0, 160, 120);
        glDisable(GL_SCISSOR_TEST);
        glClearColor(0, 0, 1, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glViewport(0, 30, 160, 60);                 /* a letterbox: the middle half */
        tri(1, 0, 0);                               /* hidden by the next clear but for nothing */
        glClearColor(0, 1, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);               /* the whole window, the viewport set or not */
        tri(1, 1, 0);                               /* the letterbox */
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, 40, 120);                   /* the left 40 columns, every row */
        glClearColor(1, 0, 1, 1);
        glClear(GL_COLOR_BUFFER_BIT);               /* the scissor's box whole */
        tri(1, 1, 1);                               /* the box within the letterbox */
        pnd_gl_swap();
    }
    if (threaded)
        pnd_thread_stop();
    return 0;
}
