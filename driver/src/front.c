/* front.c - The calls of OpenGL 1.0 to 1.4 that are another call with other argument types, or a
 * few of them in a row: the colors, normals, texture coordinates, vertices and rectangles in
 * every type the specification has, the integer forms of lights and materials, transposed
 * matrices, several draws in one call. Each is carried out here, on the program's side, with the
 * call the driver has (include/pinedra_gl.h above its "front" line), through that call's entry
 * point: compiled without gl_rename.h, as procs.c is. So the driver, its thread, the display
 * lists and the shadow of its state see only calls they knew before.
 *
 * Integers as colors and normals (OpenGL 1.5, table 2.9): an unsigned c of b bits is c / (2^b - 1),
 * a signed one (2c + 1) / (2^b - 1). Integers as coordinates are their value. */
#include "../include/pinedra_gl.h"

#define NB(c) ((2.0 * (c) + 1.0) / 255.0)
#define NS(c) ((2.0 * (c) + 1.0) / 65535.0)
#define NI(c) ((2.0 * (c) + 1.0) / 4294967295.0)
#define NUS(c) ((c) / 65535.0)
#define NUI(c) ((c) / 4294967295.0)

/* ------------------------------------------------------- colors and normals */

#define COLOR(S, T, N) \
    void glColor3##S(T r, T g, T b) { glColor4d(N(r), N(g), N(b), 1.0); } \
    void glColor3##S##v(const T *v) { glColor4d(N(v[0]), N(v[1]), N(v[2]), 1.0); } \
    void glColor4##S(T r, T g, T b, T a) { glColor4d(N(r), N(g), N(b), N(a)); } \
    void glColor4##S##v(const T *v) { glColor4d(N(v[0]), N(v[1]), N(v[2]), N(v[3])); }
COLOR(b, GLbyte, NB)
COLOR(s, GLshort, NS)
COLOR(i, GLint, NI)
COLOR(us, GLushort, NUS)
COLOR(ui, GLuint, NUI)

#define NORMAL(S, T, N) \
    void glNormal3##S(T x, T y, T z) { glNormal3d(N(x), N(y), N(z)); } \
    void glNormal3##S##v(const T *v) { glNormal3d(N(v[0]), N(v[1]), N(v[2])); }
NORMAL(b, GLbyte, NB)
NORMAL(s, GLshort, NS)
NORMAL(i, GLint, NI)

/* ------------------------------------------------------- texture coordinates
 * One or two of them are glTexCoord2d's (t 0), three and four the driver's float calls. */

#define TC1(S, T) \
    void glTexCoord1##S(T s) { glTexCoord2d(s, 0.0); } \
    void glTexCoord1##S##v(const T *v) { glTexCoord2d(v[0], 0.0); }
TC1(d, GLdouble)
TC1(f, GLfloat)
TC1(i, GLint)
TC1(s, GLshort)

void glTexCoord2iv(const GLint *v) { glTexCoord2d(v[0], v[1]); }
void glTexCoord2s(GLshort s, GLshort t) { glTexCoord2d(s, t); }
void glTexCoord2sv(const GLshort *v) { glTexCoord2d(v[0], v[1]); }

#define TC3(S, T) void glTexCoord3##S(T s, T t, T r) { glTexCoord3f((GLfloat)s, (GLfloat)t, (GLfloat)r); }
#define TC3V(S, T) void glTexCoord3##S##v(const T *v) { glTexCoord3f((GLfloat)v[0], (GLfloat)v[1], (GLfloat)v[2]); }
TC3(d, GLdouble) TC3V(d, GLdouble)
TC3V(f, GLfloat)
TC3(i, GLint) TC3V(i, GLint)
TC3(s, GLshort) TC3V(s, GLshort)

#define TC4(S, T) \
    void glTexCoord4##S(T s, T t, T r, T q) { glTexCoord4f((GLfloat)s, (GLfloat)t, (GLfloat)r, (GLfloat)q); } \
    void glTexCoord4##S##v(const T *v) { glTexCoord4f((GLfloat)v[0], (GLfloat)v[1], (GLfloat)v[2], (GLfloat)v[3]); }
TC4(d, GLdouble)
TC4(i, GLint)
TC4(s, GLshort)

/* a unit's: one or two are glMultiTexCoord2f's, three (q 1) and four glMultiTexCoord4f's; with the
 * extension's names (A: ARB) */
#define MT1(S, T, A) \
    void glMultiTexCoord1##S##A(GLenum unit, T s) { glMultiTexCoord2f(unit, (GLfloat)s, 0.0f); } \
    void glMultiTexCoord1##S##v##A(GLenum unit, const T *v) { glMultiTexCoord2f(unit, (GLfloat)v[0], 0.0f); }
#define MT2(S, T, A) \
    void glMultiTexCoord2##S##A(GLenum unit, T s, T t) { glMultiTexCoord2f(unit, (GLfloat)s, (GLfloat)t); } \
    void glMultiTexCoord2##S##v##A(GLenum unit, const T *v) { glMultiTexCoord2f(unit, (GLfloat)v[0], (GLfloat)v[1]); }
#define MT3(S, T, A) \
    void glMultiTexCoord3##S##A(GLenum unit, T s, T t, T r) { glMultiTexCoord4f(unit, (GLfloat)s, (GLfloat)t, (GLfloat)r, 1.0f); } \
    void glMultiTexCoord3##S##v##A(GLenum unit, const T *v) { glMultiTexCoord4f(unit, (GLfloat)v[0], (GLfloat)v[1], (GLfloat)v[2], 1.0f); }
#define MT4(S, T, A) \
    void glMultiTexCoord4##S##A(GLenum unit, T s, T t, T r, T q) { glMultiTexCoord4f(unit, (GLfloat)s, (GLfloat)t, (GLfloat)r, (GLfloat)q); } \
    void glMultiTexCoord4##S##v##A(GLenum unit, const T *v) { glMultiTexCoord4f(unit, (GLfloat)v[0], (GLfloat)v[1], (GLfloat)v[2], (GLfloat)v[3]); }
#define MT(A) \
    MT1(d, GLdouble, A) MT1(f, GLfloat, A) MT1(i, GLint, A) MT1(s, GLshort, A) \
    MT2(d, GLdouble, A) MT2(i, GLint, A) MT2(s, GLshort, A) \
    MT3(d, GLdouble, A) MT3(f, GLfloat, A) MT3(i, GLint, A) MT3(s, GLshort, A) \
    MT4(d, GLdouble, A) MT4(i, GLint, A) MT4(s, GLshort, A)
MT()
MT(ARB)

/* ------------------------------------------------------- vertices and rectangles */

void glVertex4dv(const GLdouble *v) { glVertex4d(v[0], v[1], v[2], v[3]); }
void glVertex4i(GLint x, GLint y, GLint z, GLint w) { glVertex4d(x, y, z, w); }
void glVertex4iv(const GLint *v) { glVertex4d(v[0], v[1], v[2], v[3]); }
void glVertex4s(GLshort x, GLshort y, GLshort z, GLshort w) { glVertex4d(x, y, z, w); }
void glVertex4sv(const GLshort *v) { glVertex4d(v[0], v[1], v[2], v[3]); }

void glRectd(GLdouble x1, GLdouble y1, GLdouble x2, GLdouble y2) { glRectf((GLfloat)x1, (GLfloat)y1, (GLfloat)x2, (GLfloat)y2); }
void glRectdv(const GLdouble *a, const GLdouble *b) { glRectf((GLfloat)a[0], (GLfloat)a[1], (GLfloat)b[0], (GLfloat)b[1]); }
void glRectfv(const GLfloat *a, const GLfloat *b) { glRectf(a[0], a[1], b[0], b[1]); }
void glRectiv(const GLint *a, const GLint *b) { glRectf((GLfloat)a[0], (GLfloat)a[1], (GLfloat)b[0], (GLfloat)b[1]); }
void glRects(GLshort x1, GLshort y1, GLshort x2, GLshort y2) { glRectf(x1, y1, x2, y2); }
void glRectsv(const GLshort *a, const GLshort *b) { glRectf(a[0], a[1], b[0], b[1]); }

/* ------------------------------------------------------- lights and materials in integers
 * A color's components are normalized (NI), everything else is its value. */

static int is_color(GLenum pname)
{
    return pname == GL_AMBIENT || pname == GL_DIFFUSE || pname == GL_SPECULAR || pname == GL_EMISSION
        || pname == GL_AMBIENT_AND_DIFFUSE || pname == GL_LIGHT_MODEL_AMBIENT;
}

static void to_floats(GLenum pname, const GLint *p, int n, GLfloat *f)
{
    for (int i = 0; i < n; i++)
        f[i] = is_color(pname) ? (GLfloat)NI(p[i]) : (GLfloat)p[i];
}

void glLightiv(GLenum light, GLenum pname, const GLint *params)
{
    GLfloat f[4];
    to_floats(pname, params, pname == GL_SPOT_DIRECTION ? 3 : is_color(pname) || pname == GL_POSITION ? 4 : 1, f);
    glLightfv(light, pname, f);
}

void glLightModeliv(GLenum pname, const GLint *params)
{
    GLfloat f[4];
    to_floats(pname, params, is_color(pname) ? 4 : 1, f);
    glLightModelfv(pname, f);
}

void glMateriali(GLenum face, GLenum pname, GLint param) { glMaterialf(face, pname, (GLfloat)param); }

void glMaterialiv(GLenum face, GLenum pname, const GLint *params)
{
    GLfloat f[4];
    if (pname == GL_COLOR_INDEXES)
        return;                         /* color index mode: the driver has none */
    to_floats(pname, params, is_color(pname) ? 4 : 1, f);
    glMaterialfv(face, pname, f);
}

/* a float as an integer answer: a color's 1.0 the largest integer, -1.0 the smallest (table 6.1's
 * rule for colors), anything else rounded */
static GLint to_int(GLenum pname, GLfloat f)
{
    double d = is_color(pname) ? (4294967295.0 * f - 1.0) / 2.0 : f < 0 ? f - 0.5 : f + 0.5;
    return d >= 2147483647.0 ? 2147483647 : d <= -2147483648.0 ? (GLint)-2147483647 - 1 : (GLint)d;
}

void glGetMaterialiv(GLenum face, GLenum pname, GLint *params)
{
    GLfloat f[4] = { 0 };
    int n = pname == GL_SHININESS ? 1 : is_color(pname) ? 4 : 0;
    glGetMaterialfv(face, pname, f);
    for (int i = 0; i < n; i++)
        params[i] = to_int(pname, f[i]);
}

void glGetTexGendv(GLenum coord, GLenum pname, GLdouble *params)
{
    GLfloat f[4] = { 0 };
    glGetTexGenfv(coord, pname, f);
    for (int i = 0; i < (pname == GL_TEXTURE_GEN_MODE ? 1 : 4); i++)
        params[i] = f[i];
}

void glGetTexGeniv(GLenum coord, GLenum pname, GLint *params)
{
    GLfloat f[4] = { 0 };
    glGetTexGenfv(coord, pname, f);
    for (int i = 0; i < (pname == GL_TEXTURE_GEN_MODE ? 1 : 4); i++)
        params[i] = to_int(0, f[i]);
}

/* ------------------------------------------------------- matrices given by rows */

void glLoadTransposeMatrixd(const GLdouble *m)
{
    GLdouble t[16];
    for (int i = 0; i < 16; i++)
        t[i] = m[4 * (i & 3) + (i >> 2)];
    glLoadMatrixd(t);
}

void glMultTransposeMatrixd(const GLdouble *m)
{
    GLdouble t[16];
    for (int i = 0; i < 16; i++)
        t[i] = m[4 * (i & 3) + (i >> 2)];
    glMultMatrixd(t);
}

void glMultTransposeMatrixf(const GLfloat *m)
{
    GLfloat t[16];
    for (int i = 0; i < 16; i++)
        t[i] = m[4 * (i & 3) + (i >> 2)];
    glMultMatrixf(t);
}

/* ------------------------------------------------------- the rest */

void glPixelStoref(GLenum pname, GLfloat value) { glPixelStorei(pname, (GLint)(value < 0 ? value - 0.5f : value + 0.5f)); }

void glPointParameteri(GLenum pname, GLint param) { glPointParameterf(pname, (GLfloat)param); }

void glPointParameteriv(GLenum pname, const GLint *params)
{
    GLfloat f[3] = { 0 };
    for (int i = 0; i < (pname == GL_POINT_DISTANCE_ATTENUATION ? 3 : 1); i++)
        f[i] = (GLfloat)params[i];
    glPointParameterfv(pname, f);
}

/* every texture is where the core draws from, or goes there when it is drawn with: none is
 * reported as not resident (the answer that leaves residences as they are) */
GLboolean glAreTexturesResident(GLsizei n, const GLuint *textures, GLboolean *residences)
{
    (void)n, (void)textures, (void)residences;
    return GL_TRUE;
}

/* the fog coordinate's other forms (the driver's is glFogCoordd) and the extension's names */
void glFogCoordf(GLfloat coord) { glFogCoordd(coord); }
void glFogCoordfv(const GLfloat *coord) { glFogCoordd(coord[0]); }
void glFogCoorddv(const GLdouble *coord) { glFogCoordd(coord[0]); }
void glFogCoordfEXT(GLfloat coord) { glFogCoordd(coord); }
void glFogCoordfvEXT(const GLfloat *coord) { glFogCoordd(coord[0]); }
void glFogCoorddEXT(GLdouble coord) { glFogCoordd(coord); }
void glFogCoorddvEXT(const GLdouble *coord) { glFogCoordd(coord[0]); }
void glFogCoordPointerEXT(GLenum type, GLsizei stride, const GLvoid *ptr) { glFogCoordPointer(type, stride, ptr); }

/* several draws in one call (OpenGL 1.4, GL_EXT_multi_draw_arrays) */
void glMultiDrawArrays(GLenum mode, const GLint *first, const GLsizei *count, GLsizei n)
{
    for (GLsizei i = 0; i < n; i++)
        if (count[i] > 0)
            glDrawArrays(mode, first[i], count[i]);
}

void glMultiDrawElements(GLenum mode, const GLsizei *count, GLenum type, const GLvoid *const *indices, GLsizei n)
{
    for (GLsizei i = 0; i < n; i++)
        if (count[i] > 0)
            glDrawElements(mode, count[i], type, indices[i]);
}

void glMultiDrawArraysEXT(GLenum mode, const GLint *first, const GLsizei *count, GLsizei n) { glMultiDrawArrays(mode, first, count, n); }
void glMultiDrawElementsEXT(GLenum mode, const GLsizei *count, GLenum type, const GLvoid *const *indices, GLsizei n)
{
    glMultiDrawElements(mode, count, type, indices, n);
}

/* The name without a suffix (OpenGL 3.0's, GL_ARB_framebuffer_object's): what programs ask a
 * driver for by name whatever its extension string says. OpenLara does, found none, and the port
 * ran without mipmaps (ports/openlara, 0.5.20 in the README). */
void glGenerateMipmap(GLenum target) { glGenerateMipmapEXT(target); }

/* the raster position's forms: glRasterPos4d's, glWindowPos3d's (gl_pixel.c) */
void glRasterPos2s(GLshort x, GLshort y) { glRasterPos4d(x, y, 0, 1); }
void glRasterPos2i(GLint x, GLint y) { glRasterPos4d(x, y, 0, 1); }
void glRasterPos2f(GLfloat x, GLfloat y) { glRasterPos4d(x, y, 0, 1); }
void glRasterPos2d(GLdouble x, GLdouble y) { glRasterPos4d(x, y, 0, 1); }
void glRasterPos3s(GLshort x, GLshort y, GLshort z) { glRasterPos4d(x, y, z, 1); }
void glRasterPos3i(GLint x, GLint y, GLint z) { glRasterPos4d(x, y, z, 1); }
void glRasterPos3f(GLfloat x, GLfloat y, GLfloat z) { glRasterPos4d(x, y, z, 1); }
void glRasterPos3d(GLdouble x, GLdouble y, GLdouble z) { glRasterPos4d(x, y, z, 1); }
void glRasterPos4s(GLshort x, GLshort y, GLshort z, GLshort w) { glRasterPos4d(x, y, z, w); }
void glRasterPos4i(GLint x, GLint y, GLint z, GLint w) { glRasterPos4d(x, y, z, w); }
void glRasterPos4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w) { glRasterPos4d(x, y, z, w); }
void glRasterPos2sv(const GLshort *v) { glRasterPos4d(v[0], v[1], 0, 1); }
void glRasterPos2iv(const GLint *v) { glRasterPos4d(v[0], v[1], 0, 1); }
void glRasterPos2fv(const GLfloat *v) { glRasterPos4d(v[0], v[1], 0, 1); }
void glRasterPos2dv(const GLdouble *v) { glRasterPos4d(v[0], v[1], 0, 1); }
void glRasterPos3sv(const GLshort *v) { glRasterPos4d(v[0], v[1], v[2], 1); }
void glRasterPos3iv(const GLint *v) { glRasterPos4d(v[0], v[1], v[2], 1); }
void glRasterPos3fv(const GLfloat *v) { glRasterPos4d(v[0], v[1], v[2], 1); }
void glRasterPos3dv(const GLdouble *v) { glRasterPos4d(v[0], v[1], v[2], 1); }
void glRasterPos4sv(const GLshort *v) { glRasterPos4d(v[0], v[1], v[2], v[3]); }
void glRasterPos4iv(const GLint *v) { glRasterPos4d(v[0], v[1], v[2], v[3]); }
void glRasterPos4fv(const GLfloat *v) { glRasterPos4d(v[0], v[1], v[2], v[3]); }
void glRasterPos4dv(const GLdouble *v) { glRasterPos4d(v[0], v[1], v[2], v[3]); }
void glWindowPos2s(GLshort x, GLshort y) { glWindowPos3d(x, y, 0); }
void glWindowPos2i(GLint x, GLint y) { glWindowPos3d(x, y, 0); }
void glWindowPos2f(GLfloat x, GLfloat y) { glWindowPos3d(x, y, 0); }
void glWindowPos2d(GLdouble x, GLdouble y) { glWindowPos3d(x, y, 0); }
void glWindowPos3s(GLshort x, GLshort y, GLshort z) { glWindowPos3d(x, y, z); }
void glWindowPos3i(GLint x, GLint y, GLint z) { glWindowPos3d(x, y, z); }
void glWindowPos3f(GLfloat x, GLfloat y, GLfloat z) { glWindowPos3d(x, y, z); }
void glWindowPos2sv(const GLshort *v) { glWindowPos3d(v[0], v[1], 0); }
void glWindowPos2iv(const GLint *v) { glWindowPos3d(v[0], v[1], 0); }
void glWindowPos2fv(const GLfloat *v) { glWindowPos3d(v[0], v[1], 0); }
void glWindowPos2dv(const GLdouble *v) { glWindowPos3d(v[0], v[1], 0); }
void glWindowPos3sv(const GLshort *v) { glWindowPos3d(v[0], v[1], v[2]); }
void glWindowPos3iv(const GLint *v) { glWindowPos3d(v[0], v[1], v[2]); }
void glWindowPos3fv(const GLfloat *v) { glWindowPos3d(v[0], v[1], v[2]); }
void glWindowPos3dv(const GLdouble *v) { glWindowPos3d(v[0], v[1], v[2]); }

/* ------------------------------------------------------- evaluators
 * OpenGL 1.0's Bezier maps (section 5.1): glMap1/2 define a map of order up to 8 over a parameter
 * range, glEvalCoord evaluates the defined maps at a parameter and issues the calls a program
 * would (glColor4f, glNormal3f, glTexCoord4f, glVertex4f) through their entry points, so a display
 * list records the result, glMapGrid and glEvalMesh / glEvalPoint walk an even grid of them
 * (the GLUT teapot, pipes, polyhedra). Two simplifications against the specification: a map
 * counts as enabled once it is defined (the driver keeps no GL_MAP* switches: glEnable ignores
 * them), and with no normal map a two-dimensional vertex map gives its normal (GL_AUTO_NORMAL) as
 * if that were enabled. GL_MAP*_INDEX maps are not evaluated (no color index mode). */
#ifndef GL_POINT
#define GL_POINT 0x1B00
#define GL_LINE 0x1B01
#define GL_FILL 0x1B02
#endif

#define EV_ORDER 8
/* the maps by kind: color, normal, texture coordinates 1 to 4, vertex 3 and 4 */
enum { EV_COLOR, EV_NORMAL, EV_TEX1, EV_TEX2, EV_TEX3, EV_TEX4, EV_VTX3, EV_VTX4, EV_KINDS };
static const int ev_comps[EV_KINDS] = { 4, 3, 1, 2, 3, 4, 3, 4 };
typedef struct {
    int set, uorder, vorder;
    double u1, u2, v1, v2;
    double p[EV_ORDER][EV_ORDER][4];        /* [v][u][component]; a 1D map has vorder 1 */
} ev_map;
static ev_map ev1[EV_KINDS], ev2[EV_KINDS];
static int ev_un = 1, ev_vn = 1;
static double ev_gu1, ev_gu2 = 1.0, ev_gv1, ev_gv2 = 1.0;

static int ev_kind(GLenum target, int two)
{
    GLenum base = two ? GL_MAP2_COLOR_4 : GL_MAP1_COLOR_4;
    switch ((int)(target - base)) {
    case 0: return EV_COLOR;
    case 2: return EV_NORMAL;
    case 3: return EV_TEX1;
    case 4: return EV_TEX2;
    case 5: return EV_TEX3;
    case 6: return EV_TEX4;
    case 7: return EV_VTX3;
    case 8: return EV_VTX4;
    }
    return -1;
}

static void ev_define(int two, GLenum target, double u1, double u2, int ustride, int uorder, double v1, double v2,
                      int vstride, int vorder, const float *pf, const double *pd)
{
    int k = ev_kind(target, two);
    if (k < 0 || uorder < 1 || uorder > EV_ORDER || vorder < 1 || vorder > EV_ORDER || u1 == u2 || (two && v1 == v2))
        return;
    ev_map *m = two ? &ev2[k] : &ev1[k];
    m->uorder = uorder; m->vorder = vorder;
    m->u1 = u1; m->u2 = u2; m->v1 = v1; m->v2 = v2;
    for (int j = 0; j < vorder; j++)
        for (int i = 0; i < uorder; i++)
            for (int c = 0; c < ev_comps[k]; c++) {
                size_t at = (size_t)j * (size_t)vstride + (size_t)i * (size_t)ustride + (size_t)c;
                m->p[j][i][c] = pf ? pf[at] : pd[at];
            }
    m->set = 1;
}

void glMap1f(GLenum t, GLfloat u1, GLfloat u2, GLint stride, GLint order, const GLfloat *p) { ev_define(0, t, u1, u2, stride, order, 0, 1, 0, 1, p, 0); }
void glMap1d(GLenum t, GLdouble u1, GLdouble u2, GLint stride, GLint order, const GLdouble *p) { ev_define(0, t, u1, u2, stride, order, 0, 1, 0, 1, 0, p); }
void glMap2f(GLenum t, GLfloat u1, GLfloat u2, GLint us, GLint uo, GLfloat v1, GLfloat v2, GLint vs, GLint vo, const GLfloat *p)
{
    ev_define(1, t, u1, u2, us, uo, v1, v2, vs, vo, p, 0);
}
void glMap2d(GLenum t, GLdouble u1, GLdouble u2, GLint us, GLint uo, GLdouble v1, GLdouble v2, GLint vs, GLint vo, const GLdouble *p)
{
    ev_define(1, t, u1, u2, us, uo, v1, v2, vs, vo, 0, p);
}
void glMapGrid1f(GLint un, GLfloat u1, GLfloat u2) { ev_un = un > 0 ? un : 1; ev_gu1 = u1; ev_gu2 = u2; }
void glMapGrid1d(GLint un, GLdouble u1, GLdouble u2) { ev_un = un > 0 ? un : 1; ev_gu1 = u1; ev_gu2 = u2; }
void glMapGrid2f(GLint un, GLfloat u1, GLfloat u2, GLint vn, GLfloat v1, GLfloat v2)
{
    ev_un = un > 0 ? un : 1; ev_gu1 = u1; ev_gu2 = u2;
    ev_vn = vn > 0 ? vn : 1; ev_gv1 = v1; ev_gv2 = v2;
}
void glMapGrid2d(GLint un, GLdouble u1, GLdouble u2, GLint vn, GLdouble v1, GLdouble v2)
{
    glMapGrid2f(un, (GLfloat)u1, (GLfloat)u2, vn, (GLfloat)v1, (GLfloat)v2);
}

/* a Bezier curve of order n at t (0..1) by de Casteljau, and its derivative by t */
static void ev_curve(const double (*pts)[4], int n, int comps, double t, double *out, double *dout)
{
    double b[EV_ORDER][4];
    for (int i = 0; i < n; i++)
        for (int c = 0; c < comps; c++)
            b[i][c] = pts[i][c];
    for (int r = 1; r < n; r++) {
        if (r == n - 1 && dout)
            for (int c = 0; c < comps; c++)
                dout[c] = (double)(n - 1) * (b[1][c] - b[0][c]);
        for (int i = 0; i < n - r; i++)
            for (int c = 0; c < comps; c++)
                b[i][c] = (1.0 - t) * b[i][c] + t * b[i + 1][c];
    }
    for (int c = 0; c < comps; c++) {
        out[c] = b[0][c];
        if (n == 1 && dout)
            dout[c] = 0.0;
    }
}

/* a map at (u, v) in the map's own range; with d, also the derivatives by u and by v */
static void ev_at(const ev_map *m, int comps, double u, double v, double *out, double *du, double *dv)
{
    double s = (u - m->u1) / (m->u2 - m->u1), t = m->vorder > 1 ? (v - m->v1) / (m->v2 - m->v1) : 0.0;
    double row[EV_ORDER][4], drow[EV_ORDER][4];
    for (int j = 0; j < m->vorder; j++)
        ev_curve((const double (*)[4])m->p[j], m->uorder, comps, s, row[j], drow[j]);
    ev_curve((const double (*)[4])row, m->vorder, comps, t, out, dv);
    if (du)
        ev_curve((const double (*)[4])drow, m->vorder, comps, t, du, NULL);
    for (int c = 0; c < comps; c++) {
        if (du) du[c] /= (m->u2 - m->u1);
        if (dv) dv[c] = m->vorder > 1 ? dv[c] / (m->v2 - m->v1) : 0.0;
    }
}

static void ev_coord(int two, double u, double v)
{
    ev_map *maps = two ? ev2 : ev1;
    double o[4];
    if (maps[EV_COLOR].set) {
        ev_at(&maps[EV_COLOR], 4, u, v, o, NULL, NULL);
        glColor4f((GLfloat)o[0], (GLfloat)o[1], (GLfloat)o[2], (GLfloat)o[3]);
    }
    for (int k = EV_TEX4; k >= EV_TEX1; k--)
        if (maps[k].set) {
            double t[4] = { 0.0, 0.0, 0.0, 1.0 };
            ev_at(&maps[k], ev_comps[k], u, v, t, NULL, NULL);
            if (k <= EV_TEX2)
                glTexCoord2f((GLfloat)t[0], (GLfloat)t[1]);
            else
                glTexCoord4f((GLfloat)t[0], (GLfloat)t[1], (GLfloat)t[2], (GLfloat)t[3]);
            break;
        }
    int vk = maps[EV_VTX4].set ? EV_VTX4 : maps[EV_VTX3].set ? EV_VTX3 : -1;
    if (maps[EV_NORMAL].set) {
        ev_at(&maps[EV_NORMAL], 3, u, v, o, NULL, NULL);
        glNormal3f((GLfloat)o[0], (GLfloat)o[1], (GLfloat)o[2]);
    } else if (two && vk >= 0) {
        /* GL_AUTO_NORMAL: dP/du x dP/dv, of P = (x, y, z) / w for a four-component map */
        double p[4] = { 0, 0, 0, 1 }, pu[4] = { 0 }, pv[4] = { 0 };
        ev_at(&maps[vk], ev_comps[vk], u, v, p, pu, pv);
        if (vk == EV_VTX4 && p[3] != 0.0)
            for (int c = 0; c < 3; c++) {
                pu[c] = (pu[c] * p[3] - p[c] * pu[3]) / (p[3] * p[3]);
                pv[c] = (pv[c] * p[3] - p[c] * pv[3]) / (p[3] * p[3]);
            }
        glNormal3f((GLfloat)(pu[1] * pv[2] - pu[2] * pv[1]), (GLfloat)(pu[2] * pv[0] - pu[0] * pv[2]),
                   (GLfloat)(pu[0] * pv[1] - pu[1] * pv[0]));
    }
    if (vk >= 0) {
        double p[4] = { 0, 0, 0, 1 };
        ev_at(&maps[vk], ev_comps[vk], u, v, p, NULL, NULL);
        if (vk == EV_VTX3)
            glVertex3f((GLfloat)p[0], (GLfloat)p[1], (GLfloat)p[2]);
        else
            glVertex4f((GLfloat)p[0], (GLfloat)p[1], (GLfloat)p[2], (GLfloat)p[3]);
    }
}

void glEvalCoord1f(GLfloat u) { ev_coord(0, u, 0.0); }
void glEvalCoord1d(GLdouble u) { ev_coord(0, u, 0.0); }
void glEvalCoord1fv(const GLfloat *u) { ev_coord(0, u[0], 0.0); }
void glEvalCoord1dv(const GLdouble *u) { ev_coord(0, u[0], 0.0); }
void glEvalCoord2f(GLfloat u, GLfloat v) { ev_coord(1, u, v); }
void glEvalCoord2d(GLdouble u, GLdouble v) { ev_coord(1, u, v); }
void glEvalCoord2fv(const GLfloat *u) { ev_coord(1, u[0], u[1]); }
void glEvalCoord2dv(const GLdouble *u) { ev_coord(1, u[0], u[1]); }

static double ev_gu(int i) { return i == ev_un ? ev_gu2 : ev_gu1 + i * (ev_gu2 - ev_gu1) / ev_un; }
static double ev_gv(int j) { return j == ev_vn ? ev_gv2 : ev_gv1 + j * (ev_gv2 - ev_gv1) / ev_vn; }
void glEvalPoint1(GLint i) { ev_coord(0, ev_gu(i), 0.0); }
void glEvalPoint2(GLint i, GLint j) { ev_coord(1, ev_gu(i), ev_gv(j)); }

void glEvalMesh1(GLenum mode, GLint i1, GLint i2)
{
    if (mode != GL_POINT && mode != GL_LINE)
        return;
    glBegin(mode == GL_POINT ? GL_POINTS : GL_LINE_STRIP);
    for (int i = i1; i <= i2; i++)
        ev_coord(0, ev_gu(i), 0.0);
    glEnd();
}

void glEvalMesh2(GLenum mode, GLint i1, GLint i2, GLint j1, GLint j2)
{
    if (mode == GL_FILL) {
        for (int j = j1; j < j2; j++) {
            glBegin(GL_QUAD_STRIP);
            for (int i = i1; i <= i2; i++) {
                ev_coord(1, ev_gu(i), ev_gv(j));
                ev_coord(1, ev_gu(i), ev_gv(j + 1));
            }
            glEnd();
        }
    } else if (mode == GL_LINE) {
        for (int j = j1; j <= j2; j++) {
            glBegin(GL_LINE_STRIP);
            for (int i = i1; i <= i2; i++)
                ev_coord(1, ev_gu(i), ev_gv(j));
            glEnd();
        }
        for (int i = i1; i <= i2; i++) {
            glBegin(GL_LINE_STRIP);
            for (int j = j1; j <= j2; j++)
                ev_coord(1, ev_gu(i), ev_gv(j));
            glEnd();
        }
    } else if (mode == GL_POINT) {
        glBegin(GL_POINTS);
        for (int j = j1; j <= j2; j++)
            for (int i = i1; i <= i2; i++)
                ev_coord(1, ev_gu(i), ev_gv(j));
        glEnd();
    }
}

/* ------------------------------------------------------- 1D textures
 * OpenGL 1.0's one-dimensional textures as two-dimensional ones one texel high (0.5.25): the
 * driver takes GL_TEXTURE_1D for GL_TEXTURE_2D where a switch or a binding is named (gl_state.c,
 * gl_query.c), so a 1D texture is the unit's 2D one. A coordinate's t then picks the one row
 * whatever it is with GL_REPEAT or GL_CLAMP_TO_EDGE as the t wrap (a program may give a t, as 1D GL
 * ignores it); glTexCoord1 gives t 0. A unit has one texture, so a program
 * that enables a 1D and a 2D texture on the same unit at once gets the one bound last. */
void glTexImage1D(GLenum target, GLint level, GLint internal, GLsizei w, GLint border, GLenum format, GLenum type,
                  const GLvoid *pixels)
{
    if (target == GL_TEXTURE_1D)
        glTexImage2D(GL_TEXTURE_2D, level, internal, w, 1, border, format, type, pixels);
}
void glTexSubImage1D(GLenum target, GLint level, GLint xoff, GLsizei w, GLenum format, GLenum type, const GLvoid *pixels)
{
    if (target == GL_TEXTURE_1D)
        glTexSubImage2D(GL_TEXTURE_2D, level, xoff, 0, w, 1, format, type, pixels);
}
void glCopyTexImage1D(GLenum target, GLint level, GLenum internal, GLint x, GLint y, GLsizei w, GLint border)
{
    if (target == GL_TEXTURE_1D)
        glCopyTexImage2D(GL_TEXTURE_2D, level, (GLint)internal, x, y, w, 1, border);
}
void glCopyTexSubImage1D(GLenum target, GLint level, GLint xoff, GLint x, GLint y, GLsizei w)
{
    if (target == GL_TEXTURE_1D)
        glCopyTexSubImage2D(GL_TEXTURE_2D, level, xoff, 0, x, y, w, 1);
}

/* ------------------------------------------------------- selection
 * OpenGL 1.0's selection mode (section 5.2) without hit records (0.5.25): glRenderMode(GL_SELECT)
 * keeps the buffers from being written (the color, depth and stencil write masks off, under an
 * attribute push that the return to GL_RENDER pops), and the return answers 0 hits. The name
 * stack is counted as GL keeps it, the names themselves are not needed. The driver transforms
 * and clips no primitive for a hit record: a program picking by selection finds nothing under the
 * pointer (a gear under the mouse, which the MiSTer does not have).
 * GL_FEEDBACK is taken as GL_SELECT: nothing drawn, nothing written into its buffer. */
#ifndef GL_RENDER
#define GL_RENDER 0x1C00
#define GL_FEEDBACK 0x1C01
#define GL_SELECT 0x1C02
#endif
static GLenum sel_mode = GL_RENDER;
static int sel_names;

void glSelectBuffer(GLsizei size, GLuint *buffer) { (void)size; (void)buffer; }
void glFeedbackBuffer(GLsizei size, GLenum type, GLfloat *buffer) { (void)size; (void)type; (void)buffer; }

GLint glRenderMode(GLenum mode)
{
    if ((mode != GL_RENDER && mode != GL_SELECT && mode != GL_FEEDBACK) || mode == sel_mode)
        return 0;
    if (sel_mode == GL_RENDER) {
        glPushAttrib(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        glDepthMask(GL_FALSE);
        glStencilMask(0);
    } else if (mode == GL_RENDER)
        glPopAttrib();
    sel_mode = mode;
    sel_names = 0;
    return 0;
}

void glInitNames(void) { sel_names = 0; }
void glPushName(GLuint name) { (void)name; if (sel_mode == GL_SELECT) sel_names++; }
void glPopName(void) { if (sel_mode == GL_SELECT && sel_names > 0) sel_names--; }
void glLoadName(GLuint name) { (void)name; }
void glPassThrough(GLfloat token) { (void)token; }
