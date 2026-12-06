/* rawgl.c - The SDK's second example: the driver's own calls, no SDL, the library loaded at run
 * time, as an emulator or a decompilation with a video layer of its own would do it.
 *
 * libGL.so.1 is opened with dlopen and every function taken by name (dlsym; pnd_gl_get_proc for
 * the extensions' functions): the program starts without Pinedra too and can fall back to another
 * renderer. It draws 4-bit paletted tiles (GL_EXT_paletted_texture, a bank of 16 ARGB4444
 * entries as emulated palette RAM has it: docs/09-emulators.md) through a palette that changes
 * every frame, for 20 seconds, then
 * ends with status 0. It reads no input (an emulator has its own; SDL's needs SDL's video).
 */
#include <dlfcn.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "pinedra.h"

/* the driver's calls and the GL ones this program uses, taken by name */
static int (*p_open)(int, int);
static void (*p_swap)(void), (*p_interval)(int), (*p_close)(void);
static void *(*p_proc)(const char *);
static int (*p_gone)(void);
#define GLF(ret, name, args) static ret (*name) args
GLF(void, gClear, (GLbitfield));
GLF(void, gClearColor, (GLfloat, GLfloat, GLfloat, GLfloat));
GLF(void, gViewport, (GLint, GLint, GLsizei, GLsizei));
GLF(void, gMatrixMode, (GLenum));
GLF(void, gLoadIdentity, (void));
GLF(void, gOrtho, (GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble));
GLF(void, gEnable, (GLenum));
GLF(void, gGenTextures, (GLsizei, GLuint *));
GLF(void, gBindTexture, (GLenum, GLuint));
GLF(void, gTexParameteri, (GLenum, GLenum, GLint));
GLF(void, gTexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *));
GLF(void, gColorTableEXT, (GLenum, GLenum, GLsizei, GLenum, GLenum, const void *));
GLF(void, gBegin, (GLenum));
GLF(void, gEnd, (void));
GLF(void, gTexCoord2f, (GLfloat, GLfloat));
GLF(void, gVertex2f, (GLfloat, GLfloat));
GLF(const GLubyte *, gGetString, (GLenum));

static int load(void)
{
    void *lib = dlopen("libGL.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        fprintf(stderr, "rawgl: %s\n", dlerror());
        return 0;
    }
    p_open = (int (*)(int, int))dlsym(lib, "pnd_gl_open");
    p_swap = (void (*)(void))dlsym(lib, "pnd_gl_swap");
    p_interval = (void (*)(int))dlsym(lib, "pnd_gl_swap_interval");
    p_close = (void (*)(void))dlsym(lib, "pnd_gl_close");
    p_proc = (void *(*)(const char *))dlsym(lib, "pnd_gl_get_proc");
    p_gone = (int (*)(void))dlsym(lib, "pnd_gl_core_gone");
    if (!p_open || !p_swap || !p_interval || !p_close || !p_proc || !p_gone) {
        fprintf(stderr, "rawgl: libGL.so.1 is not Pinedra's\n");
        return 0;
    }
    /* OpenGL's own functions by dlsym, the extensions' by pnd_gl_get_proc (which knows their ARB and
     * EXT names too) */
#define GET(v, name) if (!(*(void **)&v = dlsym(lib, name))) { fprintf(stderr, "rawgl: no %s\n", name); return 0; }
#define GETX(v, name) if (!(*(void **)&v = p_proc(name))) { fprintf(stderr, "rawgl: no %s\n", name); return 0; }
    GET(gClear, "glClear") GET(gClearColor, "glClearColor") GET(gViewport, "glViewport")
    GET(gMatrixMode, "glMatrixMode") GET(gLoadIdentity, "glLoadIdentity") GET(gOrtho, "glOrtho")
    GET(gEnable, "glEnable") GET(gGenTextures, "glGenTextures") GET(gBindTexture, "glBindTexture")
    GET(gTexParameteri, "glTexParameteri") GET(gTexImage2D, "glTexImage2D")
    GETX(gColorTableEXT, "glColorTableEXT") GET(gBegin, "glBegin") GET(gEnd, "glEnd")
    GET(gTexCoord2f, "glTexCoord2f") GET(gVertex2f, "glVertex2f") GET(gGetString, "glGetString")
    return 1;
}

int main(void)
{
    const int w = 640, h = 480;
    if (!load())
        return 1;
    if (!p_open(w, h)) {
        fprintf(stderr, "rawgl: no Pinedra core loaded\n");
        return 1;
    }
    p_interval(1);
    printf("rawgl: %s\n", (const char *)gGetString(GL_EXTENSIONS));
    gViewport(0, 0, w, h);
    gMatrixMode(GL_PROJECTION);
    gLoadIdentity();
    gOrtho(0, w, h, 0, -1, 1);
    gMatrixMode(GL_MODELVIEW);
    gLoadIdentity();
    gEnable(GL_TEXTURE_2D);
    /* a 32 x 32 tile of 4-bit indices, one index a byte (rings around its middle) */
    static uint8_t idx[32 * 32];
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++)
            idx[y * 32 + x] = (uint8_t)((int)sqrtf((float)((x - 16) * (x - 16) + (y - 16) * (y - 16))) & 15);
    GLuint tex;
    gGenTextures(1, &tex);
    gBindTexture(GL_TEXTURE_2D, tex);
    gTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX4_EXT, 32, 32, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, idx);
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int frame = 0;; frame++) {
        clock_gettime(CLOCK_MONOTONIC, &t);
        if (t.tv_sec - t0.tv_sec >= 20 || p_gone())
            break;
        /* the palette: a bank of 16 entries in ARGB4444; it turns every frame */
        uint16_t pal[16];
        for (int i = 0; i < 16; i++) {
            int k = (i + frame / 2) & 15, v = k < 8 ? k * 2 : (15 - k) * 2;
            pal[i] = (uint16_t)(0xF000 | (v << 8) | (v << 4) | (k & 1 ? 0 : 3));
        }
        gColorTableEXT(GL_TEXTURE_2D, GL_RGBA4, 16, GL_BGRA, GL_UNSIGNED_SHORT_4_4_4_4_REV, pal);
        gClearColor(0, 0, 0, 1);
        gClear(GL_COLOR_BUFFER_BIT);
        gBegin(GL_QUADS);
        for (int y = 0; y < h; y += 64)
            for (int x = 0; x < w; x += 64) {
                gTexCoord2f(0, 0), gVertex2f((float)x, (float)y);
                gTexCoord2f(1, 0), gVertex2f((float)x + 64, (float)y);
                gTexCoord2f(1, 1), gVertex2f((float)x + 64, (float)y + 64);
                gTexCoord2f(0, 1), gVertex2f((float)x, (float)y + 64);
            }
        gEnd();
        p_swap();
    }
    p_close();
    return 0;
}
