/* sdl_2d_bench.c - SDL2's 2D API on the MiSTer, function by function: every call of the render API
 * a 2D program uses, drawn first by SDL's software renderer (the CPU fills the window's surface,
 * which SDL then shows through the GPU as one texture) and then by its "opengl" renderer on the
 * Pinedra driver (the GPU draws). One table at the end: each test's time a frame both ways, the
 * gain, how far the two pictures differ, and "not accelerated" with SDL's error where the GPU's
 * way does not work yet. A test joins the accelerated column by itself once its call works.
 *
 *     LD_LIBRARY_PATH=/media/fat/pinedra/lib sdl_2d_bench [--show] [WxH] [SECONDS] [TEST...]
 *
 * WxH the window (640x480), SECONDS the time a test runs in each pass (1.5), TEST the tests to run
 * (all). PND_BENCH_DUMP=DIR writes each test's reference frame of both passes as BMP.
 *
 * Per frame: the screen cleared, the test's calls, SDL_RenderPresent. "frame" is all of it, "draw"
 * the calls alone (the software renderer's own work; the GPU's calls only queue, its work is in
 * the present). The third frame of every test is drawn once more and read back
 * (SDL_RenderReadPixels) in both passes and compared: the share of pixels with a channel off by more than 24 of 255. Everything a test
 * draws follows its frame's number, so both passes draw the same pictures. No vertical sync.
 *
 * --show: for an audience (a video). A title, then test by test: a card with the test's name and
 * "SOFTWARE RENDERING (CPU)", the test drawn by the software renderer (4 s by default), a card
 * "PINEDRA GPU ACCELERATED", the test drawn by the GPU, and a card with both results, a bar each
 * and the gain; at the end the table in pages. Nothing is drawn over a running test, so the
 * times are the plain benchmark's. The text is
 * DejaVu Sans as Pinedra Collection has it (PND_BENCH_FONTS: the directory with DejaVuSans.ttf and
 * DejaVuSans-Bold.ttf, /media/fat/pinedra/config/fonts by default), set by stb_truetype into one
 * texture of the window's size. Built with -DBENCH_TTF and
 * stb_truetype.h on the include path; without, --show is refused. */
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    SDL_Renderer *r;
    int w, h, frame;
    SDL_Texture *spr, *tile, *big, *s320, *s640, *s512, *yuv, *s565, *target;
    uint32_t *px;               /* 640 x 480 of scratch pixels */
    uint8_t *yuvbuf;
    uint32_t rnd;
} ctx;

static double now_s(void) { return (double)SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency(); }

/* the same numbers in both passes */
static int rnd(ctx *c, int n)
{
    c->rnd = c->rnd * 1664525u + 1013904223u;
    return (int)((c->rnd >> 8) % (unsigned)n);
}

static void seed(ctx *c, int test_salt) { c->rnd = 0x9E3779B9u * (unsigned)(c->frame + 1) + (unsigned)test_salt * 7919u; }

/* a place for sprite i that moves with the frame */
static SDL_Rect place(ctx *c, int i, int sw, int sh)
{
    double ph = c->frame * (0.02 + (i % 7) * 0.004) + i * 0.37;
    SDL_Rect d = { (int)((c->w - sw) * (0.5 + 0.5 * SDL_sin(ph))), (int)((c->h - sh) * (0.5 + 0.5 * SDL_cos(ph * 1.3 + i))), sw, sh };
    return d;
}

/* ---- the tests: one frame's calls each; a negative return: SDL refused (SDL_GetError) ---------- */

static int t_clear(ctx *c)
{
    SDL_SetRenderDrawColor(c->r, (Uint8)(c->frame * 3), 40, 90, 255);
    return SDL_RenderClear(c->r);
}

static int rects(ctx *c, int n, int size, int blend, int outline)
{
    seed(c, 1);
    SDL_SetRenderDrawBlendMode(c->r, blend ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE);
    for (int i = 0; i < n; i++) {
        SDL_Rect d = place(c, i, size, size);
        SDL_SetRenderDrawColor(c->r, (Uint8)rnd(c, 256), (Uint8)rnd(c, 256), (Uint8)rnd(c, 256), blend ? 128 : 255);
        if ((outline ? SDL_RenderDrawRect(c->r, &d) : SDL_RenderFillRect(c->r, &d)) < 0)
            return -1;
    }
    return 0;
}
static int t_fillrect(ctx *c) { return rects(c, 200, 48, 0, 0); }
static int t_fillrect_blend(ctx *c) { return rects(c, 200, 48, 1, 0); }
static int t_drawrect(ctx *c) { return rects(c, 300, 48, 0, 1); }

static int t_fillrects(ctx *c)
{
    static SDL_Rect rc[1000];
    seed(c, 2);
    for (int i = 0; i < 1000; i++)
        rc[i].x = rnd(c, c->w - 8), rc[i].y = rnd(c, c->h - 8), rc[i].w = rc[i].h = 8;
    SDL_SetRenderDrawBlendMode(c->r, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(c->r, 254, 241, 0, 255);
    return SDL_RenderFillRects(c->r, rc, 1000);
}

static int t_drawline(ctx *c)
{
    seed(c, 3);
    SDL_SetRenderDrawBlendMode(c->r, SDL_BLENDMODE_NONE);
    for (int i = 0; i < 500; i++) {
        SDL_SetRenderDrawColor(c->r, (Uint8)rnd(c, 256), (Uint8)rnd(c, 256), 255, 255);
        if (SDL_RenderDrawLine(c->r, rnd(c, c->w), rnd(c, c->h), rnd(c, c->w), rnd(c, c->h)) < 0)
            return -1;
    }
    return 0;
}

static int t_drawlines(ctx *c)
{
    static SDL_Point p[1000];
    for (int i = 0; i < 1000; i++) {
        double a = i * 0.05 + c->frame * 0.03, rad = (c->h * 0.48) * i / 1000.0;
        p[i].x = c->w / 2 + (int)(rad * SDL_cos(a)), p[i].y = c->h / 2 + (int)(rad * SDL_sin(a));
    }
    SDL_SetRenderDrawColor(c->r, 255, 255, 255, 255);
    return SDL_RenderDrawLines(c->r, p, 1000);
}

static int t_drawpoints(ctx *c)
{
    static SDL_Point p[5000];
    seed(c, 4);
    for (int i = 0; i < 5000; i++)
        p[i].x = rnd(c, c->w), p[i].y = rnd(c, c->h);
    SDL_SetRenderDrawColor(c->r, 254, 241, 0, 255);
    return SDL_RenderDrawPoints(c->r, p, 5000);
}

static int t_copy_tiles(ctx *c)
{
    SDL_SetTextureBlendMode(c->tile, SDL_BLENDMODE_NONE);
    int off = c->frame % 32;
    for (int y = -32; y < c->h; y += 32)
        for (int x = -32; x < c->w; x += 32) {
            SDL_Rect d = { x + off, y + off, 32, 32 };
            if (SDL_RenderCopy(c->r, c->tile, NULL, &d) < 0)
                return -1;
        }
    return 0;
}

static int sprites(ctx *c, int n, int size, SDL_BlendMode mode, int mod, int ex)
{
    if (SDL_SetTextureBlendMode(c->spr, mode) < 0)
        return -1;
    for (int i = 0; i < n; i++) {
        SDL_Rect d = place(c, i, size, size);
        if (mod) {
            SDL_SetTextureColorMod(c->spr, (Uint8)(100 + i * 37 % 156), (Uint8)(100 + i * 59 % 156), (Uint8)(100 + i * 83 % 156));
            SDL_SetTextureAlphaMod(c->spr, (Uint8)(96 + i % 160));
        }
        int rc = ex ? SDL_RenderCopyEx(c->r, c->spr, NULL, &d, c->frame * 2.0 + i * 13, NULL, (SDL_RendererFlip)(i & 3))
                    : SDL_RenderCopy(c->r, c->spr, NULL, &d);
        if (rc < 0)
            return -1;
    }
    SDL_SetTextureColorMod(c->spr, 255, 255, 255);
    SDL_SetTextureAlphaMod(c->spr, 255);
    return 0;
}
static int t_copy_blend(ctx *c) { return sprites(c, 200, 64, SDL_BLENDMODE_BLEND, 0, 0); }
static int t_copy_ex(ctx *c) { return sprites(c, 200, 64, SDL_BLENDMODE_BLEND, 0, 1); }
static int t_colormod(ctx *c) { return sprites(c, 200, 64, SDL_BLENDMODE_BLEND, 1, 0); }
static int t_blend_add(ctx *c) { return sprites(c, 200, 64, SDL_BLENDMODE_ADD, 0, 0); }
static int t_blend_mod(ctx *c) { return sprites(c, 200, 64, SDL_BLENDMODE_MOD, 0, 0); }
static int t_blend_mul(ctx *c) { return sprites(c, 200, 64, SDL_BLENDMODE_MUL, 0, 0); }

static int scaled(ctx *c, SDL_ScaleMode sm)
{
    if (SDL_SetTextureScaleMode(c->big, sm) < 0 || SDL_SetTextureScaleMode(c->spr, sm) < 0)
        return -1;
    SDL_SetTextureBlendMode(c->big, SDL_BLENDMODE_NONE);
    if (SDL_RenderCopy(c->r, c->big, NULL, NULL) < 0)           /* 256 x 256 over the whole window */
        return -1;
    int rc = sprites(c, 40, 160, SDL_BLENDMODE_BLEND, 0, 0);
    SDL_SetTextureScaleMode(c->spr, SDL_ScaleModeNearest);
    SDL_SetTextureScaleMode(c->big, SDL_ScaleModeNearest);
    return rc;
}
static int t_copy_scaled(ctx *c) { return scaled(c, SDL_ScaleModeNearest); }
static int t_scale_linear(ctx *c) { return scaled(c, SDL_ScaleModeLinear); }

static int t_geometry(ctx *c)
{
    static SDL_Vertex v[1800];
    seed(c, 5);
    for (int i = 0; i < 600; i++) {
        float cx = (float)rnd(c, c->w), cy = (float)rnd(c, c->h), a = c->frame * 0.05f + (float)i;
        for (int k = 0; k < 3; k++) {
            SDL_Vertex *q = &v[i * 3 + k];
            q->position.x = cx + 30 * SDL_cosf(a + k * 2.094f), q->position.y = cy + 30 * SDL_sinf(a + k * 2.094f);
            q->color.r = (Uint8)(k == 0 ? 255 : 60), q->color.g = (Uint8)(k == 1 ? 255 : 60), q->color.b = (Uint8)(k == 2 ? 255 : 60);
            q->color.a = 255;
            q->tex_coord.x = k == 1 ? 1.0f : 0.0f, q->tex_coord.y = k == 2 ? 1.0f : 0.0f;
        }
    }
    SDL_SetTextureBlendMode(c->big, SDL_BLENDMODE_NONE);
    /* the first half plain colours, the second half textured */
    if (SDL_RenderGeometry(c->r, NULL, v, 900, NULL, 0) < 0)
        return -1;
    return SDL_RenderGeometry(c->r, c->big, v + 900, 900, NULL, 0);
}

static void pattern(ctx *c, int w, int h)
{
    unsigned k = (unsigned)c->frame;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            c->px[y * w + x] = 0xFF000000u | ((((unsigned)x + k) ^ ((unsigned)y + k / 2)) * 0x010203u & 0xFFFFFFu);
}

static int t_update_texture(ctx *c)
{
    if (!c->s320)
        return SDL_SetError("no 320 x 240 streaming texture");
    pattern(c, 320, 240);
    if (SDL_UpdateTexture(c->s320, NULL, c->px, 320 * 4) < 0)
        return -1;
    return SDL_RenderCopy(c->r, c->s320, NULL, NULL);
}

static int t_lock_texture(ctx *c)
{
    void *p;
    int pitch;
    if (!c->s320)
        return SDL_SetError("no 320 x 240 streaming texture");
    if (SDL_LockTexture(c->s320, NULL, &p, &pitch) < 0)
        return -1;
    unsigned k = (unsigned)c->frame;
    for (int y = 0; y < 240; y++) {
        uint32_t *row = (uint32_t *)((uint8_t *)p + y * pitch);
        for (int x = 0; x < 320; x++)
            row[x] = 0xFF000000u | ((((unsigned)x + k) ^ ((unsigned)y + k / 2)) * 0x010203u & 0xFFFFFFu);
    }
    SDL_UnlockTexture(c->s320);
    return SDL_RenderCopy(c->r, c->s320, NULL, NULL);
}

static int t_update_640(ctx *c)
{
    if (!c->s640)
        return SDL_SetError("no 640 x 480 streaming texture");
    pattern(c, 640, 480);
    if (SDL_UpdateTexture(c->s640, NULL, c->px, 640 * 4) < 0)
        return -1;
    return SDL_RenderCopy(c->r, c->s640, NULL, NULL);
}

/* a small part of a large texture changes: 64 x 64 of 512 x 512 */
static int t_update_rect(ctx *c)
{
    if (!c->s512)
        return SDL_SetError("no 512 x 512 streaming texture");
    SDL_Rect part = { (c->frame * 16) % 448, (c->frame * 8) % 448, 64, 64 };
    for (int i = 0; i < 64 * 64; i++)
        c->px[i] = 0xFF000000u | (unsigned)(c->frame * 40503 + i * 97) % 0xFFFFFFu;
    if (SDL_UpdateTexture(c->s512, &part, c->px, 64 * 4) < 0)
        return -1;
    return SDL_RenderCopy(c->r, c->s512, NULL, NULL);
}

static int t_yuv(ctx *c)
{
    if (!c->yuv)
        return SDL_SetError("no IYUV texture");
    uint8_t *Y = c->yuvbuf, *U = Y + 320 * 240, *V = U + 160 * 120;
    for (int y = 0; y < 240; y++)
        for (int x = 0; x < 320; x++)
            Y[y * 320 + x] = (uint8_t)(x + y + c->frame * 2);
    for (int y = 0; y < 120; y++)
        for (int x = 0; x < 160; x++)
            U[y * 160 + x] = (uint8_t)(x * 2 + c->frame), V[y * 160 + x] = (uint8_t)(y * 2 - c->frame);
    if (SDL_UpdateYUVTexture(c->yuv, NULL, Y, 320, U, 160, V, 160) < 0)
        return -1;
    return SDL_RenderCopy(c->r, c->yuv, NULL, NULL);
}

static int t_rgb565(ctx *c)
{
    if (!c->s565)
        return SDL_SetError("no RGB565 texture");
    uint16_t *p = (uint16_t *)c->px;
    for (int y = 0; y < 240; y++)
        for (int x = 0; x < 320; x++)
            p[y * 320 + x] = (uint16_t)(((x + c->frame) >> 3 << 11) | ((y & 63) << 5) | ((x ^ y) & 31));
    if (SDL_UpdateTexture(c->s565, NULL, p, 320 * 2) < 0)
        return -1;
    return SDL_RenderCopy(c->r, c->s565, NULL, NULL);
}

/* 50 sprites into a 256 x 256 texture, that texture four times onto the screen */
static int t_target(ctx *c)
{
    if (!c->target)
        return SDL_SetError("no render target texture: %s", SDL_RenderTargetSupported(c->r) ? "not created" : "the renderer has none");
    if (SDL_SetRenderTarget(c->r, c->target) < 0)
        return -1;
    SDL_SetRenderDrawColor(c->r, 30, 0, 60, 255);
    SDL_RenderClear(c->r);
    int w = c->w, h = c->h;
    c->w = c->h = 256;
    int rc = sprites(c, 50, 64, SDL_BLENDMODE_BLEND, 0, 0);
    c->w = w, c->h = h;
    SDL_SetRenderTarget(c->r, NULL);
    if (rc < 0)
        return rc;
    for (int i = 0; i < 4; i++) {
        SDL_Rect d = { (i & 1) * c->w / 2, (i >> 1) * c->h / 2, c->w / 2, c->h / 2 };
        if (SDL_RenderCopy(c->r, c->target, NULL, &d) < 0)
            return -1;
    }
    return 0;
}

/* the target test's second half alone, from an ordinary texture and from a target drawn once: what
 * reading a target costs against reading a texture */
static int quarters(ctx *c, SDL_Texture *t)
{
    for (int i = 0; i < 4; i++) {
        SDL_Rect d = { (i & 1) * c->w / 2, (i >> 1) * c->h / 2, c->w / 2, c->h / 2 };
        if (SDL_RenderCopy(c->r, t, NULL, &d) < 0)
            return -1;
    }
    return 0;
}
static int t_quarters(ctx *c)
{
    SDL_SetTextureBlendMode(c->big, SDL_BLENDMODE_NONE);
    return quarters(c, c->big);
}
static int t_target_kept(ctx *c)
{
    if (!c->target)
        return SDL_SetError("no render target texture");
    if (c->frame == 0) {
        if (SDL_SetRenderTarget(c->r, c->target) < 0)
            return -1;
        SDL_SetTextureBlendMode(c->big, SDL_BLENDMODE_NONE);
        int rc = SDL_RenderCopy(c->r, c->big, NULL, NULL);
        SDL_SetRenderTarget(c->r, NULL);
        if (rc < 0)
            return rc;
    }
    return quarters(c, c->target);
}

static int t_cliprect(ctx *c)
{
    SDL_Rect clip = { c->w / 4, c->h / 4, c->w / 2, c->h / 2 };
    if (SDL_RenderSetClipRect(c->r, &clip) < 0)
        return -1;
    int rc = sprites(c, 200, 64, SDL_BLENDMODE_BLEND, 0, 0);
    SDL_RenderSetClipRect(c->r, NULL);
    return rc;
}

static int t_viewport(ctx *c)
{
    int rc = 0;
    for (int i = 0; i < 4 && rc >= 0; i++) {
        SDL_Rect vp = { (i & 1) * c->w / 2, (i >> 1) * c->h / 2, c->w / 2, c->h / 2 };
        if (SDL_RenderSetViewport(c->r, &vp) < 0)
            return -1;
        int w = c->w, h = c->h;
        c->w /= 2, c->h /= 2;
        rc = sprites(c, 50, 64, SDL_BLENDMODE_BLEND, 0, 0);
        c->w = w, c->h = h;
    }
    SDL_RenderSetViewport(c->r, NULL);
    return rc;
}

/* a 320 x 240 game on the window's size (SDL_RenderSetLogicalSize) */
static int t_logical(ctx *c)
{
    if (SDL_RenderSetLogicalSize(c->r, 320, 240) < 0)
        return -1;
    int w = c->w, h = c->h;
    c->w = 320, c->h = 240;
    int rc = t_copy_tiles(c);
    if (rc >= 0)
        rc = sprites(c, 50, 32, SDL_BLENDMODE_BLEND, 0, 0);
    c->w = w, c->h = h;
    SDL_RenderSetLogicalSize(c->r, 0, 0);
    SDL_RenderSetScale(c->r, 1, 1);
    SDL_RenderSetViewport(c->r, NULL);
    return rc;
}

static int t_readpixels(ctx *c)
{
    if (sprites(c, 50, 64, SDL_BLENDMODE_BLEND, 0, 0) < 0)
        return -1;
    return SDL_RenderReadPixels(c->r, NULL, SDL_PIXELFORMAT_ARGB8888, c->px, 640 * 4);
}

static const struct {
    const char *name, *what;
    int (*fn)(ctx *);
} TESTS[] = {
    { "clear", "SDL_RenderClear", t_clear },
    { "fillrect", "200 x SDL_RenderFillRect 48x48", t_fillrect },
    { "fillrect_blend", "the same, alpha blended", t_fillrect_blend },
    { "fillrects", "SDL_RenderFillRects, 1000 of 8x8", t_fillrects },
    { "drawrect", "300 x SDL_RenderDrawRect", t_drawrect },
    { "drawline", "500 x SDL_RenderDrawLine", t_drawline },
    { "drawlines", "SDL_RenderDrawLines, 1000 points", t_drawlines },
    { "drawpoints", "SDL_RenderDrawPoints, 5000", t_drawpoints },
    { "copy_tiles", "SDL_RenderCopy, 32x32 tiles over the screen", t_copy_tiles },
    { "copy_blend", "200 x SDL_RenderCopy 64x64, alpha blended", t_copy_blend },
    { "copy_scaled", "a 256x256 stretched over the screen, 40 x 160x160", t_copy_scaled },
    { "scale_linear", "the same with SDL_ScaleModeLinear", t_scale_linear },
    { "copy_ex", "200 x SDL_RenderCopyEx, turned and flipped", t_copy_ex },
    { "colormod", "200 sprites with colour and alpha modulation", t_colormod },
    { "blend_add", "200 sprites, SDL_BLENDMODE_ADD", t_blend_add },
    { "blend_mod", "200 sprites, SDL_BLENDMODE_MOD", t_blend_mod },
    { "blend_mul", "200 sprites, SDL_BLENDMODE_MUL", t_blend_mul },
    { "geometry", "SDL_RenderGeometry, 600 triangles", t_geometry },
    { "update_texture", "SDL_UpdateTexture 320x240, stretched", t_update_texture },
    { "lock_texture", "SDL_LockTexture 320x240, stretched", t_lock_texture },
    { "update_640", "SDL_UpdateTexture 640x480", t_update_640 },
    { "update_rect", "SDL_UpdateTexture, 64x64 of a 512x512", t_update_rect },
    { "rgb565", "a 320x240 RGB565 texture updated", t_rgb565 },
    { "yuv", "SDL_UpdateYUVTexture 320x240 (IYUV)", t_yuv },
    { "target", "SDL_SetRenderTarget: 50 sprites into a texture", t_target },
    { "quarters", "a 256x256 texture in the four quarters", t_quarters },
    { "target_kept", "the same from a target drawn once", t_target_kept },
    { "cliprect", "SDL_RenderSetClipRect, 200 sprites", t_cliprect },
    { "viewport", "SDL_RenderSetViewport, four quarters", t_viewport },
    { "logical", "SDL_RenderSetLogicalSize 320x240", t_logical },
    { "readpixels", "SDL_RenderReadPixels, the whole frame", t_readpixels },
};
#define NTESTS ((int)(sizeof TESTS / sizeof TESTS[0]))
#define REF 2                   /* the frame compared */

typedef struct {
    int ran, frames;
    double frame_ms, draw_ms;
    char err[160];
    uint32_t *shot;
} result;

/* ------------------------------------------------------------------ --show: the text */

#define YELLOW 0xFFFEF100u
#define WHITE 0xFFFFFFFFu
#define BLACK 0xFF000000u

#ifdef BENCH_TTF
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
typedef struct { unsigned char *bm; int s; float px, asc; stbtt_bakedchar ch[95]; } font;
#else
typedef struct { float px; } font;
#endif

static struct {
    int on, w, h;
    double k;                   /* the window's height / 480 */
    font big, reg, huge;
    uint32_t *buf;              /* w x h, ARGB */
    int top_h, bot_h;
    int index, count;           /* the test's place among the chosen */
    const result *sw, *hw;
} S;

#ifdef BENCH_TTF
static int font_make(font *f, const unsigned char *ttf, float px)
{
    stbtt_fontinfo info;
    if (!stbtt_InitFont(&info, ttf, stbtt_GetFontOffsetForIndex(ttf, 0)))
        return 0;
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&info, &asc, &desc, &gap);
    f->px = px, f->asc = (float)asc * stbtt_ScaleForPixelHeight(&info, px);
    for (int s = 256; s <= 2048; s *= 2) {
        f->bm = malloc((size_t)s * s);
        if (stbtt_BakeFontBitmap(ttf, 0, px, f->bm, s, s, 32, 95, f->ch) > 0) {
            f->s = s;
            return 1;
        }
        free(f->bm);
    }
    return 0;
}

static unsigned char *slurp(const char *dir, const char *name)
{
    char p[600];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *d = malloc((size_t)n);
    if (fread(d, 1, (size_t)n, f) != (size_t)n) {
        free(d);
        d = NULL;
    }
    fclose(f);
    return d;
}

static int show_init(int w, int h)
{
    const char *dir = getenv("PND_BENCH_FONTS") ? getenv("PND_BENCH_FONTS") : "/media/fat/pinedra/config/fonts";
    unsigned char *reg = slurp(dir, "DejaVuSans.ttf"), *bold = slurp(dir, "DejaVuSans-Bold.ttf");
    if (!reg || !bold) {
        printf("--show: no DejaVuSans.ttf and DejaVuSans-Bold.ttf in %s (PND_BENCH_FONTS)\n", dir);
        return 0;
    }
    S.w = w, S.h = h, S.k = h / 480.0;
    if (!font_make(&S.big, bold, (float)(25 * S.k)) || !font_make(&S.reg, reg, (float)(17 * S.k))
        || !font_make(&S.huge, bold, (float)(54 * S.k))) {
        printf("--show: the fonts cannot be set\n");
        return 0;
    }
    S.buf = malloc((size_t)w * h * 4);
    S.top_h = (int)(72 * S.k), S.bot_h = (int)(52 * S.k);
    S.on = 1;
    return 1;
}

static int text_w(const font *f, const char *s)
{
    float x = 0;
    for (; *s; s++)
        if (*s >= 32 && *s < 127)
            x += f->ch[*s - 32].xadvance;
    return (int)(x + 0.5f);
}

/* s with its top at y, in color, over what S.buf has; the x behind it */
static int text(const font *f, int x, int y, uint32_t color, const char *s)
{
    float pen = (float)x;
    int base = y + (int)(f->asc + 0.5f);
    for (; *s; s++) {
        if (*s < 32 || *s >= 127)
            continue;
        const stbtt_bakedchar *c = &f->ch[*s - 32];
        int gx = (int)(pen + c->xoff + 0.5f), gy = base + (int)(c->yoff + 0.5f);
        for (int j = c->y0; j < c->y1; j++)
            for (int i = c->x0; i < c->x1; i++) {
                int px = gx + i - c->x0, py = gy + j - c->y0;
                unsigned a = f->bm[j * f->s + i];
                if (!a || px < 0 || py < 0 || px >= S.w || py >= S.h)
                    continue;
                uint32_t d = S.buf[py * S.w + px], o = 0xFF000000u;
                for (int k = 0; k < 24; k += 8)
                    o |= (((color >> k & 255) * a + (d >> k & 255) * (255 - a)) / 255) << k;
                S.buf[py * S.w + px] = o;
            }
        pen += c->xadvance;
    }
    return (int)(pen + 0.5f);
}
#else
static int show_init(int w, int h)
{
    (void)w, (void)h;
    printf("--show: built without the text (-DBENCH_TTF and stb_truetype.h)\n");
    return 0;
}
static int text_w(const font *f, const char *s) { (void)f, (void)s; return 0; }
static int text(const font *f, int x, int y, uint32_t color, const char *s) { (void)f, (void)y, (void)color, (void)s; return x; }
#endif

static void fill(int x, int y, int w, int h, uint32_t color)
{
    for (int j = y < 0 ? 0 : y; j < y + h && j < S.h; j++)
        for (int i = x < 0 ? 0 : x; i < x + w && i < S.w; i++)
            S.buf[j * S.w + i] = color;
}

static void fps_str(char *o, size_t n, double ms)
{
    double fps = ms > 0 ? 1e3 / ms : 0;
    snprintf(o, n, fps < 20 ? "%.1f fps" : "%.0f fps", fps);
}

/* S.buf whole on the screen for secs */
static void show_page(SDL_Renderer *r, SDL_Texture *ovl, double secs)
{
    SDL_UpdateTexture(ovl, NULL, S.buf, S.w * 4);
    for (double t0 = now_s(); now_s() - t0 < secs;) {
        SDL_Event e;
        while (SDL_PollEvent(&e))
            ;
        SDL_RenderCopy(r, ovl, NULL, NULL);
        SDL_RenderPresent(r);
        SDL_Delay(10);
    }
}

static void centred(const font *f, int y, uint32_t color, const char *s)
{
    text(f, (S.w - text_w(f, s)) / 2, y, color, s);
}

/* before a run: the test (its place and what it draws) and which renderer draws it now */
static void show_intro(int accelerated, const char *name, const char *what)
{
    char a[64];
    fill(0, 0, S.w, S.h, BLACK);
    snprintf(a, sizeof a, "Test %d of %d: %s", S.index, S.count, name);
    centred(&S.reg, (int)(120 * S.k), WHITE, a);
    centred(text_w(&S.big, what) <= S.w - (int)(40 * S.k) ? &S.big : &S.reg, (int)(156 * S.k), WHITE, what);
    fill(S.w / 4, (int)(210 * S.k), S.w / 2, 2, YELLOW);
    centred(&S.big, (int)(250 * S.k), accelerated ? YELLOW : WHITE,
            accelerated ? "PINEDRA GPU ACCELERATED" : "SOFTWARE RENDERING (CPU)");
    centred(&S.reg, (int)(296 * S.k), WHITE, accelerated ? "now the same, drawn by the GPU" : "first drawn by the CPU alone");
}

/* a test's two results: the lines, a bar each as long as its frames a second, the gain */
static void show_card(const char *what, const result *sw, const result *hw)
{
    int m = (int)(48 * S.k), w = S.w;
    char a[32], b[160];
    fill(0, 0, w, S.h, BLACK);
    snprintf(a, sizeof a, "%d / %d", S.index, S.count);
    text(&S.reg, w - m - text_w(&S.reg, a), (int)(34 * S.k), WHITE, a);
    text(&S.reg, m, (int)(34 * S.k), WHITE, what);
    fill(m, (int)(62 * S.k), w - 2 * m, 2, YELLOW);
    int sw_ok = sw->ran && !sw->err[0] && sw->frame_ms > 0, hw_ok = hw->ran && !hw->err[0] && hw->frame_ms > 0;
    double fs = sw_ok ? 1e3 / sw->frame_ms : 0, fh = hw_ok ? 1e3 / hw->frame_ms : 0, top = fs > fh ? fs : fh;
    int full = w - 2 * m, y = (int)(96 * S.k);
    text(&S.big, m, y, WHITE, "Software rendering");
    if (sw_ok) {
        fps_str(a, sizeof a, sw->frame_ms);
        snprintf(b, sizeof b, "%s   %.1f ms", a, sw->frame_ms);
    } else
        snprintf(b, sizeof b, "failed");
    text(&S.big, w - m - text_w(&S.big, b), y, WHITE, b);
    fill(m, y + (int)(38 * S.k), top > 0 ? (int)(full * fs / top) + 2 : 2, (int)(22 * S.k), WHITE);
    y = (int)(196 * S.k);
    text(&S.big, m, y, YELLOW, "Pinedra GPU");
    if (hw_ok) {
        fps_str(a, sizeof a, hw->frame_ms);
        snprintf(b, sizeof b, "%s   %.1f ms", a, hw->frame_ms);
    } else
        snprintf(b, sizeof b, "not accelerated");
    text(&S.big, w - m - text_w(&S.big, b), y, YELLOW, b);
    fill(m, y + (int)(38 * S.k), top > 0 ? (int)(full * fh / top) + 2 : 2, (int)(22 * S.k), YELLOW);
    if (sw_ok && hw_ok) {
        double g = sw->frame_ms / hw->frame_ms;
        snprintf(a, sizeof a, g >= 10 ? "%.0fx" : "%.1fx", g);
        centred(&S.huge, (int)(312 * S.k), YELLOW, a);
        centred(&S.reg, (int)(378 * S.k), WHITE, g >= 1.05 ? "as fast as the software renderer" : g > 0.95 ? "the same speed" : "of the software renderer's speed");
        /* three new frames fit into a refresh of the screen (the core's four framebuffers) */
        if (hw->frame_ms < 5.75)
            centred(&S.reg, (int)(410 * S.k), WHITE, "the GPU at the display's limit: three frames a refresh");
    }
}

static void show_title(int w, int h)
{
    char a[96];
    fill(0, 0, S.w, S.h, BLACK);
    centred(&S.huge, (int)(96 * S.k), YELLOW, "SDL2 in 2D");
    centred(&S.big, (int)(176 * S.k), WHITE, "Software rendering vs. Pinedra GPU");
    fill(S.w / 4, (int)(224 * S.k), S.w / 2, 2, YELLOW);
    centred(&S.reg, (int)(250 * S.k), WHITE, "Every call of SDL2's render API, drawn first by the CPU");
    centred(&S.reg, (int)(276 * S.k), WHITE, "(SDL's software renderer), then by the Pinedra GPU.");
    snprintf(a, sizeof a, "MiSTer FPGA (DE10-Nano), %d x %d, %d tests", w, h, S.count);
    centred(&S.reg, (int)(330 * S.k), WHITE, a);
}

/* the table from row first on; the next row to show, or -1 when it ended */
static int show_table(const result *sw, const result *hw, int ntests, int first)
{
    int m = (int)(36 * S.k), row = (int)(23 * S.k), y = (int)(84 * S.k);
    int c1 = m, c2 = (int)(330 * S.k), c3 = (int)(456 * S.k), c4 = S.w - m;
    fill(0, 0, S.w, S.h, BLACK);
    text(&S.big, m, (int)(22 * S.k), YELLOW, "SDL2 in 2D: frames a second");
    text(&S.reg, c2 - text_w(&S.reg, "software"), (int)(56 * S.k), WHITE, "software");
    text(&S.reg, c3 - text_w(&S.reg, "Pinedra GPU"), (int)(56 * S.k), YELLOW, "Pinedra GPU");
    text(&S.reg, c4 - text_w(&S.reg, "gain"), (int)(56 * S.k), WHITE, "gain");
    fill(m, (int)(78 * S.k), S.w - 2 * m, 2, YELLOW);
    int t = first;
    for (; t < ntests && y + row < S.h - (int)(24 * S.k); t++) {
        if (!sw[t].ran && !hw[t].ran)
            continue;
        char a[64];
        text(&S.reg, c1, y, WHITE, TESTS[t].name);
        if (!sw[t].err[0] && sw[t].frame_ms > 0) {
            fps_str(a, sizeof a, sw[t].frame_ms);
            a[strlen(a) - 4] = 0;
            text(&S.reg, c2 - text_w(&S.reg, a), y, WHITE, a);
        }
        if (!hw[t].err[0] && hw[t].frame_ms > 0) {
            fps_str(a, sizeof a, hw[t].frame_ms);
            a[strlen(a) - 4] = 0;
            text(&S.reg, c3 - text_w(&S.reg, a), y, YELLOW, a);
            if (!sw[t].err[0] && sw[t].frame_ms > 0) {
                snprintf(a, sizeof a, "%.1fx", sw[t].frame_ms / hw[t].frame_ms);
                text(&S.reg, c4 - text_w(&S.reg, a), y, WHITE, a);
            }
        } else
            text(&S.reg, c3 - text_w(&S.reg, "-"), y, YELLOW, "-");
        y += row;
    }
    for (int u = t; u < ntests; u++)
        if (sw[u].ran || hw[u].ran)
            return t;
    return -1;
}

static void reset(ctx *c)
{
    SDL_SetRenderTarget(c->r, NULL);
    SDL_RenderSetClipRect(c->r, NULL);
    SDL_RenderSetLogicalSize(c->r, 0, 0);
    SDL_RenderSetScale(c->r, 1, 1);
    SDL_RenderSetViewport(c->r, NULL);
    SDL_SetRenderDrawBlendMode(c->r, SDL_BLENDMODE_NONE);
}

static SDL_Texture *tex(ctx *c, Uint32 fmt, int access, int w, int h)
{
    SDL_Texture *t = SDL_CreateTexture(c->r, fmt, access, w, h);
    if (!t)
        printf("  no %s texture %d x %d: %s\n", SDL_GetPixelFormatName(fmt), w, h, SDL_GetError());
    return t;
}

/* one pass: the window, a renderer of that kind, every chosen test (only >= 0: that test alone) */
static int pass(int accelerated, int w, int h, double secs, int argc, char **argv, result *res, int only)
{
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, accelerated ? "opengl" : "software");
    SDL_Window *win = SDL_CreateWindow("sdl_2d_bench", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w, h, 0);
    if (!win) {
        printf("no window: %s\n", SDL_GetError());
        return 1;
    }
    ctx c;
    memset(&c, 0, sizeof c);
    c.w = w, c.h = h;
    c.r = SDL_CreateRenderer(win, -1, accelerated ? SDL_RENDERER_ACCELERATED : SDL_RENDERER_SOFTWARE);
    if (!c.r) {
        printf("no %s renderer: %s\n", accelerated ? "accelerated" : "software", SDL_GetError());
        SDL_DestroyWindow(win);
        return 1;
    }
    SDL_RendererInfo ri;
    SDL_GetRendererInfo(c.r, &ri);
    if (only < 0)
        printf("=== %s pass: renderer \"%s\"%s%s, textures up to %d x %d\n", accelerated ? "accelerated" : "software", ri.name,
           ri.flags & SDL_RENDERER_ACCELERATED ? ", accelerated" : "", ri.flags & SDL_RENDERER_TARGETTEXTURE ? ", render targets" : ", no render targets",
           ri.max_texture_width, ri.max_texture_height);
    c.px = malloc(640 * 480 * 4);
    c.yuvbuf = malloc(320 * 240 * 3 / 2);
    c.spr = tex(&c, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, 64, 64);
    c.tile = tex(&c, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, 32, 32);
    c.big = tex(&c, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, 256, 256);
    c.s320 = tex(&c, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 320, 240);
    c.s640 = tex(&c, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 640, 480);
    c.s512 = tex(&c, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 512, 512);
    c.s565 = tex(&c, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, 320, 240);
    c.yuv = tex(&c, SDL_PIXELFORMAT_IYUV, SDL_TEXTUREACCESS_STREAMING, 320, 240);
    c.target = SDL_RenderTargetSupported(c.r) ? tex(&c, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, 256, 256) : NULL;
    if (!c.spr || !c.tile || !c.big)
        return 1;
    SDL_Texture *ovl = S.on ? tex(&c, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h) : NULL;
    if (S.on && !ovl)
        return 1;
    /* the sprite: a disc with a soft edge, a checker inside; the tile: a framed square; the large
     * one: a gradient with rings */
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            int dx = x - 32, dy = y - 32, d = dx * dx + dy * dy, rr = 30 * 30;
            unsigned a = d >= rr ? 0 : d > rr * 3 / 4 ? (unsigned)(255 * (rr - d) / (rr / 4)) : 255;
            c.px[y * 64 + x] = a << 24 | (((x >> 3) ^ (y >> 3)) & 1 ? 0xFEF100u : 0xFFFFFFu);
        }
    SDL_UpdateTexture(c.spr, NULL, c.px, 64 * 4);
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++)
            c.px[y * 32 + x] = 0xFF000000u | (x == 0 || y == 0 ? 0x404040u : (unsigned)(40 + x * 3) << 16 | (unsigned)(40 + y * 3) << 8 | 90u);
    SDL_UpdateTexture(c.tile, NULL, c.px, 32 * 4);
    for (int y = 0; y < 256; y++)
        for (int x = 0; x < 256; x++) {
            int dx = x - 128, dy = y - 128;
            c.px[y * 256 + x] = 0xFF000000u | (unsigned)x << 16 | (unsigned)y << 8 | (((dx * dx + dy * dy) >> 8) & 1 ? 0xC0u : 0x30u);
        }
    SDL_UpdateTexture(c.big, NULL, c.px, 256 * 4);
    memset(c.px, 0, 640 * 480 * 4);
    if (c.s512)
        SDL_UpdateTexture(c.s512, NULL, c.px, 512 * 4);

    for (int t = 0; t < NTESTS; t++) {
        int chosen = argc == 0;
        for (int i = 0; i < argc; i++)
            chosen |= !strcmp(argv[i], TESTS[t].name);
        if (!chosen)
            continue;
        if (only >= 0 && t != only)
            continue;
        result *q = &res[t];
        q->ran = 1;
        reset(&c);
        if (ovl) {
            show_intro(accelerated, TESTS[t].name, TESTS[t].what);
            show_page(c.r, ovl, accelerated ? 2.0 : 3.0);
        }
        double t0 = now_s(), draw = 0, total = 0;
        int n = 0, failed = 0;
        while (!failed && (n < 3 || now_s() - t0 < secs)) {
            SDL_Event e;
            while (SDL_PollEvent(&e))
                ;
            c.frame = n;
            double a = now_s();
            SDL_SetRenderDrawColor(c.r, 8, 8, 16, 255);
            SDL_RenderClear(c.r);
            if (TESTS[t].fn(&c) < 0) {
                snprintf(q->err, sizeof q->err, "%s", SDL_GetError());
                failed = 1;
                break;
            }
            double b = now_s();
            SDL_RenderPresent(c.r);
            double e2 = now_s();
            if (n == REF && !S.on) {        /* (--show compares no pictures) */
                /* outside the times: the frame both passes are compared by, drawn once more and read
                 * back. Drawn twice because the Pinedra driver's glReadPixels returns the last
                 * finished frame, a desktop GL the one being drawn: either way this frame */
                SDL_SetRenderDrawColor(c.r, 8, 8, 16, 255);
                SDL_RenderClear(c.r);
                if (TESTS[t].fn(&c) >= 0) {
                    q->shot = malloc((size_t)w * h * 4);
                    if (SDL_RenderReadPixels(c.r, NULL, SDL_PIXELFORMAT_ARGB8888, q->shot, w * 4) < 0) {
                        free(q->shot);
                        q->shot = NULL;
                    }
                }
                SDL_RenderPresent(c.r);
            }
            draw += b - a, total += e2 - a;
            n++;
        }
        reset(&c);
        q->frames = n;
        if (!failed && n) {
            q->frame_ms = 1e3 * total / n, q->draw_ms = 1e3 * draw / n;
            printf("  %-15s %7.2f ms a frame (draw %6.2f), %d frames\n", TESTS[t].name, q->frame_ms, q->draw_ms, n);
        } else {
            printf("  %-15s FAILED: %s\n", TESTS[t].name, q->err[0] ? q->err : "no frame");
            if (!q->err[0])
                snprintf(q->err, sizeof q->err, "no frame");
        }
        fflush(stdout);
        if (ovl && accelerated) {
            show_card(TESTS[t].what, &S.sw[t], q);
            show_page(c.r, ovl, 3.5);
        }
        const char *dump = getenv("PND_BENCH_DUMP");
        if (dump && q->shot) {
            char p[512];
            snprintf(p, sizeof p, "%s/%s_%s.bmp", dump, TESTS[t].name, accelerated ? "gpu" : "sw");
            SDL_Surface *s = SDL_CreateRGBSurfaceWithFormatFrom(q->shot, w, h, 32, w * 4, SDL_PIXELFORMAT_ARGB8888);
            if (s) {
                SDL_SaveBMP(s, p);
                SDL_FreeSurface(s);
            }
        }
    }
    SDL_DestroyRenderer(c.r);
    SDL_DestroyWindow(win);
    free(c.px);
    free(c.yuvbuf);
    return 0;
}

int main(int argc, char **argv)
{
    int w = 640, h = 480, a = 1, show = 0;
    double secs = 1.5;
    if (a < argc && !strcmp(argv[a], "--show"))
        show = 1, secs = 4, a++;
    if (a < argc && strchr(argv[a], 'x') && argv[a][0] >= '0' && argv[a][0] <= '9')
        sscanf(argv[a++], "%dx%d", &w, &h);
    if (a < argc && argv[a][0] >= '0' && argv[a][0] <= '9')
        secs = atof(argv[a++]);
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        printf("SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    printf("sdl_2d_bench: video driver %s, %d x %d, %.1f s a test and pass\n", SDL_GetCurrentVideoDriver(), w, h, secs);
    static result sw[NTESTS], hw[NTESTS];
    int no_sw = 0, no_hw = 0;
    if (show) {
        if (!show_init(w, h))
            return 1;
        S.sw = sw, S.hw = hw;
        int chosen[NTESTS];
        for (int t = 0; t < NTESTS; t++) {
            chosen[t] = argc == a;
            for (int i = a; i < argc; i++)
                chosen[t] |= !strcmp(argv[i], TESTS[t].name);
            S.count += chosen[t];
        }
        /* the title and the table by the GPU's renderer, the software one where there is none */
        for (int part = 0; part < 2; part++) {
            if (part)
                for (int t = 0; t < NTESTS && !no_sw && !no_hw; t++)
                    if (chosen[t]) {
                        S.index++;
                        no_sw = pass(0, w, h, secs, argc - a, argv + a, sw, t);
                        no_hw = pass(1, w, h, secs, argc - a, argv + a, hw, t);
                    }
            SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengl");
            SDL_Window *win = SDL_CreateWindow("sdl_2d_bench", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w, h, 0);
            SDL_Renderer *r = win ? SDL_CreateRenderer(win, -1, 0) : NULL;
            SDL_Texture *ovl = r ? SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h) : NULL;
            if (ovl && !part) {
                show_title(w, h);
                show_page(r, ovl, 6);
            } else if (ovl) {
                for (int first = 0; first >= 0;) {
                    first = show_table(sw, hw, NTESTS, first);
                    show_page(r, ovl, 10);
                }
            }
            if (r)
                SDL_DestroyRenderer(r);
            if (win)
                SDL_DestroyWindow(win);
        }
    } else {
        no_sw = pass(0, w, h, secs, argc - a, argv + a, sw, -1);
        no_hw = pass(1, w, h, secs, argc - a, argv + a, hw, -1);
    }
    printf("\n%-15s %-46s %9s %9s %9s %7s %8s\n", "test", "what", "software", "(draw)", "GPU", "gain", "differ");
    int acc = 0, total = 0;
    for (int t = 0; t < NTESTS; t++) {
        if (!sw[t].ran && !hw[t].ran)
            continue;
        total++;
        char s1[32] = "-", s2[32] = "-", s3[160] = "-", s4[32] = "", s5[32] = "";
        if (!no_sw && !sw[t].err[0])
            snprintf(s1, sizeof s1, "%.2f ms", sw[t].frame_ms), snprintf(s2, sizeof s2, "%.2f ms", sw[t].draw_ms);
        else if (!no_sw)
            snprintf(s1, sizeof s1, "failed");
        if (!no_hw && !hw[t].err[0]) {
            snprintf(s3, sizeof s3, "%.2f ms", hw[t].frame_ms);
            acc++;
            if (!no_sw && !sw[t].err[0] && hw[t].frame_ms > 0)
                snprintf(s4, sizeof s4, "%.1fx", sw[t].frame_ms / hw[t].frame_ms);
            if (sw[t].shot && hw[t].shot) {
                long off = 0;
                for (int i = 0; i < w * h; i++) {
                    uint32_t p = sw[t].shot[i], q = hw[t].shot[i];
                    int d = 0;
                    for (int k = 0; k < 24; k += 8) {
                        int e = (int)(p >> k & 255) - (int)(q >> k & 255);
                        d = e < 0 ? (-e > d ? -e : d) : (e > d ? e : d);
                    }
                    off += d > 24;
                }
                snprintf(s5, sizeof s5, "%.1f %%", 100.0 * off / (w * h));
            }
        } else if (!no_hw)
            snprintf(s3, sizeof s3, "not accelerated: %s", hw[t].err);
        printf("%-15s %-46s %9s %9s %9s %7s %8s\n", TESTS[t].name, TESTS[t].what, s1, s2, s3, s4, s5);
    }
    printf("\n%d of %d tests accelerated\n", acc, total);
    SDL_Quit();
    return 0;
}
