/* splash.c - The start animation: seven seconds of the Pinedra logo in motion, played at the first
 * window a game opens after its core has loaded (doc/DISTRIBUTION.md, "The start animation"), as
 * 3dfx's Glide played its logo.
 *
 * The mark, the geometric P in yellow lines with its faces open, arrives from far behind as a
 * wireframe prism, spinning, its lines tracing themselves in with a white pen at their tips. Its
 * depth collapses, and at the lock it stands as the artwork's exact strokes: a white flash, a
 * shockwave, shards of line. The mark then moves to its place in the lockup, the white letters of
 * "Pinedra" flip in, the yellow "GPU" slides in, a glint runs across, and the lockup stands on a
 * reflecting floor before everything fades to black; from 3.2 s the core's and the driver's
 * versions stand in the lower right corner (versions_draw). At rest the shapes are flat and in the
 * artwork's exact colours on black. The geometry comes from
 * assets/branding/pinedra-horizontal-dark.svg through tools/mkmesh.py (splash_mesh.h).
 *
 * The scene draws with GL 1.x only (vertex and colour arrays, blending, depth, stencil, culling).
 * In the driver its gl* calls are the driver's own functions (gl_rename.h): splash_play() draws
 * the frames in the driver thread's turn, before the game's first call, while the game's thread
 * goes on loading (src/glue.c), and leaves the GL state as a new context has it. With
 * SPLASH_STANDALONE defined the file is the scene alone, for ports/splash's viewer on a desktop GL
 * or on the driver as a program. */
#ifdef SPLASH_STANDALONE
#include <GL/gl.h>
#else
#include <sys/stat.h>
#include "gl_int.h"
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "splash_mesh.h"
#include "hud_font.h"       /* the overlay's font, for the versions in the corner */

#define DURATION 7.0f
#define PI 3.14159265f

/* ---- small math ---------------------------------------------------------------------------- */

typedef struct { float x, y, z; } v3;
typedef struct { float m[9]; } m3;
typedef struct { float r, g, b; } rgb;

static v3 V(float x, float y, float z) { v3 r = { x, y, z }; return r; }
static v3 add(v3 a, v3 b) { return V(a.x + b.x, a.y + b.y, a.z + b.z); }
static v3 sub(v3 a, v3 b) { return V(a.x - b.x, a.y - b.y, a.z - b.z); }
static v3 scl(v3 a, float s) { return V(a.x * s, a.y * s, a.z * s); }
static float dot(v3 a, v3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static v3 norm(v3 a) { float l = sqrtf(dot(a, a)); return l > 0 ? scl(a, 1 / l) : a; }

static m3 rot(v3 axis, float ang)
{
    v3 u = norm(axis);
    float c = cosf(ang), s = sinf(ang), t = 1 - c;
    m3 r = { { t * u.x * u.x + c, t * u.x * u.y - s * u.z, t * u.x * u.z + s * u.y,
               t * u.x * u.y + s * u.z, t * u.y * u.y + c, t * u.y * u.z - s * u.x,
               t * u.x * u.z - s * u.y, t * u.y * u.z + s * u.x, t * u.z * u.z + c } };
    return r;
}

static v3 mul(const m3 *m, v3 v)
{
    return V(m->m[0] * v.x + m->m[1] * v.y + m->m[2] * v.z,
             m->m[3] * v.x + m->m[4] * v.y + m->m[5] * v.z,
             m->m[6] * v.x + m->m[7] * v.y + m->m[8] * v.z);
}

static float sat(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
static float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static float phase(float t, float t0, float t1) { return sat((t - t0) / (t1 - t0)); }
static float smooth(float x) { x = sat(x); return x * x * (3 - 2 * x); }
static float ease_out3(float x) { x = 1 - sat(x); return 1 - x * x * x; }
static float ease_out5(float x) { x = 1 - sat(x); return 1 - x * x * x * x * x; }
static float ease_in2(float x) { x = sat(x); return x * x; }
static float ease_inout3(float x)
{
    x = sat(x);
    return x < 0.5f ? 4 * x * x * x : 1 - powf(-2 * x + 2, 3) / 2;
}
static float ease_out_back(float x)
{
    const float c1 = 1.9f, c3 = c1 + 1;
    x = sat(x) - 1;
    return 1 + c3 * x * x * x + c1 * x * x;
}

static rgb hex(unsigned h) { rgb c = { ((h >> 16) & 255) / 255.0f, ((h >> 8) & 255) / 255.0f, (h & 255) / 255.0f }; return c; }

/* the palette (assets/branding/palette.json: Pinedra Yellow Linework) */
#define C_YELLOW 0xFEF100u
#define C_WHITE 0xFFFFFFu

static unsigned rng_state = 0x5EED1234u;
static float rnd(void) { rng_state = rng_state * 1664525u + 1013904223u; return (rng_state >> 8) / 16777216.0f; }
static float rnds(void) { return rnd() * 2 - 1; }

/* ---- drawing ------------------------------------------------------------------------------- */

typedef struct { float x, y, z; GLubyte c[4]; } svtx;
#define MAXV 8192               /* the most one flush draws: the reflection, 1,536 */
static svtx *vb;                 /* splash_init .. splash_end */
static int nv;

static GLubyte byte(float v) { return (GLubyte)(sat(v) * 255.0f + 0.5f); }
static float dim = 1;   /* the fade to black, applied to every colour: no full-screen layer */
static float skip_dim = 1;  /* the quicker fade after a button press (splash_play) */

static void put(v3 p, rgb c, float a)
{
    if (!vb || nv >= MAXV)
        return;
    svtx *v = &vb[nv++];
    v->x = p.x, v->y = p.y, v->z = p.z;
    v->c[0] = byte(c.r * dim), v->c[1] = byte(c.g * dim), v->c[2] = byte(c.b * dim), v->c[3] = byte(a);
}

static void flush(void)
{
    if (!nv)
        return;
    glVertexPointer(3, GL_FLOAT, sizeof(svtx), &vb[0].x);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(svtx), vb[0].c);
    glDrawArrays(GL_TRIANGLES, 0, nv);
    nv = 0;
}

static void blend_add(void) { glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE); }
static void blend_alpha(void) { glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); }

/* a filled ellipse in the plane z, colour ci/ai at the centre fading to co/ao at the rim */
static void fan(v3 c, float rx, float ry, rgb ci, float ai, rgb co, float ao, int seg)
{
    for (int k = 0; k < seg; k++) {
        float a0 = 2 * PI * k / seg, a1 = 2 * PI * (k + 1) / seg;
        put(c, ci, ai);
        put(V(c.x + rx * cosf(a0), c.y + ry * sinf(a0), c.z), co, ao);
        put(V(c.x + rx * cosf(a1), c.y + ry * sinf(a1), c.z), co, ao);
    }
}

/* a ring in the plane z: radius r, width w, its colour fading to nothing at both edges */
static void ring(v3 c, float r, float w, rgb col, float a, int seg)
{
    float r0 = r - w, r1 = r + w;
    if (r0 < 0)
        r0 = 0;
    for (int k = 0; k < seg; k++) {
        float a0 = 2 * PI * k / seg, a1 = 2 * PI * (k + 1) / seg;
        float c0 = cosf(a0), s0 = sinf(a0), c1 = cosf(a1), s1 = sinf(a1);
        v3 i0 = V(c.x + r0 * c0, c.y + r0 * s0, c.z), i1 = V(c.x + r0 * c1, c.y + r0 * s1, c.z);
        v3 m0 = V(c.x + r * c0, c.y + r * s0, c.z), m1 = V(c.x + r * c1, c.y + r * s1, c.z);
        v3 o0 = V(c.x + r1 * c0, c.y + r1 * s0, c.z), o1 = V(c.x + r1 * c1, c.y + r1 * s1, c.z);
        put(i0, col, 0); put(m0, col, a); put(m1, col, a);
        put(i0, col, 0); put(m1, col, a); put(i1, col, 0);
        put(m0, col, a); put(o0, col, 0); put(o1, col, 0);
        put(m0, col, a); put(o1, col, 0); put(m1, col, a);
    }
}

/* ---- the scene ----------------------------------------------------------------------------- */

static int W, H;            /* framebuffer */
static float hvis, dcam;    /* the visible height at z = 0, the camera's distance */
static v3 cam;              /* the camera, in the world */

#define MARK 0
#define LETTER0 1
#define NSHAPE ((int)(sizeof mesh_shapes / sizeof mesh_shapes[0]))
#define MAXVERT 32

static v3 mark_c;           /* the mark's centre in lockup units */
static float mark_r;        /* about its radius */
static v3 vert[MAXVERT];    /* the ends of the mark's lines, each once */
static int nvert;
static v3 corner_right;     /* the mark's rightmost upper corner */
static v3 corner_top;       /* its upper right corner */

static v3 box_c(int k)
{
    const float *b = mesh_shapes[k].box;
    return V((b[0] + b[2]) / 2, (b[1] + b[3]) / 2, 0);
}

/* where the mark group is: its centre and scale, from the intro's close-up to the lockup */
static float g_scale;
static v3 g_center;

static v3 to_world(v3 p) { return add(g_center, scl(sub(p, mark_c), g_scale)); }

/* the mark in flight: turned about its centre, moved, its lines' depth (a prism of its linework,
 * front at z = 0, back at -depth, lockup units) */
typedef struct {
    m3 r;
    v3 off;
    float depth;
} mpose;

#define T_ARRIVE0 0.05f     /* from far behind, spinning */
#define T_ARRIVE1 1.85f
#define T_FLAT0 1.50f       /* the depth collapses */
#define T_LOCK 2.10f        /* the exact strokes, a flash */
#define T_MOVE0 2.35f       /* the mark goes to its place in the lockup */
#define T_MOVE1 3.15f
#define T_GLINT0 3.50f
#define T_GLINT1 4.10f
#define T_FADE0 6.40f       /* the finished lockup stands from 4.1 s */
#define DEPTH 70.0f

static mpose mark_pose(float t)
{
    mpose m;
    float p = phase(t, T_ARRIVE0, T_ARRIVE1);
    float e = ease_out3(p);
    m.r = rot(V(0.35f, 1, 0.12f), (1 - ease_out5(p)) * 1.35f * 2 * PI);
    m.off = V(-0.10f * hvis * (1 - e), -0.04f * hvis * (1 - e), -2.6f * dcam * (1 - e));
    m.depth = DEPTH * (1 - smooth(phase(t, T_FLAT0, T_LOCK)));
    return m;
}

static v3 mark_point(const mpose *m, float x, float y, float z)
{
    v3 p = add(mark_c, mul(&m->r, sub(V(x, y, z), mark_c)));
    return add(to_world(p), m->off);
}

/* a line in 3D: a strip facing the camera, w wide, with a glow (a band four times as wide, fading
 * to nothing at its sides; additive). In pieces at most about ten widths long: the core walks a
 * triangle's whole bounding box, and a long diagonal strip's box is mostly empty. */
static void line3(v3 a, v3 b, float w, rgb c, float alpha, float glow)
{
    float len = sqrtf(dot(sub(b, a), sub(b, a)));
    if (len < 1e-4f || (alpha <= 0 && glow <= 0))
        return;
    int n = (int)ceilf(len / (10 * w));
    n = n < 1 ? 1 : n > 24 ? 24 : n;
    for (int i = 0; i < n; i++) {
        v3 p = add(a, scl(sub(b, a), (float)i / n)), q = add(a, scl(sub(b, a), (float)(i + 1) / n));
        v3 mid = scl(add(p, q), 0.5f);
        v3 d = sub(q, p), e = sub(mid, cam);
        v3 side = norm(V(d.y * e.z - d.z * e.y, d.z * e.x - d.x * e.z, d.x * e.y - d.y * e.x));
        if (glow > 0) {
            v3 g = scl(side, w * 2);
            for (int k = -1; k <= 1; k += 2) {
                v3 gs = scl(g, (float)k);
                put(p, c, glow); put(add(p, gs), c, 0); put(add(q, gs), c, 0);
                put(p, c, glow); put(add(q, gs), c, 0); put(q, c, glow);
            }
        }
        if (alpha > 0) {
            v3 h = scl(side, w / 2);
            put(sub(p, h), c, alpha); put(add(p, h), c, alpha); put(add(q, h), c, alpha);
            put(sub(p, h), c, alpha); put(add(q, h), c, alpha); put(sub(q, h), c, alpha);
        }
    }
}

/* the mark's exact strokes (shape 0) at rest, in one colour */
static void mark_strokes(rgb c, float a, int mirror, float floor_y, float fl)
{
    const mesh_shape *m = &mesh_shapes[MARK];
    for (int i = 0; i < m->ntri * 3; i++) {
        v3 p = to_world(V(m->tri[2 * i], m->tri[2 * i + 1], 0));
        if (mirror) {
            p.y = 2 * floor_y - p.y;
            put(p, c, a * sat(1 - (floor_y - p.y) / fl));
        } else {
            put(p, c, a);
        }
    }
}

/* each line's tracing: a window in which it grows from its first end to its second */
static float trace(int i, float t) { return ease_inout3(phase(t, 0.12f + 0.055f * i, 0.57f + 0.055f * i)); }

/* the mark as a wireframe prism: its lines in front, the same behind, the edges between */
static void mark_wire(float t, const mpose *m, float alpha)
{
    rgb y = hex(C_YELLOW), wh = hex(C_WHITE);
    float w = MESH_LINE_W * g_scale;
    float dz = m->depth;
    for (int i = 0; i < MESH_NLINE; i++) {
        float f = trace(i, t);
        if (f <= 0)
            continue;
        const float *l = mesh_line + 4 * i;
        float x1 = lerpf(l[0], l[2], f), y1 = lerpf(l[1], l[3], f);
        line3(mark_point(m, l[0], l[1], 0), mark_point(m, x1, y1, 0), w, y, alpha, 0.16f * alpha);
        if (dz > 0.5f)
            line3(mark_point(m, l[0], l[1], -dz), mark_point(m, x1, y1, -dz), w * 0.8f, y,
                  0.38f * alpha * sat(dz / 20), 0.06f * alpha);
        if (f < 1) {
            /* the pen */
            v3 tip = mark_point(m, x1, y1, 0);
            fan(tip, w * 2.6f, w * 2.6f, wh, 0.9f * alpha, y, 0, 16);
        }
    }
    if (dz > 0.5f)
        for (int j = 0; j < nvert; j++) {
            float f = ease_inout3(phase(t, 0.80f + 0.035f * j, 1.20f + 0.035f * j));
            if (f <= 0)
                continue;
            v3 a = vert[j];
            line3(mark_point(m, a.x, a.y, 0), mark_point(m, a.x, a.y, -dz * f), w * 0.7f, y,
                  0.5f * alpha * sat(dz / 20), 0.05f * alpha);
        }
}

/* the letters: Pinedra flips in about its baseline, GPU slides in from the right */
typedef struct {
    m3 r;
    v3 off;
    float alpha;
} lpose;

static int letter_pose(int k, float t, lpose *ps, float *flash)
{
    int i = k - LETTER0;
    float t0 = i < 7 ? 2.70f + 0.07f * i : 3.22f + 0.08f * (i - 7);
    float p = phase(t, t0, t0 + 0.55f);
    *flash = 0;
    if (p <= 0)
        return 0;
    const float *b = mesh_shapes[k].box;
    v3 pivot = V((b[0] + b[2]) / 2, b[1], 0);
    if (i < 7) {
        float ang = (1 - ease_out_back(p)) * (PI * 0.55f);
        ps->r = rot(V(1, 0, 0), -ang);
        ps->off = V(0, 0, (1 - ease_out3(p)) * 60);
    } else {
        ps->r = rot(V(0, 1, 0), 0);
        ps->off = V((1 - ease_out5(p)) * 220, 0, 0);
    }
    /* the letters pivot on their own baseline: fold that into the offset */
    v3 rp = mul(&ps->r, sub(V(0, 0, 0), pivot));
    ps->off = add(ps->off, add(pivot, rp));
    ps->alpha = smooth(p * 2.5f);
    *flash = (1 - smooth(phase(t, t0 + 0.15f, t0 + 0.6f))) * smooth(phase(t, t0, t0 + 0.15f));
    return 1;
}

static v3 letter_point(const lpose *ps, float x, float y)
{
    return add(mul(&ps->r, V(x, y, 0)), ps->off);   /* letters are in lockup units = world at rest */
}

static void letter_fronts(int k, const lpose *ps, rgb c, float a, float dx)
{
    const mesh_shape *m = &mesh_shapes[k];
    for (int i = 0; i < m->ntri; i++) {
        const float *t = m->tri + 6 * i;
        for (int j = 0; j < 3; j++) {
            v3 p = letter_point(ps, t[2 * j], t[2 * j + 1]);
            p.x += dx;
            put(p, c, a);
        }
    }
}

/* ---- particles ----------------------------------------------------------------------------- */

#define NDUST 70
#define NSHARD 110
static struct { v3 p, v, axis; float size, spin, a; rgb c; } dust[NDUST], shard[NSHARD];
static float shard_life[NSHARD];

static void particles_init(void)
{
    float wvis = hvis * W / H;
    for (int i = 0; i < NDUST; i++) {
        dust[i].p = V(rnds() * wvis * 1.3f, rnds() * hvis * 0.8f, -rnd() * dcam * 2.2f + dcam * 0.2f);
        dust[i].v = V(8 + rnd() * 18, 4 + rnd() * 10, 0);
        dust[i].axis = V(rnds(), rnds(), rnds());
        dust[i].size = 2.5f + rnd() * 6;
        dust[i].spin = 0.5f + rnd() * 2;
        dust[i].a = 0.18f + rnd() * 0.35f;
        dust[i].c = rnd() < 0.6f ? hex(C_WHITE) : hex(C_YELLOW);
    }
    /* shards of line from the mark's lines at the lock, in lockup units around the mark's centre */
    for (int i = 0; i < NSHARD; i++) {
        const float *l = mesh_line + 4 * ((int)(rnd() * MESH_NLINE) % MESH_NLINE);
        float u = rnd();
        v3 p = V(lerpf(l[0], l[2], u), lerpf(l[1], l[3], u), 0);
        v3 dir = norm(V(p.x - mark_c.x + rnds() * 8, p.y - mark_c.y + rnds() * 8, 0));
        float sp = 240 + rnd() * 850;
        shard[i].p = p;
        shard[i].v = V(dir.x * sp, dir.y * sp, rnds() * 500 + 200);
        shard[i].axis = V(rnds(), rnds(), rnds());
        shard[i].size = 6 + rnd() * 16;
        shard[i].spin = 4 + rnd() * 14;
        shard[i].a = 0.75f + rnd() * 0.25f;
        shard[i].c = rnd() < 0.7f ? hex(C_YELLOW) : hex(C_WHITE);
        shard_life[i] = 0.7f + rnd() * 0.8f;
    }
}

static void tri3(v3 c, float size, const m3 *r, rgb col, float a)
{
    for (int j = 0; j < 3; j++) {
        float ang = 2 * PI * j / 3;
        put(add(c, mul(r, V(cosf(ang) * size, sinf(ang) * size * 0.8f, 0))), col, a);
    }
}

/* ---- one frame ----------------------------------------------------------------------------- */

static void perspective(float push, float lift)
{
    float n = dcam * 0.05f, f = dcam * 8;
    float th = n * tanf(15 * PI / 180);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-th * W / H, th * W / H, -th, th, n, f);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0, -lift, -dcam * push);
    cam = V(0, lift, dcam * push);
}

/* ---- the versions in the corner -------------------------------------------------------------
 *
 * Once the mark has settled in the lockup, the core's version and the driver's come in at the
 * lower right corner, each line sliding in from the right as it fades in, the second a little
 * after the first (small letters, and no "GPU"): "core" and "driver" white at 62 %, the numbers white
 * (doc/BRANDING.md: labels fainter), in the overlay's font (DejaVu Sans Bold, hud_font.h), 13 units
 * of a 480th of the height an em, the numbers in a column; they fade with the rest. The core's
 * number is the core's own (pnd_gl_core_version: the control block's 0x58 from identity level 15,
 * core 1.1.0); an older core reports none, and the package's list stands in for it
 * (pinedra/VERSIONS, as Pinedra Collection's System page has it). The driver's as it answers
 * GL_VERSION ("1.4 Pinedra X"). Between them the core's clock (0.5.81: "clock 125 MHz", 0x58 [63:48]), only
 * with the core's own number. A line whose version is not known is left out. */
#define T_VER0 3.20f        /* the mark has reached its place at T_MOVE1 */
#define VER_STEP 0.12f      /* the second line after the first */
#define VER_IN 0.50f        /* each line's slide and fade */
#define VERSIONS_FILE "/media/fat/pinedra/VERSIONS"
#ifdef SPLASH_STANDALONE
/* the driver's (src/glue.c) when the viewer runs on it; another GL (Mesa on a PC) has none */
extern int pnd_gl_core_version(char *buf, int n) __attribute__((weak));
#define CORE_VERSION_OK (pnd_gl_core_version != NULL)
#else
int pnd_gl_core_version(char *buf, int n);
#define CORE_VERSION_OK 1
#endif
#ifdef SPLASH_STANDALONE
static GLuint font_tex;     /* glGenTextures' */
#else
#define FONT_TEX 0x7FFE0003u    /* a name no program asks for (hud.c's are 0x7FFE0001 and 2) */
static GLuint font_tex;     /* FONT_TEX once made, 0 before */
#endif
static char ver_line[3][2][40];     /* [line][name, number] */
static int ver_n;

/* printable ASCII the font has, no line end */
static void ver_copy(char *d, size_t n, const char *s)
{
    size_t k = 0;
    for (; *s && *s != '\n' && *s != '\r' && k + 1 < n; s++)
        if (*s >= 32 && *s < 127)
            d[k++] = *s;
    while (k && d[k - 1] == ' ')
        k--;
    d[k] = 0;
}

static void versions_read(void)
{
    char core[40] = "", drv[40] = "", own[40] = "", clk[24] = "";
    if (CORE_VERSION_OK && pnd_gl_core_version(own, sizeof own) > 0)
        ver_copy(core, sizeof core, own);
#ifndef SPLASH_STANDALONE
    /* the core's clock (0.5.81), as the core says it in the same word as its version (0x58 [63:48]: 125
     * in the 125 MHz core, 0 in every 100 MHz core), a line of its own under the core's: the corner
     * shows which of the package's cores was loaded (Pinedra Collection's GPU clock) */
    if (core[0] && g && g->dev)
        snprintf(clk, sizeof clk, "%u MHz", dev_core_mhz(g->dev));
#endif
    FILE *f = core[0] ? NULL : fopen(VERSIONS_FILE, "r");      /* an older core: the package's */
    if (f) {
        char line[96];
        while (fgets(line, sizeof line, f))
            if (!strncmp(line, "core ", 5)) {
                ver_copy(core, sizeof core, line + 5);
                break;
            }
        fclose(f);
    }
    const char *gv = (const char *)glGetString(GL_VERSION), *p = gv ? strstr(gv, "Pinedra ") : NULL;
    if (p)
        ver_copy(drv, sizeof drv, p + 8);
    ver_n = 0;
    if (core[0])
        snprintf(ver_line[ver_n][0], sizeof ver_line[0][0], "core"), snprintf(ver_line[ver_n++][1], sizeof ver_line[0][1], "%s", core);
    if (clk[0])
        snprintf(ver_line[ver_n][0], sizeof ver_line[0][0], "clock"), snprintf(ver_line[ver_n++][1], sizeof ver_line[0][1], "%s", clk);
    if (drv[0])
        snprintf(ver_line[ver_n][0], sizeof ver_line[0][0], "driver"), snprintf(ver_line[ver_n++][1], sizeof ver_line[0][1], "%s", drv);
}

/* the font's picture as an alpha texture */
static int font_bind(void)
{
    if (font_tex) {
        glBindTexture(GL_TEXTURE_2D, font_tex);
        return 1;
    }
    unsigned char *px = malloc(HUD_FONT_W * HUD_FONT_H);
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
#ifdef SPLASH_STANDALONE
    glGenTextures(1, &font_tex);
#else
    font_tex = FONT_TEX;
#endif
    glBindTexture(GL_TEXTURE_2D, font_tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, HUD_FONT_W, HUD_FONT_H, 0, GL_ALPHA, GL_UNSIGNED_BYTE, px);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);  /* as a new context has it: the game's uploads follow */
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    free(px);
    return 1;
}

typedef struct { float x, y, u, v; GLubyte c[4]; } tvtx;
#define MAXT 512
static tvtx tv[MAXT];
static int ntv;

static float text_width(const char *s, float px)
{
    float w = 0;
    for (; *s; s++)
        w += hud_glyph[*s - 32].adv;
    return w * px / HUD_FONT_SIZE;
}

/* S with its line's top at (x, y) in pixels from the upper left, PX pixels an em */
static void text_put(float x, float y, float px, const char *s, float lum, float a)
{
    float k = px / HUD_FONT_SIZE;
    GLubyte c[4] = { byte(lum), byte(lum), byte(lum), byte(a) };
    for (; *s; s++) {
        const __typeof__(hud_glyph[0]) *gl = &hud_glyph[*s - 32];
        if (gl->w && gl->h && ntv + 6 <= MAXT) {
            float x0 = x + gl->xo * k, y0 = y + gl->yo * k, x1 = x0 + gl->w * k, y1 = y0 + gl->h * k;
            float u0 = gl->x / (float)HUD_FONT_W, v0 = gl->y / (float)HUD_FONT_H;
            float u1 = (gl->x + gl->w) / (float)HUD_FONT_W, v1 = (gl->y + gl->h) / (float)HUD_FONT_H;
            const float q[6][4] = { { x0, y0, u0, v0 }, { x1, y0, u1, v0 }, { x1, y1, u1, v1 },
                                    { x0, y0, u0, v0 }, { x1, y1, u1, v1 }, { x0, y1, u0, v1 } };
            for (int i = 0; i < 6; i++) {
                tvtx *v = &tv[ntv++];
                v->x = q[i][0], v->y = q[i][1], v->u = q[i][2], v->v = q[i][3];
                memcpy(v->c, c, 4);
            }
        }
        x += gl->adv * k;
    }
}

static void versions_draw(float t)
{
    if (!ver_n || t < T_VER0)
        return;
    float u = H / 480.0f, em = 13 * u, gap = 0.42f * em, m = 26 * u, step = 1.38f * em;
    /* the names right-aligned against the numbers' column, the block's widest line at the margin */
    float wn = 0, wv = 0;
    for (int i = 0; i < ver_n; i++) {
        wn = fmaxf(wn, text_width(ver_line[i][0], em));
        wv = fmaxf(wv, text_width(ver_line[i][1], em));
    }
    float xcol = W - m - wv;                                    /* the numbers start here */
    float base = H - m - (float)HUD_FONT_ASCENT / HUD_FONT_SIZE * em;   /* the last line's top */
    ntv = 0;
    for (int i = 0; i < ver_n; i++) {
        float p = phase(t, T_VER0 + VER_STEP * i, T_VER0 + VER_STEP * i + VER_IN);
        float a = smooth(p) * dim, dx = 14 * u * (1 - ease_out3(p));
        float y = base - step * (ver_n - 1 - i);
        text_put(xcol - gap - text_width(ver_line[i][0], em) + dx, y, em, ver_line[i][0], 1, 0.62f * a);
        text_put(xcol + dx, y, em, ver_line[i][1], 1, a);
    }
    if (!ntv || !font_bind())
        return;
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    blend_alpha();
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, W, H, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glEnable(GL_TEXTURE_2D);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glVertexPointer(2, GL_FLOAT, sizeof(tvtx), &tv[0].x);
    glTexCoordPointer(2, GL_FLOAT, sizeof(tvtx), &tv[0].u);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(tvtx), tv[0].c);
    glDrawArrays(GL_TRIANGLES, 0, ntv);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);
    ntv = 0;
}

static void splash_frame(float t)
{
    float bright = smooth(phase(t, 0, 0.35f));
    float fade = ease_in2(phase(t, T_FADE0, DURATION));
    rgb yel = hex(C_YELLOW), wht = hex(C_WHITE);

    glViewport(0, 0, W, H);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_LIGHTING);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDepthMask(GL_TRUE);
    dim = (1 - fade) * skip_dim;
    glClearColor(0, 0, 0, 1);   /* black behind everything */
    glClearStencil(0);
    glClearDepth(1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);

    float push = lerpf(1.06f, 1.0f, ease_inout3(phase(t, 0, T_MOVE1)));
    perspective(push, hvis * 0.075f * ease_inout3(phase(t, T_MOVE0, T_MOVE1)));

    /* the mark's group: big in the middle, then at its place in the lockup */
    float mv = ease_inout3(phase(t, T_MOVE0, T_MOVE1));
    float s0 = 0.56f * hvis / (mark_r * 2);
    g_scale = lerpf(s0, 1, mv);
    g_center = V(lerpf(0, mark_c.x, mv), lerpf(hvis * 0.02f, mark_c.y, mv), 0);
    v3 mark_w = to_world(mark_c);
    float lock = phase(t, T_LOCK, T_LOCK + 0.6f);
    float after = smooth(phase(t, T_LOCK, T_LOCK + 0.3f));
    float exact = smooth(phase(t, T_LOCK - 0.08f, T_LOCK + 0.10f));     /* the strokes replace the wires */

    /* rays and a faint glow behind the mark */
    blend_add();
    if (after > 0) {
        float ra = (1 - 0.55f * smooth(phase(t, T_MOVE0, T_GLINT0))) * after;
        float rr = hvis * 0.95f;
        for (int i = 0; i < 12; i++) {
            float a = t * 0.18f + i * 2 * PI / 12;
            float wdt = 0.020f + 0.012f * sinf(i * 1.7f);
            put(V(mark_w.x, mark_w.y, -2), yel, 0.10f * ra);
            put(V(mark_w.x + rr * cosf(a - wdt), mark_w.y + rr * sinf(a - wdt), -2), yel, 0);
            put(V(mark_w.x + rr * cosf(a + wdt), mark_w.y + rr * sinf(a + wdt), -2), yel, 0);
        }
        flush();
    }
    {
        float g = 0.06f * smooth(phase(t, T_ARRIVE0, T_ARRIVE1)) + 0.10f * after * (1 - 0.5f * mv);
        float rg = mark_r * g_scale * 1.45f;
        fan(V(mark_w.x, mark_w.y, -3), rg, rg, yel, g, yel, 0, 40);
        float lk = smooth(phase(t, 3.0f, 3.8f)) * (0.85f + 0.15f * sinf(t * 5));
        fan(V(0, 0, -4), MESH_LOCKUP_W * 0.62f, MESH_LOCKUP_H * 0.62f, yel, 0.07f * lk, yel, 0, 48);
        flush();
    }

    /* drifting dust */
    for (int i = 0; i < NDUST; i++) {
        v3 p = add(dust[i].p, scl(dust[i].v, t));
        p.z += dcam * 1.6f * (1 - expf(-t * 2.6f));
        m3 r = rot(dust[i].axis, t * dust[i].spin);
        tri3(p, dust[i].size, &r, dust[i].c, dust[i].a * bright * 0.55f);
    }
    flush();

    /* the poses */
    mpose mp = mark_pose(t);
    lpose lp[NSHAPE];
    float lflash[NSHAPE];
    int lon[NSHAPE];
    for (int k = LETTER0; k < NSHAPE; k++)
        lon[k] = letter_pose(k, t, &lp[k], &lflash[k]);

    /* the floor's reflection and its line */
    float floor_y = mesh_shapes[MARK].box[1] - 6;
    float refl = smooth(phase(t, 3.05f, 3.6f));
    if (refl > 0) {
        float fl = 200;
        blend_alpha();
        mark_strokes(yel, refl * 0.28f, 1, floor_y, fl);
        for (int k = LETTER0; k < NSHAPE; k++) {
            const mesh_shape *m = &mesh_shapes[k];
            if (!lon[k])
                continue;
            rgb c = hex(m->rgb);
            for (int i = 0; i < m->ntri; i++) {
                const float *tr = m->tri + 6 * i;
                for (int j = 0; j < 3; j++) {
                    v3 p = letter_point(&lp[k], tr[2 * j], tr[2 * j + 1]);
                    p.y = 2 * floor_y - p.y;
                    put(p, c, refl * lp[k].alpha * 0.22f * sat(1 - (floor_y - p.y) / fl));
                }
            }
        }
        flush();
        blend_add();
        float wl = hvis * W / H * 0.62f;
        for (int s = 0; s < 2; s++) {
            float x0 = s ? 0 : -wl, x1 = s ? wl : 0;
            float a0 = s ? 0.45f : 0, a1 = s ? 0 : 0.45f;
            float h0 = 1.2f, h1 = 9.0f;
            put(V(x0, floor_y - h0, 0), yel, a0 * refl); put(V(x1, floor_y - h0, 0), yel, a1 * refl);
            put(V(x1, floor_y + h0, 0), yel, a1 * refl);
            put(V(x0, floor_y - h0, 0), yel, a0 * refl); put(V(x1, floor_y + h0, 0), yel, a1 * refl);
            put(V(x0, floor_y + h0, 0), yel, a0 * refl);
            put(V(x0, floor_y + h0, 0), yel, a0 * refl * 0.25f); put(V(x1, floor_y + h0, 0), yel, a1 * refl * 0.25f);
            put(V(x1, floor_y + h1, 0), yel, 0);
            put(V(x0, floor_y + h0, 0), yel, a0 * refl * 0.25f); put(V(x1, floor_y + h1, 0), yel, 0);
            put(V(x0, floor_y + h1, 0), yel, 0);
        }
        flush();
    }

    /* the mark in flight: its wireframe, lines of light */
    if (exact < 1 && t >= T_ARRIVE0) {
        blend_add();
        mark_wire(t, &mp, (1 - exact) * smooth(phase(t, T_ARRIVE0, T_ARRIVE0 + 0.3f)));
        flush();
    }

    /* the mark's strokes and the letters, depth-tested; their fronts mark the stencil for the glint */
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_ALWAYS, 1, 0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    blend_alpha();
    if (exact > 0)
        mark_strokes(yel, exact, 0, 0, 1);
    flush();
    for (int k = LETTER0; k < NSHAPE; k++)
        if (lon[k])
            letter_fronts(k, &lp[k], hex(mesh_shapes[k].rgb), lp[k].alpha, 0);
    flush();
    glDisable(GL_DEPTH_TEST);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glDisable(GL_STENCIL_TEST);

    /* GPU's motion trail */
    blend_add();
    for (int k = LETTER0 + 7; k < NSHAPE; k++) {
        if (!lon[k])
            continue;
        float p = phase(t, 3.22f + 0.08f * (k - LETTER0 - 7), 3.22f + 0.08f * (k - LETTER0 - 7) + 0.55f);
        float trail = (1 - ease_out5(p)) * 220;
        for (int g = 1; g <= 4; g++)
            letter_fronts(k, &lp[k], yel, 0.14f * (1 - p) / g, trail * g * 0.07f);
    }
    flush();

    /* the lock: the strokes white-hot, a flash, an anamorphic streak */
    {
        float f = (1 - ease_out3(phase(t, T_LOCK, T_LOCK + 0.45f))) * (t >= T_LOCK);
        if (f > 0) {
            mark_strokes(wht, 0.75f * f, 0, 0, 1);
            flush();
            float rf = mark_r * g_scale * (0.6f + 0.9f * phase(t, T_LOCK, T_LOCK + 0.4f));
            fan(V(mark_w.x, mark_w.y, 2), rf, rf, wht, 0.55f * f, yel, 0, 40);
            float wf = hvis * W / H * 1.3f;
            fan(V(mark_w.x, mark_w.y, 3), wf, hvis * 0.012f * 1.6f, wht, 0.85f * f, yel, 0, 32);
            fan(V(mark_w.x, mark_w.y, 3), wf * 0.45f, hvis * 0.035f * 1.6f, yel, 0.30f * f, yel, 0, 32);
            flush();
        }
    }

    /* the shockwave */
    if (lock > 0 && lock < 1) {
        float r = mark_r * g_scale * (0.6f + 4.2f * ease_out3(lock));
        ring(V(mark_w.x, mark_w.y, 1), r, mark_r * g_scale * (0.08f * (1 - lock) + 0.012f), yel, 0.55f * (1 - lock), 72);
        float l2 = phase(t, T_LOCK + 0.09f, T_LOCK + 0.75f);
        if (l2 > 0 && l2 < 1) {
            float r2 = mark_r * g_scale * (0.5f + 3.2f * ease_out3(l2));
            ring(V(mark_w.x, mark_w.y, 1), r2, mark_r * g_scale * 0.06f * (1 - l2) + 1, wht, 0.6f * (1 - l2), 72);
        }
        flush();
    }

    /* shards of line */
    if (t >= T_LOCK) {
        float dt = t - T_LOCK;
        for (int i = 0; i < NSHARD; i++) {
            float life = dt / shard_life[i];
            if (life >= 1)
                continue;
            float drag = (1 - expf(-dt * 2.2f)) / 2.2f;
            v3 p = add(shard[i].p, scl(shard[i].v, drag));
            p.y -= 90 * dt * dt;
            v3 w = add(to_world(V(p.x, p.y, 0)), V(0, 0, p.z));
            m3 r = rot(shard[i].axis, dt * shard[i].spin);
            v3 h = scl(mul(&r, V(1, 0, 0)), shard[i].size * g_scale * 0.5f);
            line3(sub(w, h), add(w, h), MESH_LINE_W * g_scale * 0.7f, shard[i].c,
                  shard[i].a * powf(1 - life, 1.5f), 0);
        }
        flush();
    }

    /* sparkles: a four-pointed star where the glint leaves a corner */
    {
        static const struct { float t, s; } SP[3] = {
            { 3.70f, 1.0f },      /* the mark's right corner */
            { 3.98f, 0.8f },      /* the end of "Pinedra" */
            { 1.95f, 0.7f },      /* before the lock: the mark's upper right corner */
        };
        for (int i = 0; i < 3; i++) {
            float p = phase(t, SP[i].t - 0.12f, SP[i].t + 0.32f);
            if (p <= 0 || p >= 1)
                continue;
            v3 c;
            if (i == 1) {
                const float *b = mesh_shapes[LETTER0 + 6].box;
                c = V(b[2] - 4, b[3] - 6, 6);
            } else {
                c = i == 0 ? to_world(corner_right) : mark_point(&mp, corner_top.x, corner_top.y, 0);
                c.z += 6;
            }
            float a = sinf(p * PI);
            float r = 46 * SP[i].s * g_scale * (0.4f + 0.6f * a);
            m3 rr = rot(V(0, 0, 1), t * 1.4f);
            for (int arm = 0; arm < 2; arm++) {
                v3 ax = mul(&rr, arm ? V(0, 1, 0) : V(1, 0, 0));
                v3 ay = mul(&rr, arm ? V(-1, 0, 0) : V(0, 1, 0));
                for (int q = 0; q < 16; q++) {
                    float a0 = 2 * PI * q / 16, a1 = 2 * PI * (q + 1) / 16;
                    put(c, wht, 0.95f * a);
                    put(add(c, add(scl(ax, r * cosf(a0)), scl(ay, r * 0.06f * sinf(a0)))), yel, 0);
                    put(add(c, add(scl(ax, r * cosf(a1)), scl(ay, r * 0.06f * sinf(a1)))), yel, 0);
                }
            }
            fan(c, r * 0.22f, r * 0.22f, wht, 0.8f * a, yel, 0, 20);
        }
        flush();
    }

    /* the letters' flashes */
    blend_add();
    for (int k = LETTER0; k < NSHAPE; k++)
        if (lon[k] && lflash[k] > 0)
            letter_fronts(k, &lp[k], wht, 0.7f * lflash[k], 0);
    flush();

    /* the glint across the whole lockup, only where its fronts are */
    float gl = phase(t, T_GLINT0, T_GLINT1);
    if (gl > 0 && gl < 1) {
        glEnable(GL_STENCIL_TEST);
        glStencilFunc(GL_EQUAL, 1, 0xff);
        float x = lerpf(-MESH_LOCKUP_W * 0.62f, MESH_LOCKUP_W * 0.62f, ease_inout3(gl));
        float yb = -MESH_LOCKUP_H * 0.6f, yt = MESH_LOCKUP_H * 0.6f, sl = 0.38f;
        static const float off[5] = { -1, -0.32f, 0, 0.32f, 1 }, al[5] = { 0, 0.32f, 0.95f, 0.32f, 0 };
        for (int band = 0; band < 2; band++) {
            float bw = band ? 14 : 48, bx = x - band * 95, ba = band ? 0.55f : 1;
            for (int i = 0; i < 4; i++) {
                float xa = bx + off[i] * bw, xb = bx + off[i + 1] * bw;
                put(V(xa + yb * sl, yb, 5), wht, al[i] * ba); put(V(xb + yb * sl, yb, 5), wht, al[i + 1] * ba);
                put(V(xb + yt * sl, yt, 5), wht, al[i + 1] * ba);
                put(V(xa + yb * sl, yb, 5), wht, al[i] * ba); put(V(xb + yt * sl, yt, 5), wht, al[i + 1] * ba);
                put(V(xa + yt * sl, yt, 5), wht, al[i] * ba);
            }
        }
        flush();
        glDisable(GL_STENCIL_TEST);
    }

    versions_draw(t);
    glDisable(GL_BLEND);
}

static void splash_init(int w, int h)
{
    W = w, H = h;
    if (!vb)
        vb = malloc(MAXV * sizeof *vb);
    nv = 0;
    rng_state = 0x5EED1234u;
    /* the camera frames the lockup: 76 % of the width, at most 60 % of the height */
    hvis = MESH_LOCKUP_W / 0.76f / ((float)W / H);
    if (hvis < MESH_LOCKUP_H / 0.60f)
        hvis = MESH_LOCKUP_H / 0.60f;
    dcam = hvis / 2 / tanf(15 * PI / 180);
    mark_c = box_c(MARK);
    const float *b = mesh_shapes[MARK].box;
    mark_r = fmaxf(b[2] - b[0], b[3] - b[1]) / 2;
    /* the lines' ends, each once */
    nvert = 0;
    for (int i = 0; i < MESH_NLINE; i++)
        for (int e = 0; e < 2; e++) {
            v3 p = V(mesh_line[4 * i + 2 * e], mesh_line[4 * i + 2 * e + 1], 0);
            int j = 0;
            while (j < nvert && (fabsf(vert[j].x - p.x) > 0.01f || fabsf(vert[j].y - p.y) > 0.01f))
                j++;
            if (j == nvert && nvert < MAXVERT)
                vert[nvert++] = p;
        }
    corner_right = corner_top = vert[0];
    for (int j = 0; j < nvert; j++) {
        v3 v = vert[j];
        if (v.x > corner_right.x + 0.01f || (fabsf(v.x - corner_right.x) <= 0.01f && v.y > corner_right.y))
            corner_right = v;
        if (v.y > corner_top.y + 0.01f || (fabsf(v.y - corner_top.y) <= 0.01f && v.x > corner_top.x))
            corner_top = v;
    }
    particles_init();
    versions_read();
    if (ver_n && font_bind())           /* the font's texture now, not in the middle of the motion */
        glBindTexture(GL_TEXTURE_2D, 0);
}


#ifndef SPLASH_STANDALONE
/* ---- in the driver ------------------------------------------------------------------------- */

#define SPLASH_MARK "/tmp/pinedra_splash"

/* PND_SPLASH=0: never; 1: at every context; otherwise at the first context after a core load.
 * MiSTer's main writes /tmp/CORENAME at every core load; the driver notes that file's time in
 * SPLASH_MARK when it plays the animation. (The core's own count of frames is no help: it lives in
 * DDR, which keeps the last session's value through a core load until the first frame.) */
int splash_wanted(void)
{
    const char *e = getenv("PND_SPLASH");
    if (e && e[0] == '0')
        return 0;
    if (e && e[0] == '1')
        return 1;
    struct stat st;
    if (stat("/tmp/CORENAME", &st) != 0)
        return 0;
    char now[48], seen[48] = "";
    snprintf(now, sizeof now, "%lld.%09ld", (long long)st.st_mtim.tv_sec, (long)st.st_mtim.tv_nsec);
    FILE *f = fopen(SPLASH_MARK, "r");
    if (f) {
        if (!fgets(seen, sizeof seen, f))
            seen[0] = 0;
        fclose(f);
    }
    if (!strcmp(now, seen))
        return 0;
    f = fopen(SPLASH_MARK, "w");
    if (f) {
        fputs(now, f);
        fclose(f);
    }
    return 1;
}

/* what the scene changed, as a new context has it */
static void splash_restore(int w, int h)
{
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glBlendFunc(GL_ONE, GL_ZERO);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glStencilFunc(GL_ALWAYS, 0, ~0u);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);
    glClearColor(0, 0, 0, 0);
    glClearDepth(1);
    glClearStencil(0);
    glDisableClientState(GL_VERTEX_ARRAY);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glVertexPointer(4, GL_FLOAT, 0, NULL);
    glColorPointer(4, GL_FLOAT, 0, NULL);
    glTexCoordPointer(4, GL_FLOAT, 0, NULL);
    glColor4f(1, 1, 1, 1);
    glDisable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);
    if (font_tex) {                     /* the versions' font: gone with the animation */
        glDeleteTextures(1, &font_tex);
        font_tex = 0;
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
}

/* the frames, timed by the clock, each with the vertical sync (every other refresh if the frames
 * take longer than a refresh: 1920 x 1080 on the current core), then a black one. A key, a mouse
 * button or a controller button skips the rest: a fade of SKIP_S. The input ring is only read, so
 * the game gets the press as well. */
#define SKIP_S 0.35f

/* The screen's own steps wait for the animation's end (0.5.75): the TV's game mode, a fixed frame rate's
 * mode and FreeSync (glue.c's own_tick, hz_tick, vrr_tick), asked for a second and a half after the start,
 * came right after the mark's lock, and a TV goes black for a moment when it switches (an LG C1 for about a
 * second at the game mode, longer at a new mode). After the fade to black they go, at the game's first
 * frames (from the fade's start on, as tried first, the TV went black before the fade was over) */
static int splash_on;

int splash_holds_screen(void)
{
    return splash_on;
}

void splash_play(int w, int h)
{
    double t0 = dev_now_us(), t_pace = t0;
    splash_init(w, h);
    if (!vb)
        return;
    splash_on = 1;
    hud_hold = 1;                       /* nothing of the overlay over the animation (hud.c) */
    uint32_t inpos = UINT32_MAX;
    dev_input_pressed(g->dev, &inpos);
    float skip_t = -1;
    skip_dim = 1;
    int interval = g->swap_interval;
    g->swap_interval = 1;
    if (!dev_display(g->dev, &g->vs_refresh))
        g->swap_interval = 0;
    unsigned frames = 0;
    for (;;) {
        float t = (float)((dev_now_us() - t0) / 1e6);
        if (skip_t < 0 && dev_input_pressed(g->dev, &inpos))
            skip_t = t;
        if (skip_t >= 0)
            skip_dim = sat(1 - (t - skip_t) / SKIP_S);
        int last = t >= DURATION || (skip_t >= 0 && t - skip_t >= SKIP_S);
        splash_frame(last ? DURATION : t);
        pnd_gl_swap_now();
        frames++;
        if (frames == 20)
            t_pace = dev_now_us();
        if (frames == 50 && g->swap_interval == 1 && (dev_now_us() - t_pace) / 30 > 17500)
            g->swap_interval = 2;
        if (last)
            break;
    }
    splash_on = 0;
    splash_restore(w, h);
    hud_hold = 0;
    free(vb);
    vb = NULL;
    g->swap_interval = interval;
    if (interval > 0 && !dev_display(g->dev, &g->vs_refresh))
        g->swap_interval = 0;
    skip_dim = 1;
    if (getenv("PND_STATS"))
        fprintf(stderr, "pinedra: the start animation, %u frames in %.2f s%s\n", frames, (dev_now_us() - t0) / 1e6,
                skip_t >= 0 ? " (skipped)" : "");
}
#endif
