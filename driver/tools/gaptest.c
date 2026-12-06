/* gaptest.c - The calls of the library's front (src/front.c, src/buffer.c; entry.c, "buffer
 * objects under the arrays") and glListBase, emulated: every one of them, and beside each the
 * same thing said with the calls the driver had before. Writes the canonical packet log to stdout:
 *
 *     gaptest [flags]     n: the new calls (without: the old ones, the reference)
 *                         t: with the driver thread        f: the fast vertex path
 *
 * The log must be the same with and without n, on both vertex paths, with the thread, and with
 * the thread and PND_SAME=0: tools/gaptest.sh compares them. What a call answers (the queries, the
 * buffers' own state) is checked here; a wrong answer is a line on stderr and status 1.
 *
 * The conversions are written out here a second time, from OpenGL 1.5's table 2.9 (an unsigned
 * integer c of b bits as a color or normal is c / (2^b - 1), a signed one (2c + 1) / (2^b - 1)):
 * the check is that each function takes the rule of its type. */
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "../include/pinedra_gl.h"
#include "../src/dev.h"
int pnd_thread_start(int core);
void pnd_thread_stop(void);

static int nw, bad;

#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "gaptest: FAILED: " __VA_ARGS__); fputc('\n', stderr); bad = 1; } } while (0)

#define NB(c) ((2.0 * (c) + 1.0) / 255.0)
#define NS(c) ((2.0 * (c) + 1.0) / 65535.0)
#define NI(c) ((2.0 * (c) + 1.0) / 4294967295.0)
#define NUS(c) ((c) / 65535.0)
#define NUI(c) ((c) / 4294967295.0)

static const GLfloat proj[16] = { 1.785714f, 0, 0, 0, 0, 2.380952f, 0, 0, 0, 0, 1, 1, 0, 0, -1, 0 };

/* the k-th vertex of a part: triangles in rows */
static int vk;
static void pos(GLfloat *x, GLfloat *y)
{
    int t = vk / 3, c = vk % 3;
    *x = 0.22f * (GLfloat)(t % 10 - 5) + (c == 1 ? 0.16f : 0), *y = 0.3f * (GLfloat)(t / 10 % 5 - 2) + (c == 2 ? 0.2f : 0);
    vk++;
}
static void V(void)
{
    GLfloat x, y;
    pos(&x, &y);
    glVertex3f(x, y, 2.5f);
}
/* to a whole triangle */
static void fill(void)
{
    while (vk % 3)
        V();
}

static GLuint tex8, tex3;

static void frame_start(void)
{
    glViewport(0, 0, 320, 240);
    glMatrixMode(GL_PROJECTION);
    glLoadMatrixf(proj);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    vk = 0;
}

/* ------------------------------------------------------- colors, normals, coordinates */

/* one vertex: its attribute by the new call or by the old one */
#define ONE(new_, old_) do { if (nw) { new_; } else { old_; } V(); } while (0)

#define C3(S, T, N, r, g, b) do { \
    ONE(glColor3##S((T)(r), (T)(g), (T)(b)), glColor4d(N((T)(r)), N((T)(g)), N((T)(b)), 1.0)); \
    const T v_[3] = { (T)(g), (T)(b), (T)(r) }; \
    ONE(glColor3##S##v(v_), glColor4d(N(v_[0]), N(v_[1]), N(v_[2]), 1.0)); } while (0)
#define C4(S, T, N, r, g, b, a) do { \
    ONE(glColor4##S((T)(r), (T)(g), (T)(b), (T)(a)), glColor4d(N((T)(r)), N((T)(g)), N((T)(b)), N((T)(a)))); \
    const T v_[4] = { (T)(b), (T)(r), (T)(g), (T)(a) }; \
    ONE(glColor4##S##v(v_), glColor4d(N(v_[0]), N(v_[1]), N(v_[2]), N(v_[3]))); } while (0)

static void part_colors(void)
{
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBegin(GL_TRIANGLES);
    C3(b, GLbyte, NB, 100, 20, 50);
    /* 64 and 4210752: where the rule's "+ 1" decides which byte the color becomes */
    C3(s, GLshort, NS, 30000, 64, 12345);
    C3(i, GLint, NI, 2000000000, 4210752, 123456789);
    C3(us, GLushort, NUS, 65535, 1000, 40000);
    C3(ui, GLuint, NUI, 4000000000u, 7u, 2000000000u);
    C4(b, GLbyte, NB, 127, 3, 64, 90);
    C4(s, GLshort, NS, 32767, 77, 16000, 20000);
    C4(i, GLint, NI, 2147483647, 99, 1000000000, 1500000000);
    C4(us, GLushort, NUS, 60000, 20000, 123, 30000);
    C4(ui, GLuint, NUI, 4294967295u, 1u, 3000000000u, 2500000000u);
    fill();
    glEnd();
    glDisable(GL_BLEND);
}

#define N3(S, T, N, x, y, z) do { \
    ONE(glNormal3##S((T)(x), (T)(y), (T)(z)), glNormal3d(N((T)(x)), N((T)(y)), N((T)(z)))); \
    const T v_[3] = { (T)(y), (T)(x), (T)(z) }; \
    ONE(glNormal3##S##v(v_), glNormal3d(N(v_[0]), N(v_[1]), N(v_[2]))); } while (0)

static void lights_on(void)
{
    static const GLfloat lp[4] = { 0.3f, 0.4f, -1, 0 }, ld[4] = { 0.9f, 0.8f, 0.7f, 1 };
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glLightfv(GL_LIGHT0, GL_POSITION, lp);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, ld);
}

static void part_normals(void)
{
    lights_on();
    glBegin(GL_TRIANGLES);
    N3(b, GLbyte, NB, 20, -40, -110);
    N3(s, GLshort, NS, -9000, 3000, -30000);
    N3(i, GLint, NI, 300000000, 500000000, -2000000000);
    fill();
    glEnd();
    glDisable(GL_LIGHTING);
}

/* texture coordinates: one and two are glTexCoord2d's (t 0), three and four the float calls */
#define T1(S, T, s) do { \
    ONE(glTexCoord1##S((T)(s)), glTexCoord2d((T)(s), 0.0)); \
    const T v_[1] = { (T)(s) + 1 }; \
    ONE(glTexCoord1##S##v(v_), glTexCoord2d(v_[0], 0.0)); } while (0)
#define T3(S, T, s, t, r) \
    ONE(glTexCoord3##S((T)(s), (T)(t), (T)(r)), glTexCoord3f((GLfloat)(T)(s), (GLfloat)(T)(t), (GLfloat)(T)(r)))
#define T3V(S, T, s, t, r) do { \
    const T v_[3] = { (T)(s), (T)(t), (T)(r) }; \
    ONE(glTexCoord3##S##v(v_), glTexCoord3f((GLfloat)v_[0], (GLfloat)v_[1], (GLfloat)v_[2])); } while (0)
#define T4(S, T, s, t, r, q) do { \
    ONE(glTexCoord4##S((T)(s), (T)(t), (T)(r), (T)(q)), \
        glTexCoord4f((GLfloat)(T)(s), (GLfloat)(T)(t), (GLfloat)(T)(r), (GLfloat)(T)(q))); \
    const T v_[4] = { (T)(t), (T)(s), (T)(r), (T)(q) }; \
    ONE(glTexCoord4##S##v(v_), glTexCoord4f((GLfloat)v_[0], (GLfloat)v_[1], (GLfloat)v_[2], (GLfloat)v_[3])); } while (0)

/* the third coordinate counts: the texture matrix adds it to the first two */
static const GLfloat r_in[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0.5f, 0.25f, 1, 0, 0, 0, 0, 1 };

static void part_texcoords(void)
{
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex8);
    glMatrixMode(GL_TEXTURE);
    glLoadMatrixf(r_in);
    glMatrixMode(GL_MODELVIEW);
    glColor4f(1, 1, 1, 1);
    glBegin(GL_TRIANGLES);
    T1(d, GLdouble, 0.25);
    T1(f, GLfloat, 0.5f);
    T1(i, GLint, 1);
    T1(s, GLshort, 2);
    {
        static const GLint iv[2] = { 1, 2 };
        static const GLshort sv[2] = { 3, 1 };
        ONE(glTexCoord2iv(iv), glTexCoord2d(1, 2));
        ONE(glTexCoord2s(2, 1), glTexCoord2d(2, 1));
        ONE(glTexCoord2sv(sv), glTexCoord2d(3, 1));
    }
    T3(d, GLdouble, 0.3, 0.6, 0.1); T3V(d, GLdouble, 0.7, 0.2, 0.4);
    T3V(f, GLfloat, 0.1f, 0.9f, 0.5f);
    T3(i, GLint, 1, 0, 2); T3V(i, GLint, 0, 1, 3);
    T3(s, GLshort, 2, 1, 0); T3V(s, GLshort, 1, 3, 1);
    T4(d, GLdouble, 0.5, 1.5, 0.0, 2.0);
    T4(i, GLint, 1, 2, 0, 2);
    T4(s, GLshort, 3, 1, 0, 4);
    fill();
    glEnd();
    glMatrixMode(GL_TEXTURE);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glDisable(GL_TEXTURE_2D);
}

/* a unit's coordinates, with the extension's names too */
#define M1(S, T, A, u, s) do { \
    ONE(glMultiTexCoord1##S##A(u, (T)(s)), glMultiTexCoord2f(u, (GLfloat)(T)(s), 0.0f)); \
    const T v_[1] = { (T)(s) + 1 }; \
    ONE(glMultiTexCoord1##S##v##A(u, v_), glMultiTexCoord2f(u, (GLfloat)v_[0], 0.0f)); } while (0)
#define M2(S, T, A, u, s, t) do { \
    ONE(glMultiTexCoord2##S##A(u, (T)(s), (T)(t)), glMultiTexCoord2f(u, (GLfloat)(T)(s), (GLfloat)(T)(t))); \
    const T v_[2] = { (T)(t), (T)(s) }; \
    ONE(glMultiTexCoord2##S##v##A(u, v_), glMultiTexCoord2f(u, (GLfloat)v_[0], (GLfloat)v_[1])); } while (0)
#define M3(S, T, A, u, s, t, r) do { \
    ONE(glMultiTexCoord3##S##A(u, (T)(s), (T)(t), (T)(r)), \
        glMultiTexCoord4f(u, (GLfloat)(T)(s), (GLfloat)(T)(t), (GLfloat)(T)(r), 1.0f)); \
    const T v_[3] = { (T)(t), (T)(s), (T)(r) }; \
    ONE(glMultiTexCoord3##S##v##A(u, v_), glMultiTexCoord4f(u, (GLfloat)v_[0], (GLfloat)v_[1], (GLfloat)v_[2], 1.0f)); } while (0)
#define M4(S, T, A, u, s, t, r, q) do { \
    ONE(glMultiTexCoord4##S##A(u, (T)(s), (T)(t), (T)(r), (T)(q)), \
        glMultiTexCoord4f(u, (GLfloat)(T)(s), (GLfloat)(T)(t), (GLfloat)(T)(r), (GLfloat)(T)(q))); \
    const T v_[4] = { (T)(t), (T)(s), (T)(r), (T)(q) }; \
    ONE(glMultiTexCoord4##S##v##A(u, v_), \
        glMultiTexCoord4f(u, (GLfloat)v_[0], (GLfloat)v_[1], (GLfloat)v_[2], (GLfloat)v_[3])); } while (0)
#define MALL(A, u0, u1) do { \
    M1(d, GLdouble, A, u0, 0.25); M1(f, GLfloat, A, u1, 0.5f); M1(i, GLint, A, u0, 1); M1(s, GLshort, A, u1, 2); \
    M2(d, GLdouble, A, u1, 0.3, 0.8); M2(i, GLint, A, u0, 1, 2); M2(s, GLshort, A, u1, 2, 1); \
    M3(d, GLdouble, A, u0, 0.2, 0.4, 0.6); M3(f, GLfloat, A, u1, 0.9f, 0.1f, 0.3f); M3(i, GLint, A, u0, 1, 0, 2); \
    M3(s, GLshort, A, u1, 0, 2, 1); \
    M4(d, GLdouble, A, u1, 0.5, 1.5, 0.0, 2.0); M4(i, GLint, A, u0, 1, 2, 0, 2); M4(s, GLshort, A, u1, 3, 1, 0, 4); } while (0)

static void part_multitexcoords(void)
{
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex8);
    glMatrixMode(GL_TEXTURE);
    glLoadMatrixf(r_in);
    glActiveTexture(GL_TEXTURE1);
    glLoadMatrixf(r_in);
    glMatrixMode(GL_MODELVIEW);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex3);
    glColor4f(1, 1, 1, 1);
    glBegin(GL_TRIANGLES);
    MALL(, GL_TEXTURE0, GL_TEXTURE1);
    MALL(ARB, GL_TEXTURE1, GL_TEXTURE0);
    fill();
    glEnd();
    glMatrixMode(GL_TEXTURE);
    glLoadIdentity();
    glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glDisable(GL_TEXTURE_2D);
}

static void part_vertices(void)
{
    static const GLdouble dv[4] = { -0.5, 0.25, 5.0, 2.0 };
    static const GLint iv[4] = { 1, -1, 6, 2 };
    static const GLshort sv[4] = { -1, 1, 5, 2 };
    glColor4f(0.3f, 0.9f, 0.5f, 1);
    glBegin(GL_TRIANGLES);
    if (nw) glVertex4dv(dv); else glVertex4d(dv[0], dv[1], dv[2], dv[3]);
    if (nw) glVertex4i(1, 1, 6, 2); else glVertex4d(1, 1, 6, 2);
    if (nw) glVertex4iv(iv); else glVertex4d(iv[0], iv[1], iv[2], iv[3]);
    if (nw) glVertex4s(-2, -1, 5, 2); else glVertex4d(-2, -1, 5, 2);
    if (nw) glVertex4sv(sv); else glVertex4d(sv[0], sv[1], sv[2], sv[3]);
    glVertex4d(0.0, 0.5, 5.0, 2.0);
    glEnd();
}

static void part_rects(void)
{
    static const GLdouble d1[2] = { -6.5, 1.25 }, d2[2] = { -5.0, 2.5 };
    static const GLfloat f1[2] = { -4.5f, 1.25f }, f2[2] = { -3.0f, 2.5f };
    static const GLint i1[2] = { -2, 1 }, i2[2] = { -1, 3 };
    static const GLshort s1[2] = { 3, 1 }, s2[2] = { 5, 2 };
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(-10, 10, -10, 10, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glColor4f(0.8f, 0.4f, 0.1f, 1);
    if (nw) glRectd(-9.5, 1.25, -7.0, 2.75); else glRectf(-9.5f, 1.25f, -7.0f, 2.75f);
    if (nw) glRectdv(d1, d2); else glRectf((GLfloat)d1[0], (GLfloat)d1[1], (GLfloat)d2[0], (GLfloat)d2[1]);
    if (nw) glRectfv(f1, f2); else glRectf(f1[0], f1[1], f2[0], f2[1]);
    if (nw) glRectiv(i1, i2); else glRectf((GLfloat)i1[0], (GLfloat)i1[1], (GLfloat)i2[0], (GLfloat)i2[1]);
    if (nw) glRects(0, 1, 2, 4); else glRectf(0, 1, 2, 4);
    if (nw) glRectsv(s1, s2); else glRectf(s1[0], s1[1], s2[0], s2[1]);
    glMatrixMode(GL_PROJECTION);
    glLoadMatrixf(proj);
    glMatrixMode(GL_MODELVIEW);
}

/* ------------------------------------------------------- lights and materials in integers */

/* Lit from behind it, where OpenGL's viewer of the highlights is too (towards +z of every
 * vertex): normals that way give a highlight, and the shininess is seen. */
static void lit_triangle(void)
{
    glBegin(GL_TRIANGLES);
    glNormal3f(0.1f, 0.2f, 1);
    V();
    glNormal3f(-0.3f, 0.1f, 1);
    V();
    glNormal3f(0.2f, -0.4f, 1);
    V();
    glEnd();
}

static void part_lights(void)
{
    static const GLint dif[4] = { 2000000000, 1000000000, 500000000, 2147483647 }, lpos[4] = { 1, 2, 10, 1 };
    static const GLint sdir[3] = { 0, 0, -1 }, cut[1] = { 60 }, amb[4] = { 400000000, 300000000, 200000000, 2147483647 };
    static const GLint two[1] = { 1 }, spec[4] = { 1500000000, 1500000000, 900000000, 2147483647 }, shin[1] = { 30 };
    static const GLfloat white[4] = { 1, 1, 1, 1 };
    GLfloat f[4];
    glEnable(GL_LIGHTING);
    glEnable((GL_LIGHT0 + 1));
    glLightfv(GL_LIGHT0 + 1, GL_SPECULAR, white);       /* a highlight: the shininess is seen */
    if (nw) {
        glLightiv((GL_LIGHT0 + 1), GL_DIFFUSE, dif);
        glLightiv((GL_LIGHT0 + 1), GL_POSITION, lpos);
        glLightiv((GL_LIGHT0 + 1), GL_SPOT_DIRECTION, sdir);
        glLightiv((GL_LIGHT0 + 1), GL_SPOT_CUTOFF, cut);
        glLightModeliv(GL_LIGHT_MODEL_AMBIENT, amb);
        glLightModeliv(GL_LIGHT_MODEL_TWO_SIDE, two);
        glMateriali(GL_FRONT, GL_SHININESS, 20);
        glMaterialiv(GL_FRONT_AND_BACK, GL_SPECULAR, spec);
    } else {
        for (int i = 0; i < 4; i++)
            f[i] = (GLfloat)NI(dif[i]);
        glLightfv((GL_LIGHT0 + 1), GL_DIFFUSE, f);
        for (int i = 0; i < 4; i++)
            f[i] = (GLfloat)lpos[i];
        glLightfv((GL_LIGHT0 + 1), GL_POSITION, f);
        for (int i = 0; i < 3; i++)
            f[i] = (GLfloat)sdir[i];
        glLightfv((GL_LIGHT0 + 1), GL_SPOT_DIRECTION, f);
        f[0] = 60;
        glLightfv((GL_LIGHT0 + 1), GL_SPOT_CUTOFF, f);
        for (int i = 0; i < 4; i++)
            f[i] = (GLfloat)NI(amb[i]);
        glLightModelfv(GL_LIGHT_MODEL_AMBIENT, f);
        f[0] = 1;
        glLightModelfv(GL_LIGHT_MODEL_TWO_SIDE, f);
        glMaterialf(GL_FRONT, GL_SHININESS, 20);
        for (int i = 0; i < 4; i++)
            f[i] = (GLfloat)NI(spec[i]);
        glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, f);
    }
    lit_triangle();
    if (nw)
        glMaterialiv(GL_FRONT, GL_SHININESS, shin);
    else
        glMaterialf(GL_FRONT, GL_SHININESS, 30);
    lit_triangle();
    if (nw) {
        GLint iv[4] = { 0 };
        glGetMaterialiv(GL_FRONT, GL_SHININESS, iv);
        CHECK(iv[0] == 30, "glGetMaterialiv: the shininess is %d, not 30", iv[0]);
        glGetMaterialiv(GL_BACK, GL_SPECULAR, iv);
        for (int i = 0; i < 4; i++)
            CHECK(iv[i] - spec[i] < 512 && spec[i] - iv[i] < 512, "glGetMaterialiv: specular %d is %d, not %d", i, iv[i], spec[i]);
    }
    f[0] = f[1] = f[2] = 0.2f, f[3] = 1;
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, f);
    f[0] = 0;
    glLightModelfv(GL_LIGHT_MODEL_TWO_SIDE, f);
    glDisable((GL_LIGHT0 + 1));
    glDisable(GL_LIGHTING);
}

/* ------------------------------------------------------- matrices by rows, point parameters, pixel store */

static void plain_triangle(void)
{
    glBegin(GL_TRIANGLES);
    V(), V(), V();
    glEnd();
}

static void part_matrices(void)
{
    /* m by columns (as glLoadMatrix takes it), r the same by rows */
    static const GLdouble m[16] = { 0.9, 0.1, 0, 0, -0.1, 0.9, 0, 0, 0, 0, 1, 0, 0.05, -0.02, 0.1, 1 };
    static const GLfloat mf[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0.1f, 0.2f, 1, 0, -0.03f, 0.04f, 0, 1 };
    GLdouble r[16];
    GLfloat rf[16];
    for (int i = 0; i < 16; i++)
        r[i] = m[4 * (i & 3) + (i >> 2)], rf[i] = mf[4 * (i & 3) + (i >> 2)];
    glColor4f(0.2f, 0.6f, 1, 1);
    glPushMatrix();
    if (nw) glLoadTransposeMatrixd(r); else glLoadMatrixd(m);
    plain_triangle();
    if (nw) glMultTransposeMatrixf(rf); else glMultMatrixf(mf);
    plain_triangle();
    if (nw) glMultTransposeMatrixd(r); else glMultMatrixd(m);
    plain_triangle();
    glPopMatrix();
}

static void part_points(void)
{
    static const GLint att[3] = { 1, 0, 1 };
    static const GLfloat attf[3] = { 1, 0, 1 }, one[3] = { 1, 0, 0 };
    glPointSize(6);
    if (nw) {
        glPointParameteri(GL_POINT_SIZE_MIN, 2);
        glPointParameteriv(GL_POINT_DISTANCE_ATTENUATION, att);
    } else {
        glPointParameterf(GL_POINT_SIZE_MIN, 2);
        glPointParameterfv(GL_POINT_DISTANCE_ATTENUATION, attf);
    }
    glBegin(GL_POINTS);
    V(), V(), V();
    glEnd();
    glPointParameterf(GL_POINT_SIZE_MIN, 0);
    glPointParameterfv(GL_POINT_DISTANCE_ATTENUATION, one);
    glPointSize(1);
}

/* a texture of rows of 9 bytes: with the alignment of 1 its rows are where they are in px */
static void part_pixel_store(void)
{
    static GLubyte px[3 * 9];
    for (int i = 0; i < 27; i++)
        px[i] = (GLubyte)(40 + 8 * i);
    if (nw) glPixelStoref(GL_UNPACK_ALIGNMENT, 1.0f); else glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glBindTexture(GL_TEXTURE_2D, tex3);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 3, 3, 0, GL_RGB, GL_UNSIGNED_BYTE, px);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glEnable(GL_TEXTURE_2D);
    glColor4f(1, 1, 1, 1);
    glBegin(GL_TRIANGLES);
    glTexCoord2f(0, 0);
    V();
    glTexCoord2f(1, 0);
    V();
    glTexCoord2f(0, 1);
    V();
    glEnd();
    glDisable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex8);
}

/* ------------------------------------------------------- glListBase */

static void list_base_is(GLuint want, const char *where)
{
    GLint b = -1;
    glGetIntegerv(GL_LIST_BASE, &b);
    CHECK((GLuint)b == want, "GL_LIST_BASE is %d, not %u (%s)", b, want, where);
}

/* the color the list called last left (list i: 1 in component i): with the driver thread the
 * answer of the shadow of the state, which follows the lists by itself */
static void color_is(int i, const char *where)
{
    GLfloat c[4] = { -1, -1, -1, -1 };
    glGetFloatv(GL_CURRENT_COLOR, c);
    CHECK(c[0] == (i == 0) && c[1] == (i == 1) && c[2] == (i == 2), "the current color is %g %g %g, not list %d's (%s)",
          c[0], c[1], c[2], i, where);
}

static void part_lists(GLuint base, GLuint la, GLuint lb, GLuint lc)
{
    static const GLubyte all[3] = { 0, 1, 2 }, zero[1] = { 0 };
    static const GLushort two[2] = { 2, 0 };
    static const GLuint first[1] = { 0 };
    /* a text: the base, and its characters as the names */
    if (nw) {
        glListBase(base);
        glCallLists(3, GL_UNSIGNED_BYTE, all);
        list_base_is(base, "set");
    } else
        for (GLuint i = 0; i < 3; i++)
            glCallList(base + i);
    color_is(2, "three lists by their names");
    /* compiled: the base is the list's too */
    glNewList(la, GL_COMPILE);
    if (nw) {
        glListBase(base);
        glCallLists(2, GL_UNSIGNED_SHORT, two);
    } else {
        glCallList(base + 2);
        glCallList(base);
    }
    glEndList();
    if (nw)
        glListBase(0);
    glCallList(la);
    color_is(0, "a list that calls two");
    if (nw)
        list_base_is(base, "set by a list");
    /* names compiled without a base take the one of the moment they are called at */
    glNewList(lb, GL_COMPILE);
    if (nw)
        glCallLists(1, GL_UNSIGNED_INT, first);
    glEndList();
    if (nw) {
        glListBase(base + 2);
        glCallList(lb);
        glListBase(base + 1);
        glCallList(lb);
    } else {
        glCallList(base + 2);
        glCallList(base + 1);
    }
    color_is(1, "names compiled without a base");
    /* compiled and carried out: now with this base, later with another */
    if (nw) {
        glListBase(base + 2);
        glNewList(lc, GL_COMPILE_AND_EXECUTE);
        glCallLists(1, GL_UNSIGNED_BYTE, zero);
        glEndList();
        glListBase(base);
        glCallList(lc);
    } else {
        glCallList(base + 2);
        glCallList(base);
    }
    color_is(0, "compiled and carried out");
    /* the attribute stack's GL_LIST_BIT */
    if (nw) {
        glPushAttrib(GL_LIST_BIT);
        glListBase(base + 1);
        glCallLists(1, GL_UNSIGNED_BYTE, zero);
        glPopAttrib();
        list_base_is(base, "after glPopAttrib");
        glCallLists(1, GL_UNSIGNED_BYTE, zero);
        glListBase(0);
    } else {
        glPushAttrib(GL_LIST_BIT);      /* the pair ends a batch of vertices, with any bits */
        glCallList(base + 1);
        glPopAttrib();
        glCallList(base);
    }
}

/* ------------------------------------------------------- buffer objects */

typedef struct { GLfloat pos[3], col[4], uv[2]; } vtx;
static vtx va[8], va2[8], va3[8], vmix[8], big[16];
static GLfloat cols[8][4];
static const GLushort idx16[12] = { 0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7 };
static const GLuint idx32[6] = { 4, 5, 6, 4, 6, 7 };
static const GLubyte idx8[6] = { 0, 1, 2, 0, 2, 3 };

static void quads(vtx *v, int n, int k)
{
    for (int i = 0; i < n; i++) {
        int q = i / 4, c = i % 4;
        v[i].pos[0] = -1.0f + 0.5f * (GLfloat)((q + k) % 4) + (c == 1 || c == 2 ? 0.4f : 0);
        v[i].pos[1] = -0.6f + 0.3f * (GLfloat)((q + k / 4) % 4) + (c >= 2 ? 0.25f : 0);
        v[i].pos[2] = 3.0f + 0.05f * (GLfloat)k;
        v[i].col[0] = 0.25f * (GLfloat)(c + 1), v[i].col[1] = 0.1f * (GLfloat)(k % 10), v[i].col[2] = 0.5f, v[i].col[3] = 1;
        v[i].uv[0] = (GLfloat)(c == 1 || c == 2), v[i].uv[1] = (GLfloat)(c >= 2);
    }
}

/* the reference's arrays: the program's own memory */
static void own(const vtx *v)
{
    glVertexPointer(3, GL_FLOAT, sizeof *v, v->pos);
    glColorPointer(4, GL_FLOAT, sizeof *v, v->col);
    glTexCoordPointer(2, GL_FLOAT, sizeof *v, v->uv);
}

/* the new calls' arrays: offsets into the buffer bound to GL_ARRAY_BUFFER */
static void offsets(void)
{
    glVertexPointer(3, GL_FLOAT, sizeof(vtx), (const GLvoid *)offsetof(vtx, pos));
    glColorPointer(4, GL_FLOAT, sizeof(vtx), (const GLvoid *)offsetof(vtx, col));
    glTexCoordPointer(2, GL_FLOAT, sizeof(vtx), (const GLvoid *)offsetof(vtx, uv));
}

static void part_buffers(void)
{
    GLuint vb = 0, ib = 0, vb2 = 0;
    GLint q[4];
    quads(va, 8, 0), quads(va2, 8, 3), quads(va3, 8, 6), quads(big, 16, 9);
    memcpy(vmix, va, sizeof va);
    memcpy(vmix + 4, va2 + 4, 4 * sizeof(vtx));
    for (int i = 0; i < 8; i++)
        cols[i][0] = 1, cols[i][1] = 0.125f * (GLfloat)i, cols[i][2] = 0, cols[i][3] = 1;
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex8);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);

    /* a: the arrays in a buffer, a draw */
    if (nw) {
        glGenBuffers(1, &vb);
        glGenBuffers(1, &ib);
        CHECK(vb && ib && vb != ib, "glGenBuffers gave %u and %u", vb, ib);
        CHECK(!glIsBuffer(vb), "a name glGenBuffers gave is a buffer before it is bound");
        glBindBuffer(GL_ARRAY_BUFFER, vb);
        CHECK(glIsBuffer(vb), "a bound name is no buffer");
        glBufferData(GL_ARRAY_BUFFER, sizeof va, va, GL_STATIC_DRAW);
        offsets();
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, q);
        CHECK((GLuint)q[0] == vb, "GL_ARRAY_BUFFER_BINDING is %d, not %u", q[0], vb);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glGetIntegerv(GL_VERTEX_ARRAY_BUFFER_BINDING, q);
        glGetIntegerv(GL_TEXTURE_COORD_ARRAY_BUFFER_BINDING, q + 1);
        glGetIntegerv(GL_NORMAL_ARRAY_BUFFER_BINDING, q + 2);
        CHECK((GLuint)q[0] == vb && (GLuint)q[1] == vb && !q[2], "the arrays' buffer bindings are %d, %d, %d", q[0], q[1], q[2]);
        GLvoid *p = (GLvoid *)16;
        glGetPointerv(GL_COLOR_ARRAY_POINTER, &p);
        CHECK(p == (GLvoid *)offsetof(vtx, col), "glGetPointerv: the color array's offset is %p", p);
        CHECK(glIsEnabled(GL_COLOR_ARRAY) && !glIsEnabled(GL_NORMAL_ARRAY), "glIsEnabled of the arrays");
    } else
        own(va);
    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);

    /* b, c: the indices in a buffer, from its start and from an offset; a range */
    if (nw) {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof idx16, idx16, GL_STATIC_DRAW);
        glDrawElements(GL_TRIANGLES, 12, GL_UNSIGNED_SHORT, (const GLvoid *)0);
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (const GLvoid *)(6 * sizeof(GLushort)));
        glDrawRangeElements(GL_TRIANGLES, 4, 7, 6, GL_UNSIGNED_SHORT, (const GLvoid *)(6 * sizeof(GLushort)));
    } else {
        glDrawElements(GL_TRIANGLES, 12, GL_UNSIGNED_SHORT, idx16);
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx16 + 6);
        glDrawRangeElements(GL_TRIANGLES, 4, 7, 6, GL_UNSIGNED_SHORT, idx16 + 6);
    }

    /* d: a part of the buffer written anew */
    if (nw) {
        glBindBuffer(GL_ARRAY_BUFFER, vb);
        glBufferSubData(GL_ARRAY_BUFFER, 4 * sizeof(vtx), 4 * sizeof(vtx), va2 + 4);
        glDrawElements(GL_TRIANGLES, 12, GL_UNSIGNED_SHORT, (const GLvoid *)0);
    } else {
        own(vmix);
        glDrawElements(GL_TRIANGLES, 12, GL_UNSIGNED_SHORT, idx16);
    }

    /* e: written through glMapBuffer (the extension's names) */
    if (nw) {
        GLvoid *p = glMapBufferARB(GL_ARRAY_BUFFER, GL_WRITE_ONLY);
        CHECK(p != NULL, "glMapBuffer gave no memory");
        glGetBufferParameterivARB(GL_ARRAY_BUFFER, GL_BUFFER_MAPPED, q);
        glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, q + 1);
        glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_USAGE, q + 2);
        CHECK(q[0] == 1 && q[1] == (GLint)sizeof va && q[2] == GL_STATIC_DRAW, "a mapped buffer's parameters: %d, %d, 0x%x", q[0], q[1], q[2]);
        GLvoid *mp = NULL;
        glGetBufferPointerv(GL_ARRAY_BUFFER, GL_BUFFER_MAP_POINTER, &mp);
        CHECK(mp == p, "GL_BUFFER_MAP_POINTER is not glMapBuffer's pointer");
        if (p)
            memcpy(p, va2, sizeof va2);
        CHECK(glUnmapBufferARB(GL_ARRAY_BUFFER) == GL_TRUE, "glUnmapBuffer");
        vtx back[2];
        glGetBufferSubData(GL_ARRAY_BUFFER, 3 * sizeof(vtx), sizeof back, back);
        CHECK(!memcmp(back, va2 + 3, sizeof back), "glGetBufferSubData reads other bytes than were written");
    } else
        own(va2);
    glDrawArrays(GL_TRIANGLE_FAN, 4, 4);

    /* f: a new store of the same size asked for and filled (what a program does every frame) */
    if (nw) {
        glBufferData(GL_ARRAY_BUFFER, sizeof va3, NULL, GL_STREAM_DRAW);
        glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof va3, va3);
    } else
        own(va3);
    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);

    /* g: a larger store: the arrays, set before, read from where it is now */
    if (nw)
        glBufferData(GL_ARRAY_BUFFER, sizeof big, big, GL_DYNAMIC_DRAW);
    else
        own(big);
    glDrawArrays(GL_TRIANGLE_FAN, 8, 4);
    glDrawArrays(GL_TRIANGLE_FAN, 12, 4);

    /* h: one array from the program's memory beside two from the buffer */
    if (nw)
        glBindBuffer(GL_ARRAY_BUFFER, 0);
    glColorPointer(4, GL_FLOAT, 0, cols);
    glDrawArrays(GL_TRIANGLE_FAN, 4, 4);

    /* the second unit's coordinates from the buffer too (the colors' first two floats) */
    glActiveTexture(GL_TEXTURE1);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex3);
    glActiveTexture(GL_TEXTURE0);
    glClientActiveTexture(GL_TEXTURE1);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    if (nw) {
        glGetIntegerv(GL_TEXTURE_COORD_ARRAY_BUFFER_BINDING, q);
        CHECK(!q[0], "the second unit's array, never set, names buffer %d", q[0]);
        glBindBuffer(GL_ARRAY_BUFFER, vb);
        glTexCoordPointer(2, GL_FLOAT, sizeof(vtx), (const GLvoid *)offsetof(vtx, col));
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glGetIntegerv(GL_TEXTURE_COORD_ARRAY_BUFFER_BINDING, q);
        CHECK((GLuint)q[0] == vb, "the second unit's array names buffer %d, not %u", q[0], vb);
    } else
        glTexCoordPointer(2, GL_FLOAT, sizeof(vtx), big->col);
    glClientActiveTexture(GL_TEXTURE0);
    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
    glClientActiveTexture(GL_TEXTURE1);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glClientActiveTexture(GL_TEXTURE0);
    glActiveTexture(GL_TEXTURE1);
    glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);

    /* i: indices of four bytes and of one */
    if (nw) {
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof idx32, idx32, GL_STATIC_DRAW);
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_INT, (const GLvoid *)0);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof idx8, idx8, GL_STATIC_DRAW);
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_BYTE, (const GLvoid *)0);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof idx16, idx16, GL_STATIC_DRAW);
    } else {
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_INT, idx32);
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_BYTE, idx8);
    }

    /* j: the client attribute stack keeps the arrays' buffers and the bindings */
    glPushClientAttrib(GL_CLIENT_VERTEX_ARRAY_BIT);
    if (nw) {
        glGenBuffersARB(1, &vb2);
        glBindBufferARB(GL_ARRAY_BUFFER, vb2);
        glBufferDataARB(GL_ARRAY_BUFFER, sizeof va, va, GL_STATIC_DRAW);
        glVertexPointer(3, GL_FLOAT, sizeof(vtx), (const GLvoid *)offsetof(vtx, pos));
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx16);
    } else {
        glVertexPointer(3, GL_FLOAT, sizeof(vtx), va->pos);
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx16);
    }
    glPopClientAttrib();
    if (nw) {
        glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, q);
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, q + 1);
        glGetIntegerv(GL_VERTEX_ARRAY_BUFFER_BINDING, q + 2);
        CHECK((GLuint)q[0] == ib && !q[1] && (GLuint)q[2] == vb, "after glPopClientAttrib the bindings are %d, %d, %d", q[0], q[1], q[2]);
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (const GLvoid *)(6 * sizeof(GLushort)));
    } else
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx16 + 6);

    /* k: several draws in one call */
    {
        static const GLint first[2] = { 0, 4 };
        static const GLsizei count[2] = { 4, 4 }, icount[2] = { 6, 3 };
        if (nw) {
            static const GLvoid *const at[2] = { (const GLvoid *)0, (const GLvoid *)(6 * sizeof(GLushort)) };
            glMultiDrawArrays(GL_TRIANGLE_FAN, first, count, 2);
            glMultiDrawElements(GL_TRIANGLES, icount, GL_UNSIGNED_SHORT, at, 2);
            glMultiDrawArraysEXT(GL_LINE_LOOP, first, count, 2);
            glMultiDrawElementsEXT(GL_TRIANGLES, icount, GL_UNSIGNED_SHORT, at, 1);
        } else {
            glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
            glDrawArrays(GL_TRIANGLE_FAN, 4, 4);
            glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx16);
            glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx16 + 6);
            glDrawArrays(GL_LINE_LOOP, 0, 4);
            glDrawArrays(GL_LINE_LOOP, 4, 4);
            glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx16);
        }
    }

    /* l: single elements between glBegin and glEnd */
    glBegin(GL_TRIANGLES);
    glArrayElement(5);
    glArrayElement(6);
    glArrayElement(7);
    glEnd();

    /* m: a buffer deleted under an array: nothing to read, nothing drawn; then the program's memory */
    if (nw) {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        glDeleteBuffers(1, &vb);
        CHECK(!glIsBuffer(vb), "a deleted buffer is still one");
        glGetIntegerv(GL_VERTEX_ARRAY_BUFFER_BINDING, q);
        CHECK(!q[0], "an array still names the deleted buffer %d", q[0]);
        glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
        glDeleteBuffersARB(1, &ib);
        glDeleteBuffers(1, &vb2);
    }
    own(va3);
    glDrawArrays(GL_TRIANGLE_FAN, 4, 4);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    glDisable(GL_TEXTURE_2D);
}

/* ------------------------------------------------------- glInterleavedArrays */

typedef struct { GLfloat uv[2]; GLubyte c[4]; GLfloat pos[3]; } tcv;      /* GL_T2F_C4UB_V3F */
typedef struct { GLfloat c[4], n[3], pos[3]; } cnv;                       /* GL_C4F_N3F_V3F */
typedef struct { GLfloat uv[4], c[4], n[3], pos[4]; } tcnv;               /* GL_T4F_C4F_N3F_V4F */

static void part_interleaved(void)
{
    static tcv a[8];
    static cnv b[4];
    static tcnv c[8];                   /* every second one is drawn: a stride of two */
    static GLfloat d[4][2];
    for (int i = 0; i < 8; i++) {
        int k = i % 4;
        a[i].uv[0] = (GLfloat)(k == 1 || k == 2), a[i].uv[1] = (GLfloat)(k >= 2);
        a[i].c[0] = (GLubyte)(60 * k + 20), a[i].c[1] = 200, a[i].c[2] = (GLubyte)(i * 30), a[i].c[3] = 255;
        a[i].pos[0] = -1.2f + 0.6f * (GLfloat)(i / 4) + (k == 1 || k == 2 ? 0.5f : 0), a[i].pos[1] = 0.5f + (k >= 2 ? 0.3f : 0);
        a[i].pos[2] = 3.5f;
    }
    for (int i = 0; i < 4; i++) {
        b[i].c[0] = 0.9f, b[i].c[1] = 0.25f * (GLfloat)i, b[i].c[2] = 0.3f, b[i].c[3] = 1;
        b[i].n[0] = 0.1f * (GLfloat)i, b[i].n[1] = 0.2f, b[i].n[2] = -1;
        b[i].pos[0] = 0.2f + (i == 1 || i == 2 ? 0.5f : 0), b[i].pos[1] = 0.5f + (i >= 2 ? 0.3f : 0), b[i].pos[2] = 3.5f;
        tcnv *e = &c[2 * i];
        e->uv[0] = (GLfloat)(i == 1 || i == 2) * 2, e->uv[1] = (GLfloat)(i >= 2) * 2, e->uv[2] = 0, e->uv[3] = 2;
        memcpy(e->c, b[i].c, sizeof b[i].c);
        memcpy(e->n, b[i].n, sizeof b[i].n);
        e->pos[0] = 2 * (-0.4f + (i == 1 || i == 2 ? 0.5f : 0)), e->pos[1] = 2 * (-0.9f + (i >= 2 ? 0.3f : 0));
        e->pos[2] = 7, e->pos[3] = 2;
        e[1] = *e;                              /* the ones between: elsewhere, another color */
        e[1].pos[0] += 1.5f, e[1].c[1] = 1;
        d[i][0] = 0.9f + (i == 1 || i == 2 ? 0.3f : 0), d[i][1] = -0.9f + (i >= 2 ? 0.3f : 0);
    }
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex8);
    glEnableClientState(GL_NORMAL_ARRAY);       /* a format without normals turns them off */

    if (nw)
        glInterleavedArrays(GL_T2F_C4UB_V3F, 0, a);
    else {
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glTexCoordPointer(2, GL_FLOAT, sizeof *a, a->uv);
        glEnableClientState(GL_COLOR_ARRAY);
        glColorPointer(4, GL_UNSIGNED_BYTE, sizeof *a, a->c);
        glDisableClientState(GL_NORMAL_ARRAY);
        glEnableClientState(GL_VERTEX_ARRAY);
        glVertexPointer(3, GL_FLOAT, sizeof *a, a->pos);
    }
    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
    if (nw) {
        CHECK(glIsEnabled(GL_TEXTURE_COORD_ARRAY) && glIsEnabled(GL_COLOR_ARRAY) && !glIsEnabled(GL_NORMAL_ARRAY)
              && glIsEnabled(GL_VERTEX_ARRAY), "the arrays glInterleavedArrays(GL_T2F_C4UB_V3F) turned on");
        GLvoid *p = NULL;
        glGetPointerv(GL_VERTEX_ARRAY_POINTER, &p);
        CHECK(p == (GLvoid *)a->pos, "glGetPointerv: the vertex array is not where glInterleavedArrays put it");
    }

    /* the same from a buffer, from its second quad on, with the stride given */
    if (nw) {
        GLuint vb;
        glGenBuffers(1, &vb);
        glBindBuffer(GL_ARRAY_BUFFER, vb);
        glBufferData(GL_ARRAY_BUFFER, sizeof a, a, GL_STATIC_DRAW);
        glInterleavedArrays(GL_T2F_C4UB_V3F, sizeof *a, (const GLvoid *)(4 * sizeof *a));
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
        glDeleteBuffers(1, &vb);
    } else {
        glTexCoordPointer(2, GL_FLOAT, sizeof *a, a[4].uv);
        glColorPointer(4, GL_UNSIGNED_BYTE, sizeof *a, a[4].c);
        glVertexPointer(3, GL_FLOAT, sizeof *a, a[4].pos);
        glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
    }

    /* colors and normals in floats, lit */
    lights_on();
    glEnable(GL_COLOR_MATERIAL);
    glDisable(GL_TEXTURE_2D);
    if (nw)
        glInterleavedArrays(GL_C4F_N3F_V3F, 0, b);
    else {
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        glEnableClientState(GL_COLOR_ARRAY);
        glColorPointer(4, GL_FLOAT, sizeof *b, b->c);
        glEnableClientState(GL_NORMAL_ARRAY);
        glNormalPointer(GL_FLOAT, sizeof *b, b->n);
        glEnableClientState(GL_VERTEX_ARRAY);
        glVertexPointer(3, GL_FLOAT, sizeof *b, b->pos);
    }
    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);

    /* everything, four coordinates each */
    glEnable(GL_TEXTURE_2D);
    if (nw)
        glInterleavedArrays(GL_T4F_C4F_N3F_V4F, 2 * sizeof *c, c);
    else {
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glTexCoordPointer(4, GL_FLOAT, 2 * sizeof *c, c->uv);
        glColorPointer(4, GL_FLOAT, 2 * sizeof *c, c->c);
        glNormalPointer(GL_FLOAT, 2 * sizeof *c, c->n);
        glVertexPointer(4, GL_FLOAT, 2 * sizeof *c, c->pos);
    }
    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
    glDisable(GL_COLOR_MATERIAL);
    glDisable(GL_LIGHTING);
    glDisable(GL_TEXTURE_2D);

    /* positions alone */
    glColor4f(0.6f, 0.6f, 1, 1);
    glPushMatrix();
    glTranslatef(0, 0, 3.5f);
    if (nw)
        glInterleavedArrays(GL_V2F, 0, d);
    else {
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        glDisableClientState(GL_COLOR_ARRAY);
        glDisableClientState(GL_NORMAL_ARRAY);
        glVertexPointer(2, GL_FLOAT, sizeof *d, d);
    }
    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
    glPopMatrix();
    glDisableClientState(GL_VERTEX_ARRAY);
}

/* ------------------------------------------------------- the fog coordinate
 * Linear fog from 2 to 5 by a coordinate that is each vertex's depth plus 1 is linear fog from 1 to
 * 4 by the depth: the same factor to the bit ((5 - (z + 1)) / 3 and (4 - z) / 3, the depths of a
 * few binary digits). So the old calls fog by the depth with the one range, the new calls by the
 * coordinate with the other. A clip plane that cuts nothing keeps both on the exact vertex path
 * (fog by the coordinate has no fast one). */
typedef struct { GLfloat pos[3], fc; } fvtx;

/* a vertex at depth z; its coordinate by call number c of the eight (0: the current one stays) */
static void fog_vertex(GLfloat x, GLfloat y, GLfloat z, int c)
{
    const GLfloat f[1] = { z + 1 };
    const GLdouble d[1] = { -(GLdouble)z - 1 };     /* the coordinate's sign does not count */
    if (nw)
        switch (c) {
        case 1: glFogCoordf(f[0]); break;
        case 2: glFogCoordd(d[0]); break;
        case 3: glFogCoordfv(f); break;
        case 4: glFogCoorddv(d); break;
        case 5: glFogCoordfEXT(f[0]); break;
        case 6: glFogCoorddEXT(d[0]); break;
        case 7: glFogCoordfvEXT(f); break;
        case 8: glFogCoorddvEXT(d); break;
        }
    glVertex3f(x, y, z);
}

static void fog_range(int by_coordinate)
{
    glFogi(GL_FOG_COORDINATE_SOURCE, by_coordinate ? GL_FOG_COORDINATE : GL_FRAGMENT_DEPTH);
    glFogf(GL_FOG_START, by_coordinate ? 2 : 1);
    glFogf(GL_FOG_END, by_coordinate ? 5 : 4);
}

static void part_fog(GLuint lf)
{
    static const GLfloat white[4] = { 1, 1, 1, 1 };
    static const GLdouble far_plane[4] = { 0, 0, -1, 100 };
    static fvtx a[8];
    static GLdouble dc[8];
    GLint q[2];
    for (int i = 0; i < 8; i++) {
        int k = i % 4;
        a[i].pos[0] = -0.9f + 0.5f * (GLfloat)(i / 4) + (k == 1 || k == 2 ? 0.4f : 0);
        a[i].pos[1] = -0.2f + (k >= 2 ? 0.3f : 0);
        a[i].pos[2] = 2.25f + 0.25f * (GLfloat)i;
        a[i].fc = a[i].pos[2] + 1;
        dc[i] = -(GLdouble)a[i].fc;
    }
    glClipPlane(GL_CLIP_PLANE0, far_plane);
    glEnable(GL_CLIP_PLANE0);
    glEnable(GL_FOG);
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogfv(GL_FOG_COLOR, white);
    fog_range(nw);
    glColor4f(0.1f, 0.2f, 0.6f, 1);
    if (nw) {
        GLfloat f[1] = { -1 };
        glGetIntegerv(GL_FOG_COORDINATE_SOURCE, q);
        CHECK(q[0] == GL_FOG_COORDINATE, "GL_FOG_COORDINATE_SOURCE is 0x%x", q[0]);
        glFogCoordf(3.75f);
        glGetFloatv(GL_CURRENT_FOG_COORDINATE, f);
        CHECK(f[0] == 3.75f, "GL_CURRENT_FOG_COORDINATE is %g, not 3.75", f[0]);
    }

    /* every call, a coordinate a vertex */
    glBegin(GL_TRIANGLES);
    for (int c = 1; c <= 8; c++) {
        GLfloat x = -1.0f + 0.25f * (GLfloat)c, z = 2.0f + 0.25f * (GLfloat)c;
        fog_vertex(x, 0.4f, z, c);
        fog_vertex(x + 0.2f, 0.4f, z + 0.5f, c);
        fog_vertex(x, 0.6f, z + 0.25f, c);
    }
    glEnd();

    /* the current coordinate for a whole triangle (at one depth), kept by glPushAttrib's GL_CURRENT_BIT */
    if (nw)
        glFogCoordf(4.5f);
    glPushAttrib(GL_CURRENT_BIT);
    if (nw)
        glFogCoordf(9);
    glPopAttrib();
    glBegin(GL_TRIANGLES);
    fog_vertex(0.5f, 0.7f, 3.5f, 0);
    fog_vertex(0.7f, 0.7f, 3.5f, 0);
    fog_vertex(0.5f, 0.9f, 3.5f, 0);
    glEnd();

    /* the range and the source in glPushAttrib's GL_FOG_BIT: inside by the depth for both */
    glPushAttrib(GL_FOG_BIT);
    fog_range(0);
    glBegin(GL_TRIANGLES);
    fog_vertex(0.8f, 0.4f, 2.5f, 0);
    fog_vertex(0.95f, 0.4f, 3.0f, 0);
    fog_vertex(0.8f, 0.6f, 3.5f, 0);
    glEnd();
    glPopAttrib();

    /* compiled into a list */
    glNewList(lf, GL_COMPILE);
    glBegin(GL_TRIANGLES);
    fog_vertex(-0.9f, 0.7f, 2.75f, 1);
    fog_vertex(-0.7f, 0.7f, 3.25f, 2);
    fog_vertex(-0.9f, 0.9f, 4.0f, 3);
    glEnd();
    glEndList();
    glCallList(lf);

    /* without the clip plane the coordinate alone keeps a draw off the fast path, which knows
     * nothing of it (the old calls keep the plane: the same path, the same packets) */
    if (nw)
        glDisable(GL_CLIP_PLANE0);
    glBegin(GL_TRIANGLES);
    fog_vertex(-0.5f, 0.7f, 2.5f, 1);
    fog_vertex(-0.3f, 0.7f, 3.0f, 1);
    fog_vertex(-0.5f, 0.9f, 3.75f, 1);
    glEnd();
    glEnable(GL_CLIP_PLANE0);

    /* the array: floats beside the positions, doubles of their own, floats in a buffer object */
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(3, GL_FLOAT, sizeof *a, a->pos);
    if (nw) {
        glEnableClientState(GL_FOG_COORDINATE_ARRAY);
        glFogCoordPointer(GL_FLOAT, sizeof *a, &a->fc);
        CHECK(glIsEnabled(GL_FOG_COORDINATE_ARRAY), "glIsEnabled(GL_FOG_COORDINATE_ARRAY)");
        GLvoid *p = NULL;
        glGetPointerv(GL_FOG_COORDINATE_ARRAY_POINTER, &p);
        CHECK(p == (GLvoid *)&a->fc, "glGetPointerv: the fog coordinate array");
    }
    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
    if (nw)
        glFogCoordPointerEXT(GL_DOUBLE, 0, dc);
    glDrawArrays(GL_TRIANGLE_FAN, 4, 4);
    if (nw) {
        GLuint vb;
        glGenBuffers(1, &vb);
        glBindBuffer(GL_ARRAY_BUFFER, vb);
        glBufferData(GL_ARRAY_BUFFER, sizeof a, a, GL_STATIC_DRAW);
        glFogCoordPointer(GL_FLOAT, sizeof *a, (const GLvoid *)offsetof(fvtx, fc));
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glGetIntegerv(GL_FOG_COORDINATE_ARRAY_BUFFER_BINDING, q);
        CHECK((GLuint)q[0] == vb, "the fog coordinate array names buffer %d, not %u", q[0], vb);
        glDrawArrays(GL_TRIANGLES, 1, 3);
        glDeleteBuffers(1, &vb);
        glDisableClientState(GL_FOG_COORDINATE_ARRAY);
    } else
        glDrawArrays(GL_TRIANGLES, 1, 3);
    glDisableClientState(GL_VERTEX_ARRAY);
    fog_range(0);
    glFogf(GL_FOG_START, 0);
    glFogf(GL_FOG_END, 1);
    glDisable(GL_FOG);
    glDisable(GL_CLIP_PLANE0);
}

/* ------------------------------------------------------- answers without a picture */

static void part_answers(void)
{
    static const GLfloat plane[4] = { 0.5f, 0, 0.25f, 1 };
    GLfloat f[4] = { 0 };
    GLdouble d[4] = { 0 };
    GLint i[4] = { 0 };
    GLuint t = 0;
    GLboolean res[1] = { 7 };
    glGenTextures(1, &t);
    CHECK(!glIsTexture(t), "a name glGenTextures gave is a texture before it is bound");
    glBindTexture(GL_TEXTURE_2D, t);
    CHECK(glIsTexture(t) && !glIsTexture(0), "glIsTexture of a bound name, and of 0");
    CHECK(glAreTexturesResident(1, &t, res) == GL_TRUE && res[0] == 7, "glAreTexturesResident");
    glBindTexture(GL_TEXTURE_2D, tex8);
    glDeleteTextures(1, &t);
    CHECK(!glIsTexture(t), "a deleted texture is still one");
    glTexGeni(GL_S, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR);
    glTexGenfv(GL_S, GL_OBJECT_PLANE, plane);
    glGetTexGeniv(GL_S, GL_TEXTURE_GEN_MODE, i);
    glGetTexGenfv(GL_S, GL_OBJECT_PLANE, f);
    glGetTexGendv(GL_S, GL_OBJECT_PLANE, d);
    CHECK(i[0] == GL_OBJECT_LINEAR, "glGetTexGeniv: the mode is 0x%x", i[0]);
    CHECK(!memcmp(f, plane, sizeof plane) && d[0] == 0.5 && d[2] == 0.25 && d[3] == 1.0, "glGetTexGen: the object plane");
    glTexGeni(GL_S, GL_TEXTURE_GEN_MODE, GL_EYE_LINEAR);
    static const GLfloat s_plane[4] = { 1, 0, 0, 0 };
    glTexGenfv(GL_S, GL_OBJECT_PLANE, s_plane);
}

int main(int argc, char **argv)
{
    const char *fl = argc > 1 ? argv[1] : "";
    int threaded = strchr(fl, 't') != NULL, fast = strchr(fl, 'f') != NULL;
    nw = strchr(fl, 'n') != NULL;
    pnd_dev *dev = dev_open(1, 0);
    pnd_gl_config cfg = { 320, 240, 1, 1, 2, { 1.0, 1.0 }, stdout, NULL, 0, fast, 0, 0, 0, 0, 0 };
    pnd_gl_create(dev, &cfg);
    if (threaded && !pnd_thread_start(-1))
        return 2;
    static GLubyte px[8 * 8 * 4];
    for (int i = 0; i < 8 * 8; i++)
        px[4 * i] = (GLubyte)(i * 37), px[4 * i + 1] = (GLubyte)(i * 11), px[4 * i + 2] = (GLubyte)(255 - 3 * i), px[4 * i + 3] = 255;
    glGenTextures(1, &tex8);
    glGenTextures(1, &tex3);
    for (int k = 0; k < 2; k++) {
        glBindTexture(GL_TEXTURE_2D, k ? tex3 : tex8);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    }
    glBindTexture(GL_TEXTURE_2D, tex8);
    /* three small lists, each a triangle of its own place and color */
    GLuint base = glGenLists(3), la = glGenLists(1), lb = glGenLists(1), lc = glGenLists(1), lf = glGenLists(1);
    for (GLuint i = 0; i < 3; i++) {
        glNewList(base + i, GL_COMPILE);
        glColor4f(i == 0, i == 1, i == 2, 1);
        glBegin(GL_TRIANGLES);
        glVertex3f(-0.9f + 0.3f * (GLfloat)i, -0.8f, 4);
        glVertex3f(-0.7f + 0.3f * (GLfloat)i, -0.8f, 4);
        glVertex3f(-0.9f + 0.3f * (GLfloat)i, -0.6f, 4);
        glEnd();
        glEndList();
    }
    for (int f = 0; f < 3; f++) {
        frame_start();
        part_colors();
        part_normals();
        part_texcoords();
        part_multitexcoords();
        part_vertices();
        part_rects();
        pnd_gl_swap();
        frame_start();
        part_lights();
        part_matrices();
        part_points();
        part_pixel_store();
        part_lists(base, la, lb, lc);
        pnd_gl_swap();
        frame_start();
        part_fog(lf);
        pnd_gl_swap();
        frame_start();
        part_buffers();
        part_interleaved();
        if (nw)
            part_answers();
        pnd_gl_swap();
    }
    if (threaded)
        pnd_thread_stop();
    return bad;
}
