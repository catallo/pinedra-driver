/* pvtest.c - The back buffer kept across the swap (cfg.preserve, gl_draw.c pv_copy; SPEC D39),
 * emulated. The canonical packet log is read back and checked; the verdict goes to stderr and the
 * exit status:
 *
 *     pvtest MODE [t]             t: with the driver thread
 *
 *   off      five frames drawn in part, nothing kept: rows of the model's stride, no copy
 *   on       the same kept: rows a power of two wide (640: 4096 bytes), every frame after the
 *            first starts with the frame before bound as a format 8 texture (1024 x 512 rows,
 *            clamped, nearest) and drawn before the frame's first draw of its own
 *   state    kept, with state set before each swap that the copy changes for itself: blending, the
 *            scissor, the viewport, a texture bound, a line polygon mode, the matrices: the same
 *            after the swap
 *   later    turned on in the third frame before it draws (fb_preserve, as pnd_gl_preserve calls
 *            it): that frame gets the rows at once (no copy, its layout is new), the next the copy
 *   big      1920 x 1080 kept: the rows would not fit a framebuffer, so neither rows nor copy
 *   one      one framebuffer kept: no copy, no DISCARD (its tiles load what is there) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../include/pinedra_gl.h"
#include "../src/dev.h"
int pnd_thread_start(int core);
void pnd_thread_stop(void);
void pnd_thread_sync(void);
int fb_preserve(int on);

static int bad;
#define CHECK(c, ...) ((c) ? 0 : (fprintf(stderr, __VA_ARGS__), fputc('\n', stderr), bad++))

/* a frame that draws over a part of the window only */
static void part(int k)
{
    glBegin(GL_TRIANGLES);
    glColor4f(1, 0.5f, 0, 1);
    glVertex2f(-0.9f + 0.1f * k, -0.5f), glVertex2f(-0.7f + 0.1f * k, -0.5f), glVertex2f(-0.8f + 0.1f * k, 0.5f);
    glEnd();
}

/* per frame of the log: its SET_FB stride, whether a copy's bind came, and before any draw */
typedef struct { unsigned stride; int copy, copy_first, draws, discard; } frm;

static int parse(char *log, frm *f, int max, unsigned want_desc)
{
    int n = -1;
    for (char *l = strtok(log, "\n"); l; l = strtok(NULL, "\n")) {
        unsigned w0, a, b;
        char word[16];
        if (!strncmp(l, "frame ", 6)) {
            if (++n >= max)
                break;
            memset(&f[n], 0, sizeof f[n]);
            continue;
        }
        if (n < 0)
            continue;
        if (sscanf(l, "%x fb %x %x", &w0, &a, &b) == 3 && w0 >> 24 == 7)
            f[n].stride = b;
        else if (sscanf(l, "%x %15s %x", &w0, word, &a) == 3 && w0 >> 24 == 6 && word[0] == 't'
                 && (a & 0x00FFFFFFu) == want_desc) {
            f[n].copy++;
            if (!f[n].draws)
                f[n].copy_first = 1;
        } else if (sscanf(l, "%x", &w0) == 1 && w0 >> 24 == 2)
            f[n].draws++;
        else if (sscanf(l, "%x", &w0) == 1 && w0 >> 24 == 4)
            f[n].discard = w0 >> 16 & 1;
    }
    return n + 1;
}

int main(int argc, char **argv)
{
    const char *m = argc > 1 ? argv[1] : "";
    int threaded = argc > 2 && strchr(argv[2], 't');
    int big = !strcmp(m, "big"), one = !strcmp(m, "one");
    int W = big ? 1920 : 640, H = big ? 1080 : 480;
    char *log = NULL;
    size_t log_n = 0;
    FILE *canon = open_memstream(&log, &log_n);
    pnd_dev *dev = dev_open(1, 0);
    int keep = strcmp(m, "off") && strcmp(m, "later");
    pnd_gl_config cfg = { W, H, 1, 1, one ? 1 : 4, { 1.0, 1.0 }, canon, NULL, 0, 1, 0, 0, 0, keep, 0 };
    pnd_gl_create(dev, &cfg);
    if (threaded && !pnd_thread_start(-1))
        return 2;
    GLuint tex = 0;
    static const unsigned char px[16] = { 255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255 };
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    for (int k = 0; k < 5; k++) {
        if (!strcmp(m, "later") && k == 2) {
            pnd_thread_sync();
            CHECK(fb_preserve(1) == 1, "fb_preserve(1) at 640 x 480 says the rows do not fit");
        }
        if (!strcmp(m, "state")) {
            glEnable(GL_BLEND), glBlendFunc(GL_SRC_ALPHA, GL_ONE);
            glEnable(GL_SCISSOR_TEST), glScissor(10, 20, 300, 200);
            glViewport(5, 6, 320, 240);
            glEnable(GL_TEXTURE_2D), glBindTexture(GL_TEXTURE_2D, tex);
            glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
            glMatrixMode(GL_PROJECTION), glLoadIdentity(), glOrtho(-2, 2, -2, 2, -1, 1);
            glMatrixMode(GL_MODELVIEW), glLoadIdentity(), glTranslatef(0.25f, 0, 0);
        }
        part(k);
        pnd_gl_swap();
        if (!strcmp(m, "state")) {
            GLint v[4], b;
            GLfloat p[16], mv[16];
            glGetIntegerv(GL_VIEWPORT, v);
            CHECK(v[0] == 5 && v[1] == 6 && v[2] == 320 && v[3] == 240, "frame %d: viewport %d %d %d %d", k, v[0], v[1], v[2], v[3]);
            glGetIntegerv(GL_SCISSOR_BOX, v);
            CHECK(v[0] == 10 && v[1] == 20 && v[2] == 300 && v[3] == 200, "frame %d: scissor %d %d %d %d", k, v[0], v[1], v[2], v[3]);
            CHECK(glIsEnabled(GL_BLEND) && glIsEnabled(GL_SCISSOR_TEST) && glIsEnabled(GL_TEXTURE_2D), "frame %d: blend, scissor or texture off", k);
            glGetIntegerv(GL_BLEND_DST, &b);
            CHECK(b == GL_ONE, "frame %d: blend dst 0x%x", k, b);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &b);
            CHECK(b == (GLint)tex, "frame %d: texture %d bound, not %u", k, b, tex);
            glGetIntegerv(GL_POLYGON_MODE, v);
            CHECK(v[0] == GL_LINE, "frame %d: polygon mode 0x%x", k, v[0]);
            glGetFloatv(GL_PROJECTION_MATRIX, p);
            glGetFloatv(GL_MODELVIEW_MATRIX, mv);
            CHECK(p[0] == 0.5f && p[5] == 0.5f && mv[12] == 0.25f, "frame %d: matrices %g %g %g", k, p[0], p[5], mv[12]);
            glGetIntegerv(GL_MATRIX_MODE, &b);
            CHECK(b == GL_MODELVIEW, "frame %d: matrix mode 0x%x", k, b);
        }
    }
    pnd_thread_stop();
    fflush(canon);
    fclose(canon);
    fwrite(log, 1, log_n, stdout);

    /* the copy's bind: rows of 1024 x 512 (log2 10 and 9), format 8, clamped both ways, nearest */
    frm f[16];
    int n = parse(log, f, 16, 0x0005809au);
    unsigned rows = (unsigned)((W * 4 + 63) / 64 * 64), pot = 4096;
    CHECK(n >= 6, "%d frames in the log", n);
    for (int k = 1; k < n && k < 6; k++) {
        int kept = keep && !big && !one;
        if (!strcmp(m, "later"))
            kept = k >= 3;              /* rows from frame 2, the copy from frame 3 */
        unsigned want = keep && !big && !one ? pot : !strcmp(m, "later") && k >= 2 ? pot : rows;
        if (f[k].stride)
            CHECK(f[k].stride == want, "frame %d: rows of %u bytes, not %u", k, f[k].stride, want);
        CHECK(!kept == !f[k].copy, "frame %d: %d copies, %s", k, f[k].copy, kept ? "one wanted" : "none wanted");
        CHECK(!kept || f[k].copy_first, "frame %d: a draw before the copy", k);
        if (k < 5)
            CHECK(f[k].discard == !one, "frame %d: DISCARD %d", k, f[k].discard);
    }
    if (strcmp(m, "later"))
        CHECK(f[0].stride == (keep && !big && !one ? pot : rows), "frame 0: rows of %u bytes", f[0].stride);
    free(log);
    fprintf(stderr, "pvtest %s%s: %s\n", m, threaded ? " (thread)" : "", bad ? "FAILED" : "ok");
    return bad ? 1 : 0;
}
