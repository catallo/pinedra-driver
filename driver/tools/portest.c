/* portest.c - A window on end gets a 4:3 framebuffer of its height, itself unscaled in the middle
 * (gl_state.c, area_layout, 0.5.76), emulated: the window cleared, a triangle past all its edges,
 * the left ten columns cleared through a scissor; the program's viewport and scissor queries answer
 * in its own values.
 *
 *     portest [t][h] [FRAME DIR]     t: with the driver thread; h: 360 x 480 with half the lines
 *                                    (PND_240P: 640 x 240), else 120 x 160 (214 x 160);
 *                                    FRAME DIR: that frame captured into DIR (render_capture.py)
 *
 * Writes the canonical packet log to stdout; status 3 when a query answers otherwise. tools/portest.sh
 * renders the capture with the model and looks at the pixels. */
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
    int threaded = strchr(mode, 't') != NULL, half = strchr(mode, 'h') != NULL;
    int w = half ? 360 : 120, h = half ? 480 : 160;
    pnd_dev *dev = dev_open(1, 0);
    pnd_gl_config cfg = { w, h, 1, 1, 2, { 1.0, 1.0 }, stdout, NULL, 0, 0, 0, 0, half, 0, 0 };
    if (argc > 3)
        cfg.capture_frame = (unsigned)atoi(argv[2]), cfg.capture_dir = argv[3];
    pnd_gl_create(dev, &cfg);
    if (threaded && !pnd_thread_start(-1))
        return 2;
    int bad = 0;
    for (int f = 0; f < 3; f++) {
        glViewport(0, 0, w, h);
        glDisable(GL_SCISSOR_TEST);
        glClearColor(0, 0, 1, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        tri(1, 1, 0);                               /* the whole window, nothing beside it */
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, 10, h);                     /* the window's left ten columns */
        glClearColor(1, 0, 1, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        GLint vp[4], sc[4];
        glGetIntegerv(GL_VIEWPORT, vp);
        glGetIntegerv(GL_SCISSOR_BOX, sc);
        if (vp[0] != 0 || vp[1] != 0 || vp[2] != w || vp[3] != h || sc[0] != 0 || sc[1] != 0 || sc[2] != 10 || sc[3] != h) {
            fprintf(stderr, "portest: the queries answer viewport %d %d %d %d, scissor %d %d %d %d\n", vp[0], vp[1], vp[2],
                    vp[3], sc[0], sc[1], sc[2], sc[3]);
            bad = 1;
        }
        pnd_gl_swap();
    }
    if (threaded)
        pnd_thread_stop();
    return bad ? 3 : 0;
}
