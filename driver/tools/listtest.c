/* listtest.c - Display lists and the OpenGL 1.0 calls 0.5.25 added, emulated: each scene drawn two
 * ways that must give the same packets. Writes the canonical packet log to stdout:
 *
 *     listtest SCENE [flags]    the scene's first way; with n its second way
 *                               t: with the driver thread     f: the fast vertex path
 *
 *     a   arrays (vertex, normal, texture coordinates; one glDrawArrays strip) drawn directly,
 *         n: compiled into a list whose arrays are overwritten and freed before it is called
 *     e   the same as glDrawElements with an index array, n: from a list
 *     c   a quad colored by glColor3f inside glBegin and a triangle by glColor4ub, after another
 *         current color, lighting off: directly, n: from a list (the list keeps the color calls)
 *     m   two lit quads in one glBegin, a glMaterialfv between them: exact path, n: the fast
 *         path (the material lights the vertices after it only; with f, both ways run the fast
 *         path's flag: listtest.sh compares "m" with "m n f")
 *     v   a flat Bezier patch of order 2 x 2 by glMap2f / glMapGrid2f / glEvalMesh2: n draws the
 *         same grid's quad strips by hand (positions, the patch's normal)
 *     x   a 1D texture: glTexImage1D (n) against glTexImage2D one texel high, both sampled
 *     i   immediate calls (a lit strip with colors, normals and texture coordinates set before
 *         its first vertex; a quad whose color changes between vertices) drawn directly, n:
 *         from a list (the strip compacted into an array record, the quad left as calls)
 *
 * tools/listtest.sh runs the pairs on both vertex paths, with and without the thread. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../include/pinedra_gl.h"
#include "../src/dev.h"
int pnd_thread_start(int core);
void pnd_thread_stop(void);

static const GLfloat proj[16] = { 1.785714f, 0, 0, 0, 0, 2.380952f, 0, 0, 0, 0, 1, 1, 0, 0, -1, 0 };
typedef struct { GLfloat p[3], n[3], s[2]; } vert;
#define NV 24

static vert *strip_data(void)
{
    vert *a = calloc(NV, sizeof *a);
    for (int i = 0; i < NV; i++) {
        a[i].p[0] = -0.8f + 0.07f * (GLfloat)(i / 2), a[i].p[1] = (i & 1) ? 0.3f : -0.3f, a[i].p[2] = 2.5f;
        a[i].n[0] = 0.1f * (GLfloat)(i % 3), a[i].n[2] = -1, a[i].s[0] = (GLfloat)i / NV, a[i].s[1] = (GLfloat)(i & 1);
    }
    return a;
}

static void set_arrays(const vert *a)
{
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glVertexPointer(3, GL_FLOAT, sizeof *a, &a[0].p);
    glNormalPointer(GL_FLOAT, sizeof *a, &a[0].n);
    glTexCoordPointer(2, GL_FLOAT, sizeof *a, &a[0].s);
}

static const GLushort idx[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 7, 8, 9, 10, 20, 21, 22, 23 };

static void colored(void)
{
    glBegin(GL_QUADS);
    glColor3f(0.0f, 0.0f, 0.15f);
    glVertex3f(-0.5f, -0.5f, 2.5f), glVertex3f(0.5f, -0.5f, 2.5f), glVertex3f(0.5f, 0.5f, 2.5f), glVertex3f(-0.5f, 0.5f, 2.5f);
    glEnd();
    glColor4ub(10, 200, 30, 255);
    glBegin(GL_TRIANGLES);
    glVertex3f(-0.9f, -0.9f, 2.5f), glVertex3f(-0.7f, -0.9f, 2.5f), glVertex3f(-0.9f, -0.7f, 2.5f);
    glEnd();
}

static void immediate(void)
{
    glBegin(GL_TRIANGLE_STRIP);
    glColor4ub(200, 100, 50, 255);
    glNormal3f(0.2f, 0.1f, -1.0f);
    glTexCoord2f(0.25f, 0.5f);
    for (int i = 0; i < 12; i++) {
        glColor3f(0.1f * (GLfloat)i, 0.5f, 1.0f - 0.05f * (GLfloat)i);
        glNormal3f(0.05f * (GLfloat)i, 0.1f, -1.0f);
        glTexCoord2f((GLfloat)i / 12.0f, (GLfloat)(i & 1));
        glVertex3f(-0.8f + 0.1f * (GLfloat)(i / 2), (i & 1) ? 0.3f : -0.3f, 2.5f);
    }
    glEnd();
    glBegin(GL_QUADS);
    glVertex3f(-0.4f, -0.8f, 2.5f);
    glColor3f(0.0f, 1.0f, 0.0f);                /* after a vertex: the span stays calls */
    glVertex3f(0.4f, -0.8f, 2.5f), glVertex3f(0.4f, -0.5f, 2.5f), glVertex3f(-0.4f, -0.5f, 2.5f);
    glEnd();
}

static void lit_quads(void)
{
    static const GLfloat red[4] = { 0.8f, 0.1f, 0.1f, 1 }, blue[4] = { 0.1f, 0.2f, 0.9f, 1 };
    glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, red);
    glBegin(GL_QUADS);
    glNormal3f(0, 0, -1);
    glVertex3f(-0.8f, -0.4f, 2.5f), glVertex3f(-0.1f, -0.4f, 2.5f), glVertex3f(-0.1f, 0.4f, 2.5f), glVertex3f(-0.8f, 0.4f, 2.5f);
    glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, blue);
    glVertex3f(0.1f, -0.4f, 2.5f), glVertex3f(0.8f, -0.4f, 2.5f), glVertex3f(0.8f, 0.4f, 2.5f), glVertex3f(0.1f, 0.4f, 2.5f);
    glEnd();
}

/* a flat patch: the plane z = 2.5 over [-0.5, 0.5]^2, order 2 in u and v (its corners) */
static const GLfloat patch[2][2][3] = { { { -0.5f, -0.5f, 2.5f }, { 0.5f, -0.5f, 2.5f } },
                                        { { -0.5f, 0.5f, 2.5f }, { 0.5f, 0.5f, 2.5f } } };
#define GRID 4

static void evaluated(void)
{
    glMap2f(GL_MAP2_VERTEX_3, 0, 1, 3, 2, 0, 1, 6, 2, &patch[0][0][0]);
    glEnable(GL_MAP2_VERTEX_3);
    glEnable(GL_AUTO_NORMAL);
    glMapGrid2f(GRID, 0, 1, GRID, 0, 1);
    glEvalMesh2(GL_FILL, 0, GRID, 0, GRID);
}

/* the same mesh by hand: quad strips row by row, the patch's normal dP/du x dP/dv = (0, 0, 1) */
static void by_hand(void)
{
    for (int j = 0; j < GRID; j++) {
        glBegin(GL_QUAD_STRIP);
        for (int i = 0; i <= GRID; i++)
            for (int k = 0; k < 2; k++) {
                GLfloat u = (GLfloat)i / GRID, v = (GLfloat)(j + k) / GRID;
                glNormal3f(0, 0, 1);
                glVertex3f(-0.5f + u, -0.5f + v, 2.5f);
            }
        glEnd();
    }
}

int main(int argc, char **argv)
{
    char scene = argc > 1 ? argv[1][0] : 'a';
    const char *fl = argc > 2 ? argv[2] : "";
    int nw = strchr(fl, 'n') != NULL, threaded = strchr(fl, 't') != NULL;
    pnd_dev *dev = dev_open(1, 0);
    pnd_gl_config cfg = { 320, 240, 1, 1, 2, { 1.0, 1.0 }, stdout, NULL, 0, strchr(fl, 'f') != NULL, 0, 0, 0, 0, 0 };
    pnd_gl_create(dev, &cfg);
    if (threaded && !pnd_thread_start(-1))
        return 2;
    GLuint list = 0;
    vert *a = strip_data();
    if (nw && (scene == 'a' || scene == 'e' || scene == 'c' || scene == 'i')) {
        list = glGenLists(1);
        glNewList(list, GL_COMPILE);
        if (scene == 'c')
            colored();
        else if (scene == 'i')
            immediate();
        else {
            set_arrays(a);
            if (scene == 'a')
                glDrawArrays(GL_TRIANGLE_STRIP, 0, NV);
            else
                glDrawElements(GL_TRIANGLE_STRIP, (GLsizei)(sizeof idx / sizeof idx[0]), GL_UNSIGNED_SHORT, idx);
            memset(a, 0xFF, NV * sizeof *a);
            free(a);
            a = strip_data();
            for (int i = 0; i < NV; i++)
                a[i].p[1] += 5.0f;          /* other arrays now: the list must hold its own */
        }
        glEndList();
    }
    glViewport(0, 0, 320, 240);
    glMatrixMode(GL_PROJECTION);
    glLoadMatrixf(proj);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    GLfloat pos[4] = { 0, 0, -1, 0 };
    glLightfv(GL_LIGHT0, GL_POSITION, pos);
    switch (scene) {
    case 'a':
    case 'e':
        glEnable(GL_LIGHTING), glEnable(GL_LIGHT0);
        if (list)
            glCallList(list);
        else {
            set_arrays(a);
            if (scene == 'a')
                glDrawArrays(GL_TRIANGLE_STRIP, 0, NV);
            else
                glDrawElements(GL_TRIANGLE_STRIP, (GLsizei)(sizeof idx / sizeof idx[0]), GL_UNSIGNED_SHORT, idx);
        }
        break;
    case 'c':
        glDisable(GL_LIGHTING);
        glColor3f(1.0f, 0.0f, 0.6f);
        if (list)
            glCallList(list);
        else
            colored();
        break;
    case 'm':
        glEnable(GL_LIGHTING), glEnable(GL_LIGHT0);
        lit_quads();
        break;
    case 'i':
        glEnable(GL_LIGHTING), glEnable(GL_LIGHT0);
        glColor3f(1.0f, 0.0f, 1.0f);
        if (list)
            glCallList(list);
        else
            immediate();
        /* the current values the calls left: a triangle with them */
        glBegin(GL_TRIANGLES);
        glVertex3f(0.5f, 0.5f, 2.5f), glVertex3f(0.7f, 0.5f, 2.5f), glVertex3f(0.5f, 0.7f, 2.5f);
        glEnd();
        break;
    case 'v':
        glEnable(GL_LIGHTING), glEnable(GL_LIGHT0);
        if (nw)
            evaluated();
        else
            by_hand();
        break;
    case 'x': {
        GLubyte px[16 * 4];
        for (int i = 0; i < 16; i++)
            px[4 * i] = (GLubyte)(i * 16), px[4 * i + 1] = (GLubyte)(255 - i * 16), px[4 * i + 2] = 40, px[4 * i + 3] = 255;
        GLuint t;
        glGenTextures(1, &t);
        if (nw) {
            glBindTexture(GL_TEXTURE_1D, t);
            glTexParameteri(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexImage1D(GL_TEXTURE_1D, 0, GL_RGBA, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
            glEnable(GL_TEXTURE_1D);
        } else {
            glBindTexture(GL_TEXTURE_2D, t);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
            glEnable(GL_TEXTURE_2D);
        }
        glBegin(GL_QUADS);
        glTexCoord2f(0, 0), glVertex3f(-0.5f, -0.5f, 2.5f);
        glTexCoord2f(1, 0), glVertex3f(0.5f, -0.5f, 2.5f);
        glTexCoord2f(1, 0), glVertex3f(0.5f, 0.5f, 2.5f);
        glTexCoord2f(0, 0), glVertex3f(-0.5f, 0.5f, 2.5f);
        glEnd();
        GLint b1 = -1, b2 = -1;
        glGetIntegerv(GL_TEXTURE_BINDING_1D, &b1);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &b2);
        if (b1 != (GLint)t || b2 != (GLint)t) {
            fprintf(stderr, "listtest: FAILED: bindings %d %d, not %u\n", b1, b2, t);
            return 1;
        }
        break;
    }
    default:
        fprintf(stderr, "listtest: no scene %c\n", scene);
        return 1;
    }
    /* selection draws nothing and answers no hits (not in m, whose two ways are two vertex paths:
     * the drawing under selection would differ between them) */
    if (scene != 'm') {
        glRenderMode(GL_SELECT);
        glInitNames();
        glPushName(1);
        by_hand();
        glPopName();
        if (glRenderMode(GL_RENDER) != 0) {
            fprintf(stderr, "listtest: FAILED: hits from selection\n");
            return 1;
        }
    }
    pnd_gl_swap();
    if (threaded)
        pnd_thread_stop();
    free(a);
    return 0;
}
