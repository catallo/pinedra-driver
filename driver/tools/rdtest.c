/* rdtest.c - Reads of the frame being drawn and glCopyPixels (SPEC D41; gl_draw.c read_surface,
 * gl_pixel.c), emulated: the canonical packet log is read back and checked; the verdict goes to
 * stderr and the exit status:
 *
 *     rdtest MODE [t]             t: with the driver thread
 *
 *   read      a frame drawn in part (no depth), glReadPixels, more drawn: the part before the read
 *             ends in a frame that is not shown, the read waits at the reads' fence, the frame
 *             goes on and ends without DISCARD (its tiles load what the first part left)
 *   depth     the same with the depth test on: the read takes the frame before, nothing ends early
 *   cleared   depth drawn, then the whole depth cleared, then the read: as read
 *   front     glReadBuffer(GL_FRONT): the frame before, nothing ends early
 *   copy      the back buffer kept (rows a power of two wide), glCopyPixels: the window's part ends,
 *             a pass into the driver's texture (a render target) copies the rectangle, the frame
 *             goes on with it drawn; no wait for the core
 *   copycpu   the same without the back buffer kept: the CPU reads (the reads' fence), no pass
 *             into a texture
 *   raster    glRasterPos and glWindowPos: their window coordinates, validity, the zoom, a display
 *             list and the attribute stack
 *   texcopy   glCopyTexSubImage2D into a 64 x 64 texture in frames 1 and 2: frame 1 by the CPU (the
 *             window's rows are no power of two wide: the reads' fence), and the rows become one
 *             from frame 2 on, whose copy the core makes: the window's part ends, a pass into the
 *             texture (rows of 64 texels, its texels kept: no DISCARD), the window again; no wait
 *   pixlist   glBitmap and glDrawPixels (driver 0.5.41) drawn directly in frame 1 and from a display
 *             list in frame 2: the same packets; the raster position moved by the bitmaps; with
 *             0.5.42 a stippled polygon (glPolygonStipple) and glAccum's load and return too
 *   texdepth  1024 x 768 (rows a power of two wide from the start), the depth test on, then
 *             glCopyTexImage2D (Jedi Academy's distortion effects): the CPU copies the frame before,
 *             nothing ends in the frame (a pass into the texture would lose the depth the effects
 *             are tested against) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../include/pinedra_gl.h"
#include "../src/dev.h"
int pnd_thread_start(int core);
void pnd_thread_stop(void);

static int bad;
#define CHECK(c, ...) ((c) ? 0 : (fprintf(stderr, __VA_ARGS__), fputc('\n', stderr), bad++))

static void tri(float x)
{
    glBegin(GL_TRIANGLES);
    glColor4f(1, 0.5f, 0, 1);
    glVertex2f(x, -0.5f), glVertex2f(x + 0.2f, -0.5f), glVertex2f(x + 0.1f, 0.5f);
    glEnd();
}

/* frame 1 of the log, in order: E frame end (o not shown, d DISCARD), F fence, S SET_FB (its stride
 * after it), D a draw */
static int ev_frame = 1;

static void events(char *log, char *out, size_t max, unsigned *strides, int *nstrides)
{
    int frame = -1;
    size_t n = 0;
    *nstrides = 0;
    for (char *l = strtok(log, "\n"); l; l = strtok(NULL, "\n")) {
        unsigned w0, a, b;
        if (!strncmp(l, "frame ", 6)) {
            frame = atoi(l + 6);
            continue;
        }
        if (frame != ev_frame || n + 3 >= max || sscanf(l, "%x", &w0) != 1)
            continue;
        int op = (int)(w0 >> 24);
        if (op == 4) {
            out[n++] = 'E';
            if (w0 >> 17 & 1)
                out[n++] = 'o';
            if (w0 >> 16 & 1)
                out[n++] = 'd';
        } else if (op == 5)
            out[n++] = 'F';
        else if (op == 7 && sscanf(l, "%x fb %x %x", &w0, &a, &b) == 3) {
            out[n++] = 'S';
            if (*nstrides < 8)
                strides[(*nstrides)++] = b;
        } else if (op == 2 && (n == 0 || out[n - 1] != 'D'))
            out[n++] = 'D';
    }
    out[n] = 0;
}

static void raster(void)
{
    GLfloat p[4], z[1];
    GLint valid;
    glMatrixMode(GL_PROJECTION), glLoadIdentity(), glOrtho(0, 640, 0, 480, -1, 1);
    glMatrixMode(GL_MODELVIEW), glLoadIdentity();
    glRasterPos2i(10, 20);
    glGetFloatv(GL_CURRENT_RASTER_POSITION, p);
    glGetIntegerv(GL_CURRENT_RASTER_POSITION_VALID, &valid);
    CHECK(valid && p[0] == 10 && p[1] == 20 && p[2] == 0.5f && p[3] == 1, "glRasterPos2i(10, 20): %d %g %g %g %g", valid, p[0], p[1], p[2], p[3]);
    glTranslatef(5, 0, 0);
    glRasterPos3f(10, 20, -0.5f);       /* eye z -0.5: window z 0.75 */
    glGetFloatv(GL_CURRENT_RASTER_POSITION, p);
    CHECK(p[0] == 15 && p[1] == 20 && p[2] == 0.75f, "translated: %g %g %g", p[0], p[1], p[2]);
    glRasterPos2i(700, 20);
    glGetIntegerv(GL_CURRENT_RASTER_POSITION_VALID, &valid);
    CHECK(!valid, "outside the view volume and valid");
    glWindowPos2i(3, 4);
    glGetFloatv(GL_CURRENT_RASTER_POSITION, p);
    glGetIntegerv(GL_CURRENT_RASTER_POSITION_VALID, &valid);
    CHECK(valid && p[0] == 3 && p[1] == 4 && p[2] == 0, "glWindowPos2i(3, 4): %d %g %g %g", valid, p[0], p[1], p[2]);
    glColor4f(0.25f, 0.5f, 0.75f, 1);
    glWindowPos2i(1, 1);
    glGetFloatv(GL_CURRENT_RASTER_COLOR, p);
    CHECK(p[0] == 0.25f && p[1] == 0.5f && p[2] == 0.75f, "raster color %g %g %g", p[0], p[1], p[2]);
    glPixelZoom(2, -1);
    glGetFloatv(GL_ZOOM_X, z);
    CHECK(z[0] == 2, "zoom x %g", z[0]);
    glGetFloatv(GL_ZOOM_Y, z);
    CHECK(z[0] == -1, "zoom y %g", z[0]);
    /* a list: compiled, not carried out; called, carried out */
    glLoadIdentity();
    GLuint l = glGenLists(1);
    glNewList(l, GL_COMPILE);
    glRasterPos2i(30, 40);
    glPixelZoom(1, 1);
    glEndList();
    glGetFloatv(GL_CURRENT_RASTER_POSITION, p);
    CHECK(p[0] == 1 && p[1] == 1, "compiled and carried out: %g %g", p[0], p[1]);
    glCallList(l);
    glGetFloatv(GL_CURRENT_RASTER_POSITION, p);
    glGetFloatv(GL_ZOOM_X, z);
    CHECK(p[0] == 30 && p[1] == 40 && z[0] == 1, "the list: %g %g zoom %g", p[0], p[1], z[0]);
    /* the attribute stack */
    glPushAttrib(GL_CURRENT_BIT | GL_PIXEL_MODE_BIT);
    glWindowPos2i(7, 8);
    glPixelZoom(3, 3);
    glPopAttrib();
    glGetFloatv(GL_CURRENT_RASTER_POSITION, p);
    glGetFloatv(GL_ZOOM_X, z);
    CHECK(p[0] == 30 && p[1] == 40 && z[0] == 1, "after glPopAttrib: %g %g zoom %g", p[0], p[1], z[0]);
}

int main(int argc, char **argv)
{
    const char *m = argc > 1 ? argv[1] : "";
    int threaded = argc > 2 && strchr(argv[2], 't');
    char *log = NULL;
    size_t log_n = 0;
    FILE *canon = open_memstream(&log, &log_n);
    pnd_dev *dev = dev_open(1, 0);
    int keep = !strcmp(m, "copy"), big = !strcmp(m, "texdepth");
    pnd_gl_config cfg = { big ? 1024 : 640, big ? 768 : 480, 1, 1, 4, { 1.0, 1.0 }, canon, NULL, 0, 1, 0, 0, 0, keep, 0 };
    pnd_gl_create(dev, &cfg);
    if (threaded && !pnd_thread_start(-1))
        return 2;
    if (!strcmp(m, "pixlist")) {
        static unsigned char bits[13], px[19 * 7 * 4];
        for (int i = 0; i < 13; i++)
            bits[i] = (unsigned char)(0x81 ^ i * 37);
        for (int i = 0; i < (int)sizeof px; i++)
            px[i] = (unsigned char)(i * 13);
        glMatrixMode(GL_PROJECTION), glLoadIdentity(), glOrtho(0, 640, 0, 480, -1, 1);
        glMatrixMode(GL_MODELVIEW), glLoadIdentity();
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        static GLubyte pat[128];
        for (int i = 0; i < 128; i++)
            pat[i] = (GLubyte)(i & 4 ? 0xCC : 0x33);
        GLuint l = glGenLists(1);
        glNewList(l, GL_COMPILE);
        glColor3f(1, 0.5f, 0.25f);
        glRasterPos2i(100, 100);
        for (int k = 0; k < 5; k++)
            glBitmap(8, 13, 0, 0, 9, 1, bits);
        glRasterPos2i(200, 50);
        glDrawPixels(19, 7, GL_RGBA, GL_UNSIGNED_BYTE, px);
        glPolygonStipple(pat);
        glEnable(GL_POLYGON_STIPPLE);
        glRecti(300, 300, 400, 380);
        glDisable(GL_POLYGON_STIPPLE);
        glAccum(GL_LOAD, 1.0f);
        glAccum(GL_RETURN, 0.5f);
        glEndList();
        GLfloat p[4];
        for (int k = 0; k < 3; k++) {
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            if (k == 1) {
                glColor3f(1, 0.5f, 0.25f);
                glRasterPos2i(100, 100);
                for (int j = 0; j < 5; j++)
                    glBitmap(8, 13, 0, 0, 9, 1, bits);
                glGetFloatv(GL_CURRENT_RASTER_POSITION, p);
                CHECK(p[0] == 145 && p[1] == 105, "raster position after five bitmaps: %g %g", p[0], p[1]);
                glRasterPos2i(200, 50);
                glDrawPixels(19, 7, GL_RGBA, GL_UNSIGNED_BYTE, px);
                glPolygonStipple(pat);
                glEnable(GL_POLYGON_STIPPLE);
                glRecti(300, 300, 400, 380);
                glDisable(GL_POLYGON_STIPPLE);
                glAccum(GL_LOAD, 1.0f);
                glAccum(GL_RETURN, 0.5f);
                GLubyte back[128];
                glGetPolygonStipple(back);
                CHECK(!memcmp(back, pat, 128), "glGetPolygonStipple gives another pattern");
            } else if (k == 2) {
                memset(px, 0, sizeof px);   /* the list keeps the pixels as they were */
                glCallList(l);
            }
            pnd_gl_swap();
        }
        pnd_thread_stop();
        fflush(canon);
        fclose(canon);
        /* frames 1 and 2 (after their framebuffer's SET_FB) the same */
        char *f1 = strstr(log, "frame 1\n"), *f2 = strstr(log, "frame 2\n"), *f3 = strstr(log, "frame 3\n");
        CHECK(f1 && f2 && f3, "frames missing");
        if (f1 && f2 && f3) {
            char *b1 = strchr(f1 + 8, '\n'), *b2 = strchr(f2 + 8, '\n');   /* past each frame's SET_FB */
            char *e1 = strstr(b1, " fence "), *e2 = strstr(b2, " fence ");   /* up to the frame's fence */
            size_t n1 = (size_t)((e1 && e1 < f2 ? e1 : f2) - b1), n2 = (size_t)((e2 && e2 < f3 ? e2 : f3) - b2);
            CHECK(n1 == n2 && !memcmp(b1, b2, n1), "frame 2 from the list is not frame 1 (%zu and %zu bytes)", n1, n2);
            CHECK(strstr(b1, "\n02") && n1 > 200, "frame 1 draws nothing");
        }
        fwrite(log, 1, log_n, stdout);
        free(log);
        fprintf(stderr, "rdtest %s%s: %s\n", m, threaded ? " (thread)" : "", bad ? "FAILED" : "ok");
        return bad ? 1 : 0;
    }
    if (!strcmp(m, "raster")) {
        raster();
        pnd_thread_stop();
        fclose(canon);
        free(log);
        fprintf(stderr, "rdtest %s%s: %s\n", m, threaded ? " (thread)" : "", bad ? "FAILED" : "ok");
        return bad ? 1 : 0;
    }
    unsigned char px[16 * 16 * 4];
    GLuint tex = 0;
    if (!strcmp(m, "texcopy")) {
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        ev_frame = 2;
    }
    if (big) {
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        for (int k = 0; k < 3; k++) {
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            glEnable(GL_DEPTH_TEST);
            tri(-0.9f);
            if (k == 1)
                glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 100, 100, 256, 256, 0);
            tri(0.3f);
            glDisable(GL_DEPTH_TEST);
            pnd_gl_swap();
        }
        tex = 0;
    }
    for (int k = 0; k < (big ? 0 : 3); k++) {
        if (tex) {
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            tri(-0.9f);
            if (k > 0)
                glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 4, 4, 10, 10, 32, 32);   /* a part: the rest kept */
            tri(0.3f);
            pnd_gl_swap();
            continue;
        }
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        if (k == 1) {
            if (!strcmp(m, "depth") || !strcmp(m, "cleared"))
                glEnable(GL_DEPTH_TEST);
            tri(-0.9f);
            glDisable(GL_DEPTH_TEST);
            if (!strcmp(m, "cleared"))
                glClear(GL_DEPTH_BUFFER_BIT);
            if (!strcmp(m, "front"))
                glReadBuffer(GL_FRONT);
            if (!strcmp(m, "copy") || !strcmp(m, "copycpu")) {
                glWindowPos2i(100, 100);
                glCopyPixels(10, 10, 16, 16, GL_COLOR);
            } else
                glReadPixels(0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, px);
            glReadBuffer(GL_BACK);
            tri(0.3f);
        } else
            tri(0);
        pnd_gl_swap();
    }
    pnd_thread_stop();
    fflush(canon);
    fclose(canon);
    fwrite(log, 1, log_n, stdout);
    char ev[256];
    unsigned strides[8];
    int ns;
    events(log, ev, sizeof ev, strides, &ns);
    /* the frame's framebuffer (S), its draws (D: consecutive ones are one), the first part's end
     * (not shown, DISCARD as the frame's first part has it), the reads' fence, the rest drawn, the
     * frame's end without DISCARD and its fence; the back buffer kept adds its copy at the frame's
     * start, a draw of the first D; glCopyPixels by the core: the copy's pass into the texture
     * (S D, not shown, DISCARD), the window again (S) */
    const char *want = !strcmp(m, "read") || !strcmp(m, "cleared") || !strcmp(m, "copycpu") ? "SDEodFDEF"
                     : !strcmp(m, "depth") || !strcmp(m, "front") ? "SDEdF"
                     : !strcmp(m, "copy") ? "SDEodSDEodSDEF"
                     : !strcmp(m, "texcopy") ? "SDEodSDEoSDEF"
                     : !strcmp(m, "texdepth") ? "SDEdF" : "?";
    CHECK(!strcmp(ev, want), "frame %d: %s, not %s", ev_frame, ev, want);
    if (!strcmp(m, "texcopy"))
        CHECK(ns == 3 && strides[0] == 4096 && strides[1] == 256 && strides[2] == 4096,
              "texcopy: %d SET_FB, rows of %u %u %u bytes (the window's, now a power of two; the texture's; the window's)", ns,
              strides[0], ns > 1 ? strides[1] : 0, ns > 2 ? strides[2] : 0);
    if (!strcmp(m, "copy"))
        CHECK(ns == 3 && strides[0] == 4096 && strides[1] == 4096 && strides[2] == 4096,
              "copy: %d SET_FB, rows of %u %u %u bytes (the window's, the texture's, the window's)", ns,
              strides[0], ns > 1 ? strides[1] : 0, ns > 2 ? strides[2] : 0);
    free(log);
    fprintf(stderr, "rdtest %s%s: %s\n", m, threaded ? " (thread)" : "", bad ? "FAILED" : "ok");
    return bad ? 1 : 0;
}
