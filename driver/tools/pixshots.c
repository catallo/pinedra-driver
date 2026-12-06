/* pixshots.c - Pixel rectangles and dashed lines as pictures (driver 0.5.41, SPEC D41, D42): the
 * same scenes on a PC's GL and on Pinedra, saved as PPM files to compare (image_diff.py, or any
 * diff of the two). Without multisampling (GL_MULTISAMPLE off, PND_MSAA=0): pixels to compare
 * exactly.
 *
 *     pixshots DIR [W H]                  (640 480)
 *
 *   bitmap.ppm   glBitmap: glyphs of 8 x 13 at glRasterPos and glWindowPos, origins and moves with
 *                fractions, the raster color taken at glRasterPos, GL_UNPACK_LSB_FIRST, a row
 *                length and an alignment of 1, a display list of glyphs (glCallLists), a bitmap
 *                that only moves the raster position
 *   draw.ppm     glDrawPixels: RGBA, RGB, BGRA, luminance and alpha bytes, 5_6_5 and 4_4_4_4, a row
 *                length, zoomed by 2 and 3, mirrored (a zoom of -1), blended, from a display list
 *   stipple.ppm  glLineStipple: patterns and factors, independent lines and strips, loops, every
 *                direction, a polygon's edges
 *   copy.ppm     glCopyPixels zoomed and mirrored, glCopyTexSubImage2D into part of a texture
 *   pstipple.ppm glPolygonStipple (driver 0.5.42): a halftone and a hatching on flat and smooth
 *                polygons, a textured one, a blended one, one with an alpha test, two side by side
 *                whose patterns meet (the pattern is the window's)
 *   accum.ppm    glAccum: four passes moved by fractions of a pixel, a quarter each, returned; then
 *                in a scissor box loaded, multiplied, added to and returned; glClearAccum
 *
 * The PC: cc -O2 -o pixshots tools/pixshots.c $(sdl2-config --cflags --libs) -lGL
 * Pinedra: in the pinedra-arm image against the runtime (SDL2, libGL), as any port. */
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <GL/gl.h>

#ifndef GL_MULTISAMPLE
#define GL_MULTISAMPLE 0x809D
#endif
#ifndef GL_POLYGON_STIPPLE
#define GL_POLYGON_STIPPLE 0x0B42
#endif
#ifndef GL_BGRA
#define GL_BGRA 0x80E1
#endif
#ifndef GL_UNSIGNED_SHORT_5_6_5
#define GL_UNSIGNED_SHORT_5_6_5 0x8363
#endif
#ifndef GL_UNSIGNED_SHORT_4_4_4_4
#define GL_UNSIGNED_SHORT_4_4_4_4 0x8033
#endif

static int W = 640, H = 480;
static const char *dir;
static SDL_Window *win;
static void (*window_pos2i)(GLint, GLint);

static void shot(const char *name)
{
    unsigned char *p = malloc((size_t)W * H * 4);
    glFinish();
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, p);
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) {
        perror(path);
        exit(1);
    }
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int y = H - 1; y >= 0; y--)
        for (int x = 0; x < W; x++)
            fwrite(p + ((size_t)y * W + x) * 4, 1, 3, f);
    fclose(f);
    free(p);
    printf("pixshots: %s\n", path);
    SDL_GL_SwapWindow(win);
}

static void begin(void)
{
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION), glLoadIdentity(), glOrtho(0, W, 0, H, -1, 1);
    glMatrixMode(GL_MODELVIEW), glLoadIdentity();
    glDisable(GL_MULTISAMPLE);
    glClearColor(0.05f, 0.05f, 0.1f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

/* a glyph of 8 x 13: rows bottom up, MSB first (as GLUT's bitmap fonts) */
static void glyph(int k, unsigned char *b)
{
    for (int y = 0; y < 13; y++)
        b[y] = (unsigned char)((0x81 | (0x3C >> (y % 3)) | (k * 37 + y * 11)) & 0xFF) ^ (y == 6 ? 0xFF : 0);
}

static void scene_bitmap(void)
{
    begin();
    unsigned char b[13];
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    /* glRasterPos: the color taken there, a line of glyphs moving by 9 */
    for (int row = 0; row < 6; row++) {
        glColor3f(0.2f + 0.15f * row, 1.0f - 0.1f * row, 0.4f);
        glRasterPos2f(20.0f + row * 0.3f, 400.0f - row * 20.0f);
        glColor3f(1, 0, 0);             /* after: not the glyphs' */
        for (int k = 0; k < 40; k++) {
            glyph(k + row, b);
            glBitmap(8, 13, (float)(k % 3) * 0.5f, (float)(row % 2), 9.0f + (row == 5 ? 0.5f : 0), 0, b);
        }
    }
    /* glWindowPos, the low bit first, a row length of 16 bits from a wider image */
    unsigned char wide[13 * 2];
    for (int y = 0; y < 13; y++)
        wide[2 * y] = (unsigned char)(0x5A ^ y * 7), wide[2 * y + 1] = (unsigned char)(0xC3 ^ y);
    glColor4f(1, 1, 0, 1);
    if (window_pos2i)
        window_pos2i(30, 200);
    else
        glRasterPos2i(30, 200);
    glPixelStorei(GL_UNPACK_LSB_FIRST, 1);
    for (int k = 0; k < 20; k++)
        glBitmap(16, 13, 0, 0, 17, 1, wide);
    glPixelStorei(GL_UNPACK_LSB_FIRST, 0);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 16);
    glRasterPos2i(30, 170);
    for (int k = 0; k < 20; k++)
        glBitmap(11, 13, 0, 0, 12, 0, wide);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    /* glyphs from display lists, as glXUseXFont's text */
    GLuint base = glGenLists(26);
    for (int k = 0; k < 26; k++) {
        glyph(k * 5, b);
        glNewList(base + k, GL_COMPILE);
        glBitmap(8, 13, 0, 2, 10, 0, b);
        glEndList();
    }
    glColor3f(0.6f, 0.8f, 1.0f);
    glRasterPos2i(40, 100);
    const char *text = "PINEDRABITMAPGLYPHSLISTED";
    glListBase(base - 'A');
    glCallLists((GLsizei)strlen(text), GL_UNSIGNED_BYTE, text);
    /* a move alone, then a glyph */
    glRasterPos2i(40, 60);
    glBitmap(0, 0, 0, 0, 123.0f, 4.0f, NULL);
    glyph(3, b);
    glBitmap(8, 13, 0, 0, 0, 0, b);
    /* a glyph with blending over a rectangle */
    glColor3f(0.3f, 0.3f, 0.3f);
    glRecti(300, 40, 400, 80);
    glEnable(GL_BLEND), glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1, 0.5f, 0, 0.5f);
    glRasterPos2i(310, 50);
    for (int k = 0; k < 8; k++) {
        glyph(k, b);
        glBitmap(8, 13, 0, 0, 10, 0, b);
    }
    glDisable(GL_BLEND);
    glDeleteLists(base, 26);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    shot("bitmap.ppm");
}

static void scene_draw(void)
{
    begin();
    int w = 37, h = 23;
    unsigned char *rgba = malloc((size_t)w * h * 4), *rgb = malloc((size_t)w * h * 3), *lum = malloc((size_t)w * h);
    unsigned short *p565 = malloc((size_t)w * h * 2), *p4444 = malloc((size_t)w * h * 2);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int i = y * w + x;
            unsigned char r = (unsigned char)(x * 7), gg = (unsigned char)(y * 11), bb = (unsigned char)((x ^ y) * 9);
            rgba[4 * i] = r, rgba[4 * i + 1] = gg, rgba[4 * i + 2] = bb, rgba[4 * i + 3] = (unsigned char)(x * y);
            rgb[3 * i] = gg, rgb[3 * i + 1] = bb, rgb[3 * i + 2] = r;
            lum[i] = (unsigned char)(x * 6 + y);
            p565[i] = (unsigned short)((x & 31) << 11 | (y * 2 & 63) << 5 | ((x + y) & 31));
            p4444[i] = (unsigned short)((x & 15) << 12 | (y & 15) << 8 | ((x ^ y) & 15) << 4 | 15);
        }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glRasterPos2i(10, 10), glDrawPixels(w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glRasterPos2i(60, 10), glDrawPixels(w, h, GL_RGB, GL_UNSIGNED_BYTE, rgb);
    glRasterPos2i(110, 10), glDrawPixels(w, h, GL_BGRA, GL_UNSIGNED_BYTE, rgba);
    glRasterPos2i(160, 10), glDrawPixels(w, h, GL_LUMINANCE, GL_UNSIGNED_BYTE, lum);
    glRasterPos2i(210, 10), glDrawPixels(w, h, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, p565);
    glRasterPos2i(260, 10), glDrawPixels(w, h, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, p4444);
    /* a part of a wider image (row length), alpha onto gray with blending */
    glPixelStorei(GL_UNPACK_ROW_LENGTH, w);
    glRasterPos2i(310, 10), glDrawPixels(20, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba + 4 * 10);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glColor3f(0.5f, 0.5f, 0.5f);
    glRecti(350, 5, 420, 40);
    glEnable(GL_BLEND), glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glRasterPos2i(360, 10), glDrawPixels(w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glDisable(GL_BLEND);
    /* zoomed, mirrored */
    glPixelZoom(2, 2), glRasterPos2i(10, 60), glDrawPixels(w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glPixelZoom(3, 2), glRasterPos2i(100, 60), glDrawPixels(w, h, GL_RGB, GL_UNSIGNED_BYTE, rgb);
    glPixelZoom(1, -1), glRasterPos2i(240, 120), glDrawPixels(w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glPixelZoom(-2, 1), glRasterPos2i(370, 60), glDrawPixels(w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glPixelZoom(1, 1);
    /* from a display list (the pixels as they were when it was compiled) */
    GLuint l = glGenLists(1);
    glNewList(l, GL_COMPILE);
    glDrawPixels(w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glEndList();
    memset(rgba, 0, (size_t)w * h * 4);
    glRasterPos2i(10, 150), glCallList(l);
    glRasterPos2i(60, 150), glCallList(l);
    glDeleteLists(l, 1);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    free(rgba), free(rgb), free(lum), free(p565), free(p4444);
    shot("draw.ppm");
}

static const float ENDS[][4] = {
    { 10, 20, 300, 101 }, { 300, 121, 10, 40 }, { 20, 130, 61, 470 }, { 81, 470, 40, 130 },
    { 330, 460, 630, 300 }, { 630, 280, 330, 440 }, { 5, 250, 320, 250 }, { 320, 260, 5, 260 },
    { 400, 5, 400, 280 }, { 410, 280, 410, 5 }, { 120, 140, 290, 400 } };

static void scene_stipple(void)
{
    begin();
    glEnable(GL_LINE_STIPPLE);
    static const unsigned short pat[] = { 0x00FF, 0xAAAA, 0x0F0F, 0x1C47, 0xFFF0 };
    static const int fac[] = { 1, 1, 3, 2, 1 };
    for (int k = 0; k < (int)(sizeof ENDS / sizeof ENDS[0]); k++) {
        glLineStipple(fac[k % 5], pat[k % 5]);
        glColor3f(1.0f, 0.15f * (float)(k % 7), 0.3f);
        glBegin(GL_LINES);
        glVertex2f(ENDS[k][0] + 0.5f, ENDS[k][1] + 0.5f), glVertex2f(ENDS[k][2] + 0.5f, ENDS[k][3] + 0.5f);
        glEnd();
    }
    /* a strip and a loop: the counter goes on from segment to segment */
    glLineStipple(2, 0x3F07);
    glColor3f(0.3f, 1.0f, 0.5f);
    glBegin(GL_LINE_STRIP);
    for (int i = 0; i < 6; i++)
        glVertex2f(430.5f + (float)(i * 31 % 90), 300.5f + (float)(i * 29));
    glEnd();
    glLineStipple(1, 0x5555);
    glColor3f(0.5f, 0.6f, 1.0f);
    glBegin(GL_LINE_LOOP);
    glVertex2f(450.5f, 40.5f), glVertex2f(610.5f, 70.5f), glVertex2f(520.5f, 200.5f);
    glEnd();
    /* independent lines in one glBegin: the counter anew at each */
    glLineStipple(1, 0x0F0F);
    glColor3f(1, 1, 1);
    glBegin(GL_LINES);
    for (int i = 0; i < 8; i++)
        glVertex2f(150.5f + i * 3, 30.5f), glVertex2f(150.5f + i * 3, 100.5f + i * 5);
    glEnd();
    /* a polygon's edges */
    glLineStipple(1, 0x33FF);
    glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    glColor3f(1, 0.8f, 0.2f);
    glBegin(GL_QUADS);
    glVertex2f(200.5f, 300.5f), glVertex2f(300.5f, 310.5f), glVertex2f(290.5f, 420.5f), glVertex2f(210.5f, 400.5f);
    glEnd();
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glDisable(GL_LINE_STIPPLE);
    shot("stipple.ppm");
}

static void scene_copy(void)
{
    begin();
    for (int k = 0; k < 12; k++) {
        glColor3f((float)(k % 3) / 2, (float)(k % 4) / 3, (float)(k % 5) / 4);
        glRecti(20 + k * 13, 20 + k * 7, 60 + k * 13, 50 + k * 9);
    }
    glPixelZoom(2, 2), glRasterPos2i(300, 20), glCopyPixels(20, 20, 120, 80, GL_COLOR);
    glPixelZoom(1, -1), glRasterPos2i(20, 300), glCopyPixels(20, 20, 160, 110, GL_COLOR);
    glPixelZoom(1, 1);
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 128, 128, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 32, 16, 30, 30, 90, 70);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0), glVertex2i(400, 300);
    glTexCoord2f(1, 0), glVertex2i(528, 300);
    glTexCoord2f(1, 1), glVertex2i(528, 428);
    glTexCoord2f(0, 1), glVertex2i(400, 428);
    glEnd();
    glDisable(GL_TEXTURE_2D);
    shot("copy.ppm");
}

static void scene_pstipple(void)
{
    begin();
    GLubyte half[128], hatch[128];
    for (int y = 0; y < 32; y++)
        for (int b = 0; b < 4; b++) {
            half[y * 4 + b] = (y & 1) ? 0xAA : 0x55;
            hatch[y * 4 + b] = (GLubyte)(0x80 >> ((y + b * 8) % 8) | 0x01 << (y % 8));
        }
    glEnable(GL_POLYGON_STIPPLE);
    glPolygonStipple(half);
    glColor3f(1, 0.3f, 0.2f);
    glBegin(GL_TRIANGLES);
    glVertex2f(20, 20), glVertex2f(200, 40), glVertex2f(90, 200);
    glEnd();
    glPolygonStipple(hatch);
    glBegin(GL_QUADS);
    glColor3f(0.2f, 1, 0.3f), glVertex2f(220, 20);
    glColor3f(0.2f, 0.3f, 1), glVertex2f(400, 30);
    glColor3f(1, 1, 0.3f), glVertex2f(390, 200);
    glColor3f(1, 0.3f, 1), glVertex2f(230, 190);
    glEnd();
    /* two side by side: the pattern runs on across the seam */
    glColor3f(0.8f, 0.8f, 0.8f);
    glRectf(420.3f, 20.6f, 501.0f, 140.2f);
    glColor3f(0.4f, 0.8f, 1.0f);
    glRectf(501.0f, 20.6f, 620.7f, 140.2f);
    /* textured (the pattern on the other stage) */
    GLuint t;
    unsigned char tex[16 * 16 * 4];
    for (int i = 0; i < 16 * 16; i++)
        tex[4 * i] = (unsigned char)(i * 3), tex[4 * i + 1] = (unsigned char)(255 - i), tex[4 * i + 2] = (unsigned char)((i % 16) * 16), tex[4 * i + 3] = 255;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glColor3f(1, 1, 1);
    glPolygonStipple(half);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0), glVertex2i(20, 240);
    glTexCoord2f(1, 0), glVertex2i(180, 240);
    glTexCoord2f(1, 1), glVertex2i(180, 400);
    glTexCoord2f(0, 1), glVertex2i(20, 400);
    glEnd();
    glDisable(GL_TEXTURE_2D);
    /* blended over a rectangle drawn without the pattern */
    glDisable(GL_POLYGON_STIPPLE);
    glColor3f(0.3f, 0.3f, 0.5f);
    glRecti(220, 240, 380, 400);
    glEnable(GL_POLYGON_STIPPLE);
    glPolygonStipple(hatch);
    glEnable(GL_BLEND), glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1, 0.9f, 0.1f, 0.6f);
    glRecti(250, 260, 400, 420);
    glDisable(GL_BLEND);
    /* an alpha test of its own (greater than a half): its own drops what the pattern masks */
    glEnable(GL_ALPHA_TEST), glAlphaFunc(GL_GREATER, 0.5f);
    glBegin(GL_TRIANGLES);
    glColor4f(0.2f, 1, 1, 1), glVertex2f(430, 240);
    glColor4f(0.2f, 1, 1, 0), glVertex2f(620, 260);
    glColor4f(0.2f, 1, 1, 1), glVertex2f(520, 440);
    glEnd();
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_POLYGON_STIPPLE);
    shot("pstipple.ppm");
}

static void shape(float dx, float dy)
{
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0.6f, 0.2f), glVertex2f(40 + dx, 40 + dy);
    glColor3f(0.2f, 0.6f, 1), glVertex2f(300 + dx, 90 + dy);
    glColor3f(0.4f, 1, 0.3f), glVertex2f(110 + dx, 300 + dy);
    glEnd();
}

static void scene_accum(void)
{
    begin();
    glClearAccum(0, 0, 0, 0);
    glClear(GL_ACCUM_BUFFER_BIT);
    static const float jit[4][2] = { { 0.25f, 0.25f }, { 0.75f, 0.25f }, { 0.25f, 0.75f }, { 0.75f, 0.75f } };
    for (int k = 0; k < 4; k++) {
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        shape(jit[k][0], jit[k][1]);
        glAccum(GL_ACCUM, 0.25f);
    }
    glAccum(GL_RETURN, 1.0f);
    /* in a scissor box: loaded from what is there, halved, a little added, returned doubled */
    glColor3f(0.9f, 0.2f, 0.4f);
    glRecti(360, 40, 600, 300);
    glEnable(GL_SCISSOR_TEST);
    glScissor(380, 60, 200, 200);
    glAccum(GL_LOAD, 1.0f);
    glAccum(GL_MULT, 0.5f);
    glAccum(GL_ADD, 0.1f);
    glAccum(GL_RETURN, 2.0f);
    /* the clear value in a smaller box, returned */
    glScissor(400, 320, 120, 100);
    glClearAccum(0.25f, 0.5f, 0.75f, 1.0f);
    glClear(GL_ACCUM_BUFFER_BIT);
    glAccum(GL_RETURN, 1.0f);
    glDisable(GL_SCISSOR_TEST);
    shot("accum.ppm");
    if (getenv("PIXSHOTS_TIME")) {
        /* the cost of an operation over the whole window: ten of each */
        static const GLenum ops[] = { GL_ACCUM, GL_LOAD, GL_MULT, GL_RETURN };
        static const char *names[] = { "GL_ACCUM", "GL_LOAD", "GL_MULT", "GL_RETURN" };
        for (int k = 0; k < 4; k++) {
            unsigned char one0[4];
            glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, one0);
            Uint64 t0 = SDL_GetPerformanceCounter();
            unsigned char one[4];
            for (int i = 0; i < 10; i++) {
                shape(0.1f * i, 0);
                glAccum(ops[k], 0.1f);
            }
            glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, one);   /* (waits for all of it: glFinish
                                                                          * may return at once) */
            double ms = (double)(SDL_GetPerformanceCounter() - t0) * 1000.0 / SDL_GetPerformanceFrequency() / 10;
            printf("pixshots: %s over %d x %d with a triangle before it: %.1f ms\n", names[k], W, H, ms);
        }
        SDL_GL_SwapWindow(win);
    }
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: pixshots DIR [W H]\n");
        return 2;
    }
    dir = argv[1];
    if (argc > 3)
        W = atoi(argv[2]), H = atoi(argv[3]);
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 0);
    SDL_GL_SetAttribute(SDL_GL_ACCUM_RED_SIZE, 16);
    SDL_GL_SetAttribute(SDL_GL_ACCUM_GREEN_SIZE, 16);
    SDL_GL_SetAttribute(SDL_GL_ACCUM_BLUE_SIZE, 16);
    SDL_GL_SetAttribute(SDL_GL_ACCUM_ALPHA_SIZE, 16);
    win = SDL_CreateWindow("pixshots", 0, 0, W, H, SDL_WINDOW_OPENGL);
    if (!win || !SDL_GL_CreateContext(win)) {
        fprintf(stderr, "no GL context: %s\n", SDL_GetError());
        return 1;
    }
    window_pos2i = (void (*)(GLint, GLint))SDL_GL_GetProcAddress("glWindowPos2i");
    printf("pixshots: %s, %d x %d\n", (const char *)glGetString(GL_RENDERER), W, H);
    scene_bitmap();
    scene_draw();
    scene_stipple();
    scene_copy();
    scene_pstipple();
    scene_accum();
    SDL_Quit();
    return 0;
}
