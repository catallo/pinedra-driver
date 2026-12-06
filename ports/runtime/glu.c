/* glu.c - libGLU.so.1 of the ports' runtime: the GLU functions the ports call (DXX-Rebirth,
 * Warzone 2100), with Mesa GLU's arithmetic, on top of the Pinedra driver's libGL.so.1.
 *
 *     gluPerspective       the projection matrix, multiplied onto the current one
 *     gluBuild2DMipmaps    unsigned bytes only: scaled to powers of two (Mesa's nearestPower and
 *                          box filter), then every level by halving with 2x2 averages
 *     gluScaleImage        unsigned bytes only, the same box filter
 *     gluErrorString       the GL and GLU error names
 *     gluLookAt            the viewing matrix, multiplied onto the current one (GLExcess)
 *     gluOrtho2D           glOrtho with near -1 and far 1
 *     gluPickMatrix        the picking region's matrix, multiplied onto the current one, as
 *                          Mesa's (a program picking the gear under the mouse)
 *     gluProject           an object's point to the window and a window's point back to the
 *     gluUnProject         object, by the matrices and the viewport handed in (EDuke32 asks for
 *                          both; nothing of the GL's state is read)
 *     gluNewQuadric ...    quadrics with gluCylinder drawn filled (GLExcess); the other draw
 *                          styles draw nothing
 *     gluNewTess ...       the tessellator is not in this file: Mesa GLU's own (libtess, which
 *                          calls no GL function), linked into the library by build.sh. PrBoom+
 *                          (Doom) cuts every floor and ceiling into triangles with it; until
 *                          2026-11-12 there were empty stand-ins here, for linking only
 *                          (QuesoGLC's text styles that Warzone 2100 does not use) */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "pinedra_gl.h"

#define GLU_INVALID_ENUM 100900
#define GLU_INVALID_VALUE 100901
#define GLU_OUT_OF_MEMORY 100902

void gluPerspective(GLdouble fovy, GLdouble aspect, GLdouble zNear, GLdouble zFar)
{
    GLdouble m[16];
    double radians = fovy / 2 * M_PI / 180;
    double deltaZ = zFar - zNear, sine = sin(radians);
    if (deltaZ == 0 || sine == 0 || aspect == 0)
        return;
    double cotangent = cos(radians) / sine;
    memset(m, 0, sizeof m);
    m[0] = cotangent / aspect;
    m[5] = cotangent;
    m[10] = -(zFar + zNear) / deltaZ;
    m[11] = -1;
    m[14] = -2 * zNear * zFar / deltaZ;
    glMultMatrixd(m);
}

/* Mesa's: in single precision, as GLU 9.0 computes it */
static void normalize3(float v[3])
{
    float r = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (r == 0.0)
        return;
    v[0] /= r;
    v[1] /= r;
    v[2] /= r;
}

static void cross3(const float a[3], const float b[3], float r[3])
{
    r[0] = a[1] * b[2] - a[2] * b[1];
    r[1] = a[2] * b[0] - a[0] * b[2];
    r[2] = a[0] * b[1] - a[1] * b[0];
}

void gluOrtho2D(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top)
{
    glOrtho(left, right, bottom, top, -1.0, 1.0);
}

void gluPickMatrix(GLdouble x, GLdouble y, GLdouble deltax, GLdouble deltay, GLint viewport[4])
{
    if (deltax <= 0 || deltay <= 0)
        return;
    glTranslated((viewport[2] - 2 * (x - viewport[0])) / deltax, (viewport[3] - 2 * (y - viewport[1])) / deltay, 0);
    glScaled(viewport[2] / deltax, viewport[3] / deltay, 1.0);
}

void gluLookAt(GLdouble eyex, GLdouble eyey, GLdouble eyez, GLdouble centerx, GLdouble centery,
               GLdouble centerz, GLdouble upx, GLdouble upy, GLdouble upz)
{
    float forward[3] = { centerx - eyex, centery - eyey, centerz - eyez };
    float up[3] = { upx, upy, upz }, side[3];
    GLfloat m[16];
    normalize3(forward);
    cross3(forward, up, side);              /* side = forward x up */
    normalize3(side);
    cross3(side, forward, up);              /* up = side x forward */
    memset(m, 0, sizeof m);
    m[0] = side[0], m[4] = side[1], m[8] = side[2];
    m[1] = up[0], m[5] = up[1], m[9] = up[2];
    m[2] = -forward[0], m[6] = -forward[1], m[10] = -forward[2];
    m[15] = 1;
    glMultMatrixf(m);
    glTranslated(-eyex, -eyey, -eyez);
}

/* r = M v, the matrix in OpenGL's order (columns one after the other) */
static void mat_vec(const GLdouble m[16], const double v[4], double r[4])
{
    for (int i = 0; i < 4; i++)
        r[i] = m[i] * v[0] + m[4 + i] * v[1] + m[8 + i] * v[2] + m[12 + i] * v[3];
}

/* inv = m^-1 by Gauss-Jordan elimination with the largest pivot of the column; 0 for a
 * singular matrix */
static int mat_invert(const double m[16], double inv[16])
{
    double a[4][8];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            a[r][c] = m[c * 4 + r];
            a[r][4 + c] = r == c;
        }
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++)
            if (fabs(a[r][c]) > fabs(a[p][c]))
                p = r;
        if (a[p][c] == 0.0)
            return 0;
        if (p != c)
            for (int k = 0; k < 8; k++) {
                double t = a[c][k];
                a[c][k] = a[p][k];
                a[p][k] = t;
            }
        double d = a[c][c];
        for (int k = 0; k < 8; k++)
            a[c][k] /= d;
        for (int r = 0; r < 4; r++) {
            double f = a[r][c];
            if (r == c || f == 0.0)
                continue;
            for (int k = 0; k < 8; k++)
                a[r][k] -= f * a[c][k];
        }
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            inv[c * 4 + r] = a[r][4 + c];
    return 1;
}

/* object -> eye -> clip -> normalized device coordinates -> window (depth 0 to 1) */
GLint gluProject(GLdouble objx, GLdouble objy, GLdouble objz, const GLdouble *model, const GLdouble *proj,
                 const GLint *viewport, GLdouble *winx, GLdouble *winy, GLdouble *winz)
{
    double obj[4] = { objx, objy, objz, 1.0 }, eye[4], clip[4];
    mat_vec(model, obj, eye);
    mat_vec(proj, eye, clip);
    if (clip[3] == 0.0)
        return GL_FALSE;
    *winx = viewport[0] + (clip[0] / clip[3] * 0.5 + 0.5) * viewport[2];
    *winy = viewport[1] + (clip[1] / clip[3] * 0.5 + 0.5) * viewport[3];
    *winz = clip[2] / clip[3] * 0.5 + 0.5;
    return GL_TRUE;
}

/* the way back: the window's point to normalized device coordinates, then through the inverse
 * of projection times modelview */
GLint gluUnProject(GLdouble winx, GLdouble winy, GLdouble winz, const GLdouble *model, const GLdouble *proj,
                   const GLint *viewport, GLdouble *objx, GLdouble *objy, GLdouble *objz)
{
    double pm[16], inv[16], obj[4];
    for (int c = 0; c < 4; c++)             /* pm = proj * model, column by column */
        mat_vec(proj, model + c * 4, pm + c * 4);
    if (!mat_invert(pm, inv) || viewport[2] == 0 || viewport[3] == 0)
        return GL_FALSE;
    double ndc[4] = { (winx - viewport[0]) / viewport[2] * 2.0 - 1.0,
                      (winy - viewport[1]) / viewport[3] * 2.0 - 1.0, winz * 2.0 - 1.0, 1.0 };
    mat_vec(inv, ndc, obj);
    if (obj[3] == 0.0)
        return GL_FALSE;
    *objx = obj[0] / obj[3];
    *objy = obj[1] / obj[3];
    *objz = obj[2] / obj[3];
    return GL_TRUE;
}

/* Mesa: the power of two nearest to value (3 * 2^k rounds up) */
static int nearest_power(unsigned value)
{
    int i = 1;
    for (;;) {
        if (value == 1)
            return i;
        if (value == 3)
            return i * 4;
        value >>= 1;
        i *= 2;
    }
}

static int components(GLenum format)
{
    switch (format) {
    case GL_RGBA: return 4;
    case GL_RGB: return 3;
    case GL_LUMINANCE_ALPHA: return 2;
    case GL_LUMINANCE: case GL_ALPHA: return 1;
    default: return 0;
    }
}

/* box filter: every output texel averages the source area it covers */
static void scale(int n, int w, int h, const GLubyte *in, int stride, int nw, int nh, GLubyte *out)
{
    float sx = (float)w / nw, sy = (float)h / nh;
    for (int y = 0; y < nh; y++) {
        float y0 = y * sy, y1 = y0 + sy;
        for (int x = 0; x < nw; x++) {
            float x0 = x * sx, x1 = x0 + sx;
            float acc[4] = { 0, 0, 0, 0 }, area = 0;
            for (int j = (int)y0; j < h && j < y1; j++) {
                float fy = fminf(y1, j + 1) - fmaxf(y0, j);
                for (int i = (int)x0; i < w && i < x1; i++) {
                    float f = fy * (fminf(x1, i + 1) - fmaxf(x0, i));
                    for (int c = 0; c < n; c++)
                        acc[c] += f * in[j * stride + i * n + c];
                    area += f;
                }
            }
            for (int c = 0; c < n; c++)
                out[(y * nw + x) * n + c] = (GLubyte)(acc[c] / area + 0.5f);
        }
    }
}

/* Mesa's halveImage_ubyte (2 x 2, rounded) and halve1Dimage_ubyte (a row or a column: 2, truncated) */
static void halve(int n, int w, int h, const GLubyte *in, GLubyte *out)
{
    int nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
    for (int y = 0; y < nh; y++)
        for (int x = 0; x < nw; x++)
            for (int c = 0; c < n; c++) {
                if (w > 1 && h > 1) {
                    const GLubyte *t = in + ((2 * y) * w + 2 * x) * n + c;
                    out[(y * nw + x) * n + c] = (GLubyte)((t[0] + t[n] + t[w * n] + t[w * n + n] + 2) / 4);
                } else if (w > 1) {
                    const GLubyte *t = in + (2 * x) * n + c;
                    out[x * n + c] = (GLubyte)((t[0] + t[n]) / 2);
                } else {
                    const GLubyte *t = in + (2 * y) * n + c;
                    out[y * n + c] = (GLubyte)((t[0] + t[n]) / 2);
                }
            }
}

GLint gluBuild2DMipmaps(GLenum target, GLint internalFormat, GLsizei width, GLsizei height, GLenum format,
                        GLenum type, const void *data)
{
    int n = components(format);
    if (type != GL_UNSIGNED_BYTE || !n)
        return GLU_INVALID_ENUM;
    if (width < 1 || height < 1)
        return GLU_INVALID_VALUE;
    GLint align = 4, max = 2048;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max);
    int w = nearest_power((unsigned)width), h = nearest_power((unsigned)height);
    while (w > max) w /= 2;
    while (h > max) h /= 2;
    int stride = (width * n + align - 1) / align * align;
    GLubyte *a = malloc((size_t)w * h * n), *b = malloc((size_t)w * h * n);
    if (!a || !b) {
        free(a);
        free(b);
        return GLU_OUT_OF_MEMORY;
    }
    if (w == width && h == height)
        for (int y = 0; y < h; y++)
            memcpy(a + (size_t)y * w * n, (const GLubyte *)data + (size_t)y * stride, (size_t)w * n);
    else
        scale(n, width, height, data, stride, w, h, a);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (int level = 0;; level++) {
        glTexImage2D(target, level, internalFormat, w, h, 0, format, GL_UNSIGNED_BYTE, a);
        if (w == 1 && h == 1)
            break;
        halve(n, w, h, a, b);
        GLubyte *t = a;
        a = b;
        b = t;
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, align);
    free(a);
    free(b);
    return 0;
}

GLint gluScaleImage(GLenum format, GLsizei wIn, GLsizei hIn, GLenum typeIn, const void *dataIn,
                    GLsizei wOut, GLsizei hOut, GLenum typeOut, void *dataOut)
{
    int n = components(format);
    if (typeIn != GL_UNSIGNED_BYTE || typeOut != GL_UNSIGNED_BYTE || !n)
        return GLU_INVALID_ENUM;
    if (wIn < 0 || hIn < 0 || wOut < 0 || hOut < 0)
        return GLU_INVALID_VALUE;
    if (!wIn || !hIn || !wOut || !hOut)
        return 0;
    GLint ualign = 4, palign = 4;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &ualign);
    glGetIntegerv(GL_PACK_ALIGNMENT, &palign);
    int istride = (wIn * n + ualign - 1) / ualign * ualign, ostride = (wOut * n + palign - 1) / palign * palign;
    GLubyte *t = malloc((size_t)wOut * hOut * n);
    if (!t)
        return GLU_OUT_OF_MEMORY;
    scale(n, wIn, hIn, dataIn, istride, wOut, hOut, t);
    for (int y = 0; y < hOut; y++)
        memcpy((GLubyte *)dataOut + (size_t)y * ostride, t + (size_t)y * wOut * n, (size_t)wOut * n);
    free(t);
    return 0;
}

const GLubyte *gluErrorString(GLenum error)
{
    switch (error) {
    case GL_NO_ERROR: return (const GLubyte *)"no error";
    case GL_INVALID_ENUM: return (const GLubyte *)"invalid enumerant";
    case GL_INVALID_VALUE: return (const GLubyte *)"invalid value";
    case GL_INVALID_OPERATION: return (const GLubyte *)"invalid operation";
    case GL_STACK_OVERFLOW: return (const GLubyte *)"stack overflow";
    case GL_STACK_UNDERFLOW: return (const GLubyte *)"stack underflow";
    case GL_OUT_OF_MEMORY: return (const GLubyte *)"out of memory";
    case GLU_INVALID_ENUM: return (const GLubyte *)"invalid enumerant";
    case GLU_INVALID_VALUE: return (const GLubyte *)"invalid value";
    case GLU_OUT_OF_MEMORY: return (const GLubyte *)"out of memory";
    default: return NULL;
    }
}

/* quadrics: Mesa's state and gluCylinder's filled shape, in its order of calls and arithmetic
 * (sines and cosines in double precision, kept in single) */
#define GLU_SMOOTH 100000
#define GLU_FLAT 100001
#define GLU_NONE 100002
#define GLU_FILL 100012
#define GLU_OUTSIDE 100020
#define GLU_INSIDE 100021
#define GLU_ERROR 100103
#define QUAD_CACHE 240

typedef struct GLUquadric {
    GLenum normals, orientation, draw_style;
    GLboolean texture;
    void (*error)(GLenum);
} GLUquadric;

GLUquadric *gluNewQuadric(void)
{
    GLUquadric *q = malloc(sizeof *q);
    if (!q)
        return NULL;
    q->normals = GLU_SMOOTH, q->orientation = GLU_OUTSIDE, q->draw_style = GLU_FILL;
    q->texture = GL_FALSE;
    q->error = NULL;
    return q;
}

void gluDeleteQuadric(GLUquadric *q) { free(q); }
void gluQuadricNormals(GLUquadric *q, GLenum normals) { q->normals = normals; }
void gluQuadricTexture(GLUquadric *q, GLboolean texture) { q->texture = texture; }
void gluQuadricOrientation(GLUquadric *q, GLenum orientation) { q->orientation = orientation; }
void gluQuadricDrawStyle(GLUquadric *q, GLenum style) { q->draw_style = style; }

void gluQuadricCallback(GLUquadric *q, GLenum which, void (*fn)(void))
{
    if (which == GLU_ERROR)
        q->error = (void (*)(GLenum))fn;
}

void gluCylinder(GLUquadric *q, GLdouble baseRadius, GLdouble topRadius, GLdouble height, GLint slices,
                 GLint stacks)
{
    GLfloat sinc[QUAD_CACHE], cosc[QUAD_CACHE], sinc2[QUAD_CACHE], cosc2[QUAD_CACHE];
    GLfloat sinc3[QUAD_CACHE], cosc3[QUAD_CACHE];
    if (slices >= QUAD_CACHE)
        slices = QUAD_CACHE - 1;
    if (slices < 2 || stacks < 1 || baseRadius < 0.0 || topRadius < 0.0 || height < 0.0) {
        if (q->error)
            q->error(GLU_INVALID_VALUE);
        return;
    }
    GLfloat deltaRadius = baseRadius - topRadius;
    GLfloat length = sqrt(deltaRadius * deltaRadius + height * height);
    if (length == 0.0) {
        if (q->error)
            q->error(GLU_INVALID_VALUE);
        return;
    }
    if (q->draw_style != GLU_FILL)
        return;
    GLfloat zNormal = deltaRadius / length, xyNormalRatio = height / length;
    GLfloat sign = q->orientation == GLU_OUTSIDE ? xyNormalRatio : -xyNormalRatio;
    for (int i = 0; i < slices; i++) {
        GLfloat angle = 2 * M_PI * i / slices;
        if (q->normals == GLU_SMOOTH) {
            sinc2[i] = sign * sin(angle);
            cosc2[i] = sign * cos(angle);
        }
        sinc[i] = sin(angle);
        cosc[i] = cos(angle);
    }
    if (q->normals == GLU_FLAT)
        for (int i = 0; i < slices; i++) {
            GLfloat angle = 2 * M_PI * (i - 0.5) / slices;
            sinc3[i] = sign * sin(angle);
            cosc3[i] = sign * cos(angle);
        }
    sinc[slices] = sinc[0], cosc[slices] = cosc[0];
    if (q->normals == GLU_SMOOTH)
        sinc2[slices] = sinc2[0], cosc2[slices] = cosc2[0];
    if (q->normals == GLU_FLAT)
        sinc3[slices] = sinc3[0], cosc3[slices] = cosc3[0];
    for (int j = 0; j < stacks; j++) {
        GLfloat zLow = j * height / stacks, zHigh = (j + 1) * height / stacks;
        GLfloat radiusLow = baseRadius - deltaRadius * ((float)j / stacks);
        GLfloat radiusHigh = baseRadius - deltaRadius * ((float)(j + 1) / stacks);
        glBegin(GL_QUAD_STRIP);
        for (int i = 0; i <= slices; i++) {
            if (q->normals == GLU_FLAT)
                glNormal3f(sinc3[i], cosc3[i], zNormal);
            else if (q->normals == GLU_SMOOTH)
                glNormal3f(sinc2[i], cosc2[i], zNormal);
            /* outside: the low ring first; inside: the high one */
            for (int k = 0; k < 2; k++) {
                int high = (q->orientation == GLU_OUTSIDE) == (k == 1);
                if (q->texture)
                    glTexCoord2f(1 - (float)i / slices, (float)(j + high) / stacks);
                GLfloat r = high ? radiusHigh : radiusLow;
                glVertex3f(r * sinc[i], r * cosc[i], high ? zHigh : zLow);
            }
        }
        glEnd();
    }
}
