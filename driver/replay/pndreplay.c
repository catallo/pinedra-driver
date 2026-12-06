/* pndreplay.c - Replays a call stream (driver/tools/trace_to_calls.py) through the
 * Pinedra GL driver, on the core or emulated.
 *
 *     pndreplay [options] CALLS.pndc      (- reads the call stream from stdin)
 *       --emulate            no hardware: the packets go nowhere (with --canon: the check
 *                            against the Python driver, driver/tools/canon_log.py)
 *       --canon FILE         canonical packet log
 *       --frames N           stop after N frames
 *       --size WxH           framebuffer (1024x768)
 *       --trace-size WxH     the traced window (viewports and scissors are scaled)
 *       --fb N               1: every frame into framebuffer 0 (as the model); 2: alternate
 *       --no-msaa
 *       --no-alpha           the window without alpha (the driver's PND_ALPHA_BITS=0, SPEC D51)
 *       --dump F:FILE        after frame F has rendered, its framebuffer into FILE (raw)
 *       --stats              a line per frame: wall and CPU time, waits for the core, its cycles
 *       --from F             the summary counts frames from F on
 *       --dry                decode the calls only (the replayer's own cost)
 *       --copy-thread        the stores into the FPGA's memory from a thread on core 1
 *       --fast               the fast path (binary32, indexed draws; not the model's packets)
 *       --thread             the calls through the driver thread's queue (doc/DRIVER_THREAD.md), the
 *                            driver on core 1; the summary gives its CPU time a frame
 *       --capture F:DIR      with --emulate: frame F as a whole-core test into DIR
 *                            (driver/tools/render_capture.py renders it through the model)
 *       --safe N             a CRT's visible area, N percent (PND_SAFE; not with --trace-size): a
 *                            --size of 640x480's reduced size in 640x480, 640x480 reduced
 *       --half-lines         240p (PND_240P; not with --trace-size): a --size of 640x480 drawn into
 *                            640x240, every line of two
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../include/pinedra_gl.h"
#include "../src/dev.h"
#include "../src/thread.h"

typedef struct {
    char tag;
    int64_t i;
    double f;
    const uint8_t *p;
    uint32_t n;
} arg;

/* the call stream, read in order: a file, or stdin ("-") */
typedef struct {
    FILE *f;
    uint64_t off;
} rd;

static int rd_bytes(rd *r, void *dst, size_t n)
{
    size_t k = fread(dst, 1, n, r->f);
    r->off += k;
    return k == n;
}

/* zero padding to a multiple of 8 from the stream's start */
static void rd_pad(rd *r)
{
    uint8_t z[8];
    size_t pad = (8 - r->off % 8) % 8;
    if (pad)
        rd_bytes(r, z, pad);
}

#define MAXARGS 16
#define RING 32                         /* trace_to_calls.py's RING and RING_MIN */
#define RING_MIN 4096

static int64_t I(const arg *a, int na, int k)
{
    if (k >= na)
        return 0;
    return a[k].tag == 'i' ? a[k].i : a[k].tag == 'f' ? (int64_t)a[k].f : 0;
}

static double D(const arg *a, int na, int k)
{
    if (k >= na)
        return 0.0;
    return a[k].tag == 'f' ? a[k].f : a[k].tag == 'i' ? (double)a[k].i : 0.0;
}

/* a blob argument: its pointer, its length set as the call's extent */
static const void *P(const arg *a, int na, int k)
{
    if (k >= na || a[k].tag != 'b') {
        pnd_gl_extent(0);
        return NULL;
    }
    pnd_gl_extent(a[k].n);
    return a[k].p;
}

/* a list argument as floats / doubles / ints (up to max values; the count is returned) */
static unsigned LF(const arg *a, int na, int k, float *out, unsigned max)
{
    unsigned n = 0;
    if (k < na && a[k].tag == 'l')
        for (; n < a[k].n && n < max; n++) {
            double d;
            memcpy(&d, a[k].p + 8 * n, 8);
            out[n] = (float)d;
        }
    for (unsigned i = n; i < max; i++)
        out[i] = 0.0f;
    return n;
}

static unsigned LD(const arg *a, int na, int k, double *out, unsigned max)
{
    unsigned n = 0;
    if (k < na && a[k].tag == 'l')
        for (; n < a[k].n && n < max; n++)
            memcpy(&out[n], a[k].p + 8 * n, 8);
    for (unsigned i = n; i < max; i++)
        out[i] = 0.0;
    return n;
}

static unsigned LI(const arg *a, int na, int k, GLint *out, unsigned max)
{
    double d[64];
    unsigned n = LD(a, na, k, d, max < 64 ? max : 64);
    for (unsigned i = 0; i < max && i < 64; i++)
        out[i] = (GLint)d[i];
    return n;
}

enum {
    H_NONE,
#define F(name) H_##name,
#include "funcs.h"
#undef F
    H_COUNT
};

static const char *hnames[] = {
    "",
#define F(name) #name,
#include "funcs.h"
#undef F
};

static void dispatch(int h, const arg *a, int na)
{
    float f[16];
    double d[16];
    GLint iv[16];
#define A(k) I(a, na, k)
#define X(k) D(a, na, k)
    switch (h) {
    case H_glActiveTexture: case H_glActiveTextureARB: glActiveTexture(A(0)); break;
    case H_glAlphaFunc: glAlphaFunc(A(0), (GLfloat)X(1)); break;
    case H_glArrayElement: glArrayElement(A(0)); break;
    case H_glBegin: glBegin(A(0)); break;
    case H_glCallList: glCallList(A(0)); break;
    case H_glCallLists: {
        const void *p = P(a, na, 2);
        if (p) {
            glCallLists(A(0), A(1), p);
        } else {
            double dd[256];
            GLuint ids[256];
            unsigned n = LD(a, na, 2, dd, 256);
            for (unsigned i = 0; i < n; i++)
                ids[i] = (GLuint)dd[i];
            glCallLists((GLsizei)n, GL_UNSIGNED_INT, ids);
        }
        break;
    }
    case H_glDeleteLists: glDeleteLists(A(0), A(1)); break;
    case H_glEndList: glEndList(); break;
    case H_glGenLists: glGenLists(A(0)); break;
    case H_glIsList: glIsList(A(0)); break;
    case H_glNewList: glNewList(A(0), A(1)); break;
    case H_glPopAttrib: glPopAttrib(); break;
    case H_glPopClientAttrib: glPopClientAttrib(); break;
    case H_glPushAttrib: glPushAttrib(A(0)); break;
    case H_glPushClientAttrib: glPushClientAttrib(A(0)); break;
    case H_glVertex2iv: case H_glVertex2sv: LI(a, na, 0, iv, 2); glVertex2iv(iv); break;
    case H_glVertex3iv: case H_glVertex3sv: LI(a, na, 0, iv, 3); glVertex3iv(iv); break;
    case H_glVertex3s: glVertex3s((GLshort)A(0), (GLshort)A(1), (GLshort)A(2)); break;
    case H_glBindTexture: glBindTexture(A(0), A(1)); break;
    case H_glBlendColor: glBlendColor(X(0), X(1), X(2), X(3)); break;
    case H_glBlendEquation: glBlendEquation(A(0)); break;
    case H_glBlendFunc: glBlendFunc(A(0), A(1)); break;
    case H_glBlendFuncSeparate: glBlendFuncSeparate(A(0), A(1), A(2), A(3)); break;
    case H_glClear: glClear(A(0)); break;
    case H_glClearColor: glClearColor(X(0), X(1), X(2), X(3)); break;
    case H_glClearDepth: case H_glClearDepthf: glClearDepth(X(0)); break;
    case H_glClearStencil: glClearStencil(A(0)); break;
    case H_glClientActiveTexture: case H_glClientActiveTextureARB: glClientActiveTexture(A(0)); break;
    case H_glColor3d: case H_glColor3f: glColor3d(X(0), X(1), X(2)); break;
    case H_glColor4d: case H_glColor4f: glColor4d(X(0), X(1), X(2), X(3)); break;
    case H_glColor3dv: case H_glColor3fv: LD(a, na, 0, d, 3); glColor3dv(d); break;
    case H_glColor4dv: case H_glColor4fv: LD(a, na, 0, d, 4); glColor4dv(d); break;
    case H_glColor3ub: glColor3ub(A(0), A(1), A(2)); break;
    case H_glColor4ub: glColor4ub(A(0), A(1), A(2), A(3)); break;
    case H_glColor3ubv: LI(a, na, 0, iv, 3); glColor3ub(iv[0], iv[1], iv[2]); break;
    case H_glColor4ubv: LI(a, na, 0, iv, 4); glColor4ub(iv[0], iv[1], iv[2], iv[3]); break;
    case H_glColorMask: glColorMask(A(0), A(1), A(2), A(3)); break;
    case H_glColorMaterial: glColorMaterial(A(0), A(1)); break;
    case H_glColorPointer: { const void *p = P(a, na, 3); glColorPointer(A(0), A(1), A(2), p); break; }
    case H_glCompressedTexImage2D: { const void *p = P(a, na, 7); glCompressedTexImage2D(A(0), A(1), A(2), A(3), A(4), A(5), A(6), p); break; }
    case H_glColorTableEXT: { const void *p = P(a, na, 5); glColorTableEXT(A(0), A(1), A(2), A(3), A(4), p); break; }
    case H_glColorSubTableEXT: { const void *p = P(a, na, 5); glColorSubTableEXT(A(0), A(1), A(2), A(3), A(4), p); break; }
    case H_glCopyTexImage2D: glCopyTexImage2D(A(0), A(1), A(2), A(3), A(4), A(5), A(6), A(7)); break;
    case H_glCopyTexSubImage2D: glCopyTexSubImage2D(A(0), A(1), A(2), A(3), A(4), A(5), A(6), A(7)); break;
    case H_glCullFace: glCullFace(A(0)); break;
    case H_glDeleteTextures: {
        GLuint ids[256];
        double dd[256];
        unsigned n = LD(a, na, 1, dd, 256);
        for (unsigned i = 0; i < n; i++)
            ids[i] = (GLuint)dd[i];
        glDeleteTextures(n, ids);
        break;
    }
    case H_glDepthFunc: glDepthFunc(A(0)); break;
    case H_glDepthMask: glDepthMask(A(0)); break;
    case H_glDepthRange: case H_glDepthRangef: glDepthRange(X(0), X(1)); break;
    case H_glClipPlane: case H_glClipPlanef: LD(a, na, 1, d, 4); glClipPlane(A(0), d); break;
    case H_glDisable: glDisable(A(0)); break;
    case H_glDisableClientState: glDisableClientState(A(0)); break;
    case H_glDrawArrays: glDrawArrays(A(0), A(1), A(2)); break;
    case H_glDrawElements: { const void *p = P(a, na, 3); glDrawElements(A(0), A(1), A(2), p); break; }
    case H_glDrawRangeElements: { const void *p = P(a, na, 5); glDrawRangeElements(A(0), A(1), A(2), A(3), A(4), p); break; }
    case H_glEnable: glEnable(A(0)); break;
    case H_glEnableClientState: glEnableClientState(A(0)); break;
    case H_glEnd: glEnd(); break;
    case H_glFinish: glFinish(); break;
    case H_glFlush: glFlush(); break;
    case H_glFogCoordd: case H_glFogCoordf: glFogCoordd(X(0)); break;
    case H_glFogf: glFogf(A(0), X(1)); break;
    case H_glFogi: glFogi(A(0), A(1)); break;
    case H_glFogfv: LF(a, na, 1, f, 4); glFogfv(A(0), f); break;
    case H_glFogiv: LI(a, na, 1, iv, 4); glFogiv(A(0), iv); break;
    case H_glFrontFace: glFrontFace(A(0)); break;
    case H_glFrustum: case H_glFrustumf: glFrustum(X(0), X(1), X(2), X(3), X(4), X(5)); break;
    case H_glGenTextures: {
        GLuint ids[256];
        double dd[256];
        unsigned n = LD(a, na, 1, dd, 256);
        for (unsigned i = 0; i < n; i++)
            ids[i] = (GLuint)dd[i];
        pnd_gl_gen_textures_given(n, ids);
        break;
    }
    /* a framebuffer object's and a renderbuffer's names are the driver's own, in the order asked
     * for: the trace's too where the program made nothing else before (Mesa counts from 1 as well) */
    case H_glGenFramebuffersEXT: { GLuint ids[64]; glGenFramebuffersEXT(A(0) < 64 ? A(0) : 64, ids); break; }
    case H_glGenRenderbuffersEXT: { GLuint ids[64]; glGenRenderbuffersEXT(A(0) < 64 ? A(0) : 64, ids); break; }
    case H_glBindFramebufferEXT: glBindFramebufferEXT(A(0), A(1)); break;
    case H_glBindRenderbufferEXT: glBindRenderbufferEXT(A(0), A(1)); break;
    case H_glRenderbufferStorageEXT: glRenderbufferStorageEXT(A(0), A(1), A(2), A(3)); break;
    case H_glFramebufferRenderbufferEXT: glFramebufferRenderbufferEXT(A(0), A(1), A(2), A(3)); break;
    case H_glFramebufferTexture2DEXT: glFramebufferTexture2DEXT(A(0), A(1), A(2), A(3), A(4)); break;
    case H_glCheckFramebufferStatusEXT: (void)glCheckFramebufferStatusEXT(A(0)); break;
    case H_glBlitFramebufferEXT: glBlitFramebufferEXT(A(0), A(1), A(2), A(3), A(4), A(5), A(6), A(7), A(8), A(9)); break;
    case H_glHint: glHint(A(0), A(1)); break;
    case H_glLightf: case H_glLighti: glLightf(A(0), A(1), X(2)); break;
    case H_glLightfv: case H_glLightiv: LF(a, na, 2, f, 4); glLightfv(A(0), A(1), f); break;
    case H_glLightModelf: case H_glLightModeli: glLightModelf(A(0), X(1)); break;
    case H_glLightModelfv: case H_glLightModeliv: LF(a, na, 1, f, 4); glLightModelfv(A(0), f); break;
    case H_glLineStipple: glLineStipple(A(0), (GLushort)A(1)); break;
    case H_glLineWidth: glLineWidth(X(0)); break;
    case H_glLoadIdentity: glLoadIdentity(); break;
    case H_glLoadMatrixd: LD(a, na, 0, d, 16); glLoadMatrixd(d); break;
    /* the float call as a game makes it (its repeats are dropped at the entry: shadow_same_glLoadMatrixf) */
    case H_glLoadMatrixf: LF(a, na, 0, f, 16); glLoadMatrixf(f); break;
    case H_glLoadTransposeMatrixf: LF(a, na, 0, f, 16); glLoadTransposeMatrixf(f); break;
    case H_glLogicOp: glLogicOp(A(0)); break;
    case H_glMaterialf: case H_glMateriali: glMaterialf(A(0), A(1), X(2)); break;
    case H_glMaterialfv: case H_glMaterialiv: LF(a, na, 2, f, 4); glMaterialfv(A(0), A(1), f); break;
    case H_glMatrixMode: glMatrixMode(A(0)); break;
    case H_glMultMatrixd: case H_glMultMatrixf: LD(a, na, 0, d, 16); glMultMatrixd(d); break;
    case H_glMultiTexCoord2f: case H_glMultiTexCoord2fARB: glMultiTexCoord2f(A(0), X(1), X(2)); break;
    case H_glMultiTexCoord2fv: case H_glMultiTexCoord2fvARB: LF(a, na, 1, f, 2); glMultiTexCoord2fv(A(0), f); break;
    case H_glNormal3d: case H_glNormal3f: glNormal3d(X(0), X(1), X(2)); break;
    case H_glNormal3dv: case H_glNormal3fv: LD(a, na, 0, d, 3); glNormal3dv(d); break;
    case H_glNormalPointer: { const void *p = P(a, na, 2); glNormalPointer(A(0), A(1), p); break; }
    case H_glOrtho: case H_glOrthof: glOrtho(X(0), X(1), X(2), X(3), X(4), X(5)); break;
    case H_glPixelStorei: glPixelStorei(A(0), A(1)); break;
    case H_glPointParameterf: case H_glPointParameterx: glPointParameterf(A(0), X(1)); break;
    case H_glPointParameterfv: case H_glPointParameterxv: {
        unsigned n = LF(a, na, 1, f, 4);
        pnd_gl_extent(n * sizeof(GLfloat));
        glPointParameterfv(A(0), f);
        break;
    }
    case H_glPointSize: glPointSize(X(0)); break;
    case H_glPolygonOffset: glPolygonOffset(X(0), X(1)); break;
    case H_glPolygonMode: glPolygonMode(A(0), A(1)); break;
    case H_glPopMatrix: glPopMatrix(); break;
    case H_glPushMatrix: glPushMatrix(); break;
    case H_glRectf: case H_glRecti: glRectf(X(0), X(1), X(2), X(3)); break;
    case H_glRotated: case H_glRotatef: glRotated(X(0), X(1), X(2), X(3)); break;
    case H_glSampleCoverage: glSampleCoverage(X(0), A(1)); break;
    case H_glScaled: case H_glScalef: glScaled(X(0), X(1), X(2)); break;
    case H_glScissor: glScissor(A(0), A(1), A(2), A(3)); break;
    case H_glShadeModel: glShadeModel(A(0)); break;
    case H_glStencilFunc: glStencilFunc(A(0), A(1), A(2)); break;
    case H_glStencilMask: glStencilMask(A(0)); break;
    case H_glStencilOp: glStencilOp(A(0), A(1), A(2)); break;
    case H_glTexCoord2d: case H_glTexCoord2f: case H_glTexCoord2i: glTexCoord2d(X(0), X(1)); break;
    case H_glTexCoord2dv: case H_glTexCoord2fv: LD(a, na, 0, d, 2); glTexCoord2dv(d); break;
    case H_glTexCoord3f: glTexCoord3f(X(0), X(1), X(2)); break;
    case H_glTexCoord4f: glTexCoord4f(X(0), X(1), X(2), X(3)); break;
    case H_glTexCoordPointer: { const void *p = P(a, na, 3); glTexCoordPointer(A(0), A(1), A(2), p); break; }
    case H_glTexEnvf: glTexEnvf(A(0), A(1), X(2)); break;
    case H_glTexEnvi: glTexEnvi(A(0), A(1), A(2)); break;
    case H_glTexGeni: glTexGeni(A(0), A(1), A(2)); break;
    case H_glTexGenf: glTexGenf(A(0), A(1), (GLfloat)X(2)); break;
    case H_glTexGend: glTexGend(A(0), A(1), X(2)); break;
    case H_glTexGeniv: case H_glTexGenfv: case H_glTexGendv: LD(a, na, 2, d, 4); glTexGendv(A(0), A(1), d); break;
    case H_glTexEnvfv: LF(a, na, 2, f, 4); glTexEnvfv(A(0), A(1), f); break;
    case H_glTexEnviv: LI(a, na, 2, iv, 4); glTexEnviv(A(0), A(1), iv); break;
    case H_glTexImage2D: { const void *p = P(a, na, 8); glTexImage2D(A(0), A(1), A(2), A(3), A(4), A(5), A(6), A(7), p); break; }
    case H_glTexParameterf: glTexParameterf(A(0), A(1), X(2)); break;
    case H_glTexParameteri: glTexParameteri(A(0), A(1), A(2)); break;
    case H_glTexParameterfv: LF(a, na, 2, f, 1); glTexParameterfv(A(0), A(1), f); break;
    case H_glTexParameteriv: LI(a, na, 2, iv, 1); glTexParameteriv(A(0), A(1), iv); break;
    case H_glTexSubImage2D: { const void *p = P(a, na, 8); glTexSubImage2D(A(0), A(1), A(2), A(3), A(4), A(5), A(6), A(7), p); break; }
    case H_glTranslated: case H_glTranslatef: glTranslated(X(0), X(1), X(2)); break;
    case H_glVertex2d: case H_glVertex2f: case H_glVertex2i: case H_glVertex2s: glVertex2d(X(0), X(1)); break;
    case H_glVertex3d: case H_glVertex3f: case H_glVertex3i: glVertex3d(X(0), X(1), X(2)); break;
    case H_glVertex4f: glVertex4d(X(0), X(1), X(2), X(3)); break;
    case H_glVertex2dv: case H_glVertex2fv: LD(a, na, 0, d, 2); glVertex2dv(d); break;
    case H_glVertex3dv: case H_glVertex3fv: LD(a, na, 0, d, 3); glVertex3dv(d); break;
    case H_glVertex4fv: LD(a, na, 0, d, 4); glVertex4d(d[0], d[1], d[2], d[3]); break;
    case H_glVertexPointer: { const void *p = P(a, na, 3); glVertexPointer(A(0), A(1), A(2), p); break; }
    case H_glViewport: glViewport(A(0), A(1), A(2), A(3)); break;
    case H_glLockArraysEXT: glLockArraysEXT(A(0), A(1)); break;
    case H_glUnlockArraysEXT: glUnlockArraysEXT(); break;
    case H_gluPerspective: gluPerspective(X(0), X(1), X(2), X(3)); break;
    case H_gluLookAt: gluLookAt(X(0), X(1), X(2), X(3), X(4), X(5), X(6), X(7), X(8)); break;
    case H_glGetError: break;
    case H_glOrderKeyPointerPND: { const void *p = P(a, na, 2); glOrderKeyPointerPND(A(0), A(1), p); break; }
    case H_glPointSizePointerOES: { const void *p = P(a, na, 2); glPointSizePointerOES(A(0), A(1), p); break; }
    case H_glOrderKeyfPND: glOrderKeyfPND((GLfloat)X(0)); break;
    case H_glOrderParameterfPND: glOrderParameterfPND(A(0), (GLfloat)X(1)); break;
    case H_glWindowOriginPND: glWindowOriginPND(A(0)); break;
    case H_glCullMinAreaPND: glCullMinAreaPND((GLfloat)X(0)); break;
    }
#undef A
#undef X
}

static void usage(void)
{
    fprintf(stderr, "usage: pndreplay [--emulate] [--canon FILE] [--frames N] [--size WxH] [--trace-size WxH]\n"
                    "                 [--fb 1|2] [--no-msaa] [--no-alpha] [--dump F:FILE]... [--stats] [--from F] [--dry]\n"
                    "                 [--copy-thread] [--fast] [--capture F:DIR] [--safe N] [--half-lines] CALLS.pndc\n");
    exit(2);
}

typedef struct { unsigned frame; const char *file; } dump_req;

/* this thread's CPU time: the replay without the time the stream or the core keeps it waiting */
static double cpu_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return t.tv_sec * 1e6 + t.tv_nsec * 1e-3;
}

/* frame's framebuffer once its fence has passed, into a raw file */
static void dump_frame(pnd_dev *dev, unsigned frame, uint32_t base, int w, int h, const char *file)
{
    dev_fence_wait(dev, frame + 1);
    uint32_t stride = (uint32_t)((w * 4 + 63) / 64) * 64;
    size_t n = (size_t)stride * h;
    uint8_t *buf = malloc(n);
    volatile const uint64_t *src = dev_ptr(dev, base);
    for (size_t i = 0; i < n / 8; i++)
        ((uint64_t *)buf)[i] = src[i];
    FILE *df = fopen(file, "wb");
    if (df) {
        fwrite(buf, 1, n, df);
        fclose(df);
    } else
        perror(file);
    free(buf);
}

int main(int argc, char **argv)
{
    int emulate = 0, stats = 0, dry = 0, fbs = 1, msaa = 1, copy_thread = 0, fast = 0, threaded = 0, no_alpha = 0;
    unsigned max_frames = 0, from = 0, ndump = 0;
    int w = 1024, h = 768, tw = 0, th = 0, safe = 0, half = 0;
    const char *canon = NULL, *path = NULL, *capture_dir = NULL;
    unsigned capture_frame = 0;
    dump_req dumps[64];
    for (int i = 1; i < argc; i++) {
        const char *o = argv[i];
        if (!strcmp(o, "--emulate"))
            emulate = 1;
        else if (!strcmp(o, "--copy-thread"))
            copy_thread = 1;
        else if (!strcmp(o, "--thread"))
            threaded = 1;
        else if (!strcmp(o, "--fast"))
            fast = 1;
        else if (!strcmp(o, "--capture") && i + 1 < argc) {
            char *s = argv[++i], *c = strchr(s, ':');
            if (!c)
                usage();
            *c = 0;
            capture_frame = strtoul(s, 0, 0);
            capture_dir = c + 1;
        }
        else if (!strcmp(o, "--canon") && i + 1 < argc)
            canon = argv[++i];
        else if (!strcmp(o, "--frames") && i + 1 < argc)
            max_frames = strtoul(argv[++i], 0, 0);
        else if (!strcmp(o, "--size") && i + 1 < argc)
            sscanf(argv[++i], "%dx%d", &w, &h);
        else if (!strcmp(o, "--trace-size") && i + 1 < argc)
            sscanf(argv[++i], "%dx%d", &tw, &th);
        else if (!strcmp(o, "--safe") && i + 1 < argc)
            safe = atoi(argv[++i]);
        else if (!strcmp(o, "--half-lines"))
            half = 1;
        else if (!strcmp(o, "--fb") && i + 1 < argc)
            fbs = atoi(argv[++i]);
        else if (!strcmp(o, "--no-msaa"))
            msaa = 0;
        else if (!strcmp(o, "--no-alpha"))
            no_alpha = 1;
        else if (!strcmp(o, "--dump") && i + 1 < argc && ndump < 64) {
            char *s = argv[++i], *c = strchr(s, ':');
            if (!c)
                usage();
            *c = 0;
            dumps[ndump++] = (dump_req){ strtoul(s, 0, 0), c + 1 };
        } else if (!strcmp(o, "--stats"))
            stats = 1;
        else if (!strcmp(o, "--from") && i + 1 < argc)
            from = strtoul(argv[++i], 0, 0);
        else if (!strcmp(o, "--dry"))
            dry = 1;
        else if (o[0] == '-' && o[1])
            usage();
        else
            path = o;
    }
    if (!path)
        usage();

    rd r = { strcmp(path, "-") ? fopen(path, "rb") : stdin, 0 };
    if (!r.f) {
        perror(path);
        return 1;
    }
    setvbuf(r.f, NULL, _IOFBF, 1 << 20);
    uint8_t magic[4];
    uint32_t ver, nf;
    if (!rd_bytes(&r, magic, 4) || memcmp(magic, "PNDC", 4) || !rd_bytes(&r, &ver, 4) || !rd_bytes(&r, &nf, 4)) {
        fprintf(stderr, "%s: not a call stream\n", path);
        return 1;
    }
    int *fmap = calloc(nf, sizeof(int));
    char **fname = calloc(nf, sizeof(char *));
    unsigned long *unsup = calloc(nf, sizeof(unsigned long));
    for (uint32_t i = 0; i < nf; i++) {
        uint8_t len;
        rd_bytes(&r, &len, 1);
        fname[i] = calloc(1, len + 1u);
        rd_bytes(&r, fname[i], len);
        for (int k = 1; k < H_COUNT; k++)
            if (!strcmp(fname[i], hnames[k]))
                fmap[i] = k;
    }
    rd_pad(&r);

    FILE *cf = NULL;
    if (canon && !(cf = fopen(canon, "w"))) {
        perror(canon);
        return 1;
    }
    pnd_dev *dev = NULL;
    if (!dry) {
        dev = dev_open(emulate, copy_thread && !emulate);
        pnd_gl_config cfg = { w, h, msaa, 1, fbs, { 1.0, 1.0 }, cf, capture_dir, capture_frame, fast, safe, 0, half, 0, no_alpha };
        if (tw > 0 && th > 0)
            cfg.vp_scale[0] = (double)w / tw, cfg.vp_scale[1] = (double)h / th;
        pnd_gl_create(dev, &cfg);
        if (threaded && !pnd_thread_start(1)) {
            fprintf(stderr, "the driver thread did not start\n");
            return 1;
        }
    }

    arg a[MAXARGS];
    int ref[MAXARGS] = { 0 };           /* the argument is a ring slot's blob ('r') */
    /* the client arrays' data stays until the array is set again (vertex, normal, color, tex 0, tex 1,
     * the keys of GL_PND_ordered_translucency, the point sizes of GL_OES_point_size_array) */
    uint8_t *kept[7] = { 0 }, *pool[MAXARGS] = { 0 };
    size_t kcap[7] = { 0 }, pcap[MAXARGS] = { 0 };
    /* version 2: the large blobs' ring (driver/tools/trace_to_calls.py), a reference points into it */
    uint8_t *ring[RING] = { 0 };
    size_t ring_cap[RING] = { 0 };
    uint32_t ring_n[RING] = { 0 }, ring_next = 0;
    int client_unit = 0;
    unsigned frame = 0;
    unsigned long calls = 0;
    double t_start = dev_now_us(), t_frame = t_start, c_frame = cpu_us();
    double wait_sum = 0, wall_sum = 0, thr_sum = 0, copy_from = 0, drv_from = 0;
    unsigned counted = 0;
    for (;;) {
        uint16_t fi;
        if (!rd_bytes(&r, &fi, 2))
            break;
        if (fi == 0xFFFF) {
            double w0 = dev_wait_us;
            if (!dry)
                pnd_gl_swap();
            double now = dev_now_us(), wall = now - t_frame, waited = dev_wait_us - w0, thr = cpu_us() - c_frame;
            uint32_t gframes = 0, gcycles = 0;
            if (dev)
                dev_status(dev, &gframes, &gcycles);
            if (stats)
                printf("frame %5u  wall %7.2f ms  cpu %7.2f ms  wait %6.2f ms  | core: frame %u, %u cycles (%.1f fps)\n",
                       frame, wall / 1e3, thr / 1e3, waited / 1e3, gframes, gcycles,
                       gcycles ? 1e8 / gcycles : 0.0);
            if (frame >= from)
                wait_sum += waited, wall_sum += wall, thr_sum += thr, counted++;
            for (unsigned k = 0; k < ndump; k++)
                if (dumps[k].frame == frame && dev && !emulate)
                    dump_frame(dev, frame, pnd_fb(frame % (unsigned)(fbs < 1 ? 1 : fbs > 4 ? 4 : fbs)), w, h, dumps[k].file);
            frame++;
            t_frame = dev_now_us();
            c_frame = cpu_us();
            if (frame == from && dev)
                copy_from = dev_copy_cpu_us(dev), drv_from = thread_cpu_us;
            if (max_frames && frame >= max_frames)
                break;
            continue;
        }
        uint8_t na;
        if (fi >= nf || !rd_bytes(&r, &na, 1) || na > MAXARGS) {
            fprintf(stderr, "bad record at byte %llu\n", (unsigned long long)r.off);
            return 1;
        }
        for (int k = 0; k < na; k++) {
            arg *x = &a[k];
            ref[k] = 0;
            if (!rd_bytes(&r, &x->tag, 1)) {
                fprintf(stderr, "truncated call stream\n");
                return 1;
            }
            switch (x->tag) {
            case 'i': rd_bytes(&r, &x->i, 8); break;
            case 'f': rd_bytes(&r, &x->f, 8); break;
            case 'n': break;
            case 'b': case 'l': {
                rd_bytes(&r, &x->n, 4);
                rd_pad(&r);
                /* a buffer per argument position, kept from call to call: no allocation per call */
                size_t n = x->tag == 'b' ? x->n : 8 * (size_t)x->n;
                if (pcap[k] < n) {
                    pcap[k] = n + n / 2 + 64;
                    pool[k] = realloc(pool[k], pcap[k]);
                }
                if (!rd_bytes(&r, pool[k], n)) {
                    fprintf(stderr, "truncated call stream\n");
                    return 1;
                }
                x->p = pool[k];
                rd_pad(&r);
                if (ver >= 2 && x->tag == 'b' && x->n >= RING_MIN) {
                    uint32_t q = ring_next++ % RING;
                    if (ring_cap[q] < n) {
                        ring_cap[q] = n + n / 2;
                        ring[q] = realloc(ring[q], ring_cap[q]);
                    }
                    memcpy(ring[q], x->p, n);
                    ring_n[q] = (uint32_t)n;
                }
                break;
            }
            case 'r': {
                uint32_t q, len;
                rd_bytes(&r, &q, 4);
                rd_bytes(&r, &len, 4);
                if (q >= RING || !ring[q] || len > ring_n[q]) {
                    fprintf(stderr, "bad blob reference at byte %llu\n", (unsigned long long)r.off);
                    return 1;
                }
                /* the slot stays until RING large blobs later: past the draw that reads it */
                x->tag = 'b', x->p = ring[q], x->n = len, ref[k] = 1;
                break;
            }
            default:
                fprintf(stderr, "bad argument tag %02x at byte %llu\n", x->tag, (unsigned long long)r.off);
                return 1;
            }
        }
        calls++;
        int h_ = fmap[fi], keep = -1, karg = 3;
        if (h_ == H_glVertexPointer)
            keep = 0;
        else if (h_ == H_glNormalPointer)
            keep = 1, karg = 2;
        else if (h_ == H_glColorPointer)
            keep = 2;
        else if (h_ == H_glTexCoordPointer)
            keep = 3 + client_unit;
        else if (h_ == H_glOrderKeyPointerPND)
            keep = 5, karg = 2;
        else if (h_ == H_glPointSizePointerOES)
            keep = 6, karg = 2;
        else if (h_ == H_glClientActiveTexture || h_ == H_glClientActiveTextureARB)
            client_unit = (int)(I(a, na, 0) - GL_TEXTURE0) & 1;
        if (!dry) {
            if (h_)
                dispatch(h_, a, na);
            else {
                unsup[fi]++;
                pnd_gl_unsupported(fname[fi]);
            }
        }
        if (keep >= 0 && karg < na && a[karg].tag == 'b' && !ref[karg]) {
            /* the array's data stays where the driver points; its old buffer goes to the pool */
            uint8_t *b = kept[keep];
            size_t c = kcap[keep];
            kept[keep] = pool[karg], kcap[keep] = pcap[karg];
            pool[karg] = b, pcap[karg] = c;
        }
    }
    double total = dev_now_us() - t_start;
    if (dev)
        dev_drain(dev);
    printf("%u frames, %lu calls in %.2f s\n", frame, calls, total / 1e6);
    pnd_thread_stop();
    if (counted)
        printf("frames %u..%u: wall %.2f ms/frame (%.1f fps), CPU %.2f ms/frame (replayer and driver), "
               "waiting %.2f ms/frame, copy thread %.2f ms/frame\n",
               from, frame - 1, wall_sum / counted / 1e3, 1e6 * counted / wall_sum, thr_sum / counted / 1e3,
               wait_sum / counted / 1e3, dev ? (dev_copy_cpu_us(dev) - copy_from) / counted / 1e3 : 0.0);
    if (counted && threaded)
        printf("the driver thread %.2f ms/frame (as of its last swap)\n", (thread_cpu_us - drv_from) / counted / 1e3);
    if (!dry) {
        const pnd_gl_stats *s = pnd_gl_get_stats();
        printf("draws %llu, triangles %llu in / %llu out (%llu clipped), vertex data %.1f MB, state packets %llu, "
               "texture uploads %llu (%.1f MB), binds %llu, clears %llu (%llu of them window-filling rectangles)\n",
               (unsigned long long)s->draws, (unsigned long long)s->triangles_in, (unsigned long long)s->triangles_out,
               (unsigned long long)s->clipped, s->vertex_bytes / 1e6, (unsigned long long)s->state_packets,
               (unsigned long long)s->tex_uploads, s->tex_upload_bytes / 1e6, (unsigned long long)s->tex_binds,
               (unsigned long long)s->clears, (unsigned long long)s->rect_clears);
        printf("a frame at most: %u triangles to the core (frame %u), %.2f MB of vertex data; texture heap up to "
               "%.1f MB, %u waits for room\n", s->tri_frame_max, s->tri_frame_max_at, s->vtx_frame_max / 1048576.0,
               s->tex_heap_top / 1048576.0, s->tex_heap_waits);
        if (s->pal_expansions || s->pal_reuses)
            printf("paletted textures: %u expansions through another palette, %u images bound again\n",
                   s->pal_expansions, s->pal_reuses);
        if (s->tex_direct)
            printf("texture uploads straight from the application's pixels or indices: %u\n", s->tex_direct);
        for (uint32_t i = 0; i < nf; i++)
            if (unsup[i])
                printf("  unsupported: %8lu  %s\n", unsup[i], fname[i]);
        if (dev && !emulate)
            dev_fence_wait(dev, frame);
        pnd_gl_destroy();
        dev_drain(dev);
        if (copy_thread && !emulate) {
            uint64_t st, it;
            double put, rw;
            dev_copy_stats(dev, &st, &it, &put, &rw);
            double cpu = dev_copy_cpu_us(dev);
            printf("copy thread: %.1f MB in %llu items, %.0f ms CPU (%.1f MB/s), ring waits %.0f ms; "
                   "queuing on the caller's side %.0f ms\n", st / 1e6, (unsigned long long)it, cpu / 1e3,
                   st / cpu, rw / 1e3, put / 1e3);
        }
        dev_close(dev);
    }
    if (cf)
        fclose(cf);
    return 0;
}
