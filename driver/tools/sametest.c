/* sametest.c - Calls that change nothing and draws that reuse their arrays (shadow.c, "calls that
 * change nothing"; entry.c, record_draw's short record), emulated: what Descent 3 does before
 * every polygon (the viewport, both matrix modes, both matrices, the three array pointers, a draw
 * of a few vertices from one array whose contents change), with what must not be dropped mixed
 * in: another matrix, a matrix changed by another call, the viewport and the mode through
 * glPushAttrib, a list compiled, another count, another pointer, glPushClientAttrib, an indexed
 * draw. Then what a short record's kept plan (0.5.34) must not survive: two arrays taken in turn
 * with the same elements, more first and last elements than there are plans (some sharing one),
 * an array off and on again, another stride at the same pointer, a texture unit's array switched
 * on, arrays changed while the driver thread is stopped; the vertices change between the draws. Writes the canonical packet log to stdout:
 *
 *     sametest [t]        t: with the driver thread
 *
 * The log must be the same without the thread, with it, and with it and PND_SAME=0 (every call
 * recorded, every draw's record whole): tools/fbotest.sh compares the three. */
#include <stdio.h>
#include <string.h>
#include "../include/pinedra_gl.h"
#include "../src/dev.h"
int pnd_thread_start(int core);
void pnd_thread_stop(void);

typedef struct { GLfloat pos[3], col[4], uv[4]; } vtx;
static vtx va[8], vb[8];
static GLushort idx[6] = { 0, 1, 2, 0, 2, 3 };

static void fill(vtx *v, int n, int k)
{
    for (int i = 0; i < n; i++) {
        float a = 0.7f * (float)(i + k);
        v[i].pos[0] = 0.5f * (float)((i & 1) * 2 - 1) + 0.01f * (float)k, v[i].pos[1] = 0.5f * (float)((i >> 1 & 1) * 2 - 1);
        v[i].pos[2] = 2.0f + 0.1f * (float)(k % 7);
        v[i].col[0] = 0.5f + 0.5f * (float)(i & 1), v[i].col[1] = a - (float)(int)a, v[i].col[2] = 0.25f, v[i].col[3] = 0.5f;
        v[i].uv[0] = (float)(i & 1), v[i].uv[1] = (float)(i >> 1 & 1), v[i].uv[2] = 0, v[i].uv[3] = 1;
    }
}

static const GLfloat proj[16] = { 1.785714f, 0, 0, 0, 0, 2.380952f, 0, 0, 0, 0, 1, 1, 0, 0, -1, 0 };
static GLfloat mv[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
static const GLfloat texm[16] = { 0.5f, 0, 0, 0, 0, 0.5f, 0, 0, 0, 0, 1, 0, 0.25f, 0.25f, 0, 1 };

/* two draws of 0..n - 1, the vertices changed between them */
static void twice(int n)
{
    static int k;
    fill(va, n, 17 * ++k);
    glDrawArrays(GL_POLYGON, 0, n);
    fill(va, n, 17 * ++k + 5);
    glDrawArrays(GL_POLYGON, 0, n);
}

/* the engine's polygon: everything set anew, then the draw */
static void polygon(vtx *v, int n, int k)
{
    fill(v, n, k);
    glViewport(0, 0, 320, 240);
    glMatrixMode(GL_PROJECTION);
    glLoadMatrixf(proj);
    glMatrixMode(GL_MODELVIEW);
    glLoadMatrixf(mv);
    glVertexPointer(3, GL_FLOAT, sizeof *v, v->pos);
    glColorPointer(4, GL_FLOAT, sizeof *v, v->col);
    glClientActiveTexture(GL_TEXTURE0);
    glTexCoordPointer(4, GL_FLOAT, sizeof *v, v->uv);
    glClientActiveTexture(GL_TEXTURE1);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDrawArrays(GL_POLYGON, 0, n);
}

int main(int argc, char **argv)
{
    int threaded = argc > 1 && strchr(argv[1], 't');
    pnd_dev *dev = dev_open(1, 0);
    pnd_gl_config cfg = { 320, 240, 1, 1, 2, { 1.0, 1.0 }, stdout, NULL, 0, 1, 0, 0, 0, 0, 0 };
    pnd_gl_create(dev, &cfg);
    if (threaded && !pnd_thread_start(-1))
        return 2;
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glClientActiveTexture(GL_TEXTURE0);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    GLuint list = glGenLists(1);
    static GLubyte px[8 * 8 * 4];
    for (int i = 0; i < 8 * 8; i++)
        px[4 * i] = (GLubyte)(i * 37), px[4 * i + 1] = (GLubyte)(i * 11), px[4 * i + 2] = (GLubyte)(255 - 3 * i), px[4 * i + 3] = 255;
    GLuint tex;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    for (int f = 0; f < 6; f++) {
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        for (int k = 0; k < 12; k++) {
            int n = k % 5 == 4 ? 3 : 4;                 /* another count now and then */
            polygon(k % 6 == 5 ? vb : va, n, 10 * f + k);   /* ... and another array */
            if (k == 3) {
                mv[12] = 0.05f * (float)(f + 1);        /* another matrix: must arrive */
            } else if (k == 6) {
                /* the stack changed by other calls, the same matrix loaded after them: must arrive */
                glMatrixMode(GL_MODELVIEW);
                glTranslatef(0.3f, 0, 0);
                glPushMatrix();
                glScalef(0.5f, 0.5f, 1);
                glPopMatrix();
            } else if (k == 8) {
                /* the viewport and the mode put back by glPopAttrib: the same values are another's now */
                glPushAttrib(GL_VIEWPORT_BIT | GL_TRANSFORM_BIT);
                glViewport(10, 10, 100, 80);
                glMatrixMode(GL_TEXTURE);
                glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
                glPopAttrib();
                /* the values set inside are the ones before the pop: now they are new again */
                glViewport(10, 10, 100, 80);
                glMatrixMode(GL_TEXTURE);
                glLoadMatrixf(texm);
                glEnable(GL_TEXTURE_2D);
                glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
                glLoadIdentity();
                /* the same matrix into the other unit's stack, and back: each is a load of its own */
                glActiveTexture(GL_TEXTURE1);
                glLoadMatrixf(texm);
                glActiveTexture(GL_TEXTURE0);
                glLoadMatrixf(texm);
                glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
                glLoadIdentity();
                glActiveTexture(GL_TEXTURE1);
                glLoadIdentity();
                glActiveTexture(GL_TEXTURE0);
                glDisable(GL_TEXTURE_2D);
            } else if (k == 9) {
                /* a list: its calls belong into it, the same values or not */
                glNewList(list, f & 1 ? GL_COMPILE : GL_COMPILE_AND_EXECUTE);
                glViewport(0, 0, 320, 240);
                glMatrixMode(GL_MODELVIEW);
                glLoadMatrixf(mv);
                glTranslatef(-0.2f, 0.1f, 0);
                glEndList();
                glViewport(5, 5, 50, 50);               /* the list sets its own */
                glCallList(list);
                glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
            } else if (k == 10) {
                glPushClientAttrib(GL_CLIENT_VERTEX_ARRAY_BIT);
                glColorPointer(4, GL_FLOAT, sizeof *vb, vb->col);
                fill(vb, 4, 7 * f);
                glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
                glPopClientAttrib();
                glDrawArrays(GL_TRIANGLE_FAN, 0, 4);    /* the arrays of before the push */
            } else if (k == 7) {
                /* an array switched off between two draws, and one of another form: both arrive */
                glDisableClientState(GL_COLOR_ARRAY);
                glColor4f(0.2f, 0.9f, 0.4f, 1);
                glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
                glEnableClientState(GL_COLOR_ARRAY);
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
                glColorPointer(3, GL_FLOAT, sizeof *va, va->col);   /* without the alpha (0.5 in the array) */
                glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
                glDisable(GL_BLEND);
            } else if (k == 11) {
                glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
                glDrawArrays(GL_TRIANGLE_FAN, 1, 3);
            }
        }
        /* the plans (record_draw, 0.5.34) */
        if (f == 3) {                                   /* the arrays changed while the thread is off */
            glVertexPointer(3, GL_FLOAT, sizeof *va, va->pos);  /* a plan for these elements before */
            glColorPointer(4, GL_FLOAT, sizeof *va, va->col);
            twice(4);
            if (threaded)
                pnd_thread_stop();
            glVertexPointer(3, GL_FLOAT, sizeof *vb, vb->pos);
            glColorPointer(4, GL_FLOAT, sizeof *vb, vb->col);
            if (threaded && !pnd_thread_start(-1))
                return 2;
            twice(4);
        }
        for (int r = 0; r < 4; r++) {
            polygon(r & 1 ? vb : va, 4, 3 * f + r);     /* the other array, the same elements */
            polygon(r & 1 ? va : vb, 4, 5 * f + r);
        }
        polygon(va, 8, f);
        for (int r = 0; r < 40; r++) {                  /* 0..7 and 1..8 elements from several firsts */
            int first = (r * 3 + f) % 5, n = 2 + (r * 7 + f) % (7 - first);
            fill(va, 8, 11 * f + r);
            glDrawArrays(r % 3 ? GL_TRIANGLE_FAN : GL_POLYGON, first, n);
        }
        fill(va, 4, 13 * f);
        /* each change followed by two draws of the same elements: the first is recorded whole, the
         * second short, from a plan (one made before the change must not be taken) */
        glDisableClientState(GL_COLOR_ARRAY);           /* an array off: the same elements */
        twice(4);
        glEnableClientState(GL_COLOR_ARRAY);
        twice(4);
        glVertexPointer(3, GL_FLOAT, 16, va->pos);       /* another stride at the same pointer */
        twice(4);
        glVertexPointer(3, GL_FLOAT, sizeof *va, va->pos);
        twice(4);
        glClientActiveTexture(GL_TEXTURE1);              /* the second unit's array on */
        glTexCoordPointer(2, GL_FLOAT, sizeof *vb, vb->uv);
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        twice(4);
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        glClientActiveTexture(GL_TEXTURE0);
        twice(4);
        glPushClientAttrib(GL_CLIENT_VERTEX_ARRAY_BIT);  /* arrays changed and put back by the pop */
        glColorPointer(4, GL_FLOAT, sizeof *vb, vb->col);
        twice(4);
        glPopClientAttrib();
        twice(4);
        pnd_gl_swap();
    }
    if (threaded)
        pnd_thread_stop();
    return 0;
}
