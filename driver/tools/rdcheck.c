/* rdcheck.c - Reads of the frame being drawn and glCopyPixels on the device (driver 0.5.40, SPEC
 * D41). Rectangles of solid colors on pixel edges (whole pixels with or without multisampling), so
 * the CPU knows every pixel: each check compares the window read back with the same operations
 * done on the CPU, every byte of color and alpha.
 *
 *   read      rectangles drawn, glReadPixels in the middle of the frame: what was drawn so far
 *   copy      glCopyPixels of rectangles onto themselves moved by up to 3 pixels (overlapping, as
 *             an X11 program drawn through GL does), with XOR (glLogicOp) and with a zoom of 2,
 *             rectangles drawn between, the frame read back at its end
 *   texcopy   glCopyTexSubImage2D of a part in the middle of the frame, drawn elsewhere
 *   depth     the depth test on before a read: the frame before (the core keeps no depth across
 *             the part's end)
 *   swap      a read after the swap before anything is drawn: the frame before
 *   target    a framebuffer object's texture: drawn, read, copied onto itself, read
 *
 * On a Pinedra core, no game running:
 *
 *     LD_LIBRARY_PATH=DIR/lib rdcheck [W H [ROUNDS]]      (640 480 20)
 *
 * PND_PRESERVE=0 (not kept: the CPU reads each copy's rectangle) and PND_MSAA=0 apply as for any
 * program. Status 0 when every check holds; the first differing pixels are named. Built against
 * the runtime's libGL.so.1 in the pinedra-arm image (ports/runtime/build.sh WORK gl makes it):
 *
 *     arm-linux-gnueabihf-gcc -O2 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -I include \
 *         -o rdcheck tools/rdcheck.c -LWORK/runtime/lib -lGL */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../include/pinedra_gl.h"

int pnd_gl_open(int width, int height);
void pnd_gl_close(void);
int pnd_gl_preserve(int on);

static int W, H, bad;
static uint32_t *ref, *got;             /* RGBA bytes a pixel, rows bottom up (glReadPixels') */

static unsigned rnd = 4321;
static int irnd(int n)
{
    rnd = rnd * 1103515245u + 12345u;
    return (int)((rnd >> 8) % (unsigned)n);
}

static uint32_t rgba(int r, int g, int b, int a)
{
    uint8_t c[4] = { (uint8_t)r, (uint8_t)g, (uint8_t)b, (uint8_t)a };
    uint32_t v;
    memcpy(&v, c, 4);
    return v;
}

/* ---- the CPU's picture ---- */
static void ref_rect(uint32_t *p, int pw, int x, int y, int w, int h, uint32_t c)
{
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++)
            p[(size_t)j * pw + i] = c;
}

/* the source read whole first, then written (GL's copy), each pixel ZOOM x ZOOM, XOR or not */
static void ref_copy(uint32_t *p, int pw, int sx, int sy, int w, int h, int dx, int dy, int zoom, int xor)
{
    uint32_t *t = malloc((size_t)w * h * 4);
    for (int j = 0; j < h; j++)
        memcpy(t + (size_t)j * w, p + (size_t)(sy + j) * pw + sx, (size_t)w * 4);
    for (int j = 0; j < h * zoom; j++)
        for (int i = 0; i < w * zoom; i++) {
            uint32_t *d = &p[(size_t)(dy + j) * pw + dx + i], s = t[(size_t)(j / zoom) * w + i / zoom];
            *d = xor ? *d ^ s : s;
        }
    free(t);
}

/* ---- the GPU's ---- */
static void gl_rect(int x, int y, int w, int h, uint32_t c)
{
    uint8_t b[4];
    memcpy(b, &c, 4);
    glColor4ub(b[0], b[1], b[2], b[3]);
    glBegin(GL_QUADS);
    glVertex2i(x, y), glVertex2i(x + w, y), glVertex2i(x + w, y + h), glVertex2i(x, y + h);
    glEnd();
}

static void both_rect(int x, int y, int w, int h, uint32_t c)
{
    gl_rect(x, y, w, h, c);
    ref_rect(ref, W, x, y, w, h, c);
}

static void random_rects(int n)
{
    for (int k = 0; k < n; k++) {
        int w = 1 + irnd(W / 4), h = 1 + irnd(H / 4);
        both_rect(irnd(W - w), irnd(H - h), w, h, rgba(irnd(256), irnd(256), irnd(256), irnd(256)));
    }
}

static void ortho(int w, int h)
{
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION), glLoadIdentity(), glOrtho(0, w, 0, h, -1, 1);
    glMatrixMode(GL_MODELVIEW), glLoadIdentity();
}

/* the window (or the bound object's color buffer, PW x PH) read back against P */
static void check(const char *what, const uint32_t *p, int pw, int ph)
{
    memset(got, 0, (size_t)pw * ph * 4);
    glReadPixels(0, 0, pw, ph, GL_RGBA, GL_UNSIGNED_BYTE, got);
    size_t n = (size_t)pw * ph, diff = 0, first = 0;
    for (size_t i = 0; i < n; i++)
        if (got[i] != p[i] && !diff++)
            first = i;
    if (diff) {
        uint8_t a[4], b[4];
        memcpy(a, &got[first], 4), memcpy(b, &p[first], 4);
        fprintf(stderr, "rdcheck %s: %zu of %zu pixels differ, the first at (%zu, %zu): %02x%02x%02x%02x, not %02x%02x%02x%02x\n",
                what, diff, n, first % (size_t)pw, first / (size_t)pw, a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]);
        bad++;
    } else
        fprintf(stderr, "rdcheck %s: ok\n", what);
}

/* a rectangle and its place, both inside the window (an area of the window is copied as GL has it
 * only inside; outside is undefined) */
static void copy_rect(int *sx, int *sy, int *w, int *h, int *dx, int *dy, int zoom)
{
    *w = 1 + irnd(W / 3), *h = 1 + irnd(H / 3);
    *sx = irnd(W - *w), *sy = irnd(H - *h);
    if (zoom == 1) {
        *dx = *sx + irnd(7) - 3, *dy = *sy + irnd(7) - 3;
    } else
        *dx = irnd(W - *w * zoom + 1), *dy = irnd(H - *h * zoom + 1);
    if (*dx < 0)
        *dx = 0;
    if (*dy < 0)
        *dy = 0;
    if (*dx + *w * zoom > W)
        *dx = W - *w * zoom;
    if (*dy + *h * zoom > H)
        *dy = H - *h * zoom;
}

int main(int argc, char **argv)
{
    W = argc > 2 ? atoi(argv[1]) : 640, H = argc > 2 ? atoi(argv[2]) : 480;
    int rounds = argc > 3 ? atoi(argv[3]) : 20;
    pnd_gl_preserve(1);
    if (!pnd_gl_open(W, H)) {
        fprintf(stderr, "rdcheck: no context\n");
        return 2;
    }
    int kept = pnd_gl_preserve(1);
    fprintf(stderr, "rdcheck %d x %d: the back buffer %s\n", W, H,
            kept ? "kept (copies by the core)" : "not kept (the first frame's copies by the CPU)");
    ref = calloc((size_t)W * H, 4), got = calloc((size_t)W * H, 4);
    ortho(W, H);

    /* read: what was drawn so far */
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    ref_rect(ref, W, 0, 0, W, H, rgba(0, 0, 0, 255));
    random_rects(40);
    check("read in the frame", ref, W, H);

    /* copy: onto themselves, moved a little; XOR; zoomed; rectangles between */
    for (int k = 0; k < rounds; k++) {
        int sx, sy, w, h, dx, dy, xor = k % 4 == 3, zoom = k % 5 == 4 ? 2 : 1;
        copy_rect(&sx, &sy, &w, &h, &dx, &dy, zoom);
        if (xor)
            glEnable(GL_COLOR_LOGIC_OP), glLogicOp(GL_XOR);
        glPixelZoom((float)zoom, (float)zoom);
        glWindowPos2i(dx, dy);
        glCopyPixels(sx, sy, w, h, GL_COLOR);
        ref_copy(ref, W, sx, sy, w, h, dx, dy, zoom, xor);
        glPixelZoom(1, 1);
        glDisable(GL_COLOR_LOGIC_OP);
        if (k % 3 == 0)
            random_rects(2);
    }
    check("copies onto the window", ref, W, H);

    /* texcopy: a part into a texture in the middle of the frame, drawn elsewhere */
    {
        GLuint tex;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        both_rect(10, 10, 30, 30, rgba(200, 10, 30, 255));
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 64, 64);
        ref_copy(ref, W, 0, 0, 64, 64, 300, 200, 1, 0);    /* where the texture goes below */
        both_rect(0, 0, 64, 64, rgba(1, 2, 3, 255));       /* drawn over after the copy */
        glEnable(GL_TEXTURE_2D);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
        glBegin(GL_QUADS);
        glTexCoord2f(0, 0), glVertex2i(300, 200);
        glTexCoord2f(1, 0), glVertex2i(364, 200);
        glTexCoord2f(1, 1), glVertex2i(364, 264);
        glTexCoord2f(0, 1), glVertex2i(300, 264);
        glEnd();
        glDisable(GL_TEXTURE_2D);
    }
    check("glCopyTexSubImage2D in the frame", ref, W, H);
    pnd_gl_swap();

    /* swap: read before anything is drawn: the frame before */
    check("read after the swap", ref, W, H);

    /* depth: a draw with the depth test on, then a read: the frame before */
    uint32_t *before = malloc((size_t)W * H * 4);
    memcpy(before, ref, (size_t)W * H * 4);
    glClear(GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    both_rect(100, 100, 50, 50, rgba(9, 99, 199, 255));
    glDisable(GL_DEPTH_TEST);
    check("read with depth in the part (the frame before)", before, W, H);
    pnd_gl_swap();
    if (kept)                           /* (not kept: the frame started black where it drew) */
        check("read after the swap (with the depth frame's rectangle)", ref, W, H);
    free(before);

    /* target: a framebuffer object's texture */
    {
        int TW = 256, TH = 128;
        uint32_t *tref = calloc((size_t)TW * TH, 4);
        GLuint tex, fb;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, TW, TH, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glGenFramebuffersEXT(1, &fb);
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
        glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, tex, 0);
        ortho(TW, TH);
        glClearColor(0.5f, 0.25f, 0.125f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ref_rect(tref, TW, 0, 0, TW, TH, rgba(128, 64, 32, 255));
        for (int k = 0; k < 10; k++) {
            int w = 1 + irnd(TW / 3), h = 1 + irnd(TH / 3), x = irnd(TW - w), y = irnd(TH - h);
            uint32_t c = rgba(irnd(256), irnd(256), irnd(256), 255);
            gl_rect(x, y, w, h, c);
            ref_rect(tref, TW, x, y, w, h, c);
        }
        check("a render target read", tref, TW, TH);
        glWindowPos2i(5, 3);
        glCopyPixels(0, 0, 100, 60, GL_COLOR);
        ref_copy(tref, TW, 0, 0, 100, 60, 5, 3, 1, 0);
        check("a render target copied onto itself", tref, TW, TH);
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
        ortho(W, H);
        free(tref);
    }
    pnd_gl_swap();

    /* texcore: copies into textures in a later frame (by the core: the window's rows a power of two
     * wide by now, also when the back buffer is not kept), a sub-image by the CPU after one (the
     * texture read back), a second copy that keeps both, glCopyTexImage2D; the textures drawn */
    {
        int TW = 128, TH = 64;
        uint32_t *tt = calloc((size_t)TW * TH, 4), *t3 = calloc(64 * 64, 4);
        GLuint tex2, tex3;
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        ref_rect(ref, W, 0, 0, W, H, rgba(0, 0, 0, 255));
        random_rects(30);
        glGenTextures(1, &tex2);
        glBindTexture(GL_TEXTURE_2D, tex2);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, TW, TH, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 8, 8, 100, 50, 64, 32);
        for (int j = 0; j < 32; j++)
            memcpy(tt + (size_t)(8 + j) * TW + 8, ref + (size_t)(50 + j) * W + 100, 64 * 4);
        both_rect(90, 40, 90, 50, rgba(7, 77, 177, 255));  /* over the source after the copy */
        uint8_t patch[8 * 8 * 4];
        for (int i = 0; i < 64; i++)
            patch[4 * i] = 250, patch[4 * i + 1] = (uint8_t)(i * 3), patch[4 * i + 2] = 9, patch[4 * i + 3] = 255;
        glBindTexture(GL_TEXTURE_2D, tex2);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 20, 20, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, patch);
        for (int j = 0; j < 8; j++)
            memcpy(tt + (size_t)(20 + j) * TW + 20, patch + (size_t)j * 32, 32);
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 80, 8, 0, 0, 16, 16);
        for (int j = 0; j < 16; j++)
            memcpy(tt + (size_t)(8 + j) * TW + 80, ref + (size_t)j * W, 16 * 4);
        glGenTextures(1, &tex3);
        glBindTexture(GL_TEXTURE_2D, tex3);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 200, 150, 64, 64, 0);
        for (int j = 0; j < 64; j++)
            memcpy(t3 + (size_t)j * 64, ref + (size_t)(150 + j) * W + 200, 64 * 4);
        glEnable(GL_TEXTURE_2D);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
        int ax = W / 2, ay = H / 2, bx = 10, by = 10;
        glBindTexture(GL_TEXTURE_2D, tex2);
        glBegin(GL_QUADS);
        glTexCoord2f(0, 0), glVertex2i(ax, ay);
        glTexCoord2f(1, 0), glVertex2i(ax + TW, ay);
        glTexCoord2f(1, 1), glVertex2i(ax + TW, ay + TH);
        glTexCoord2f(0, 1), glVertex2i(ax, ay + TH);
        glEnd();
        glBindTexture(GL_TEXTURE_2D, tex3);
        glBegin(GL_QUADS);
        glTexCoord2f(0, 0), glVertex2i(bx, by);
        glTexCoord2f(1, 0), glVertex2i(bx + 64, by);
        glTexCoord2f(1, 1), glVertex2i(bx + 64, by + 64);
        glTexCoord2f(0, 1), glVertex2i(bx, by + 64);
        glEnd();
        glDisable(GL_TEXTURE_2D);
        for (int j = 0; j < TH; j++)
            memcpy(ref + (size_t)(ay + j) * W + ax, tt + (size_t)j * TW, (size_t)TW * 4);
        for (int j = 0; j < 64; j++)
            memcpy(ref + (size_t)(by + j) * W + bx, t3 + (size_t)j * 64, 64 * 4);
        check("copies into textures by the core, a sub-image between", ref, W, H);
        free(tt), free(t3);
    }
    pnd_gl_swap();
    pnd_gl_close();
    printf("rdcheck %d x %d (%s): %s\n", W, H, kept ? "kept" : "not kept", bad ? "FAILED" : "ok");
    return bad ? 1 : 0;
}
