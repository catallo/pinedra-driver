/* fbotest.c - Renderbuffers and glBlitFramebufferEXT (gl_draw.c), emulated. One mode a run; the
 * canonical packet log goes to stdout, the checks' verdict to stderr and the exit status:
 *
 *     fbotest MODE [t]            t: with the driver thread
 *
 * Pairs whose logs must be the same (fbotest.sh compares them, with and without the thread):
 *   game-window   five frames drawn into the window
 *   game-fbo      the same as Descent 3 draws its game: an object with a color and a depth
 *                 renderbuffer of the window's size, the window cleared and the whole object
 *                 copied to it before every swap. The object stands for the window.
 *   menu-fbo      Descent 3's menus: a 640 x 480 object in an 800 x 600 window, copied to the
 *                 whole window with GL_LINEAR. The renderbuffer is a surface of its own.
 *   menu-tex      the same picture made by a program itself: a 640 x 480 texture as the object's
 *                 color buffer, drawn into the window as one rectangle
 *   real-fbo      game-fbo with PND_FBO_ALIAS=0: the window-sized renderbuffer a surface of its own
 *   real-tex      that by a program itself, as menu-tex
 *   keep-bound    an object stays bound over the swaps (the swap shows the window, the object's
 *                 surface is drawn into again after it)
 *   keep-rebind   the same with the object bound anew after every swap
 * Checks of their own:
 *   restore       every piece of state a copy touches is as before after it
 *   end           what ends an object's standing for the window: a draw into the window before
 *                 the copy, a copy of a part, a window shown without the copy (each a run of its
 *                 own: end1, end2, end3)
 *   queries       names, sizes, formats, attachments, status */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../include/pinedra_gl.h"
#include "../src/dev.h"
int pnd_thread_start(int core);
void pnd_thread_stop(void);

static int bad;
#define CHECK(c, ...) ((c) ? 0 : (fprintf(stderr, __VA_ARGS__), fputc('\n', stderr), bad++))

static void scene(int k)
{
    glClearColor(0.1f, 0.2f, 0.3f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glBegin(GL_TRIANGLES);
    glColor4f(1, 0, 0, 1); glVertex3f(-0.8f, -0.8f, 0.1f * k);
    glColor4f(0, 1, 0, 1); glVertex3f(0.8f, -0.8f, 0);
    glColor4f(0, 0, 1, 1); glVertex3f(0, 0.8f, -0.1f * k);
    glEnd();
}

/* an object with a color and a depth renderbuffer, as Descent 3 makes its own */
static GLuint make_fbo(int w, int h, GLuint *rb)
{
    GLuint fb = 0;
    glGenFramebuffersEXT(1, &fb);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
    glGenRenderbuffersEXT(1, &rb[0]);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, rb[0]);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGB, w, h);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, rb[0]);
    glGenRenderbuffersEXT(1, &rb[1]);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, rb[1]);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, 0x81A5, w, h);    /* GL_DEPTH_COMPONENT16 */
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, rb[1]);
    GLenum st = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT);
    CHECK(st == GL_FRAMEBUFFER_COMPLETE_EXT, "status %x of a %d x %d object", st, w, h);
    CHECK(fb && rb[0] && rb[1] && rb[0] != rb[1], "names %u %u %u", fb, rb[0], rb[1]);
    return fb;
}

/* the same with a texture of the program's as the color buffer */
static GLuint make_tex_fbo(int w, int h, GLuint *tex)
{
    GLuint fb = 0;
    glGenTextures(1, tex);
    glBindTexture(GL_TEXTURE_2D, *tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffersEXT(1, &fb);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, *tex, 0);
    GLenum st = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT);
    CHECK(st == GL_FRAMEBUFFER_COMPLETE_EXT, "status %x of a texture's object", st);
    return fb;
}

/* the texture over the whole window, as a program draws what glBlitFramebufferEXT copies */
static void quad(GLuint tex, int w, int h)
{
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glMatrixMode(GL_PROJECTION), glPushMatrix(), glLoadIdentity(), glOrtho(0, w, 0, h, -1, 1);
    glMatrixMode(GL_MODELVIEW), glPushMatrix(), glLoadIdentity();
    glViewport(0, 0, w, h);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(0);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0), glVertex2f(0, 0);
    glTexCoord2f(1, 0), glVertex2f((float)w, 0);
    glTexCoord2f(1, 1), glVertex2f((float)w, (float)h);
    glTexCoord2f(0, 1), glVertex2f(0, (float)h);
    glEnd();
    glMatrixMode(GL_MODELVIEW), glPopMatrix();
    glMatrixMode(GL_PROJECTION), glPopMatrix();
    glPopAttrib();
}

/* the state a copy touches, as numbers */
static int state(double *v)
{
    static const GLenum caps[] = { GL_DEPTH_TEST, GL_ALPHA_TEST, GL_BLEND, GL_LIGHTING, GL_FOG, GL_CULL_FACE, GL_STENCIL_TEST,
                                   GL_TEXTURE_2D, GL_SCISSOR_TEST };
    static const GLenum ints[] = { 0x0BA2 /* viewport */, 0x0BA0 /* matrix mode */, 0x8069 /* texture binding */,
                                   0x84E0 /* active texture */, 0x0BE0, 0x0BE1 /* blend */, 0x0B74 /* depth func */,
                                   0x0B72 /* depth mask */, 0x0C23 /* color mask */, 0x0C10 /* scissor box */ };
    static const GLenum mats[] = { 0x0BA7, 0x0BA6, 0x0BA8 };       /* projection, modelview, texture */
    int n = 0;
    for (unsigned i = 0; i < sizeof caps / sizeof caps[0]; i++)
        v[n++] = glIsEnabled(caps[i]);
    for (unsigned i = 0; i < sizeof ints / sizeof ints[0]; i++) {
        GLint q[4] = { 0, 0, 0, 0 };
        glGetIntegerv(ints[i], q);
        for (int k = 0; k < 4; k++)
            v[n++] = q[k];
    }
    for (unsigned i = 0; i < sizeof mats / sizeof mats[0]; i++) {
        GLfloat m[16] = { 0 };
        glGetFloatv(mats[i], m);
        for (int k = 0; k < 16; k++)
            v[n++] = m[k];
    }
    GLfloat c[4] = { 0 };
    glGetFloatv(GL_CURRENT_COLOR, c);
    for (int k = 0; k < 4; k++)
        v[n++] = c[k];
    GLint env = 0;
    glGetTexEnviv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &env);
    v[n++] = env;
    return n;
}

static uint64_t unsupported(void)
{
    return pnd_gl_get_stats()->unsupported;
}

int main(int argc, char **argv)
{
    const char *m = argc > 1 ? argv[1] : "";
    int threaded = argc > 2 && strchr(argv[2], 't');
    int menu = !strncmp(m, "menu", 4), real = !strncmp(m, "real", 4);
    int W = menu || !strcmp(m, "restore") ? 800 : 640, H = menu || !strcmp(m, "restore") ? 600 : 480;
    if (real)
        setenv("PND_FBO_ALIAS", "0", 1);
    /* the window's first clear is held back for a program's own render targets (clear_defer): the
     * same picture, the packets in another order than a renderbuffer's */
    if (strstr(m, "-tex"))
        setenv("PND_CLEAR_DEFER", "0", 1);
    pnd_dev *dev = dev_open(1, 0);
    pnd_gl_config cfg = { W, H, 1, 1, 2, { 1.0, 1.0 }, stdout, NULL, 0, 1, 0, 0, 0, 0, 0 };
    pnd_gl_create(dev, &cfg);
    if (threaded && !pnd_thread_start(-1))
        return 2;
    GLuint fb = 0, rb[2] = { 0, 0 }, tex = 0;
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);     /* the engine clears the window and swaps first */
    pnd_gl_swap();

    if (!strcmp(m, "game-window")) {
        for (int k = 0; k < 5; k++)
            glViewport(0, 0, W, H), scene(k), pnd_gl_swap();
    } else if (!strcmp(m, "game-fbo") || !strcmp(m, "menu-fbo") || !strcmp(m, "real-fbo")) {
        int w = menu ? 640 : W, h = menu ? 480 : H;
        uint64_t u0 = unsupported();
        fb = make_fbo(w, h, rb);
        for (int k = 0; k < 5; k++) {
            glViewport(0, 0, w, h);
            scene(k);
            glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, 0);
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            glBlitFramebufferEXT(0, 0, w, h, 0, 0, W, H, GL_COLOR_BUFFER_BIT, GL_LINEAR);
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
            pnd_gl_swap();
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
        }
        pnd_thread_stop();
        CHECK(unsupported() == u0, "%d calls counted as unsupported", (int)(unsupported() - u0));
        threaded = 0;
    } else if (!strcmp(m, "menu-tex") || !strcmp(m, "real-tex")) {
        int w = menu ? 640 : W, h = menu ? 480 : H;
        fb = make_tex_fbo(w, h, &tex);
        for (int k = 0; k < 5; k++) {
            glViewport(0, 0, w, h);
            scene(k);
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            quad(tex, W, H);
            pnd_gl_swap();
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
        }
    } else if (!strncmp(m, "keep", 4)) {
        fb = make_tex_fbo(256, 256, &tex);
        for (int k = 0; k < 4; k++) {
            /* the window's picture with the object's as it is, then the object's next */
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
            glViewport(0, 0, W, H);
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            quad(tex, W, H);
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
            pnd_gl_swap();
            if (!strcmp(m, "keep-rebind"))
                glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
            glViewport(0, 0, 256, 256);
            scene(k);
        }
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
        pnd_gl_swap();
    } else if (!strcmp(m, "restore")) {
        static double a[128], b[128];
        fb = make_fbo(640, 480, rb);
        scene(1);
        /* state unlike a copy's: everything it turns off is on, the matrices are none of its own */
        glEnable(GL_BLEND), glEnable(GL_ALPHA_TEST), glEnable(GL_CULL_FACE), glEnable(GL_FOG), glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, W, H);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        glColorMask(1, 0, 1, 0);
        glViewport(3, 5, 70, 90);
        glMatrixMode(GL_TEXTURE), glLoadIdentity(), glTranslatef(0.25f, 0.5f, 0);
        glMatrixMode(GL_PROJECTION), glLoadIdentity(), glFrustum(-1, 1, -1, 1, 1, 100);
        glMatrixMode(GL_MODELVIEW), glLoadIdentity(), glRotatef(30, 0, 0, 1);
        glColor4f(0.25f, 0.5f, 0.75f, 1);
        glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, 0);
        pnd_thread_stop(), threaded = 0;
        uint64_t u0 = unsupported();
        int n = state(a);
        uint64_t u1 = unsupported();
        glBlitFramebufferEXT(0, 0, 640, 480, 0, 0, W, H, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        uint64_t u2 = unsupported();
        state(b);
        CHECK(u2 == u1, "the copy counted as unsupported");
        for (int i = 0; i < n; i++)
            CHECK(a[i] == b[i], "state value %d: %g before the copy, %g after", i, a[i], b[i]);
        fprintf(stderr, "restore: %d values compared (%d of the queries unknown to the driver)\n", n, (int)(u1 - u0));
        pnd_gl_swap();
    } else if (!strncmp(m, "end", 3)) {
        fb = make_fbo(W, H, rb);
        for (int k = 0; k < 6; k++) {
            uint64_t u0 = unsupported();
            scene(k);
            glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, 0);
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            if (k == 2 && m[3] != '2')          /* end1, end3: a draw into the window */
                scene(9);
            if (k == 2 && m[3] == '2')          /* end2: a part of the picture, scaled */
                glBlitFramebufferEXT(0, 0, W / 2, H / 2, 0, 0, W, H, GL_COLOR_BUFFER_BIT, GL_LINEAR);
            else if (!(k == 2 && m[3] == '3'))  /* end3: no copy in that frame */
                glBlitFramebufferEXT(0, 0, W, H, 0, 0, W, H, GL_COLOR_BUFFER_BIT, GL_LINEAR);
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
            pnd_gl_swap();
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
            if (threaded)
                (void)glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT);     /* waits for the thread */
            int u = (int)(unsupported() - u0);
            /* the frame that ends it is counted (end3 finds out at the swap: nothing to count),
             * every other frame is drawn */
            CHECK(u == (k == 2 && m[3] != '3'), "frame %d: %d calls counted as unsupported", k, u);
            CHECK(glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT, "frame %d: incomplete", k);
        }
    } else if (!strcmp(m, "queries")) {
        GLint v = -1;
        fb = make_fbo(320, 200, rb);
        CHECK(glIsFramebufferEXT(fb) && !glIsFramebufferEXT(fb + 1), "glIsFramebufferEXT");
        CHECK(glIsRenderbufferEXT(rb[0]) && glIsRenderbufferEXT(rb[1]) && !glIsRenderbufferEXT(40), "glIsRenderbufferEXT");
        glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &v), CHECK(v == (GLint)fb, "framebuffer binding %d", v);
        glGetIntegerv(GL_RENDERBUFFER_BINDING_EXT, &v), CHECK(v == (GLint)rb[1], "renderbuffer binding %d", v);
        glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE_EXT, &v), CHECK(v >= 1024, "largest renderbuffer %d", v);
        glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS_EXT, &v), CHECK(v == 1, "color attachments %d", v);
        glGetRenderbufferParameterivEXT(GL_RENDERBUFFER_EXT, GL_RENDERBUFFER_DEPTH_SIZE_EXT, &v), CHECK(v == 24, "depth bits %d", v);
        glGetRenderbufferParameterivEXT(GL_RENDERBUFFER_EXT, GL_RENDERBUFFER_RED_SIZE_EXT, &v), CHECK(v == 0, "red bits of depth %d", v);
        glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, rb[0]);
        glGetRenderbufferParameterivEXT(GL_RENDERBUFFER_EXT, GL_RENDERBUFFER_WIDTH_EXT, &v), CHECK(v == 320, "width %d", v);
        glGetRenderbufferParameterivEXT(GL_RENDERBUFFER_EXT, GL_RENDERBUFFER_HEIGHT_EXT, &v), CHECK(v == 200, "height %d", v);
        glGetRenderbufferParameterivEXT(GL_RENDERBUFFER_EXT, GL_RENDERBUFFER_INTERNAL_FORMAT_EXT, &v), CHECK(v == GL_RGB, "format %x", v);
        glGetRenderbufferParameterivEXT(GL_RENDERBUFFER_EXT, GL_RENDERBUFFER_RED_SIZE_EXT, &v), CHECK(v == 8, "red bits %d", v);
        glGetRenderbufferParameterivEXT(GL_RENDERBUFFER_EXT, GL_RENDERBUFFER_ALPHA_SIZE_EXT, &v), CHECK(v == 0, "alpha bits of RGB %d", v);
        glGetFramebufferAttachmentParameterivEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE_EXT, &v);
        CHECK(v == GL_RENDERBUFFER_EXT, "color attachment's type %x", v);
        glGetFramebufferAttachmentParameterivEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME_EXT, &v);
        CHECK(v == (GLint)rb[1], "depth attachment's name %d", v);
        glGetFramebufferAttachmentParameterivEXT(GL_FRAMEBUFFER_EXT, GL_STENCIL_ATTACHMENT_EXT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE_EXT, &v);
        CHECK(v == 0, "stencil attachment's type %x", v);
        /* another size: the surface is made anew, the object stays complete */
        glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA, 512, 256);
        CHECK(glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT, "incomplete after another size");
        glGetRenderbufferParameterivEXT(GL_RENDERBUFFER_EXT, GL_RENDERBUFFER_ALPHA_SIZE_EXT, &v), CHECK(v == 8, "alpha bits of RGBA %d", v);
        scene(1);
        /* without a color buffer: incomplete */
        glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, 0);
        GLenum st = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT);
        CHECK(st == GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT_EXT, "status %x without a color buffer", st);
        glDeleteRenderbuffersEXT(2, rb);
        CHECK(!glIsRenderbufferEXT(rb[0]), "a deleted renderbuffer is one");
        glDeleteFramebuffersEXT(1, &fb);
        glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &v), CHECK(v == 0, "binding %d after the delete", v);
        CHECK(!glIsFramebufferEXT(fb), "a deleted object is one");
        fb = 0;
        pnd_gl_swap();
    } else {
        fprintf(stderr, "fbotest: no mode \"%s\"\n", m);
        return 2;
    }
    if (threaded)
        pnd_thread_stop();
    fprintf(stderr, "%s%s: %s\n", m, argc > 2 ? " (thread)" : "", bad ? "FAILED" : "ok");
    return bad != 0;
}
