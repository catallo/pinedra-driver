/* hud.c - The driver's own overlay: a small display of the frame rate and where a frame's time
 * goes, and notices of the driver's own (the screen's mode, the CPU's clock), drawn over a game's
 * picture at the end of each of its frames. Off unless PND_HUD says otherwise:
 *
 *     PND_HUD=1   the statistics        PND_HUD=2   the notices        PND_HUD=3   both
 *     PND_HUD=5   the statistics in detail                                 PND_HUD=7   with the notices
 *
 * Alt + Print Screen steps the statistics through compact, detailed and off (0.5.56; on and off
 * before). Without PND_HUD: Pinedra Collection's Performance overlay (all.cfg's overlay=, 0.5.58), in
 * its own games only (0.5.59).
 *
 * What was wanted: a notification system of the driver's own with a style of its own, showing the
 * frame rate and other statistics on a slightly transparent background, then the CPU's figure and a
 * graph, as long as they cost little.
 *
 * What it looks like is doc/BRANDING.md's: a black panel at 60 % that lets the game show
 * through, white text, yellow (#FEF100) for the line of the frames' times and for whichever of
 * the CPU and the core is the limit, edges two pixels thick at 640 x 480 (a 15 kHz CRT's lines),
 * everything in units of a 480th of the window's height. The text is DejaVu Sans Bold out of a
 * table of glyphs (hud_font.h, tools/mkfont.py), one texture of 256 x 256 made at the first
 * frame that shows any, with a block of solid texels in a corner the glyphs leave free: the
 * panels and the graph sample that block, so everything is one draw with one state.
 *
 * It is drawn with the driver's own GL functions (gl_rename.h), as the start animation is, in the
 * driver thread's turn at the swap, after the game's last draw and before the frame ends: the
 * state it changes is saved and put back (the attribute groups, the client arrays, the three
 * matrices), and none of it reaches a display list, the program's copy of the state or a render
 * target. Its quads are gathered in an array and drawn with one glDrawElements, the graph as a
 * picture of its own pixels drawn on the CPU and handed over as a texture every frame (the
 * driver keeps such a texture in rows: gl_tex.c), one quad. What costs the core and the CPU here
 * is the triangles: the first version sent about 140 quads vertex by vertex, the graph's line
 * 95 of them, and took about 2 % of an uncapped frame rate; with the CPU's line as a second set
 * of 95 it was 2 to 3 %, gathered in one draw or not. Nothing while nothing is shown (one
 * comparison a swap).
 *
 * The statistics: frames a second and the frame's time over the last half second; the game's
 * own thread's CPU time a frame (its thread's CPU clock, read at every swap: the driver's thread
 * and the sound's run beside it on the other core); the core's time a frame (the clocks it
 * reports for the frames it finished: doc/CORE.md, control block 0x08); either in yellow while
 * the frames wait for it (its time at least nine tenths of the frame's), neither while the
 * vertical sync holds the frames, and in red when it is longer than the screen's frame (0.5.55:
 * 16.7 ms at 60 Hz, the refreshes measured, times the refreshes a swap waits for; the frames cannot
 * keep up with the screen then).
 * The graph: the last 96 frames' times in yellow and the game thread's CPU time under it as a
 * fainter white line, scaled to where most of both lie, with a faint line at the screen's frame
 * where that lies within, and a red mark under each frame that came late while the game's thread
 * waited for something outside the game and the driver: the card or a disc being read, another
 * program on its core (its time less its CPU time and its waits for the driver thread more than half
 * a frame). DRV beside CPU and GPU (0.5.56) is the driver thread's CPU time a frame (thread.c, on
 * core 1: the game's calls made into the core's packets), with the same colours.
 *
 * The detailed panel (0.5.56: everything else going on on the CPU, six figures) adds the driver thread's line to the graph (dashed)
 * and, under it, from Linux: each core's share busy over the last half second as a bar, the
 * program's own threads in white and everything else (MiSTer's main program, Linux, interrupts)
 * fainter (/proc/stat, and each thread's run time by the core it ran on last); the CPU's clock and
 * the memory available; the game thread's time ready to run while its core ran something else
 * (its schedstat), a frame; the two busiest other programs over the last two seconds, as shares of
 * one core (every /proc/N/stat). A thread of its own reads them, at SCHED_IDLE so that it only
 * runs where a core has nothing else to do, and only while the detailed panel shows. */
#define _GNU_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "gl_int.h"
#include "hud_font.h"
#include "thread.h"

#define HUD_TEX 0x7FFE0001u     /* the font's texture: a name no program asks for */
#define GRAPH_TEX 0x7FFE0002u   /* the graph's picture, drawn on the CPU (graph_picture) */
#define HIST 96
#define NOTES 6
#define NOTE_S 6.0              /* a notice's time on the screen, s */
#define NOTE_IN 0.25            /* ... of which it slides in and fades out for this long each */
#define WARN_S 10.0             /* a warning's time on the screen, s (hud_warning) */
#define STATS_W 156             /* the statistics' panel, units wide (150 before 0.5.56: two figures) */
#define STATS_H 82              /* ... units high, compact (74 before 0.5.56: the figures in one line) */
#define DETAIL_H 74             /* what the detailed panel adds under it */
#define GRAPH_MS 23.4f          /* the least the graph spans from bottom to top, ms (6 at first: the
                                 * closest zoom was too close, and moved back 20 %, then 15 %, 25 %
                                 * and 50 % more, by eye) */
#define SOLID 252               /* the font texture's solid block: texels 252..255 both ways */
#define MAXV 4096               /* the overlay's vertices a frame, at most */
#define GRAPH_US 33333.0        /* the graph's picture drawn and handed over at most this often, us */

int hud_hold;                   /* the start animation plays: not over it (splash.c) */

static int mode = -1;           /* PND_HUD's at the first look; pnd_gl_hud changes it (0.5.51) */
static double t_last, t_mark, c_last = -1;
static float hist[HIST], chist[HIST];   /* the frames' times and the game thread's CPU time, ms */
static float dhist[HIST];               /* the driver thread's CPU time, ms (0 without the thread) */
static uint8_t shist[HIST];             /* 1: late while the game's thread waited outside the game and driver */
static double d_last = -1, w_last = -1; /* the driver thread's CPU time, the game's waits for it, us */
static float drv_ms;
static double drv_acc;
static int have_drv;
static float stats_h = STATS_H;         /* the panel's height as drawn, units: the notices go under it */
static int detailed;                    /* the detailed panel shows (mode bits 0 and 2) */
static int hist_n, hist_at;
static int acc_n;
static float fps, frame_ms, core_ms, cpu_ms;
/* the screen's frame, ms: the shortest refresh of the last eight half seconds (its refresh count over
 * the time; with a TV's FreeSync the refreshes follow slow frames, so the shortest is its own rate),
 * 16.7 until the core tells one */
static float scr_ms = 16.7f, scr_hist[8];
static int scr_at;
static uint32_t scr_r;
static int scr_have;

/* the game's frame, ms: the screen's, or as many as a swap waits for (a fixed 30 frames a second on a
 * 60 Hz screen waits for two refreshes: 33.3 ms) */
static float game_frame_ms(void)
{
    return g->swap_interval > 1 ? scr_ms * g->swap_interval : scr_ms;
}
static int have_cpu;
static uint32_t core_seen;
static double core_acc, cpu_acc;
static int core_n;
static int stats_new;           /* the half second's figures changed: the text is built anew */

typedef struct { char text[64]; double since; int warn; } note;
static note notes[NOTES];
static int n_notes;
static int n_warn;              /* warnings among the notices (hud_warning) */

/* the frame's quads: four vertices each, two triangles by index */
typedef struct { float x, y, z, u, v; uint8_t c[4]; } hvtx;
static hvtx vb[MAXV];
static uint16_t ib[MAXV / 4 * 6];
static int nv, ni;
static uint8_t cur[4];

/* the graph's picture: RGBA, gw x gh pixels, and where it goes */
static uint8_t *gpx;
static int gw, gh, gtex_w, gtex_h;
static float gbox[4];
static int graph_ready, graph_new;
static double graph_t;

/* 1: the program is one of Pinedra Collection's games: the core loaded under a name of its table
 * (MiSTer's /tmp/CORENAME among pinedra/cores.txt's "NAME|DIR|SCRIPT" lines, which the daemon starts
 * games by). The player's settings in Collection (the Performance overlay, the processor clock in
 * cpu.c) are for its games alone (0.5.59: before, the driver took them for every program, titles
 * outside Pinedra Collection too): others' programs (cores.d), programs started by hand and the benchmarks
 * (PinedraBench) keep their own. Looked up once a program */
int pnd_collection_title(void)
{
    static int known = -1;
    if (known >= 0)
        return known;
    known = 0;
    char name[128] = "", line[256];
    FILE *f = fopen("/tmp/CORENAME", "r");
    if (f) {
        if (fgets(name, sizeof name, f))
            name[strcspn(name, "\r\n")] = 0;
        fclose(f);
    }
    if (!name[0])
        return known;
    f = fopen("/media/fat/pinedra/cores.txt", "r");
    while (f && !known && fgets(line, sizeof line, f)) {
        char *bar = strchr(line, '|');
        known = line[0] != '#' && bar && (size_t)(bar - line) == strlen(name) && !strncmp(line, name, strlen(name));
    }
    if (f)
        fclose(f);
    return known;
}

/* the overlay's mode: PND_HUD's, else Pinedra Collection's Performance overlay (0.5.58, Collection
 * 0.22.0: a way to turn the overlay on in its settings): all.cfg's overlay=, 0 off, 1 compact,
 * 2 detailed, for its games (pnd_collection_title); no notices (those stay off unless asked for). A key of its own: the old hud= is left on
 * players' cards, and a first 0.5.54 that read it showed the overlay in every game where an old
 * line was left (MvC2's select stuttered under it) */
static int hud_mode(void)
{
    if (mode < 0) {
        const char *e = getenv("PND_HUD");
        int m = 0;
        if (e)
            m = atoi(e) & 7;
        else if (pnd_collection_title()) {
            FILE *f = fopen("/media/fat/pinedra/settings/all.cfg", "r");
            char line[96];
            while (f && fgets(line, sizeof line, f))
                if (!strncmp(line, "overlay=", 8)) {
                    int v = atoi(line + 8);
                    m = v == 1 ? 1 : v == 2 ? 5 : 0;
                }
            if (f)
                fclose(f);
        }
        mode = m;
    }
    return mode;
}

/* the overlay's mode from now on (0 to 7, as PND_HUD's), or < 0: the statistics' next step, the
 * notices as they are (Alt + Print Screen, 0.5.51: the frame rate's overlay on and off from the
 * keyboard; since 0.5.56 off, compact, detailed, off); the mode afterwards. Any thread: the driver's thread reads it at the next swap */
int hud_set(int m)
{
    int md = hud_mode();
    int now = (m >= 0 ? m : !(md & 1) ? (md & 2) | 1 : !(md & 4) ? md | 4 : md & 2) & 7;
    __atomic_store_n(&mode, now, __ATOMIC_RELAXED);
    return now;
}

static void note_add(int warn, const char *fmt, va_list ap)
{
    if (n_notes == NOTES) {
        n_warn -= notes[0].warn;
        memmove(notes, notes + 1, sizeof notes - sizeof notes[0]);
        n_notes--;
    }
    vsnprintf(notes[n_notes].text, sizeof notes[n_notes].text, fmt, ap);
    notes[n_notes].warn = warn;
    n_warn += warn;
    notes[n_notes++].since = -1;
}

/* a notice of the driver's own: shown for NOTE_S from the first frame after it (PND_HUD 2 or 3) */
void hud_notice(const char *fmt, ...)
{
    if (!(hud_mode() & 2))
        return;
    va_list ap;
    va_start(ap, fmt);
    note_add(0, fmt, ap);
    va_end(ap);
}

/* a warning of the driver's own (0.5.26): a notice in yellow for WARN_S, such as a bin heap that
 * could not lie where it should (glue.c). Since 0.5.43 shown only with the notices (PND_HUD 2 or 3),
 * as every other notice: the notices stay off unless asked for. The log
 * has its line either way (dev.c) */
void hud_warning(const char *fmt, ...)
{
    if (!(hud_mode() & 2))
        return;
    va_list ap;
    va_start(ap, fmt);
    note_add(1, fmt, ap);
    va_end(ap);
}

/* the font's texture, of the glyph table's run-length pairs, with the solid block */
static int font_texture(void)
{
    gltex *t = tex_get(HUD_TEX, 0);
    if (t && (t->has & 1)) {
        glBindTexture(GL_TEXTURE_2D, HUD_TEX);
        return 1;
    }
    uint8_t *px = malloc(HUD_FONT_W * HUD_FONT_H);
    if (!px)
        return 0;
    size_t o = 0;
    for (size_t i = 0; i + 1 < sizeof hud_font_rle && o < HUD_FONT_W * HUD_FONT_H; i += 2) {
        size_t n = hud_font_rle[i];
        if (o + n > HUD_FONT_W * HUD_FONT_H)
            n = HUD_FONT_W * HUD_FONT_H - o;
        memset(px + o, hud_font_rle[i + 1], n);
        o += n;
    }
    for (int y = SOLID; y < HUD_FONT_H; y++)
        memset(px + y * HUD_FONT_W + SOLID, 255, HUD_FONT_W - SOLID);
    glBindTexture(GL_TEXTURE_2D, HUD_TEX);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, HUD_FONT_W, HUD_FONT_H, 0, GL_ALPHA, GL_UNSIGNED_BYTE, px);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    free(px);
    return 1;
}

static void color(float r, float gg, float b, float a)
{
    cur[0] = (uint8_t)(r * 255 + 0.5f), cur[1] = (uint8_t)(gg * 255 + 0.5f), cur[2] = (uint8_t)(b * 255 + 0.5f);
    cur[3] = (uint8_t)((a < 0 ? 0 : a > 1 ? 1 : a) * 255 + 0.5f);
}
#define YELLOW(a) color(254 / 255.0f, 241 / 255.0f, 0, (a))
/* over the screen's frame (a figure that takes more than 100 % of the frame is red): a warning's own colour, not the brand's (doc/BRANDING.md: "the brand colours are not
 * warning colours") */
#define RED(a) color(255 / 255.0f, 69 / 255.0f, 58 / 255.0f, (a))
#define WHITE(a) color(1, 1, 1, (a))
#define BLACK(a) color(0, 0, 0, (a))

/* a quad of four corners in order round it, with the texture's (u0, v0) .. (u1, v1) */
static void quad(const float *xy, float u0, float v0, float u1, float v1)
{
    if (nv + 4 > MAXV)
        return;
    const float uv[8] = { u0, v0, u1, v0, u1, v1, u0, v1 };
    for (int i = 0; i < 4; i++) {
        hvtx *p = &vb[nv + i];
        p->x = xy[2 * i], p->y = xy[2 * i + 1], p->z = 0, p->u = uv[2 * i], p->v = uv[2 * i + 1];
        memcpy(p->c, cur, 4);
    }
    static const uint16_t k[6] = { 0, 1, 2, 0, 2, 3 };
    for (int i = 0; i < 6; i++)
        ib[ni + i] = (uint16_t)(nv + k[i]);
    nv += 4, ni += 6;
}

#define SOLID_UV ((SOLID + 2) / (float)HUD_FONT_W)
static void rect(float x0, float y0, float x1, float y1)
{
    const float xy[8] = { x0, y0, x1, y0, x1, y1, x0, y1 };
    quad(xy, SOLID_UV, SOLID_UV, SOLID_UV, SOLID_UV);
}

/* the width of S at PX pixels an em */
static float text_width(const char *s, float px)
{
    float w = 0;
    for (; *s; s++)
        if (*s >= 32 && *s < 127)
            w += hud_glyph[*s - 32].adv;
    return w * px / HUD_FONT_SIZE;
}

/* S with its line's top at (x, y), PX pixels an em. Returns the pen's x afterwards */
static float text(float x, float y, float px, const char *s)
{
    float k = px / HUD_FONT_SIZE;
    for (; *s; s++) {
        if (*s < 32 || *s >= 127)
            continue;
        const __typeof__(hud_glyph[0]) *gl = &hud_glyph[*s - 32];
        if (gl->w && gl->h) {
            float x0 = x + gl->xo * k, y0 = y + gl->yo * k, x1 = x0 + gl->w * k, y1 = y0 + gl->h * k;
            const float xy[8] = { x0, y0, x1, y0, x1, y1, x0, y1 };
            quad(xy, gl->x / (float)HUD_FONT_W, gl->y / (float)HUD_FONT_H, (gl->x + gl->w) / (float)HUD_FONT_W,
                 (gl->y + gl->h) / (float)HUD_FONT_H);
        }
        x += gl->adv * k;
    }
    return x;
}

/* a panel: the black ground the game shows through, and its edge. (The first version had Pinedra
 * Config's #0A0A0A at 72 % and a yellow bar at the left: on a screen the bar went, and the ground
 * became darker and slightly more transparent.) */
#define PANEL_ALPHA 0.60f
/* With the back buffer kept (gl_draw.c, pv_copy) the frame before is under the panels, overlay and
 * all: a panel the game shows through would darken a little more every frame and keep the figures
 * before under the new ones, so the panels are opaque then and stand still (no sliding in, no fading
 * out); what the game drew under one stays black until it draws there again. */
static void panel(float x0, float y0, float x1, float y1, float u, float a)
{
    float e = u * 2 < 2 ? 2 : u * 2;
    if (pv_active())
        a = 1;
    BLACK((pv_active() ? 1.0f : PANEL_ALPHA) * a);
    rect(x0, y0, x1, y1);
    WHITE(0.16f * a);
    rect(x0, y0, x1, y0 + e), rect(x0, y1 - e, x1, y1), rect(x0, y0 + e, x0 + e, y1 - e), rect(x1 - e, y0 + e, x1, y1 - e);
}

/* the picture's pixel (x, y) takes colour C at alpha A (0..255) where that is more than it has:
 * the lines are thin and drawn in order, so the more opaque one shows where two meet (no blending
 * on the CPU: a first version that blended in floats took 0.6 ms a frame on the ARM) */
static void put_px(int x, int y, const uint8_t *c, unsigned a)
{
    uint8_t *p = gpx + 4 * ((size_t)y * gw + x);
    if (a >= p[3])
        p[0] = c[0], p[1] = c[1], p[2] = c[2], p[3] = (uint8_t)a;
}

/* rows y0 .. y1 of column x (fractions: the edge rows covered in part), alpha A (0..255) */
static void span(int x, float y0, float y1, const uint8_t *c, unsigned a)
{
    if (y0 < 0)
        y0 = 0;
    if (y1 > gh)
        y1 = (float)gh;
    int r0 = (int)y0, r1 = (int)y1;
    if (r0 >= gh || y1 <= y0)
        return;
    if (r0 == r1) {
        put_px(x, r0, c, (unsigned)(a * (y1 - y0)));
        return;
    }
    put_px(x, r0, c, (unsigned)(a * (r0 + 1 - y0)));
    for (int y = r0 + 1; y < r1; y++)
        put_px(x, y, c, a);
    if (r1 < gh && y1 > r1)
        put_px(x, r1, c, (unsigned)(a * (y1 - r1)));
}

/* one of the graph's lines: the values V (oldest first, N of them) as places in the picture,
 * TH pixels thick, as a column of pixels at every x from the line's place at the column before to
 * its place here; DASH: drawn DASH columns, left out as many (0: whole) */
static void graph_line(const float *v, int n, float lo, float scale, float th, const uint8_t *c, unsigned a, int dash)
{
    float prev = -1, step = (float)(HIST - 1) / (gw - 1), skip = (float)(HIST - n);
    for (int x = 0; x < gw; x++) {
        float t = x * step - skip;
        if (t < 0)
            continue;
        int i = (int)t;
        float f = t - i, a0 = v[i], a1 = i + 1 < n ? v[i + 1] : a0;
        float y = (gh - 1) - (a0 + (a1 - a0) * f - lo) * scale;
        y = y < 0 ? 0 : y > gh - 1 ? gh - 1 : y;
        float top = prev < 0 ? y : (prev < y ? prev : y), bot = prev < 0 ? y : (prev > y ? prev : y);
        if (!dash || (x / dash) % 2 == 0)
            span(x, top - th / 2, bot + th / 2 + 0.5f, c, a);
        prev = y;
    }
}

/* the graph's picture, GW x GH pixels: the line of the screen's frame (16.7 ms at 60 Hz), the CPU's
 * line, the frames' line */
static int graph_picture(int w_px, int h_px, float lo, float hi, float th)
{
    if (w_px < 8 || h_px < 4)
        return 0;
    if (w_px != gw || h_px != gh || !gpx) {
        free(gpx);
        gpx = malloc((size_t)w_px * h_px * 4);
        if (!gpx)
            return 0;
        gw = w_px, gh = h_px;
    }
    memset(gpx, 0, (size_t)gw * gh * 4);
    static const uint8_t white[3] = { 255, 255, 255 }, yellow[3] = { 254, 241, 0 }, red[3] = { 255, 69, 58 };
    float scale = (gh - 1) / (hi - lo);
    /* the values oldest first, out of the rings */
    float fv[HIST], cv[HIST], dv[HIST];
    uint8_t sv[HIST];
    int at = (hist_at - hist_n + HIST) % HIST;
    for (int i = 0; i < hist_n; i++) {
        fv[i] = hist[at], cv[i] = chist[at], dv[i] = dhist[at], sv[i] = shist[at];
        if (++at == HIST)
            at = 0;
    }
    float fr = game_frame_ms();
    if (lo < fr && hi > fr) {
        float y = (gh - 1) - (fr - lo) * scale;
        for (int x = 0; x < gw; x++)
            span(x, y - 1, y + 1, white, 41);
    }
    if (detailed && have_drv)
        graph_line(dv, hist_n, lo, scale, th, white, 110, (int)(th * 2));
    if (have_cpu)
        graph_line(cv, hist_n, lo, scale, th, white, 140, 0);
    graph_line(fv, hist_n, lo, scale, th, yellow, 255, 0);
    /* the late frames that waited outside the game and the driver: a red mark at the bottom under each */
    float step = (float)(HIST - 1) / (gw - 1), skip = (float)(HIST - hist_n);
    int mark = gh / 6 < 3 ? 3 : gh / 6;
    for (int x = 0; x < gw; x++) {
        float t = x * step - skip;
        int i = (int)(t + 0.5f);
        if (t >= 0 && i < hist_n && sv[i])
            span(x, (float)(gh - mark), (float)gh, red, 255);
    }
    return 1;
}

static float g_th;

/* the graph's scale, (lo, hi) in ms: the values between the 5th and the 95th of a hundred of both
 * lines, with half of that as room on either side (so that most take the middle half of the
 * height; one long frame stands out at the top and does not flatten the others), never below 0,
 * never less than GRAPH_MS from bottom to top (the first version drew 0 to 33.3 ms over 16 units,
 * a flat line at 60 frames a second: a taller swing wanted, then a little less, half-way) */
static void graph_scale(float *plo, float *phi)
{
    float sorted[3 * HIST];
    int n = 0;
    for (int i = 0; i < hist_n; i++)
        for (int s = 0; s < 3; s++) {
            if ((s == 1 && !have_cpu) || (s == 2 && !(detailed && have_drv)))
                continue;
            float v = (s == 2 ? dhist : s ? chist : hist)[(hist_at - hist_n + i + 2 * HIST) % HIST];
            int k = n++;
            for (; k > 0 && sorted[k - 1] > v; k--)
                sorted[k] = sorted[k - 1];
            sorted[k] = v;
        }
    float lo = sorted[n / 20], hi = sorted[n - 1 - n / 20];
    float room = (hi - lo) / 2;
    lo -= room, hi += room;
    if (hi - lo < GRAPH_MS) {
        float mid = (hi + lo) / 2;
        lo = mid - GRAPH_MS / 2, hi = mid + GRAPH_MS / 2;
    }
    if (lo < 0)
        hi -= lo, lo = 0;
    *plo = lo, *phi = hi;
}

/* ---- the detailed panel's figures from Linux (0.5.56), read by a thread of their own ---------- */

typedef struct {
    float busy[2], game[2];     /* each core's share busy over the half second, and the program's part */
    float wait_ms_s;            /* the game thread ready to run while its core ran something else, ms a second */
    int mhz, mem_mb;            /* the CPU's clock (0: not known), the memory available (-1: not known) */
    int ntop;                   /* the busiest other programs over two seconds, shares of one core */
    char top[2][16];
    float top_pct[2];
} sample;
static sample smp[2];
static _Atomic int smp_cur = -1;        /* the one to read; -1 none yet */
static _Atomic int smp_want, smp_alive, smp_game_tid;
/* cpu.c's (the kernel's figure, or the clock manager's registers): the library has it, the host's
 * tools (pndreplay) do not */
extern int cpu_clock_mhz(void) __attribute__((weak));

static int slurp(const char *path, char *buf, int n)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    int k = (int)read(fd, buf, (size_t)n - 1);
    close(fd);
    if (k < 0)
        return -1;
    buf[k] = 0;
    return k;
}

/* a /proc stat line's name (in its parentheses) and its fields after it: f[0] is field 3, the state */
static int stat_split(char *s, char **name, char **f, int max)
{
    char *l = strchr(s, '('), *r = strrchr(s, ')');
    if (!l || !r || r < l)
        return 0;
    *r = 0, *name = l + 1;
    int n = 0;
    for (char *q = r + 1; *q && n < max;) {
        while (*q == ' ')
            q++;
        if (!*q || *q == '\n')
            break;
        f[n++] = q;
        while (*q && *q != ' ' && *q != '\n')
            q++;
        if (*q)
            *q++ = 0;
    }
    return n;
}

static double mono_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e9 + t.tv_nsec;
}

typedef struct { int id; unsigned long long t; } idtime;
static int idt_cmp(const void *a, const void *b)
{
    return ((const idtime *)a)->id - ((const idtime *)b)->id;
}
static const idtime *idt_find(const idtime *v, int n, int id)
{
    idtime k = { id, 0 };
    return bsearch(&k, v, (size_t)n, sizeof *v, idt_cmp);
}

#define MAX_TASKS 64
#define MAX_PROCS 512
static idtime tasks[2][MAX_TASKS], procs[2][MAX_PROCS];
static char pname[MAX_PROCS][16];

static void *sampler(void *arg)
{
    (void)arg;
    /* any core: a thread inherits its maker's, and the driver thread that starts this one keeps to
     * core 1, which MiSTer's main program and the driver thread fill (a first version, held there,
     * read its figures seconds late) */
    cpu_set_t all;
    CPU_ZERO(&all);
    for (int c = 0; c < CPU_SETSIZE && c < 8; c++)
        CPU_SET(c, &all);
    pthread_setaffinity_np(pthread_self(), sizeof all, &all);
    struct sched_param sp = { 0 };
    pthread_setschedparam(pthread_self(), SCHED_IDLE, &sp);
    int me = (int)syscall(SYS_gettid), self = (int)getpid();
    long tck = sysconf(_SC_CLK_TCK);
    if (tck <= 0)
        tck = 100;
    unsigned long long cb[2] = { 0 }, ca[2] = { 0 }, gw = 0;
    int nt = 0, np = 0, have_c = 0, have_g = 0, have_p = 0, round = 0;
    double t_c = 0, t_p = 0;
    sample s;
    memset(&s, 0, sizeof s);
    s.mem_mb = -1;
    atomic_store(&smp_cur, -1);
    char buf[1024], path[64];
    for (;;) {
        while (atomic_load(&smp_want)) {
            /* the cores: busy and all ticks of /proc/stat's cpu0 and cpu1 lines (a share of their own:
             * no time needed) */
            unsigned long long b2[2] = { 0 }, a2[2] = { 0 };
            if (slurp("/proc/stat", buf, sizeof buf) > 0)
                for (char *l = buf; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
                    int c;
                    unsigned long long v[8] = { 0 };
                    if (l[0] != 'c' || l[3] < '0' || l[3] > '9')       /* not "cpu  ", the sum */
                        continue;
                    if (sscanf(l, "cpu%d %llu %llu %llu %llu %llu %llu %llu %llu", &c, &v[0], &v[1], &v[2], &v[3],
                               &v[4], &v[5], &v[6], &v[7]) >= 8 && c >= 0 && c < 2) {
                        b2[c] = v[0] + v[1] + v[2] + v[5] + v[6] + v[7];
                        a2[c] = b2[c] + v[3] + v[4];
                    }
                }
            /* the program's threads: their run time (schedstat, ns) by the core each ran on last
             * (stat's field 39), the game thread's time waiting to run */
            double now = mono_ns();        /* the threads' window starts here */
            int cur = round & 1, n2 = 0, game = atomic_load(&smp_game_tid);
            double run[2] = { 0, 0 };
            unsigned long long gw2 = 0;
            int have_gw2 = 0;
            DIR *dir = opendir("/proc/self/task");
            struct dirent *de;
            while (dir && (de = readdir(dir)) && n2 < MAX_TASKS) {
                int tid = atoi(de->d_name);
                if (tid <= 0 || tid == me)
                    continue;
                unsigned long long rn = 0, wn = 0;
                snprintf(path, sizeof path, "/proc/self/task/%d/schedstat", tid);
                if (slurp(path, buf, sizeof buf) <= 0 || sscanf(buf, "%llu %llu", &rn, &wn) != 2)
                    continue;
                snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
                char *nm, *f[40];
                int core = 0;
                if (slurp(path, buf, sizeof buf) > 0 && stat_split(buf, &nm, f, 40) > 36)
                    core = atoi(f[36]) & 1;
                if (tid == game)
                    gw2 = wn, have_gw2 = 1;
                const idtime *o = have_c ? idt_find(tasks[cur ^ 1], nt, tid) : NULL;
                if (o && rn >= o->t)
                    run[core] += (double)(rn - o->t);
                tasks[cur][n2].id = tid, tasks[cur][n2].t = rn, n2++;
            }
            if (dir)
                closedir(dir);
            qsort(tasks[cur], (size_t)n2, sizeof tasks[cur][0], idt_cmp);
            if (have_c) {
                double el = now - t_c;
                for (int c = 0; c < 2; c++) {
                    unsigned long long db = b2[c] - cb[c], da = a2[c] - ca[c];
                    s.busy[c] = da ? (float)db / da : 0;
                    float gs = el > 0 ? (float)(run[c] / el) : 0;
                    s.game[c] = gs > s.busy[c] ? s.busy[c] : gs;
                }
                s.wait_ms_s = have_g && have_gw2 && gw2 >= gw && el > 0 ? (float)((gw2 - gw) / 1e6 / (el / 1e9)) : 0;
            }
            memcpy(cb, b2, sizeof cb), memcpy(ca, a2, sizeof ca);
            nt = n2, have_c = 1, t_c = now, gw = gw2, have_g = have_gw2;
            /* the clock and the memory */
            s.mhz = cpu_clock_mhz ? cpu_clock_mhz() : 0;
            s.mem_mb = -1;
            if (slurp("/proc/meminfo", buf, sizeof buf) > 0) {
                char *m = strstr(buf, "MemAvailable:");
                if (m)
                    s.mem_mb = (int)(atol(m + 13) / 1024);
            }
            /* every two seconds: every program's CPU time (utime + stime, ticks), the busiest two
             * others than this one */
            if (round % 4 == 0) {
                int pc = (round / 4) & 1, n3 = 0;
                unsigned long long best[2] = { 0, 0 };
                int bi[2] = { -1, -1 };
                dir = opendir("/proc");
                while (dir && (de = readdir(dir)) && n3 < MAX_PROCS) {
                    int pid = atoi(de->d_name);
                    if (pid <= 0 || pid == self)
                        continue;
                    snprintf(path, sizeof path, "/proc/%d/stat", pid);
                    char *nm, *f[16];
                    if (slurp(path, buf, sizeof buf) <= 0 || stat_split(buf, &nm, f, 16) < 13)
                        continue;
                    unsigned long long t = strtoull(f[11], NULL, 10) + strtoull(f[12], NULL, 10);
                    const idtime *o = have_p ? idt_find(procs[pc ^ 1], np, pid) : NULL;
                    unsigned long long d = o && t >= o->t ? t - o->t : 0;
                    snprintf(pname[n3], sizeof pname[n3], "%s", nm);
                    if (d > best[0])
                        best[1] = best[0], bi[1] = bi[0], best[0] = d, bi[0] = n3;
                    else if (d > best[1])
                        best[1] = d, bi[1] = n3;
                    procs[pc][n3].id = pid, procs[pc][n3].t = t, n3++;
                }
                if (dir)
                    closedir(dir);
                double el = (now - t_p) / 1e9;
                if (have_p && el > 0) {
                    s.ntop = 0;
                    for (int k = 0; k < 2; k++)
                        if (bi[k] >= 0) {
                            snprintf(s.top[s.ntop], sizeof s.top[0], "%s", pname[bi[k]]);
                            s.top_pct[s.ntop++] = (float)(best[k] * 100.0 / tck / el);
                        }
                }
                /* sorted for the next round's lookups (pname follows the order read, used above) */
                qsort(procs[pc], (size_t)n3, sizeof procs[pc][0], idt_cmp);
                np = n3, have_p = 1, t_p = now;
            }
            if (round > 0) {
                int nx = atomic_load(&smp_cur) == 0 ? 1 : 0;
                smp[nx] = s;
                atomic_store(&smp_cur, nx);
            }
            round++;
            usleep(500000);
        }
        atomic_store(&smp_alive, 0);
        /* asked again just as it stopped: on */
        if (!atomic_load(&smp_want) || atomic_exchange(&smp_alive, 1))
            break;
    }
    return NULL;
}

/* the thread while the detailed panel shows; it ends within half a second after */
static void sampler_want(int on)
{
    atomic_store(&smp_want, on);
    if (on && !atomic_exchange(&smp_alive, 1)) {
        pthread_t t;
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&at, 128 * 1024);
        if (pthread_create(&t, &at, sampler, NULL))
            atomic_store(&smp_alive, 0);
        pthread_attr_destroy(&at);
    }
}

/* a figure of the panel's second line: its label small and faint over its value; ALIGN 0 at x on the
 * left, 1 centred on x, 2 ending at x; STATE 0 plain, 1 yellow (the limit), 2 red (over the frame) */
static void figure(float x, float y, float u, int align, const char *label, const char *val, int state)
{
    float lw = text_width(label, 9 * u), vw = text_width(val, 13 * u);
    WHITE(0.5f);
    text(align == 0 ? x : align == 1 ? x - lw / 2 : x - lw, y, 9 * u, label);
    if (state == 2)
        RED(1);
    else if (state == 1)
        YELLOW(1);
    else
        WHITE(0.8f);
    text(align == 0 ? x : align == 1 ? x - vw / 2 : x - vw, y + 9 * u, 13 * u, val);
}

/* a line of the detailed part: a faint label at x0, a value ending at x1 (STATE as figure's) */
static void detail_row(float x0, float x1, float y, float u, const char *l, const char *r, int state)
{
    WHITE(0.5f);
    text(x0, y, 9 * u, l);
    if (state == 2)
        RED(1);
    else if (state == 1)
        YELLOW(1);
    else
        WHITE(0.75f);
    text(x1 - text_width(r, 9 * u), y, 9 * u, r);
}

/* a core's bar: the program's share in white, the rest busy fainter, the whole a faint track */
static void core_bar(float x0, float x1, float y, float u, int c, float busy, float game)
{
    char a[16];
    snprintf(a, sizeof a, "Core %d", c);
    WHITE(0.5f);
    text(x0, y, 9 * u, a);
    float bx0 = x0 + 36 * u, bx1 = x1 - 33 * u, by0 = y + 3 * u, by1 = y + 8 * u;
    busy = busy < 0 ? 0 : busy > 1 ? 1 : busy, game = game < 0 ? 0 : game > busy ? busy : game;
    WHITE(0.12f);
    rect(bx0, by0, bx1, by1);
    float gx = bx0 + (bx1 - bx0) * game, ox = bx0 + (bx1 - bx0) * busy;
    WHITE(0.85f);
    rect(bx0, by0, gx, by1);
    WHITE(0.4f);
    rect(gx, by0, ox, by1);
    /* no yellow for a full core: core 1 is full nearly always, MiSTer's main program polling in what
     * the driver thread leaves (DRV's colours say when the driver thread is the limit) */
    snprintf(a, sizeof a, "%.0f %%", busy * 100);
    WHITE(0.75f);
    text(x1 - text_width(a, 9 * u), y, 9 * u, a);
}

static void stats_panel(int w, int h, float u)
{
    float pw = STATS_W * u, ph = (STATS_H + (detailed ? DETAIL_H : 0)) * u, m = 12 * u;
    float x0 = (float)w - m - pw, y0 = m, x1 = x0 + pw, y1 = y0 + ph;
    char a[32];
    float fr = game_frame_ms();
    int bound = frame_ms > 0;
    (void)h;
    stats_h = STATS_H + (detailed ? DETAIL_H : 0);

    panel(x0, y0, x1, y1, u, 1);
    /* the graph's place, 22 units high, in whole pixels (one texel a pixel), at the compact panel's
     * bottom; its picture is drawn by graph_picture */
    float gx0 = x0 + 9 * u, gx1 = x1 - 8 * u, gy1 = y0 + (STATS_H - 6) * u, gheight = 22 * u;
    gbox[0] = floorf(gx0), gbox[1] = floorf(gy1 - gheight), gbox[2] = floorf(gx1), gbox[3] = floorf(gy1);
    g_th = u * 1.5f < 2 ? 2 : u * 1.5f;
    graph_ready = 1;

    /* the numbers: the frame rate (white digits, yellow before) and the frame's time, then the CPU's, the driver thread's and the core's */
    snprintf(a, sizeof a, "%.0f", fps);
    WHITE(1);
    float x = text(x0 + 9 * u, y0 + 1 * u, 24 * u, a);
    WHITE(0.62f);
    text(x + 5 * u, y0 + 11 * u, 12 * u, "FPS");
    snprintf(a, sizeof a, "%.1f ms", frame_ms);
    WHITE(0.92f);
    text(x1 - 8 * u - text_width(a, 12 * u), y0 + 3 * u, 12 * u, a);
#define STATE(v) ((v) > fr ? 2 : bound && (v) >= 0.9f * frame_ms ? 1 : 0)
    if (have_cpu) {
        snprintf(a, sizeof a, "%.1f", cpu_ms);
        figure(x0 + 9 * u, y0 + 27 * u, u, 0, "CPU", a, STATE(cpu_ms));
    }
    if (have_drv) {
        snprintf(a, sizeof a, "%.1f", drv_ms);
        figure(x0 + pw / 2, y0 + 27 * u, u, 1, "DRV", a, STATE(drv_ms));
    }
    snprintf(a, sizeof a, "%.1f", core_ms);
    figure(x1 - 8 * u, y0 + 27 * u, u, 2, "GPU", a, STATE(core_ms));
#undef STATE
    if (!detailed)
        return;

    /* the detailed part, from the sampler's last figures */
    float lx = x0 + 9 * u, rx = x1 - 8 * u, y = y0 + STATS_H * u;
    int c = atomic_load(&smp_cur);
    sample s;
    if (c >= 0)
        s = smp[c];
    else
        memset(&s, 0, sizeof s), s.mem_mb = -1;
    core_bar(lx, rx, y, u, 0, s.busy[0], s.game[0]);
    core_bar(lx, rx, y + 11 * u, u, 1, s.busy[1], s.game[1]);
    char b[32];
    if (s.mhz > 0)
        snprintf(a, sizeof a, "%d MHz", s.mhz);
    else
        snprintf(a, sizeof a, "-");
    if (s.mem_mb >= 0)
        snprintf(b, sizeof b, "%d MB free", s.mem_mb);
    else
        snprintf(b, sizeof b, "-");
    WHITE(0.75f);
    text(lx, y + 25 * u, 9 * u, a);
    if (s.mem_mb >= 0 && s.mem_mb < 16)
        RED(1);
    else if (s.mem_mb >= 0 && s.mem_mb < 48)
        YELLOW(1);
    else
        WHITE(0.75f);
    text(rx - text_width(b, 9 * u), y + 25 * u, 9 * u, b);
    /* the game thread's time ready to run while its core ran something else, a frame */
    float wf = s.wait_ms_s * (frame_ms > 0 ? frame_ms : fr) / 1000;
    snprintf(a, sizeof a, "%.1f ms", wf);
    /* "CPU stolen" (chosen over "Waiting for its core": Linux's steal time in a virtual machine is the
     * same idea) */
    detail_row(lx, rx, y + 36 * u, u, "CPU stolen", a, wf > fr / 4 ? 2 : wf >= fr / 10 ? 1 : 0);
    for (int k = 0; k < 2; k++) {
        if (k < s.ntop) {
            snprintf(a, sizeof a, "%.0f %%", s.top_pct[k]);
            detail_row(lx, rx, y + (47 + 11 * k) * u, u, s.top[k], a, 0);
        } else if (!k)
            detail_row(lx, rx, y + 47 * u, u, "Other programs", c >= 0 ? "0 %" : "-", 0);
    }
}

/* the notices, one under the other at the top right, under the statistics when they show (games
 * write their own messages at the top left), each sliding in from the right and fading out */
static void notes_panel(int w, int h, float u, double now, int under)
{
    float y = under ? (12 + stats_h + 4) * u : 12 * u;
    (void)h;
    for (int i = 0; i < n_notes; i++) {
        note *nt = &notes[i];
        if (nt->since < 0)
            nt->since = now;
        double age = (now - nt->since) / 1e6, life = nt->warn ? WARN_S : NOTE_S;
        float in = age < NOTE_IN && !pv_active() ? (float)(age / NOTE_IN) : 1, out = age > life - NOTE_IN ? (float)((life - age) / NOTE_IN) : 1;
        float a = in < out ? in : out;
        a = a < 0 ? 0 : a;
        float tw = text_width(nt->text, 13 * u), pw = tw + 20 * u, ph = 24 * u;
        float x0 = (float)w - 12 * u - pw + (1 - in) * (1 - in) * (pw + 12 * u), y0 = y;
        panel(x0, y0, x0 + pw, y0 + ph, u, a);
        if (nt->warn)
            YELLOW(a);
        else
            WHITE(0.92f * a);
        text(x0 + 10 * u, y0 + 3 * u, 13 * u, nt->text);
        y += ph + 4 * u;
    }
    /* those whose time is over */
    int k = 0;
    n_warn = 0;
    for (int i = 0; i < n_notes; i++)
        if ((now - notes[i].since) / 1e6 < (notes[i].warn ? WARN_S : NOTE_S)) {
            n_warn += notes[i].warn;
            notes[k++] = notes[i];
        }
    n_notes = k;
}

/* the game's own thread's CPU time, us (-1: none to read). Its CPU clock by its thread id
 * (Linux's per-thread clock ids, made as glibc's pthread_getcpuclockid makes them), from any
 * thread of the process: the driver's thread runs this */
static double game_cpu_us(void)
{
    int game = 0, copy = 0;
    dev_thread_ids(g->dev, &game, &copy);
    if (game <= 0)
        return -1;
    clockid_t c = (clockid_t)((~(unsigned)game << 3) | 6);
    struct timespec ts;
    if (clock_gettime(c, &ts))
        return -1;
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

/* the frame's time into the statistics */
static void measure(double now)
{
    double c = game_cpu_us();
    /* the driver thread's CPU time; the game thread's waits for it, or without it for the core and the
     * screen, which it waits for itself then */
    double dc = pnd_threaded ? thread_cpu_us : -1;
    double wt = pnd_threaded ? (double)atomic_load_explicit(&thread_wait_us, memory_order_relaxed) : dev_wait_us + dev_screen_us;
    if (t_last > 0) {
        float ms = (float)((now - t_last) / 1e3);
        float cms = c >= 0 && c_last >= 0 ? (float)((c - c_last) / 1e3) : 0;
        float dms = dc >= 0 && d_last >= 0 ? (float)((dc - d_last) / 1e3) : 0;
        double dw = w_last < 0 ? 0 : pnd_threaded ? (double)(uint32_t)((uint32_t)wt - (uint32_t)w_last) : wt - w_last;
        float fr = game_frame_ms();
        hist[hist_at] = ms;
        chist[hist_at] = cms;
        dhist[hist_at] = dms;
        shist[hist_at] = ms > 1.25f * fr && ms - cms - (float)(dw / 1e3) > 0.5f * fr;
        hist_at = (hist_at + 1) % HIST;
        if (hist_n < HIST)
            hist_n++;
        acc_n++;
        cpu_acc += cms;
        drv_acc += dms;
    } else {
        t_mark = now;
        uint32_t r;
        scr_have = dev_display(g->dev, &r);
        scr_r = r;
    }
    t_last = now;
    have_cpu = c >= 0 && c_last >= 0;
    have_drv = dc >= 0 && d_last >= 0;
    c_last = c, d_last = dc, w_last = wt;
    uint32_t frames, cycles;
    dev_status(g->dev, &frames, &cycles);
    if (frames != core_seen) {
        core_seen = frames;
        core_acc += cycles / (1e3 * dev_core_mhz(g->dev));
        core_n++;
    }
    if (now - t_mark >= 0.5e6 && acc_n) {
        frame_ms = (float)((now - t_mark) / 1e3 / acc_n);
        fps = 1000 / frame_ms;
        cpu_ms = (float)(cpu_acc / acc_n);
        drv_ms = (float)(drv_acc / acc_n);
        if (core_n)
            core_ms = (float)(core_acc / core_n);
        uint32_t r;
        if (dev_display(g->dev, &r)) {
            unsigned n = (r - scr_r) & 0xFFFF;
            if (scr_have && n) {
                scr_hist[scr_at] = (float)((now - t_mark) / 1e3 / n);
                scr_at = (scr_at + 1) % 8;
                float lo = 0;
                for (int i = 0; i < 8; i++)
                    if (scr_hist[i] > 0 && (lo == 0 || scr_hist[i] < lo))
                        lo = scr_hist[i];
                if (lo > 0)
                    scr_ms = lo;
            }
            scr_have = 1, scr_r = r;
        }
        t_mark = now, acc_n = 0, cpu_acc = 0, drv_acc = 0, core_acc = 0, core_n = 0;
        stats_new = 1;
    }
}

/* Alt + Print Screen (or the SysRq code a keyboard of its own sends for it, set 2's 0x84; Print Screen
 * itself is E0 7C) turns the statistics on or off: read by the driver from the core's input ring
 * at every swap (0.5.54), so that every program has it, those without SDL too (gibletto's ports read
 * their pads from their own main); until 0.5.53 the runtime's SDL called pnd_gl_hud, and now it
 * only keeps the key from the program (pnd_gl_hud_keys) */
static uint32_t key_pos = UINT32_MAX;
static int alt_l, alt_r;

static void hud_keys(void)
{
    uint32_t k[64];
    int n = dev_input_keys(g->dev, &key_pos, k, 64);
    for (int i = 0; i < n; i++) {
        unsigned code = k[i] & 0xFF, e0 = k[i] >> 8 & 1, down = k[i] >> 9 & 1;
        if (code == 0x11)
            *(e0 ? &alt_r : &alt_l) = (int)down;
        else if (down && (alt_l || alt_r) && ((e0 && code == 0x7C) || (!e0 && code == 0x84)))
            hud_set(-1);
    }
}

/* at every swap, before the frame ends (gl_draw.c, pnd_gl_swap_now) */
void hud_frame(void)
{
    hud_keys();
    int md = hud_mode();
    if ((!md && !n_warn) || hud_hold || dev_emulated(g->dev))
        return;
    double now = dev_now_us();
    if (md & 1)
        measure(now);
    /* the detailed panel's sampler while it shows, told the game thread's id */
    int det = (md & 5) == 5;
    if (det != detailed) {
        if (det) {
            int game = 0, copy = 0;
            dev_thread_ids(g->dev, &game, &copy);
            atomic_store(&smp_game_tid, game);
        }
        sampler_want(det);
        detailed = det;
    }
    int stats = (md & 1) && hist_n > 1, noted = ((md & 2) || n_warn) && n_notes;
    if ((!stats && !noted) || !attrib_room())
        return;

    /* the program's window: the viewport below is mapped into its rectangle, as the program's own are
     * (gl_state.c, map_viewport): with half the lines, and with a CRT's visible area (g->sa: a
     * window reduced in the middle of the 640 x 480 framebuffer, unscaled or scaled), whose overlay
     * the framebuffer's size put partly past the rectangle's right and bottom edges, into the part
     * the CRT does not show (0.5.66: the statistics were cut off on 15 kHz CRTs whose visible area was
     * made smaller) */
    int area = g->cfg.half_lines || g->sa[2];
    int w = area ? g->win_w : g->width, h = area ? g->win_h : g->height;
    float u = h / 480.0f;
    /* the panels and the text anew only when their figures changed (twice a second), while a
     * notice moves, and after a change of the window's size; the graph's picture at most every
     * GRAPH_US */
    static int built_w, built_h, built_stats, built_det, notes_shown, font_n;
    if (stats_new || noted || notes_shown || w != built_w || h != built_h || stats != built_stats ||
        detailed != built_det || !ni) {
        nv = ni = 0;
        graph_ready = 0;
        if (stats)
            stats_panel(w, h, u);
        if (noted)
            notes_panel(w, h, u, now, stats);
        /* the graph's quad last in the arrays, its own draw after the font's */
        font_n = ni;
        if (graph_ready) {
            WHITE(1);
            const float xy[8] = { gbox[0], gbox[1], gbox[2], gbox[1], gbox[2], gbox[3], gbox[0], gbox[3] };
            quad(xy, 0, 0, 1, 1);
        }
        built_w = w, built_h = h, built_stats = stats, built_det = detailed, stats_new = 0;
        graph_t = 0;
    }
    notes_shown = noted;
    if (graph_ready && now - graph_t >= GRAPH_US) {
        float lo, hi;
        graph_scale(&lo, &hi);
        graph_new = graph_picture((int)(gbox[2] - gbox[0]), (int)(gbox[3] - gbox[1]), lo, hi, g_th);
        graph_t = now;
    }
    if (!ni)
        return;

    /* the game's last batch goes out first, as it would at the swap: its cost is not the overlay's */
    flush_draw();
    int lc = g->list_compiling;
    g->list_compiling = 0;
    own_state os = own_begin();         /* drawn at once, in clip coordinates (gl_order.c) */
    double proj[16], mv[16], tm[16];
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glPushClientAttrib(~0u);
    glActiveTexture(GL_TEXTURE1);
    glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    glGetDoublev(GL_PROJECTION_MATRIX, proj);
    glGetDoublev(GL_MODELVIEW_MATRIX, mv);
    glGetDoublev(GL_TEXTURE_MATRIX, tm);
    glMatrixMode(GL_TEXTURE);
    glLoadIdentity();
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, w, h, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glViewport(0, 0, w, h);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_LIGHTING);
    glDisable(GL_FOG);
    glDisable(GL_TEXTURE_GEN_S);
    glDisable(GL_TEXTURE_GEN_T);
    for (int i = 0; i < MAX_CLIP_PLANES; i++)
        glDisable(GL_CLIP_PLANE0 + i);
    glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glShadeModel(GL_SMOOTH);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

    glClientActiveTexture(GL_TEXTURE1);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glClientActiveTexture(GL_TEXTURE0);
    glDisableClientState(GL_NORMAL_ARRAY);
    glDisableClientState(GL_FOG_COORDINATE_ARRAY);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(3, GL_FLOAT, sizeof(hvtx), &vb[0].x);
    glTexCoordPointer(2, GL_FLOAT, sizeof(hvtx), &vb[0].u);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(hvtx), vb[0].c);
    if (font_texture())
        glDrawElements(GL_TRIANGLES, font_n, GL_UNSIGNED_SHORT, ib);
    if (graph_ready && ni > font_n && gpx) {
        /* the picture when it was drawn anew: the whole level by glTexSubImage2D, which the driver
         * keeps in rows of the core's memory (gl_tex.c, rows_upload); defined anew when its size
         * changes */
        glBindTexture(GL_TEXTURE_2D, GRAPH_TEX);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        if (!graph_new)
            ;
        else if (gtex_w != gw || gtex_h != gh) {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, gw, gh, 0, GL_RGBA, GL_UNSIGNED_BYTE, gpx);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            gtex_w = gw, gtex_h = gh;
        } else
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, gw, gh, GL_RGBA, GL_UNSIGNED_BYTE, gpx);
        graph_new = 0;
        glDrawElements(GL_TRIANGLES, ni - font_n, GL_UNSIGNED_SHORT, ib + font_n);
    }

    glMatrixMode(GL_TEXTURE);
    glLoadMatrixd(tm);
    glMatrixMode(GL_PROJECTION);
    glLoadMatrixd(proj);
    glMatrixMode(GL_MODELVIEW);
    glLoadMatrixd(mv);
    glPopClientAttrib();
    glPopAttrib();
    g->list_compiling = lc;
    own_end(os);
}
