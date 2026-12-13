/* gl_fast.c - The fast path (pnd_gl_config.fast): binary32 arithmetic, each vertex of a draw
 * transformed, clip-tested and packed once, triangles as 16-bit indices into the draw's
 * vertices, flat shading by the DRAW flag (SPEC §7.4: the GPU gives vertex 2's color and fog to
 * the triangle; GL flattens the color alone, so flat shading with fog goes the exact path, D50).
 * Triangle and point modes without two-sided lighting; the rest goes the exact path (gl_draw.c).
 *
 * Its packets differ from the model's in rounding and form, so they are checked by rendering
 * them through the model (pndreplay --capture, driver/tools/render_capture.py). Plain C float
 * arithmetic, no contraction (-ffp-contract=off): the same packets on the PC and the ARM. */
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gl_int.h"

#if defined(__ARM_NEON) && defined(__arm__)
#include <arm_neon.h>
#elif defined(__SSE2__)
#include <xmmintrin.h>
#endif

#define GUARD_PX 8000.0
#define MAX_SLOTS 65535
#define HOT static inline __attribute__((always_inline))  /* the per-vertex chain, inlined into the draw loops */
#define APART static __attribute__((noinline))       /* out of the draw loops' code (lines: GLExcess) */

/* -DPND_ABLATE (measurement builds only): PND_ABLATE in the environment skips stages, 1 packing,
 * 2 the transform (on the direct path the whole vertex), 4 the attribute fetch, 8 the triangles,
 * 16 everything of a draw after its setup (fast_begin); on the direct path in NEON 32 the
 * lighting, 64 the texture coordinates, 128 the colors and texture coordinates written into the
 * vertices; the packets are then wrong */
#ifdef PND_ABLATE
static int ablate = -1;
#define SKIP(bit) (ablate & (bit))
#else
#define SKIP(bit) 0
#endif

typedef struct {
    float clip[4];
    int32_t xy[2];              /* the screen position as packed (1/256 px) */
    float rw;                   /* 1 / w, with xy (has_xy): one division a vertex, not one for the
                                   triangle tests and one for the packing */
    float fog;                  /* the model's fog value, 0 to 255 */
    float st[2][2];             /* texture coordinates, scaled for padded textures */
    float col[4];               /* clamped to [0, 1]; not set while cw_ok is 1 (col_of) */
    uint32_t cw;                /* the packed color word (color_word, alpha scale 1) while cw_ok */
    float eyed;                 /* distance from the eye (points with distance attenuation) */
    int32_t slot;               /* its index in the batch `batch` */
    uint32_t batch;
    uint8_t cw_ok;              /* 1: cw only (a byte color as it came), 2: cw and col (the current color) */
    uint8_t out;                /* outside a clip plane or the guard band */
    uint8_t has_xy;             /* xy computed */
    uint8_t pad;
    float ez;                   /* the eye z with fog on (fast_vertex; the direct path's with fog32): a
                                   clipped vertex's fog from its own distance (D50); after the fields
                                   ch_write stores in rows (with fog32 it stores this one alone) */
} fv;                           /* in this order for the NEON path's stores (ch_write): clip, then xy rw
                                   fog, st, col, then cw eyed slot batch, then the four bytes */

/* per draw */
static float mvp[16];
static double mv_d[16], nm[3][3];
static int need_eye, need_eyed;
static float e_mv[16];                  /* the modelview in binary32 for need_eyed's eye distances (eye_dist) */
static int pts_cull;                    /* a draw of points: one whose square cannot reach the viewport is not lit
                                           or textured (fast_vertex), points() draws none (D53) */
static float pts_mx, pts_my;            /* that bound in clip units: |x| > w * pts_mx (0: not worked out yet) */
static int cull_mode, cull_flip;        /* the CULL register as written for the draw (0: none) */
static float kx, ox, ky, oy, guard[4];
static double kz, oz;
static int32_t zmin_i, zmax_i = 0xFFFFFF;        /* the depth layer's codes (gl_draw.c, zl_clear) */
#if defined(__ARM_NEON) && defined(__arm__)
/* (kx, ky) and (ox, oy) as vectors, set once a draw: built in screen_xy, they went through the
 * stack as integer stores read back by NEON, a stall on the A9 for every vertex */
static float32x2_t kxy, oxy;
#endif
static int tex_ident[2];
static float texm[2][16], unit_scale[2][2];
#if defined(__ARM_NEON) && defined(__arm__)
static float32x4_t mcol[4];
#endif
/* the direct path: positions of floats or shorts, colors of floats or four bytes, texture
 * coordinates of two floats or shorts (or the current values), no lighting (or the fast lighting,
 * lit32), fog by the eye z through fog32's table (0.5.67; lit too since 0.5.70); the attributes go
 * straight into the vertex, through the texture matrices as fast_vertex takes them */
static int direct;
static float cur_col[4], cur_st[2][2];
static uint32_t cur_cw;                 /* cur_col packed */
/* its arrays, checked once a draw: the last element each holds whole (-1: none, or not read), and
 * the forms read without the general code: positions of 3 or 4 aligned floats straight into NEON
 * (loaded into the ARM's registers, each moved over to NEON, they kept the A9 waiting on every
 * vertex), shorts four at a time (last_vtx8: the last element with 8 bytes to load), texture
 * coordinates as they came where the stage's scale is 1 (pack's ftz makes x * 1 of x, and the
 * clipper's arithmetic flushes subnormals alike) */
static long last_vtx, last_vtx8, last_col, last_tex[2];
static int vtx_vec, vtx_s16, raw_st[2], tex_s16[2];
/* a texture matrix whose q is 1 for every finite (s, t, 0, 1): m3, m7 and m11 zero, m15 one;
 * coordinates of shorts then take (s, t) alone, in NEON (tex_affine: those stages) */
static int tex_affine[2];
/* The fast lighting (lit32, the direct path with GL lighting): binary32, four vertices a lane each
 * in NEON, the IEEE square root and division (the VFP's, lane by lane), so that the PC's scalar code
 * and the ARM's lanes compute the same: the eye position and the normal through the modelview and
 * its inverse transpose, each light's ambient and diffuse term with its attenuation, ambient and
 * diffuse from the vertex color with COLOR_MATERIAL. Fog by the eye z as on the unlit direct path
 * (fog32, 0.5.70: OpenLara's fixed-function fog in every room took its lit models off to
 * fast_vertex, the driver thread 6.4 -> 11.1 ms a frame). Draws with a spot light, a specular term,
 * fog that does not fall with the distance or attenuated points take fast_vertex (binary64,
 * light_vertex). Byte colors and normals of shorts or bytes are scaled by 1/255, 1/32767, 1/127 (a
 * multiplication). */
typedef struct {
    float p[3];                         /* a point light's position / w, a directional's direction */
    float a[3];                         /* attenuation */
    float la[3], ld[3];                 /* ambient, diffuse */
    int point, ambient;                 /* ambient: la is not zero */
} lit32_light;
static int lit32, l_n, l_norm, l_cm, nrm_kind;    /* nrm_kind: 0 current, 1 floats, 2 shorts, 3 bytes */
static lit32_light l_lights[8];
static float l_mv[16], l_nm[9], l_amb[3], l_dif[4], l_emi[3], l_lm[3];
static long last_nrm;
#if defined(__ARM_NEON) && defined(__arm__)
static float32x2_t tcol[2][4], tscale[2];   /* the matrix's columns (s, t) and the stage's scale */
static float32x4_t pos_def;                 /* (0, 0, 0, 1): what a position of fewer values lacks */
static uint32x4_t pos_has;                  /* the lanes a position of shorts gives */
#endif

static fv *fvs;
static uint32_t *ulist;                 /* an array draw's elements: fvs[k] is element ulist[k] (below) */
static size_t fv_cap;


/* the arrays as one draw reads them */
typedef struct {
    const uint8_t *data;
    size_t len, stride;
    int size, type, tsize, on;
} src;

static src s_vtx, s_nrm, s_col, s_tex[2];
static int use_tex[2];
static fattr cur;                       /* the current attributes, for what has no array */

/* a normalized unsigned byte, c / 255.0f, for each c: the division four times a vertex (byte
 * colors) took about a sixth of the vertex loop on the A9, whose VFP divides in some 15 clocks
 * and stalls what follows; the same values, so the same packets */
static float u8_unit[256];

/* The vertex's color as floats. A byte color is kept as it came, its four bytes, which is the
 * word color_word packs from u8_unit's floats (round to nearest of c / 255 * 255 is c, every c):
 * the floats are made only for the clipper and points, the conversions both ways took about a
 * tenth of Quake II's vertex loop on the A9. */
static inline const float *col_of(const fv *v, float tmp[4])
{
    if (v->cw_ok != 1)
        return v->col;
    for (int k = 0; k < 4; k++)
        tmp[k] = u8_unit[v->cw >> (8 * k) & 255];
    return tmp;
}

static int tsize(GLenum t)
{
    switch (t) {
    case GL_UNSIGNED_BYTE: case GL_BYTE: return 1;
    case GL_UNSIGNED_SHORT: case GL_SHORT: return 2;
    case GL_UNSIGNED_INT: case GL_INT: case GL_FLOAT: return 4;
    case GL_DOUBLE: return 8;
    }
    return 0;
}

/* the last element of the array that lies whole within its data, -1 none */
static long last_elem(const src *d, size_t bytes)
{
    if (!d->on)
        return -1;
    if (d->len == SIZE_MAX)
        return LONG_MAX;
    if (d->len < bytes)
        return -1;
    size_t q = (d->len - bytes) / d->stride;
    return q > (size_t)LONG_MAX ? LONG_MAX : (long)q;
}

static void src_init(src *d, const array_ptr *a, int on)
{
    d->on = on && a->data && a->size >= 1 && a->size <= 4 && tsize(a->type);
    if (!d->on)
        return;
    d->data = a->data, d->len = a->len, d->size = a->size, d->type = (int)a->type, d->tsize = tsize(a->type);
    d->stride = a->stride ? (size_t)a->stride : (size_t)(a->size * d->tsize);
}

/* element i: the count of values (0 where the model reads None), normalized integers if asked */
HOT int src_get(const src *d, long i, int normalize, float out[4])
{
    size_t off = (size_t)i * d->stride, bytes = (size_t)(d->size * d->tsize);
    if (i < 0 || (d->len != SIZE_MAX && off + bytes > d->len))
        return 0;
    const uint8_t *p = d->data + off;
    /* the forms the games use, each its own loop (the type switched on per value took a third of
     * OpenLara's vertices on the A9); the same values as the general loop below */
    if (d->type == GL_UNSIGNED_BYTE && normalize) {
        for (int j = 0; j < d->size; j++)
            out[j] = u8_unit[p[j]];
        return d->size;
    }
    if (d->type == GL_SHORT) {
        for (int j = 0; j < d->size; j++) {
            int16_t x;
            memcpy(&x, p + 2 * j, 2);
            out[j] = normalize ? (float)x / 32767.0f : (float)x;
        }
        return d->size;
    }
    if (d->type == GL_FLOAT) {
        switch (d->size) {
        case 4: memcpy(&out[3], p + 12, 4); /* fall through */
        case 3: memcpy(&out[2], p + 8, 4); /* fall through */
        case 2: memcpy(&out[1], p + 4, 4); /* fall through */
        default: memcpy(&out[0], p, 4);
        }
        return d->size;
    }
    for (int j = 0; j < d->size; j++, p += d->tsize) {
        float v, k = 1.0f;
        switch (d->type) {
        case GL_UNSIGNED_BYTE: v = *p, k = 255.0f; break;
        case GL_BYTE: v = (int8_t)*p, k = 127.0f; break;
        case GL_UNSIGNED_SHORT: { uint16_t x; memcpy(&x, p, 2); v = x, k = 65535.0f; break; }
        case GL_SHORT: { int16_t x; memcpy(&x, p, 2); v = x, k = 32767.0f; break; }
        case GL_UNSIGNED_INT: { uint32_t x; memcpy(&x, p, 4); v = (float)x, k = 4294967295.0f; break; }
        case GL_INT: { int32_t x; memcpy(&x, p, 4); v = (float)x, k = 2147483647.0f; break; }
        default: { double x; memcpy(&x, p, 8); v = (float)x; break; }
        }
        out[j] = normalize && d->type != GL_DOUBLE ? v / k : v;
    }
    return d->size;
}

/* element i's attributes; 0 without a position */
HOT int fetch(long i, fattr *r)
{
    if (SKIP(4))
        return 1;
    float t[4] = { 0 };
    int k = src_get(&s_vtx, i, 0, t);
    if (!k)
        return 0;
    r->pos[0] = t[0], r->pos[1] = k > 1 ? t[1] : 0.0f, r->pos[2] = k > 2 ? t[2] : 0.0f, r->pos[3] = k > 3 ? t[3] : 1.0f;
    if (s_nrm.on && src_get(&s_nrm, i, 1, t))
        memcpy(r->normal, t, sizeof r->normal);
    else
        memcpy(r->normal, cur.normal, sizeof r->normal);
    int kc;
    if (s_col.on && (kc = src_get(&s_col, i, 1, t))) {
        memcpy(r->color, t, sizeof r->color);
        if (kc == 3)
            r->color[3] = 1.0f;
    } else
        memcpy(r->color, cur.color, sizeof r->color);
    for (int u = 0; u < 2; u++) {
        if (!use_tex[u])
            continue;
        int kt;
        if (s_tex[u].on && (kt = src_get(&s_tex[u], i, 0, t))) {
            r->tex[u][0] = t[0], r->tex[u][1] = kt > 1 ? t[1] : 0.0f;
            r->tex[u][2] = kt > 2 ? t[2] : 0.0f, r->tex[u][3] = kt > 3 ? t[3] : 1.0f;
        } else
            memcpy(r->tex[u], cur.tex[u], sizeof r->tex[u]);
    }
    return 1;
}

void raw_to_f(const rawv *r, fattr *f)
{
    for (int i = 0; i < 4; i++)
        f->pos[i] = (float)r->pos[i], f->color[i] = (float)r->color[i];
    for (int i = 0; i < 3; i++)
        f->normal[i] = (float)r->normal[i];
    for (int u = 0; u < 2; u++)
        for (int i = 0; i < 4; i++)
            f->tex[u][i] = (float)r->tex[u][i];
}

/* Round half to even into an integer. On the ARM one VFP conversion in the FPSCR's mode
 * (round to nearest even), no compare: a float compare stalls the A9 until the flags reach
 * the ARM side. Elsewhere lrint, which rounds the same way. (Depth, in binary64.) */
static inline int32_t cvt_f(float x)
{
#if defined(__arm__) && defined(__ARM_FP)
    float t;
    int32_t r;
    __asm__("vcvtr.s32.f32 %0, %1" : "=t"(t) : "t"(x));
    memcpy(&r, &t, 4);
    return r;
#else
    return (int32_t)lrintf(x);
#endif
}

#if defined(__arm__) && defined(__ARM_FP)
/* cvt_d's integer, left in a VFP register (its bits in a float) */
static inline float cvt_d_vfp(double x)
{
    float t;
    __asm__("vcvtr.s32.f64 %0, %P1" : "=t"(t) : "w"(x));
    return t;
}
#endif

static inline int32_t cvt_d(double x)
{
#if defined(__arm__) && defined(__ARM_FP)
    float t;
    int32_t r;
    __asm__("vcvtr.s32.f64 %0, %P1" : "=t"(t) : "w"(x));
    memcpy(&r, &t, 4);
    return r;
#else
    return (int32_t)lrint(x);
#endif
}

static inline uint32_t bits(float x)
{
    uint32_t u;
    memcpy(&u, &x, 4);
    return u;
}

static inline float from_bits(uint32_t u)
{
    float x;
    memcpy(&x, &u, 4);
    return x;
}

/* Fog on the direct path (fog32, 0.5.67): the eye z in binary32 (e_mv's third row, eye_z and ch_fog),
 * the fog factor from its magnitude by a table instead of fog_factor's binary64 exp() a vertex.
 * fog_thr[k] (k = 1 .. 255) is the bit pattern of the largest |z| (a binary32 >= 0; patterns of
 * such floats order as their values, NaNs above infinity) whose factor fog_factor gives as k or
 * more; [0] is above every pattern. A factor that falls with the distance (linear with start <
 * end or both equal, exp and exp2 with a density of 0 or more) gives a falling table, and the
 * vertex's factor is the largest k whose threshold its |z| does not exceed: integer compares, the
 * same on the PC and the ARM. The factors are fog_factor's for that binary32 |z|; the eye z
 * itself is binary32 here, binary64 on the other paths (fast_vertex), so a vertex at a step's
 * edge can come out one step apart. Fog that grows with the distance keeps fast_vertex. Tables
 * are kept for the last FOG_TABS fog settings (a table is a binary search per step, 0.06 ms on the
 * workstation, about 8,000 exp() on the ARM). A game that fogs nearly every draw kept them all off
 * the direct path before 0.5.67: 36 % of the driver thread's time in fast_vertex and fetch, 20 % in
 * assemble, 6 % in fog_at at one spot of the game that showed it (2026-11-29), which sets its fog by
 * the map, three tables in each of two streams. Duke Nukem 3D's
 * Polymost sets a fog density for nearly every wall, by its sector's shade and visibility: E1L1's
 * first view over the city has more than four in a frame, and with four tables (0.5.67 to 0.5.79)
 * one was made for nearly every draw, 21.4 ms of the driver thread's time a frame and 23.7 ms a
 * frame at 640 x 480 (42 a second; 2.5 and 5.6 with 64, 2026-12-13, 0.5.80). A lookup stops at its
 * table, so a game with few settings looks at as many as before */
#define FOG_TABS 64
static int fog32;                       /* this draw: the direct path with fog */
static const int32_t *fog_thr;          /* its table */
static struct {
    double key[4];                      /* mode, density, start, end */
    int32_t thr[256];
    uint32_t used;
} fog_tabs[FOG_TABS];
static uint32_t fog_clock;

uint32_t fog_tables_made;              /* tables made since the start (PND_STATS's line, glue.c) */

#define FOG_AT(u) ((int)fog_factor((const double[4]){ 0.0, 0.0, (double)from_bits(u), 1.0 }))

/* where a table's step K begins by the fog's formula: the |z| whose factor is k - 0.5 steps of 255, the
 * edge of the factor's rounding to K (to_u8); negative when there is no formula (a density of 0, a linear
 * fog with start = end). Only where the search below starts: the table is fog_factor's */
static double fog_edge(int k)
{
    double f = (k - 0.5) / 255.0;
    if (g->fog_mode == GL_LINEAR) {
        double d = g->fog_end - g->fog_start;
        return d > 0.0 ? g->fog_end - f * d : -1.0;
    }
    if (!(g->fog_density > 0.0))
        return -1.0;
    if (g->fog_mode == GL_EXP)
        return -log(f) / g->fog_density;
    return sqrt(-log(f)) / g->fog_density;
}

/* the largest pattern u in [0, hi] whose factor is K or more (that of 0 is), from GUESS outwards: steps
 * that double to a bracket, then halving it. Started at the formula's edge, a few fog_factor calls a
 * step (0.5.80); the blind search below took about 32 */
static uint32_t thr_find(int k, uint32_t hi, uint32_t guess)
{
    uint32_t lo, up;                    /* the factor of lo is K or more; the answer in [lo, up] */
    if (guess > hi)
        guess = hi;
    if (FOG_AT(guess) >= k) {
        lo = guess, up = hi;
        for (uint32_t step = 1; lo < up; step *= 2) {
            uint32_t t = up - lo > step ? lo + step : up;
            if (FOG_AT(t) < k) {
                up = t - 1;
                break;
            }
            lo = t;
        }
    } else {
        up = guess - 1;                 /* (guess > 0: the factor of 0 is K or more) */
        lo = 0;
        for (uint32_t step = 1;; step *= 2) {
            uint32_t t = up > step ? up - step : 0;
            if (FOG_AT(t) >= k) {
                lo = t;
                break;
            }
            up = t - 1;
        }
    }
    while (lo < up) {
        uint32_t mid = lo + (up - lo + 1) / 2;
        if (FOG_AT(mid) >= k)
            lo = mid;
        else
            up = mid - 1;
    }
    return lo;
}

/* the table of the fog as set into THR; BLIND: every step by the search over all of [0, the last step's
 * threshold] as up to 0.5.79 (fogtabtest: both give the same table) */
static void fog_fill(int32_t *thr, int blind)
{
    int at_nan = FOG_AT(0x7FC00000u);
    thr[0] = INT32_MAX;
    uint32_t hi = 0x7F800000u;          /* the thresholds fall with k: each search below the last one */
    for (int k = 1; k < 256; k++) {
        if (at_nan >= k) {              /* (a constant factor) */
            thr[k] = INT32_MAX;
            continue;
        }
        if (FOG_AT(0) < k) {
            thr[k] = -1;                /* no |z| has it */
            continue;
        }
        uint32_t lo = 0;
        if (blind) {                    /* the largest pattern in [lo, hi] with a factor of k or more */
            if (FOG_AT(hi) >= k)
                lo = hi;
            while (lo < hi) {
                uint32_t mid = lo + (hi - lo + 1) / 2;
                if (FOG_AT(mid) >= k)
                    lo = mid;
                else
                    hi = mid - 1;
            }
        } else {
            double z = fog_edge(k);
            uint32_t guess = z >= 0.0 && z < 3.4e38 ? bits((float)z) : hi;
            lo = thr_find(k, hi, guess);
        }
        thr[k] = (int32_t)lo;
        hi = lo;
    }
}

/* the table for the fog as set, NULL for fog that does not fall with the distance */
static const int32_t *fog_table(void)
{
    double key[4] = { (double)g->fog_mode, g->fog_density, g->fog_start, g->fog_end };
    int falls = g->fog_mode == GL_LINEAR ? g->fog_end - g->fog_start >= 0.0 : g->fog_density >= 0.0;
    if (!falls)                         /* (NaNs too) */
        return NULL;
    int lru = 0;
    for (int i = 0; i < FOG_TABS; i++) {
        if (fog_tabs[i].used && !memcmp(fog_tabs[i].key, key, sizeof key)) {
            fog_tabs[i].used = ++fog_clock;
            return fog_tabs[i].thr;
        }
        if (fog_tabs[i].used < fog_tabs[lru].used)
            lru = i;
    }
    int32_t *thr = fog_tabs[lru].thr;
    memcpy(fog_tabs[lru].key, key, sizeof key);
    fog_tabs[lru].used = ++fog_clock;
    fog_fill(thr, 0);
    __atomic_fetch_add(&fog_tables_made, 1, __ATOMIC_RELAXED);
    return thr;
}

/* for the host check fogtabtest: the fog as set, HOW 0 its table by the search from the formula and by the
 * blind search, 1 when they are the same; 1 the formula's search alone, 2 the blind one alone (their times) */
int fog_table_check(int how)
{
    static int32_t a[256], b[256];
    if (how != 2)
        fog_fill(a, 0);
    if (how != 1)
        fog_fill(b, 1);
    return how || !memcmp(a, b, sizeof a);
}
#undef FOG_AT

/* the factor (0 to 255) of an eye z */
HOT float fog32_of(float ez)
{
    int32_t a = (int32_t)(bits(ez) & 0x7FFFFFFFu);
    int k = 0;
    for (int s = 128; s; s >>= 1)
        k += a <= fog_thr[k + s] ? s : 0;
    return (float)k;
}

/* host.f32's flush, on the bits: NaN, zeros and subnormals become +0 */
static inline float ftz(float x)
{
    uint32_t u = bits(x), e = u & 0x7F800000u;
    return e == 0 || (e == 0x7F800000u && (u & 0x7FFFFFu)) ? 0.0f : x;
}

/* clamp to [0, 1] on the bits (a negative sign: 0; above 1.0f's pattern: 1) */
static inline float clamp01f(float x)
{
    uint32_t u = bits(x);
    return u & 0x80000000u ? 0.0f : u > 0x3F800000u ? 1.0f : x;
}

static inline uint32_t clampi(int32_t v, int32_t hi)
{
    return v < 0 ? 0 : v > hi ? (uint32_t)hi : (uint32_t)v;
}

/* the float is negative, -0 included (an outcode bit) */
static inline uint32_t neg(float x)
{
    return bits(x) >> 31;
}

/* Round half to even for |x| < 2^22: adding 1.5 * 2^23 leaves the integer in the low mantissa
 * bits. The same operations in NEON and in scalar code, so the PC and the ARM agree. Triangle
 * vertices stay inside the guard band (|x| < 2^21); point corners need not, they take cvt_f. */
#define MAGIC 12582912.0f
static inline int32_t rnd(float x)
{
    return (int32_t)(bits(x + MAGIC) - 0x4B400000u);
}

/* NEON flushes subnormals to zero, always; during a fast draw every float operation does,
 * on both machines (FPSCR.FZ on the ARM, FTZ and DAZ on the PC) */
#if defined(__arm__) && defined(__ARM_FP)
static uint32_t fp_saved;
static inline void flush_on(void)
{
    uint32_t f;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(f) : : "memory");
    fp_saved = f;
    f |= 1u << 24;
    __asm__ volatile("vmsr fpscr, %0" : : "r"(f) : "memory");
}
static inline void flush_off(void)
{
    __asm__ volatile("vmsr fpscr, %0" : : "r"(fp_saved) : "memory");
}
#elif defined(__SSE2__)
static unsigned int mx_saved;
static inline void flush_on(void)
{
    mx_saved = _mm_getcsr();
    _mm_setcsr(mx_saved | 0x8040);
}
static inline void flush_off(void)
{
    _mm_setcsr(mx_saved);
}
#elif defined(__aarch64__)
/* an ARM64 host (the workstation since 2026-11-24) takes the PC's scalar path; FPCR.FZ flushes
 * subnormal inputs and results as FTZ and DAZ do on the PC */
static uint64_t fp_saved;
static inline void flush_on(void)
{
    uint64_t f;
    __asm__ volatile("mrs %0, fpcr" : "=r"(f) : : "memory");
    fp_saved = f;
    f |= 1u << 24;
    __asm__ volatile("msr fpcr, %0" : : "r"(f) : "memory");
}
static inline void flush_off(void)
{
    __asm__ volatile("msr fpcr, %0" : : "r"(fp_saved) : "memory");
}
#else
static inline void flush_on(void) {}
static inline void flush_off(void) {}
#endif

/* a textured unit whose q may differ from 1 and vary across a primitive: q generated, a texture
 * matrix whose q row takes s, t or r, q in the vertices (four coordinates in an array; in immediate
 * mode one current at glBegin or given since). The fast path divides by q at the corners; the exact
 * path makes such coordinates projective as GL does (rhw_q, SPEC D38): PrBoom+'s and dsda-doom's
 * sky, a few polygons a frame. */
static int proj_tc(int immediate)
{
    for (int u = 0; u < 2; u++) {
        if (!ON(CAP_TEX2D0 + u))
            continue;
        const double *m = mtop(&g->tex[u])->m;
        if ((TEXGEN_ON(u) & 8u) || m[3] != 0.0 || m[7] != 0.0 || m[11] != 0.0)
            return 1;
        if (immediate ? g->q_seen : g->arr_tex[u].enabled && g->arr_tex[u].size == 4)
            return 1;
    }
    return 0;
}

int fast_mode(GLenum mode, int immediate)
{
    /* user clip planes (rare: Quake III's portal views) and generated texture coordinates but in
     * immediate mode (GLExcess; fast_draw_raw) take the exact path, and so do projective ones */
    /* ordered translucency, window-space vertices and a minimum area (ext_on, SPEC 4.6, 4.7) take
     * the exact path (gl_order.c), and so do array draws with BGRA colors */
    if (!g->cfg.fast || g->ext_on || (!immediate && g->arr_color.size == GL_BGRA)
        || (g->two_side && ON(CAP_LIGHTING)) || USER_PLANES_ON()
        || (!immediate && (TEXGEN_ON(0) || TEXGEN_ON(1))) || proj_tc(immediate))
        return 0;
    /* fog by the fog coordinate (rare: nothing here carries the coordinate) takes the exact path,
     * and so does fog with flat shading: the GPU's flag would give the triangle its provoking
     * vertex's fog too, where GL flattens the color alone (D50: PrBoom+'s fog-based light mode,
     * every triangle flat-shaded, came out in dark wedges) */
    if (ON(CAP_FOG) && (g->fog_src == GL_FOG_COORDINATE || g->shade_flat))
        return 0;
    /* polygons with the stipple (gl_pixel.c, pstipple_begin) take the exact path */
    if (g->pstipple_on && mode >= GL_TRIANGLES)
        return 0;
    /* dashed lines (glLineStipple: gl_draw.c, line_stippled) take the exact path */
    if (g->stipple_on && (mode == GL_LINES || mode == GL_LINE_LOOP || mode == GL_LINE_STRIP))
        return 0;
    /* polygons drawn as lines or points (glPolygonMode) take the exact path */
    if (mode >= GL_TRIANGLES && (g->poly_mode[0] != GL_FILL || g->poly_mode[1] != GL_FILL))
        return 0;
    return mode <= GL_POLYGON;          /* points, lines (as quads, line), triangles, quads, polygons */
}

static void fv_room(size_t n)
{
    if (n > fv_cap) {
        fv_cap = n + 1024;
        fvs = realloc(fvs, fv_cap * sizeof(fv));
    }
}

/* ------------------------------------------------------------ setup */

HOT uint32_t color_word(const float col[4], float alpha_scale);
static void batch_start(void);

/* Lighting: the exact path's light_vertex (gl_state.c) where no light is a spot and no light's
 * specular meets the material's, its arithmetic in the same order; what stays for a draw is taken
 * once: each light's position divided by w (a directional light's direction normalized), the
 * material where COLOR_MATERIAL leaves it. The distance's square root is the one the direction's
 * normalization takes (the same sum). Other draws call light_vertex. */
typedef struct {
    const light *L;
    double p[3];
    int point;
} lit_light;
static lit_light lits[8];
static int lit_n, lit_fast;
static const double *lit_amb, *lit_dif, *lit_spec, *lit_emi;
static int lit_cm;                      /* COLOR_MATERIAL takes: 1 ambient, 2 diffuse, 4 specular, 8 emission */

static void lit_begin(void)
{
    const material *M = &g->mat[0];
    lit_amb = M->ambient, lit_dif = M->diffuse, lit_spec = M->specular, lit_emi = M->emission;
    lit_cm = 0;
    if (ON(CAP_COLOR_MATERIAL) && (g->cm_face == GL_FRONT_AND_BACK || g->cm_face == GL_FRONT)) {
        switch (g->cm_mode) {
        case GL_AMBIENT_AND_DIFFUSE: lit_cm = 3; break;
        case GL_AMBIENT: lit_cm = 1; break;
        case GL_DIFFUSE: lit_cm = 2; break;
        case GL_SPECULAR: lit_cm = 4; break;
        case GL_EMISSION: lit_cm = 8; break;
        }
    }
    lit_n = 0;
    lit_fast = !(lit_cm & 4);
    for (int li = 0; li < 8; li++) {
        if (!ON(CAP_LIGHT0 + li))
            continue;
        const light *L = &g->lights[li];
        lit_light *e = &lits[lit_n++];
        e->L = L;
        e->point = L->position[3] != 0.0;
        if (e->point)
            for (int i = 0; i < 3; i++)
                e->p[i] = L->position[i] / L->position[3];
        else {
            double n = sqrt(L->position[0] * L->position[0] + L->position[1] * L->position[1] + L->position[2] * L->position[2]);
            for (int i = 0; i < 3; i++)
                e->p[i] = n == 0.0 ? 0.0 : L->position[i] / n;
        }
        if (L->spot_cutoff != 180.0 || lit_spec[0] * L->specular[0] > 0 || lit_spec[1] * L->specular[1] > 0
            || lit_spec[2] * L->specular[2] > 0)
            lit_fast = 0;
    }
}

HOT void light_fast(const double eye[3], const double n[3], const double color[4], double out[4])
{
    const double *amb_m = lit_cm & 1 ? color : lit_amb, *dif_m = lit_cm & 2 ? color : lit_dif;
    const double *spec_m = lit_spec, *emi_m = lit_cm & 8 ? color : lit_emi;
    double r[3];
    for (int i = 0; i < 3; i++)
        r[i] = emi_m[i] + g->lm_ambient[i] * amb_m[i];
    for (int k = 0; k < lit_n; k++) {
        const lit_light *e = &lits[k];
        const light *L = e->L;
        double vp[3], att;
        if (!e->point) {
            memcpy(vp, e->p, sizeof vp);
            att = 1.0;
        } else {
            double d[3] = { e->p[0] - eye[0], e->p[1] - eye[1], e->p[2] - eye[2] };
            double dist = sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (dist == 0.0)
                vp[0] = vp[1] = vp[2] = 0.0;
            else
                vp[0] = d[0] / dist, vp[1] = d[1] / dist, vp[2] = d[2] / dist;
            double den = L->att[0] + L->att[1] * dist + L->att[2] * dist * dist;
            att = den > 0 ? 1.0 / den : 1.0;
        }
        double spot = 1.0;
        if (att * spot == 0.0)
            continue;
        double ndl = n[0] * vp[0] + n[1] * vp[1] + n[2] * vp[2];
        ndl = ndl > 0.0 ? ndl : 0.0;
        double specf = 0.0;
        for (int i = 0; i < 3; i++)
            r[i] += att * spot * (L->ambient[i] * amb_m[i] + ndl * L->diffuse[i] * dif_m[i]
                                  + specf * L->specular[i] * spec_m[i]);
    }
    out[0] = clamp01(r[0]), out[1] = clamp01(r[1]), out[2] = clamp01(r[2]), out[3] = clamp01(dif_m[3]);
}

/* stage u's coordinates (a, b, c, d) through its texture matrix, divided by q, scaled */
HOT void tex_st(int u, float a, float b, float c, float d, float st[2])
{
    float s, t, q;
    if (tex_ident[u])
        s = a, t = b, q = d;
    else {
        const float *m = texm[u];
        s = m[0] * a + m[4] * b + m[8] * c + m[12] * d;
        t = m[1] * a + m[5] * b + m[9] * c + m[13] * d;
        q = m[3] * a + m[7] * b + m[11] * c + m[15] * d;
    }
    uint32_t qb = bits(q);
    if (qb != 0x3F800000u && (qb & 0x7FFFFFFFu))      /* q is neither 1 nor 0 (0 counts as 1) */
        s /= q, t /= q;
    st[0] = s * unit_scale[u][0];
    st[1] = t * unit_scale[u][1];
}

/* what fast_begin keeps from draw to draw: the matrices' products, the viewport's constants */
static int key_ok, nm_ok, vp_ok;

/* the projection's elements that are not zero, by row: pt_k[r][0 .. pt_n[r]) the k of p[k * 4 + r],
 * in order; pt_ok: all of its elements finite */
static int pt_ok, pt_n[4], pt_k[4][4];

static int finite16(const double *a)
{
    for (int i = 0; i < 16; i++) {
        uint64_t u;
        memcpy(&u, &a[i], 8);
        if ((uint32_t)(u >> 32 & 0x7FF00000u) == 0x7FF00000u)
            return 0;
    }
    return 1;
}

static void proj_terms(const double *p)
{
    pt_ok = finite16(p);
    for (int r = 0; r < 4; r++) {
        pt_n[r] = 0;
        for (int k = 0; k < 4; k++) {
            uint64_t u;
            memcpy(&u, &p[k * 4 + r], 8);
            if (u << 1)
                pt_k[r][pt_n[r]++] = k;
        }
    }
}
static int rq1[2];                      /* rq_scan's answer for the draw that begins */
static uint32_t key_pv, key_mv;
static double vp_key[9];

void fast_reset(void)
{
    key_ok = nm_ok = vp_ok = 0;
}

/* a draw's setup; arrays: the draw reads the vertex arrays (not immediate mode) */
static void fast_begin(GLenum mode, int arrays)
{
#ifdef PND_ABLATE
    if (ablate < 0)
        ablate = getenv("PND_ABLATE") ? atoi(getenv("PND_ABLATE")) : 0;
#endif
    static int u8_ok;
    if (!u8_ok) {
        for (int i = 0; i < 256; i++)
            u8_unit[i] = (float)i / 255.0f;
        u8_ok = 1;
    }
    int flags = bind_for_draw();
    int fmt = flags & DRAW_TEX1 ? 1 : 0;
    if (g->shade_flat)
        flags |= DRAW_FLAT;
    if (g->pending_n && (!g->pending_indexed || g->pending_flags != flags || g->pending_fmt != fmt))
        flush_draw();
    g->pending_flags = flags, g->pending_fmt = fmt, g->pending_indexed = 1;
    if (!g->pending_n)
        batch_start();
    cull_mode = g->shadow_valid >> R_CULL & 1 ? (int)(g->shadow[R_CULL] & 3) : 0;
    cull_flip = (int)(g->shadow[R_CULL] >> 2 & 1);
    /* a stage the draw does not texture gets no coordinates (the GPU reads none) */
    use_tex[0] = flags & DRAW_TEX0 ? 1 : 0, use_tex[1] = flags & DRAW_TEX1 ? 1 : 0;
    if (arrays) {
        src_init(&s_vtx, &g->arr_vertex, g->arr_vertex.enabled);
        src_init(&s_nrm, &g->arr_normal, g->arr_normal.enabled && ON(CAP_LIGHTING));
        src_init(&s_col, &g->arr_color, g->arr_color.enabled);
        src_init(&s_tex[0], &g->arr_tex[0], g->arr_tex[0].enabled);
        src_init(&s_tex[1], &g->arr_tex[1], g->arr_tex[1].enabled);
        rawv rc;
        memcpy(rc.pos, (double[4]){ 0, 0, 0, 1 }, sizeof rc.pos);
        memcpy(rc.normal, g->cur_normal, sizeof rc.normal);
        memcpy(rc.color, g->cur_color, sizeof rc.color);
        memcpy(rc.tex, g->cur_tex, sizeof rc.tex);
        raw_to_f(&rc, &cur);
    } else
        s_vtx.on = s_nrm.on = s_col.on = s_tex[0].on = s_tex[1].on = 0;

    /* the products of the matrices are kept while the matrices stay (Warzone 2100 draws its
     * models polygon by polygon, about 2,200 glBegin a frame, and moves the matrices per model):
     * while the stacks' versions stay (comparing the two matrices took Half-Life 0.3 ms a frame) */
    const double *p = mtop(&g->proj)->m, *m = mtop(&g->mv)->m;
    if (!key_ok || key_pv != g->proj.ver || key_mv != g->mv.ver) {
        if (!key_ok || key_pv != g->proj.ver)
            proj_terms(p);
        key_pv = g->proj.ver, key_mv = g->mv.ver;
        /* each element's sum in the same order (k = 0 .. 3), the sixteen side by side: one after
         * the other, each sum's four multiply-adds waited for one another (OpenLara changes the
         * modelview matrix for every mesh). Where the matrices' elements are all finite, only the
         * projection's elements that are not zero (pt_k): a term with a zero factor and a finite
         * one is a zero, and a sum from +0.0 is never -0.0, so adding a zero leaves it as it is
         * (gl_state.c, mat_translate): the same bits, 28 products of a projection's usual 64
         * (1.5 us of the A9 a draw where the modelview changes) */
        double acc[16] = { 0.0 };
        if (pt_ok && finite16(m))
            for (int r = 0; r < 4; r++)         /* a row's four sums side by side, each in k's order */
                for (int j = 0; j < pt_n[r]; j++) {
                    int k = pt_k[r][j];
                    double pk = p[k * 4 + r];
                    acc[r] += pk * m[k];
                    acc[4 + r] += pk * m[4 + k];
                    acc[8 + r] += pk * m[8 + k];
                    acc[12 + r] += pk * m[12 + k];
                }
        else
            for (int k = 0; k < 4; k++)
                for (int c = 0; c < 4; c++)
                    for (int r = 0; r < 4; r++)
                        acc[c * 4 + r] += p[k * 4 + r] * m[c * 4 + k];
        for (int i = 0; i < 16; i++)
            mvp[i] = (float)acc[i];
        memcpy(mv_d, m, sizeof mv_d);
#if defined(__ARM_NEON) && defined(__arm__)
        for (int c = 0; c < 4; c++)
            mcol[c] = vld1q_f32(mvp + 4 * c);
#endif
        key_ok = 1, nm_ok = 0;
    }
    need_eyed = mode == GL_POINTS && (g->pt_att[0] != 1.0 || g->pt_att[1] != 0.0 || g->pt_att[2] != 0.0);
    need_eye = ON(CAP_LIGHTING) || ON(CAP_FOG) || need_eyed;
    pts_cull = mode == GL_POINTS;
    pts_mx = pts_my = 0.0f;
    /* fog by the eye z on the direct path (fog32): its table, NULL for fog that grows with the
     * distance (fast_mode sends fog by the coordinate and flat-shaded fog the exact path) */
    fog_thr = ON(CAP_FOG) ? fog_table() : NULL;
    if (need_eyed || fog_thr)
        for (int i = 0; i < 16; i++)
            e_mv[i] = (float)mv_d[i];
    if (ON(CAP_LIGHTING))
        lit_begin();
    if (ON(CAP_LIGHTING) && !nm_ok) {
        nm_ok = 1;
        /* the inverse transpose of the modelview's upper 3x3, as the exact path computes it */
        double a[3][3] = { { m[0], m[4], m[8] }, { m[1], m[5], m[9] }, { m[2], m[6], m[10] } };
        double det = (a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0])
                      + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]));
        if (fabs(det) < 1e-30) {
            memset(nm, 0, sizeof nm);
            nm[0][0] = nm[1][1] = nm[2][2] = 1.0;
        } else {
            nm[0][0] = (a[1][1] * a[2][2] - a[1][2] * a[2][1]) / det;
            nm[1][0] = (a[0][2] * a[2][1] - a[0][1] * a[2][2]) / det;
            nm[2][0] = (a[0][1] * a[1][2] - a[0][2] * a[1][1]) / det;
            nm[0][1] = (a[1][2] * a[2][0] - a[1][0] * a[2][2]) / det;
            nm[1][1] = (a[0][0] * a[2][2] - a[0][2] * a[2][0]) / det;
            nm[2][1] = (a[0][2] * a[1][0] - a[0][0] * a[1][2]) / det;
            nm[0][2] = (a[1][0] * a[2][1] - a[1][1] * a[2][0]) / det;
            nm[1][2] = (a[0][1] * a[2][0] - a[0][0] * a[2][1]) / det;
            nm[2][2] = (a[0][0] * a[1][1] - a[0][1] * a[1][0]) / det;
        }
    }
    for (int u = 0; u < 2; u++) {
        unit_scale[u][0] = (float)g->unit_scale[u][0], unit_scale[u][1] = (float)g->unit_scale[u][1];
        tex_ident[u] = g->tex[u].ident[g->tex[u].n - 1];
        if (use_tex[u] && !tex_ident[u])        /* read only then (fast_vertex) */
            for (int i = 0; i < 16; i++)
                texm[u][i] = (float)mtop(&g->tex[u])->m[i];
    }
    int forms = s_vtx.on && (s_vtx.type == GL_FLOAT || s_vtx.type == GL_SHORT)
             && (!s_col.on || (s_col.type == GL_FLOAT && s_col.size >= 3) || (s_col.type == GL_UNSIGNED_BYTE && s_col.size == 4));
    for (int u = 0; u < 2; u++)
        if (use_tex[u] && s_tex[u].on && ((s_tex[u].type != GL_FLOAT && s_tex[u].type != GL_SHORT)
                                          || (s_tex[u].size != 2 && !(s_tex[u].type == GL_FLOAT && rq1[u]))))
            forms = 0;
    int tex_wide[2] = { s_tex[0].on && s_tex[0].size > 2, s_tex[1].on && s_tex[1].size > 2 };
    rq1[0] = rq1[1] = 0;
    /* (lit points with distance attenuation too: the eye distance from the lighting's eye position,
     * ch_lit and vertex_direct; Super Geometry Dust's 3,840 stars and its particles a frame took the
     * scalar path's light_vertex, 20 % of the driver thread's time) */
    lit32 = forms && ON(CAP_LIGHTING) && lit_fast && (!ON(CAP_FOG) || fog_thr)
         && (!s_nrm.on || (s_nrm.size == 3 && (s_nrm.type == GL_FLOAT || s_nrm.type == GL_SHORT || s_nrm.type == GL_BYTE)));
    /* (points with distance attenuation too, unlit: their eye distance from e_mv, ch_eyed and
     * vertex_direct; Super Geometry Dust's 3,840 stars a frame took the generic path's fetch and
     * binary64 transform, 3 ms a frame more of the driver thread than its quads) */
    direct = (forms && !ON(CAP_LIGHTING) && (!ON(CAP_FOG) || fog_thr)) || lit32;
    fog32 = direct && ON(CAP_FOG);
    if (lit32) {
        for (int i = 0; i < 16; i++)
            l_mv[i] = (float)mv_d[i];
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++)
                l_nm[3 * i + j] = (float)nm[i][j];
        l_norm = ON(CAP_NORMALIZE) || ON(CAP_RESCALE_NORMAL);
        l_cm = lit_cm;
        for (int k = 0; k < 3; k++) {
            l_amb[k] = (float)lit_amb[k], l_dif[k] = (float)lit_dif[k], l_emi[k] = (float)lit_emi[k];
            l_lm[k] = (float)g->lm_ambient[k];
        }
        l_dif[3] = (float)lit_dif[3];
        l_n = lit_n;
        for (int i = 0; i < lit_n; i++) {
            lit32_light *L = &l_lights[i];
            L->point = lits[i].point;
            for (int k = 0; k < 3; k++) {
                L->p[k] = (float)lits[i].p[k], L->a[k] = (float)lits[i].L->att[k];
                L->la[k] = (float)lits[i].L->ambient[k], L->ld[k] = (float)lits[i].L->diffuse[k];
            }
            L->ambient = L->la[0] != 0.0f || L->la[1] != 0.0f || L->la[2] != 0.0f;
        }
        nrm_kind = !s_nrm.on ? 0 : s_nrm.type == GL_FLOAT ? 1 : s_nrm.type == GL_SHORT ? 2 : 3;
        last_nrm = nrm_kind ? last_elem(&s_nrm, (size_t)(3 * s_nrm.tsize)) : -1;
    }
    if (direct) {
        vtx_s16 = s_vtx.type == GL_SHORT;
        last_vtx = last_elem(&s_vtx, (size_t)(s_vtx.tsize * s_vtx.size));
        last_vtx8 = vtx_s16 ? last_elem(&s_vtx, 8) : -1;
        last_col = last_elem(&s_col, s_col.type == GL_FLOAT ? (size_t)(4 * s_col.size) : 4);
        vtx_vec = !vtx_s16 && s_vtx.size >= 3 && !(((uintptr_t)s_vtx.data | s_vtx.stride) & 3);
#if defined(__ARM_NEON) && defined(__arm__)
        pos_def = (float32x4_t){ 0.0f, 0.0f, 0.0f, 1.0f };
        pos_has = vcltq_u32((uint32x4_t){ 0, 1, 2, 3 }, vdupq_n_u32((uint32_t)s_vtx.size));
#endif
        for (int u = 0; u < 2; u++) {
            tex_s16[u] = s_tex[u].type == GL_SHORT;
            last_tex[u] = use_tex[u] ? last_elem(&s_tex[u], tex_s16[u] ? 4 : tex_wide[u] ? 4u * (size_t)s_tex[u].size : 8) : -1;
            raw_st[u] = tex_ident[u] && !tex_s16[u] && unit_scale[u][0] == 1.0f && unit_scale[u][1] == 1.0f;
            const float *m = texm[u];
            tex_affine[u] = use_tex[u] && !tex_ident[u] && bits(m[3]) << 1 == 0 && bits(m[7]) << 1 == 0 && bits(m[11]) << 1 == 0
                         && bits(m[15]) == 0x3F800000u;
#if defined(__ARM_NEON) && defined(__arm__)
            if (tex_affine[u]) {
                for (int c = 0; c < 4; c++)
                    tcol[u][c] = (float32x2_t){ m[4 * c], m[4 * c + 1] };
                tscale[u] = (float32x2_t){ unit_scale[u][0], unit_scale[u][1] };
            }
#endif
        }
    }
    for (int i = 0; i < 4; i++)
        cur_col[i] = clamp01f(cur.color[i]);
    cur_cw = color_word(cur_col, 1.0f);
    for (int u = 0; u < 2; u++) {
        if (use_tex[u])
            tex_st(u, cur.tex[u][0], cur.tex[u][1], cur.tex[u][2], cur.tex[u][3], cur_st[u]);
        else
            cur_st[u][0] = cur_st[u][1] = 0.0f;
    }
    /* screen x * 256 = ndc x * kx + ox, y likewise (y down); depth in binary64; kept while the
     * viewport, the depth range and the height stay */
    double vk[9] = { g->viewport[0], g->viewport[1], g->viewport[2], g->viewport[3], g->depth_range[0],
                     g->depth_range[1], (double)(g->rt_tex ? -g->height : g->height), g->zl_lo, g->zl_hi };
    if (vp_ok && !memcmp(vk, vp_key, sizeof vk))
        return;
    memcpy(vp_key, vk, sizeof vk);
    vp_ok = 1;
    double vx = g->viewport[0], vy = g->viewport[1], vw = g->viewport[2], vh = g->viewport[3];
    kx = (float)(vw * 128.0), ox = (float)((vx + vw / 2.0) * 256.0);
    ky = (float)(-vh * 128.0), oy = (float)((g->height - vy - vh / 2.0) * 256.0);
    if (g->rt_tex)                      /* a render target: y up, its row 0 the texture's t = 0 */
        ky = (float)(vh * 128.0), oy = (float)((vy + vh / 2.0) * 256.0);
#if defined(__ARM_NEON) && defined(__arm__)
    kxy = (float32x2_t){ kx, ky }, oxy = (float32x2_t){ ox, oy };
#endif
    {
        double zn = zl_map(g->depth_range[0]), zf = zl_map(g->depth_range[1]);
        kz = (zf - zn) / 2.0, oz = (zn + zf) / 2.0;
        zmin_i = (int32_t)rne(g->zl_lo * 16777215), zmax_i = (int32_t)rne(g->zl_hi * 16777215);
    }
    guard[0] = (float)((-GUARD_PX - vx) * 2.0 / vw - 1.0);
    guard[1] = (float)((GUARD_PX - vx) * 2.0 / vw - 1.0);
    guard[2] = (float)((-GUARD_PX - vy) * 2.0 / vh - 1.0);
    guard[3] = (float)((GUARD_PX - vy) * 2.0 / vh - 1.0);
}

/* the clip position: mvp (x, y, z, w), each component ((m0 x + m4 y) + m8 z) + m12 w */
HOT void transform(float x, float y, float z, float w, fv *v)
{
#if defined(__ARM_NEON) && defined(__arm__)
    float32x4_t c = vmulq_n_f32(mcol[0], x);
    c = vmlaq_n_f32(c, mcol[1], y);
    c = vmlaq_n_f32(c, mcol[2], z);
    c = vmlaq_n_f32(c, mcol[3], w);
    vst1q_f32(v->clip, c);
#else
    for (int i = 0; i < 4; i++)
        v->clip[i] = mvp[i] * x + mvp[4 + i] * y + mvp[8 + i] * z + mvp[12 + i] * w;
#endif
}

#if defined(__ARM_NEON) && defined(__arm__)
/* the same from (x, y) and (z, w) in NEON registers */
HOT void transform_v(float32x2_t xy, float32x2_t zw, fv *v)
{
    float32x4_t c = vmulq_lane_f32(mcol[0], xy, 0);
    c = vmlaq_lane_f32(c, mcol[1], xy, 1);
    c = vmlaq_lane_f32(c, mcol[2], zw, 0);
    c = vmlaq_lane_f32(c, mcol[3], zw, 1);
    vst1q_f32(v->clip, c);
}
#endif

/* outside: w not positive, or a negative distance to a plane (near, far, guard band). (In NEON on
 * the transform's register it came out slower on the A9, 2026-11-02: VFP and NEON share one
 * pipeline there, and the result's way back to the ARM side waits for the whole chain.) */
HOT void outcode(fv *v)
{
    float cx = v->clip[0], cy = v->clip[1], cz = v->clip[2], cw = v->clip[3];
    v->out = (uint8_t)(neg(cw) | (bits(cw) == 0) | neg(cw + cz) | neg(cw - cz) | neg(cx - guard[0] * cw)
                       | neg(guard[1] * cw - cx) | neg(cy - guard[2] * cw) | neg(guard[3] * cw - cy));
    v->batch = 0, v->has_xy = 0;
}

/* screen position * 256, rounded: (clip.xy * rw) * k + o (rw spread over the vector within the
 * FPU: taken as a scalar operand it went to an ARM register and back after the division) */
HOT void screen_xy(const fv *v, float rw, int32_t xy[2])
{
#if defined(__ARM_NEON) && defined(__arm__)
    float32x2_t t = vmul_f32(vld1_f32(v->clip), vdup_n_f32(rw));
    t = vmul_f32(t, kxy);
    t = vadd_f32(t, oxy);
    t = vadd_f32(t, vdup_n_f32(MAGIC));
    vst1_s32(xy, vreinterpret_s32_u32(vsub_u32(vreinterpret_u32_f32(t), vdup_n_u32(0x4B400000u))));
#else
    xy[0] = rnd(v->clip[0] * rw * kx + ox);
    xy[1] = rnd(v->clip[1] * rw * ky + oy);
#endif
}

static inline float ld_f(const uint8_t *p)
{
    float f;
    memcpy(&f, p, 4);
    return f;
}

/* the direct path's position of element i (inside the array) through the transform */
HOT void direct_pos(long i, fv *v)
{
    const uint8_t *p = s_vtx.data + (size_t)i * s_vtx.stride;
#if defined(__ARM_NEON) && defined(__arm__)
    if (vtx_vec) {
        const float *f = (const float *)(const void *)p;
        transform_v(vld1_f32(f), s_vtx.size > 3 ? vld1_f32(f + 2) : vld1_lane_f32(f + 2, vdup_n_f32(1.0f), 0), v);
        return;
    }
    if (vtx_s16 && i <= last_vtx8) {
        /* four shorts, each exact as a float, the lanes the position lacks from (0, 0, 0, 1) */
        float32x4_t f = vcvtq_f32_s32(vmovl_s16(vreinterpret_s16_u8(vld1_u8(p))));
        f = vbslq_f32(pos_has, f, pos_def);
        transform_v(vget_low_f32(f), vget_high_f32(f), v);
        return;
    }
#endif
    if (vtx_s16) {
        int16_t c[4] = { 0, 0, 0, 1 };
        memcpy(c, p, (size_t)(2 * s_vtx.size));
        transform(c[0], c[1], c[2], c[3], v);
    } else {
        float x = ld_f(p), y = 0.0f, z = 0.0f, w = 1.0f;
        if (s_vtx.size > 1)
            y = ld_f(p + 4);
        if (s_vtx.size > 2)
            z = ld_f(p + 8);
        if (s_vtx.size > 3)
            w = ld_f(p + 12);
        transform(x, y, z, w, v);
    }
}

/* element i's position in the direct path's forms, (0, 0, 0, 1) where it has fewer values */
HOT void direct_xyzw(long i, float p[4])
{
    const uint8_t *q = s_vtx.data + (size_t)i * s_vtx.stride;
    p[0] = p[1] = p[2] = 0.0f, p[3] = 1.0f;
    for (int k = 0; k < s_vtx.size; k++) {
        if (vtx_s16) {
            int16_t h;
            memcpy(&h, q + 2 * k, 2);
            p[k] = h;
        } else
            p[k] = ld_f(q + 4 * k);
    }
}

/* the fast lighting's inputs of element i: its normal and its color */
HOT void lit_inputs(long i, float n[3], float c[4])
{
    if (i <= last_nrm) {
        const uint8_t *q = s_nrm.data + (size_t)i * s_nrm.stride;
        for (int k = 0; k < 3; k++) {
            if (nrm_kind == 1)
                n[k] = ld_f(q + 4 * k);
            else if (nrm_kind == 2) {
                int16_t h;
                memcpy(&h, q + 2 * k, 2);
                n[k] = (float)h * (1.0f / 32767.0f);
            } else
                n[k] = (float)(int8_t)q[k] * (1.0f / 127.0f);
        }
    } else
        memcpy(n, cur.normal, 3 * sizeof(float));
    if (i <= last_col) {
        const uint8_t *q = s_col.data + (size_t)i * s_col.stride;
        if (s_col.type == GL_FLOAT) {
            for (int k = 0; k < 3; k++)
                c[k] = ld_f(q + 4 * k);
            c[3] = s_col.size == 4 ? ld_f(q + 12) : 1.0f;
        } else
            for (int k = 0; k < 4; k++)
                c[k] = (float)q[k] * (1.0f / 255.0f);
    } else
        memcpy(c, cur.color, 4 * sizeof(float));
}

/* the fast lighting of one vertex: position p, normal nn, color c (lit4: the same, four at once) */
HOT void lit_color(const float p[4], const float nn[3], const float c[4], float out[4])
{
    const float *m = l_mv;
    float ex = m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12] * p[3];
    float ey = m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13] * p[3];
    float ez = m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14] * p[3];
    float nx = l_nm[0] * nn[0] + l_nm[1] * nn[1] + l_nm[2] * nn[2];
    float ny = l_nm[3] * nn[0] + l_nm[4] * nn[1] + l_nm[5] * nn[2];
    float nz = l_nm[6] * nn[0] + l_nm[7] * nn[1] + l_nm[8] * nn[2];
    if (l_norm) {
        float q = nx * nx + ny * ny + nz * nz;
        float il = q > 0.0f ? 1.0f / sqrtf(q) : 0.0f;
        nx = nx * il, ny = ny * il, nz = nz * il;
    }
    float am[3], dm[3], r[3];
    for (int k = 0; k < 3; k++) {
        am[k] = l_cm & 1 ? c[k] : l_amb[k];
        dm[k] = l_cm & 2 ? c[k] : l_dif[k];
        r[k] = (l_cm & 8 ? c[k] : l_emi[k]) + l_lm[k] * am[k];
    }
    for (int i = 0; i < l_n; i++) {
        const lit32_light *L = &l_lights[i];
        float att, ndl;
        if (L->point) {
            float dx = L->p[0] - ex, dy = L->p[1] - ey, dz = L->p[2] - ez;
            float dd = dx * dx + dy * dy + dz * dz;
            float dist = sqrtf(dd);
            float nd = nx * dx + ny * dy + nz * dz;
            float den = L->a[0] + L->a[1] * dist + L->a[2] * dd;
            den = den > 0.0f ? den : 1.0f;
            /* one division: 1 / (dist * den) gives both the attenuation and the normalized n.l */
            float inv = 1.0f / (dd > 0.0f ? dist * den : den);
            att = dd > 0.0f ? dist * inv : inv;
            ndl = nd > 0.0f ? nd * inv : 0.0f;
        } else {
            float nd = nx * L->p[0] + ny * L->p[1] + nz * L->p[2];
            att = 1.0f;
            ndl = nd > 0.0f ? nd : 0.0f;
        }
        for (int k = 0; k < 3; k++)
            r[k] = L->ambient ? r[k] + (att * (L->la[k] * am[k]) + ndl * (L->ld[k] * dm[k])) : r[k] + ndl * (L->ld[k] * dm[k]);
    }
    for (int k = 0; k < 3; k++)
        out[k] = clamp01f(r[k]);
    out[3] = clamp01f(l_cm & 2 ? c[3] : l_dif[3]);
}

HOT void direct_st(long i, fv *v);

/* a position's distance from the eye (points with distance attenuation, need_eyed: e_mv) */
HOT float eye_dist(const float p[4])
{
    const float *m = e_mv;
    float ex = m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12] * p[3];
    float ey = m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13] * p[3];
    float ez = m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14] * p[3];
    return sqrtf(ex * ex + ey * ey + ez * ez);
}

/* the eye z of a position, e_mv's third row in ch_fog's order */
HOT float eye_z(const float p[4])
{
    const float *m = e_mv;
    return m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14] * p[3];
}

/* the direct path's color, fog and texture coordinates of element i */
HOT void direct_attrs(long i, fv *v)
{
    const uint8_t *c = i <= last_col ? s_col.data + (size_t)i * s_col.stride : NULL;
    if (!c) {
        memcpy(v->col, cur_col, sizeof cur_col);
        v->cw = cur_cw, v->cw_ok = 2;
    } else if (s_col.type == GL_FLOAT) {
        v->col[0] = clamp01f(ld_f(c)), v->col[1] = clamp01f(ld_f(c + 4)), v->col[2] = clamp01f(ld_f(c + 8));
        v->col[3] = s_col.size == 4 ? clamp01f(ld_f(c + 12)) : 1.0f;
        v->cw_ok = 0;
    } else {
        memcpy(&v->cw, c, 4);
        v->cw_ok = 1;
    }
    v->fog = 255.0f, v->eyed = 0.0f;
    direct_st(i, v);
}

HOT void direct_st_u(long i, fv *v, int u);

/* the direct path's texture coordinates of element i */
HOT void direct_st(long i, fv *v)
{
    direct_st_u(i, v, 0);
    direct_st_u(i, v, 1);
}

/* stage u's */
HOT void direct_st_u(long i, fv *v, int u)
{
    {
        if (i <= last_tex[u]) {
            const uint8_t *t = s_tex[u].data + (size_t)i * s_tex[u].stride;
            if (raw_st[u])
                memcpy(v->st[u], t, sizeof v->st[u]);
            else if (tex_s16[u]) {
                int16_t c[2];
                memcpy(c, t, sizeof c);
#if defined(__ARM_NEON) && defined(__arm__)
                if (tex_affine[u]) {
                    /* fast_vertex's sums for (s, t, 0, 1), q being 1 */
                    float32x2_t r = vmul_n_f32(tcol[u][0], c[0]);
                    r = vmla_n_f32(r, tcol[u][1], c[1]);
                    r = vmla_n_f32(r, tcol[u][2], 0.0f);
                    r = vmla_n_f32(r, tcol[u][3], 1.0f);
                    vst1_f32(v->st[u], vmul_f32(r, tscale[u]));
                } else
#endif
                    tex_st(u, c[0], c[1], 0.0f, 1.0f, v->st[u]);
            } else if (tex_ident[u])
                v->st[u][0] = ld_f(t) * unit_scale[u][0], v->st[u][1] = ld_f(t + 4) * unit_scale[u][1];
            else
                tex_st(u, ld_f(t), ld_f(t + 4), 0.0f, 1.0f, v->st[u]);
        } else
            memcpy(v->st[u], cur_st[u], sizeof v->st[u]);
    }
}

/* the direct path: element i straight from the arrays; 0 where the model reads None */
HOT int vertex_direct(long i, fv *v)
{
    if (SKIP(2)) {
        v->out = 0, v->batch = 0, v->has_xy = 0;
        return 1;
    }
    if (i < 0 || i > last_vtx)
        return 0;
    if (lit32) {
        float p[4], n[3], c[4];
        direct_xyzw(i, p);
        transform(p[0], p[1], p[2], p[3], v);
        lit_inputs(i, n, c);
        lit_color(p, n, c, v->col);
        v->cw_ok = 0, v->fog = 255.0f, v->eyed = need_eyed ? eye_dist(p) : 0.0f;
        if (fog32)
            v->ez = eye_z(p), v->fog = fog32_of(v->ez);
        direct_st(i, v);
    } else {
        direct_pos(i, v);
        direct_attrs(i, v);
        if (need_eyed || fog32) {
            float p[4];
            direct_xyzw(i, p);
            if (need_eyed)
                v->eyed = eye_dist(p);
            if (fog32)
                v->ez = eye_z(p), v->fog = fog32_of(v->ez);
        }
    }
    outcode(v);
    /* inside, the vertex's screen position now: the triangle tests waited on the division */
    if (!v->out) {
        v->rw = 1.0f / v->clip[3];
        screen_xy(v, v->rw, v->xy);
        v->has_xy = 1;
    }
    return 1;
}

#if defined(__ARM_NEON) && defined(__arm__)
/* the IEEE square root by the VFP, without the library's errno check (its compare stalled the A9
 * until the VFP was done); the same value as the PC's sqrtf */
static inline float vsqrt(float x)
{
    float r;
    __asm__("vsqrt.f32 %0, %1" : "=t"(r) : "t"(x));
    return r;
}

/* c > 0 ? a : b, lane by lane (NaN: b, as the scalar code's compare) */
HOT float32x4_t gt0(float32x4_t c, float32x4_t a, float32x4_t b)
{
    return vbslq_f32(vcgtq_f32(c, vdupq_n_f32(0.0f)), a, b);
}

/* clamp01f lane by lane */
HOT float32x4_t clamp01q(float32x4_t x)
{
    uint32x4_t u = vreinterpretq_u32_f32(x);
    float32x4_t r = vbslq_f32(vcgtq_u32(u, vdupq_n_u32(0x3F800000u)), vdupq_n_f32(1.0f), x);
    return vbslq_f32(vcltq_s32(vreinterpretq_s32_u32(u), vdupq_n_s32(0)), vdupq_n_f32(0.0f), r);
}

/* The direct path in NEON: a draw's vertices in chunks, each stage a pass over the chunk with four
 * vertices a lane each, vertex_direct's operations lane by lane (the PC's path; the canonical logs
 * of the PC and of the ARM build under QEMU are compared). A group of four through every stage at
 * once spilled NEON registers and ran 400 instructions a vertex (OpenLara, 2026-11-09); a pass
 * keeps its matrix in registers and its formats' branches out of the loop. */
#define CHUNK 64
static struct {
    float p[4][CHUNK];                  /* the positions, by component */
    float c[4][CHUNK];                  /* clip */
    float rw[CHUNK];
    int32_t sx[CHUNK], sy[CHUNK];
    uint32_t out[CHUNK];
    float e[3][CHUNK], n[3][CHUNK];     /* the fast lighting: eye position, normal */
    float ed[CHUNK];                    /* the eye distance (points with distance attenuation: need_eyed) */
    float ez[CHUNK], fg[CHUNK];         /* the eye z and the fog factor (fog32: ch_fog) */
    float vc[4][CHUNK], col[4][CHUNK];  /* the vertex color, the lit color */
    float dd[CHUNK], dist[CHUNK], nd[CHUNK], q[CHUNK];
    uint32_t cw[CHUNK];
    float s[2][CHUNK], t[2][CHUNK];
    int st_ok[2];                       /* stage u's coordinates are in s, t */
} ch __attribute__((aligned(16)));

#define LD(a, k) vld1q_f32((a) + (k))
#define ST(a, k, x) vst1q_f32((a) + (k), (x))

/* positions -> ch.p, elements ix[0..m) (m a multiple of 4), the chunk's last element top: each
 * vertex's values loaded into its lane (vld3/vld4 to one lane) */
APART void ch_positions(const uint32_t *ix, int m, uint32_t top)
{
    const uint8_t *d = s_vtx.data;
    size_t st = s_vtx.stride;
    int n = s_vtx.size;
    if (vtx_s16 && n >= 3 && (long)top <= last_vtx) {
        /* (each structure's members by name: GCC 10 kept a structure indexed in a loop on the stack,
         * a NEON store and load in between that stalled the A9) */
        float32x4_t one = vdupq_n_f32(1.0f);
        if (n == 4)
            for (int k = 0; k < m; k += 4) {
                int16x4x4_t h;
                h = vld4_dup_s16((const int16_t *)(const void *)(d + (size_t)ix[k] * st));
                h = vld4_lane_s16((const int16_t *)(const void *)(d + (size_t)ix[k + 1] * st), h, 1);
                h = vld4_lane_s16((const int16_t *)(const void *)(d + (size_t)ix[k + 2] * st), h, 2);
                h = vld4_lane_s16((const int16_t *)(const void *)(d + (size_t)ix[k + 3] * st), h, 3);
                ST(ch.p[0], k, vcvtq_f32_s32(vmovl_s16(h.val[0])));
                ST(ch.p[1], k, vcvtq_f32_s32(vmovl_s16(h.val[1])));
                ST(ch.p[2], k, vcvtq_f32_s32(vmovl_s16(h.val[2])));
                ST(ch.p[3], k, vcvtq_f32_s32(vmovl_s16(h.val[3])));
            }
        else
            for (int k = 0; k < m; k += 4) {
                int16x4x3_t h;
                h = vld3_dup_s16((const int16_t *)(const void *)(d + (size_t)ix[k] * st));
                h = vld3_lane_s16((const int16_t *)(const void *)(d + (size_t)ix[k + 1] * st), h, 1);
                h = vld3_lane_s16((const int16_t *)(const void *)(d + (size_t)ix[k + 2] * st), h, 2);
                h = vld3_lane_s16((const int16_t *)(const void *)(d + (size_t)ix[k + 3] * st), h, 3);
                ST(ch.p[0], k, vcvtq_f32_s32(vmovl_s16(h.val[0])));
                ST(ch.p[1], k, vcvtq_f32_s32(vmovl_s16(h.val[1])));
                ST(ch.p[2], k, vcvtq_f32_s32(vmovl_s16(h.val[2])));
                ST(ch.p[3], k, one);
            }
        return;
    }
    if (vtx_vec && (long)top <= last_vtx) {
        float32x4_t one = vdupq_n_f32(1.0f);
        /* two vertices to a pair of doubleword registers each (ARMv7 has no quadword dup loads) */
        if (n == 4)
            for (int k = 0; k < m; k += 4) {
                float32x2x4_t a = vld4_dup_f32((const float *)(const void *)(d + (size_t)ix[k] * st));
                a = vld4_lane_f32((const float *)(const void *)(d + (size_t)ix[k + 1] * st), a, 1);
                float32x2x4_t b = vld4_dup_f32((const float *)(const void *)(d + (size_t)ix[k + 2] * st));
                b = vld4_lane_f32((const float *)(const void *)(d + (size_t)ix[k + 3] * st), b, 1);
                ST(ch.p[0], k, vcombine_f32(a.val[0], b.val[0])), ST(ch.p[1], k, vcombine_f32(a.val[1], b.val[1]));
                ST(ch.p[2], k, vcombine_f32(a.val[2], b.val[2])), ST(ch.p[3], k, vcombine_f32(a.val[3], b.val[3]));
            }
        else
            for (int k = 0; k < m; k += 4) {
                float32x2x3_t a = vld3_dup_f32((const float *)(const void *)(d + (size_t)ix[k] * st));
                a = vld3_lane_f32((const float *)(const void *)(d + (size_t)ix[k + 1] * st), a, 1);
                float32x2x3_t b = vld3_dup_f32((const float *)(const void *)(d + (size_t)ix[k + 2] * st));
                b = vld3_lane_f32((const float *)(const void *)(d + (size_t)ix[k + 3] * st), b, 1);
                ST(ch.p[0], k, vcombine_f32(a.val[0], b.val[0])), ST(ch.p[1], k, vcombine_f32(a.val[1], b.val[1]));
                ST(ch.p[2], k, vcombine_f32(a.val[2], b.val[2])), ST(ch.p[3], k, one);
            }
        return;
    }
    for (int k = 0; k < m; k++) {
        float p[4];
        direct_xyzw(ix[k], p);
        for (int c = 0; c < 4; c++)
            ch.p[c][k] = p[c];
    }
}

/* ch.p -> clip ch.c, outcode, 1 / w, screen position (transform, outcode and screen_xy lane by lane) */
/* the eye distances of an unlit chunk's positions (points with distance attenuation: e_mv; with
 * the fast lighting ch_lit gives them) -> ch.ed */
APART void ch_eyed(int m)
{
    float32x4_t m0 = vld1q_f32(e_mv), m1 = vld1q_f32(e_mv + 4), m2 = vld1q_f32(e_mv + 8), m3 = vld1q_f32(e_mv + 12);
    for (int k = 0; k < m; k += 4) {
        float32x4_t x = LD(ch.p[0], k), y = LD(ch.p[1], k), z = LD(ch.p[2], k), w = LD(ch.p[3], k);
        float32x4_t ex = vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(x, vget_low_f32(m0), 0), y, vget_low_f32(m1), 0),
                                                       z, vget_low_f32(m2), 0), w, vget_low_f32(m3), 0);
        float32x4_t ey = vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(x, vget_low_f32(m0), 1), y, vget_low_f32(m1), 1),
                                                       z, vget_low_f32(m2), 1), w, vget_low_f32(m3), 1);
        float32x4_t ez = vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(x, vget_high_f32(m0), 0), y, vget_high_f32(m1), 0),
                                                       z, vget_high_f32(m2), 0), w, vget_high_f32(m3), 0);
        ST(ch.dd, k, vmlaq_f32(vmlaq_f32(vmulq_f32(ex, ex), ey, ey), ez, ez));
    }
    for (int k = 0; k < m; k++)
        ch.ed[k] = sqrtf(ch.dd[k]);
}

/* the eye z of the chunk's positions (e_mv's third row, eye_z's order) and the fog factors by
 * fog32's table -> ch.ez, ch.fg (the table a vertex at a time: the whole chunk's eye z stored first,
 * so that the ARM's loads do not wait for NEON's stores) */
APART void ch_fog(int m)
{
    float32x4_t m0 = vld1q_f32(e_mv), m1 = vld1q_f32(e_mv + 4), m2 = vld1q_f32(e_mv + 8), m3 = vld1q_f32(e_mv + 12);
    for (int k = 0; k < m; k += 4) {
        float32x4_t x = LD(ch.p[0], k), y = LD(ch.p[1], k), z = LD(ch.p[2], k), w = LD(ch.p[3], k);
        ST(ch.ez, k, vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(x, vget_high_f32(m0), 0), y, vget_high_f32(m1), 0),
                                                   z, vget_high_f32(m2), 0), w, vget_high_f32(m3), 0));
    }
    for (int k = 0; k < m; k++)
        ch.fg[k] = fog32_of(ch.ez[k]);
}

APART void ch_clip(int m)
{
    float32x4_t m0 = vld1q_f32(mvp), m1 = vld1q_f32(mvp + 4), m2 = vld1q_f32(mvp + 8), m3 = vld1q_f32(mvp + 12);
    for (int k = 0; k < m; k += 4) {
        float32x4_t x = LD(ch.p[0], k), y = LD(ch.p[1], k), z = LD(ch.p[2], k), w = LD(ch.p[3], k);
        ST(ch.c[0], k, vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(x, vget_low_f32(m0), 0), y, vget_low_f32(m1), 0),
                                                     z, vget_low_f32(m2), 0), w, vget_low_f32(m3), 0));
        ST(ch.c[1], k, vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(x, vget_low_f32(m0), 1), y, vget_low_f32(m1), 1),
                                                     z, vget_low_f32(m2), 1), w, vget_low_f32(m3), 1));
        ST(ch.c[2], k, vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(x, vget_high_f32(m0), 0), y, vget_high_f32(m1), 0),
                                                     z, vget_high_f32(m2), 0), w, vget_high_f32(m3), 0));
        ST(ch.c[3], k, vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(x, vget_high_f32(m0), 1), y, vget_high_f32(m1), 1),
                                                     z, vget_high_f32(m2), 1), w, vget_high_f32(m3), 1));
    }
    float32x4_t g0 = vdupq_n_f32(guard[0]), g1 = vdupq_n_f32(guard[1]), g2 = vdupq_n_f32(guard[2]), g3 = vdupq_n_f32(guard[3]);
    for (int k = 0; k < m; k += 4) {
        float32x4_t cx = LD(ch.c[0], k), cy = LD(ch.c[1], k), cz = LD(ch.c[2], k), cw = LD(ch.c[3], k);
        /* the sign bits of w and the planes' distances, w zero */
        uint32x4_t sg = vreinterpretq_u32_f32(cw);
        sg = vorrq_u32(sg, vreinterpretq_u32_f32(vaddq_f32(cw, cz)));
        sg = vorrq_u32(sg, vreinterpretq_u32_f32(vsubq_f32(cw, cz)));
        sg = vorrq_u32(sg, vreinterpretq_u32_f32(vsubq_f32(cx, vmulq_f32(cw, g0))));
        sg = vorrq_u32(sg, vreinterpretq_u32_f32(vsubq_f32(vmulq_f32(cw, g1), cx)));
        sg = vorrq_u32(sg, vreinterpretq_u32_f32(vsubq_f32(cy, vmulq_f32(cw, g2))));
        sg = vorrq_u32(sg, vreinterpretq_u32_f32(vsubq_f32(vmulq_f32(cw, g3), cy)));
        vst1q_u32(ch.out + k, vorrq_u32(vshrq_n_u32(sg, 31), vshrq_n_u32(vceqq_u32(vreinterpretq_u32_f32(cw), vdupq_n_u32(0)), 31)));
    }
    /* 1 / w by the VFP's division (the screen position of a vertex outside is not read) */
    for (int k = 0; k < m; k++)
        ch.rw[k] = 1.0f / ch.c[3][k];
    float32x4_t vkx = vdupq_n_f32(kx), vky = vdupq_n_f32(ky), vox = vdupq_n_f32(ox), voy = vdupq_n_f32(oy);
    float32x4_t mg = vdupq_n_f32(MAGIC);
    uint32x4_t mb = vdupq_n_u32(0x4B400000u);
    for (int k = 0; k < m; k += 4) {
        float32x4_t r = LD(ch.rw, k);
        float32x4_t sx = vaddq_f32(vaddq_f32(vmulq_f32(vmulq_f32(LD(ch.c[0], k), r), vkx), vox), mg);
        float32x4_t sy = vaddq_f32(vaddq_f32(vmulq_f32(vmulq_f32(LD(ch.c[1], k), r), vky), voy), mg);
        vst1q_s32(ch.sx + k, vreinterpretq_s32_u32(vsubq_u32(vreinterpretq_u32_f32(sx), mb)));
        vst1q_s32(ch.sy + k, vreinterpretq_s32_u32(vsubq_u32(vreinterpretq_u32_f32(sy), mb)));
    }
}

/* the fast lighting's inputs -> ch.n (normals), ch.vc (colors), each vertex's into its lane */
APART void ch_lit_inputs(const uint32_t *ix, int m, uint32_t top)
{
    if (nrm_kind == 2 && (long)top <= last_nrm) {
        const uint8_t *d = s_nrm.data;
        size_t st = s_nrm.stride;
        float32x4_t sc = vdupq_n_f32(1.0f / 32767.0f);
        for (int k = 0; k < m; k += 4) {
            int16x4x3_t h;
            h = vld3_dup_s16((const int16_t *)(const void *)(d + (size_t)ix[k] * st));
            h = vld3_lane_s16((const int16_t *)(const void *)(d + (size_t)ix[k + 1] * st), h, 1);
            h = vld3_lane_s16((const int16_t *)(const void *)(d + (size_t)ix[k + 2] * st), h, 2);
            h = vld3_lane_s16((const int16_t *)(const void *)(d + (size_t)ix[k + 3] * st), h, 3);
            ST(ch.n[0], k, vmulq_f32(vcvtq_f32_s32(vmovl_s16(h.val[0])), sc));
            ST(ch.n[1], k, vmulq_f32(vcvtq_f32_s32(vmovl_s16(h.val[1])), sc));
            ST(ch.n[2], k, vmulq_f32(vcvtq_f32_s32(vmovl_s16(h.val[2])), sc));
        }
    } else if (nrm_kind == 1 && (long)top <= last_nrm) {
        const uint8_t *d = s_nrm.data;
        size_t st = s_nrm.stride;
        for (int k = 0; k < m; k += 4) {
            float32x2x3_t a = vld3_dup_f32((const float *)(const void *)(d + (size_t)ix[k] * st));
            a = vld3_lane_f32((const float *)(const void *)(d + (size_t)ix[k + 1] * st), a, 1);
            float32x2x3_t b = vld3_dup_f32((const float *)(const void *)(d + (size_t)ix[k + 2] * st));
            b = vld3_lane_f32((const float *)(const void *)(d + (size_t)ix[k + 3] * st), b, 1);
            ST(ch.n[0], k, vcombine_f32(a.val[0], b.val[0])), ST(ch.n[1], k, vcombine_f32(a.val[1], b.val[1]));
            ST(ch.n[2], k, vcombine_f32(a.val[2], b.val[2]));
        }
    } else if (nrm_kind == 0) {
        for (int c = 0; c < 3; c++)
            for (int k = 0; k < m; k += 4)
                ST(ch.n[c], k, vdupq_n_f32(cur.normal[c]));
    } else
        for (int k = 0; k < m; k++) {
            float n[3], c[4];
            lit_inputs(ix[k], n, c);
            for (int j = 0; j < 3; j++)
                ch.n[j][k] = n[j];
        }
    if (s_col.on && s_col.type == GL_UNSIGNED_BYTE && (long)top <= last_col) {
        const uint8_t *d = s_col.data;
        size_t st = s_col.stride;
        float32x4_t sc = vdupq_n_f32(1.0f / 255.0f);
        for (int k = 0; k < m; k += 4) {
            /* the four vertices' words, then the bytes of each channel by zipping */
            uint32x4_t w = vld1q_dup_u32((const uint32_t *)(const void *)(d + (size_t)ix[k] * st));
            w = vld1q_lane_u32((const uint32_t *)(const void *)(d + (size_t)ix[k + 1] * st), w, 1);
            w = vld1q_lane_u32((const uint32_t *)(const void *)(d + (size_t)ix[k + 2] * st), w, 2);
            w = vld1q_lane_u32((const uint32_t *)(const void *)(d + (size_t)ix[k + 3] * st), w, 3);
            uint32x4_t m8 = vdupq_n_u32(255);
            ST(ch.vc[0], k, vmulq_f32(vcvtq_f32_u32(vandq_u32(w, m8)), sc));
            ST(ch.vc[1], k, vmulq_f32(vcvtq_f32_u32(vandq_u32(vshrq_n_u32(w, 8), m8)), sc));
            ST(ch.vc[2], k, vmulq_f32(vcvtq_f32_u32(vandq_u32(vshrq_n_u32(w, 16), m8)), sc));
            ST(ch.vc[3], k, vmulq_f32(vcvtq_f32_u32(vshrq_n_u32(w, 24)), sc));
        }
    } else if (!s_col.on) {
        for (int c = 0; c < 4; c++)
            for (int k = 0; k < m; k += 4)
                ST(ch.vc[c], k, vdupq_n_f32(cur.color[c]));
    } else
        for (int k = 0; k < m; k++) {
            float n[3], c[4];
            lit_inputs(ix[k], n, c);
            for (int j = 0; j < 4; j++)
                ch.vc[j][k] = c[j];
        }
}

/* the fast lighting (lit_color lane by lane) -> ch.col, ch.cw */
APART void ch_lit(const uint32_t *ix, int m, uint32_t top)
{
    ch_lit_inputs(ix, m, top);
    {
        float32x4_t m0 = vld1q_f32(l_mv), m1 = vld1q_f32(l_mv + 4), m2 = vld1q_f32(l_mv + 8), m3 = vld1q_f32(l_mv + 12);
        for (int k = 0; k < m; k += 4) {
            float32x4_t x = LD(ch.p[0], k), y = LD(ch.p[1], k), z = LD(ch.p[2], k), w = LD(ch.p[3], k);
            ST(ch.e[0], k, vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(x, vget_low_f32(m0), 0), y, vget_low_f32(m1), 0),
                                                         z, vget_low_f32(m2), 0), w, vget_low_f32(m3), 0));
            ST(ch.e[1], k, vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(x, vget_low_f32(m0), 1), y, vget_low_f32(m1), 1),
                                                         z, vget_low_f32(m2), 1), w, vget_low_f32(m3), 1));
            ST(ch.e[2], k, vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(x, vget_high_f32(m0), 0), y, vget_high_f32(m1), 0),
                                                         z, vget_high_f32(m2), 0), w, vget_high_f32(m3), 0));
            float32x4_t nx = LD(ch.n[0], k), ny = LD(ch.n[1], k), nz = LD(ch.n[2], k);
            for (int c = 0; c < 3; c++)
                ST(ch.n[c], k, vmlaq_n_f32(vmlaq_n_f32(vmulq_n_f32(nx, l_nm[3 * c]), ny, l_nm[3 * c + 1]), nz, l_nm[3 * c + 2]));
        }
    }
    if (need_eyed)
        for (int k = 0; k < m; k++)
            ch.ed[k] = sqrtf(ch.e[0][k] * ch.e[0][k] + ch.e[1][k] * ch.e[1][k] + ch.e[2][k] * ch.e[2][k]);
    if (l_norm) {
        for (int k = 0; k < m; k += 4) {
            float32x4_t x = LD(ch.n[0], k), y = LD(ch.n[1], k), z = LD(ch.n[2], k);
            ST(ch.dd, k, vmlaq_f32(vmlaq_f32(vmulq_f32(x, x), y, y), z, z));
        }
        for (int k = 0; k < m; k++)
            ch.q[k] = 1.0f / vsqrt(ch.dd[k]);
        for (int k = 0; k < m; k += 4) {
            float32x4_t il = gt0(LD(ch.dd, k), LD(ch.q, k), vdupq_n_f32(0.0f));
            for (int c = 0; c < 3; c++)
                ST(ch.n[c], k, vmulq_f32(LD(ch.n[c], k), il));
        }
    }
    /* r = emission + ambient of the scene, the material's or the vertex's */
    for (int c = 0; c < 3; c++) {
        float32x4_t amc = vdupq_n_f32(l_amb[c]), emc = vdupq_n_f32(l_emi[c]);
        for (int k = 0; k < m; k += 4) {
            float32x4_t am = l_cm & 1 ? LD(ch.vc[c], k) : amc;
            ST(ch.col[c], k, vmlaq_n_f32(l_cm & 8 ? LD(ch.vc[c], k) : emc, am, l_lm[c]));
        }
    }
    for (int i = 0; i < l_n; i++) {
        const lit32_light *L = &l_lights[i];
        float32x4_t zero = vdupq_n_f32(0.0f);
        if (L->point) {
            float32x4_t px = vdupq_n_f32(L->p[0]), py = vdupq_n_f32(L->p[1]), pz = vdupq_n_f32(L->p[2]);
            for (int k = 0; k < m; k += 4) {
                float32x4_t dx = vsubq_f32(px, LD(ch.e[0], k)), dy = vsubq_f32(py, LD(ch.e[1], k)), dz = vsubq_f32(pz, LD(ch.e[2], k));
                ST(ch.dd, k, vmlaq_f32(vmlaq_f32(vmulq_f32(dx, dx), dy, dy), dz, dz));
                ST(ch.nd, k, vmlaq_f32(vmlaq_f32(vmulq_f32(LD(ch.n[0], k), dx), LD(ch.n[1], k), dy), LD(ch.n[2], k), dz));
            }
            for (int k = 0; k < m; k++)
                ch.dist[k] = vsqrt(ch.dd[k]);
            float32x4_t a0 = vdupq_n_f32(L->a[0]), one = vdupq_n_f32(1.0f);
            float a1 = L->a[1], a2 = L->a[2];
            for (int k = 0; k < m; k += 4) {
                float32x4_t dd = LD(ch.dd, k), dist = LD(ch.dist, k);
                float32x4_t den = vmlaq_n_f32(vmlaq_n_f32(a0, dist, a1), dd, a2);
                den = gt0(den, den, one);
                ST(ch.q, k, gt0(dd, vmulq_f32(dist, den), den));
            }
            for (int k = 0; k < m; k++)
                ch.q[k] = 1.0f / ch.q[k];
            /* n.l and the attenuation into nd and q */
            for (int k = 0; k < m; k += 4) {
                float32x4_t inv = LD(ch.q, k), nd = LD(ch.nd, k);
                ST(ch.q, k, gt0(LD(ch.dd, k), vmulq_f32(LD(ch.dist, k), inv), inv));
                ST(ch.nd, k, gt0(nd, vmulq_f32(nd, inv), zero));
            }
        } else
            for (int k = 0; k < m; k += 4) {
                float32x4_t nd = vmlaq_n_f32(vmlaq_n_f32(vmulq_n_f32(LD(ch.n[0], k), L->p[0]), LD(ch.n[1], k), L->p[1]),
                                             LD(ch.n[2], k), L->p[2]);
                ST(ch.nd, k, gt0(nd, nd, zero));
                ST(ch.q, k, vdupq_n_f32(1.0f));
            }
        /* r += att * (la * am) + ndl * (ld * dm), each channel; a light without ambient adds the
         * diffuse term alone (lit_color likewise) */
        for (int c = 0; c < 3; c++) {
            float la = L->la[c], ld = L->ld[c];
            float32x4_t amc = vdupq_n_f32(l_amb[c]), dmc = vdupq_n_f32(l_dif[c]);
            float *col = ch.col[c];
            const float *vc = ch.vc[c];
            if (L->ambient)
                for (int k = 0; k < m; k += 4) {
                    float32x4_t am = l_cm & 1 ? LD(vc, k) : amc, dm = l_cm & 2 ? LD(vc, k) : dmc;
                    ST(col, k, vaddq_f32(LD(col, k), vaddq_f32(vmulq_f32(LD(ch.q, k), vmulq_n_f32(am, la)),
                                                               vmulq_f32(LD(ch.nd, k), vmulq_n_f32(dm, ld)))));
                }
            else
                for (int k = 0; k < m; k += 4) {
                    float32x4_t dm = l_cm & 2 ? LD(vc, k) : dmc;
                    ST(col, k, vaddq_f32(LD(col, k), vmulq_f32(LD(ch.nd, k), vmulq_n_f32(dm, ld))));
                }
        }
    }
    /* clamped; the packed word (color_word's: c * 255, rounded) */
    float32x4_t mg = vdupq_n_f32(MAGIC), a3 = vdupq_n_f32(l_dif[3]);
    uint32x4_t mb = vdupq_n_u32(0x4B400000u);
    for (int k = 0; k < m; k += 4) {
        float32x4_t r = clamp01q(LD(ch.col[0], k)), g = clamp01q(LD(ch.col[1], k)), b = clamp01q(LD(ch.col[2], k));
        float32x4_t a = clamp01q(l_cm & 2 ? LD(ch.vc[3], k) : a3);
        ST(ch.col[0], k, r), ST(ch.col[1], k, g), ST(ch.col[2], k, b), ST(ch.col[3], k, a);
        uint32x4_t w = vsubq_u32(vreinterpretq_u32_f32(vaddq_f32(vmulq_n_f32(r, 255.0f), mg)), mb);
        w = vorrq_u32(w, vshlq_n_u32(vsubq_u32(vreinterpretq_u32_f32(vaddq_f32(vmulq_n_f32(g, 255.0f), mg)), mb), 8));
        w = vorrq_u32(w, vshlq_n_u32(vsubq_u32(vreinterpretq_u32_f32(vaddq_f32(vmulq_n_f32(b, 255.0f), mg)), mb), 16));
        w = vorrq_u32(w, vshlq_n_u32(vsubq_u32(vreinterpretq_u32_f32(vaddq_f32(vmulq_n_f32(a, 255.0f), mg)), mb), 24));
        vst1q_u32(ch.cw + k, w);
    }
}

/* stage u's texture coordinates -> ch.s, ch.t where four elements at a time can take them
 * (shorts, or floats scaled; direct_st_u's operations lane by lane), else ch.st_ok[u] 0 */
APART void ch_tex(const uint32_t *ix, int m, uint32_t top, int u)
{
    if (last_tex[u] < 0) {
        /* no array (or an unused stage): the current coordinates in every lane */
        for (int k = 0; k < m; k += 4)
            ST(ch.s[u], k, vdupq_n_f32(cur_st[u][0])), ST(ch.t[u], k, vdupq_n_f32(cur_st[u][1]));
        ch.st_ok[u] = 1;
        return;
    }
    ch.st_ok[u] = (long)top <= last_tex[u] && (tex_ident[u] || (tex_s16[u] && tex_affine[u]));
    if (!ch.st_ok[u])
        return;
    const uint8_t *d = s_tex[u].data;
    size_t st = s_tex[u].stride;
    if (raw_st[u]) {
        /* floats as they came (direct_st_u's copy, the bits unchanged) */
        for (int k = 0; k < m; k += 4) {
            float32x2x2_t a = vld2_dup_f32((const float *)(const void *)(d + (size_t)ix[k] * st));
            a = vld2_lane_f32((const float *)(const void *)(d + (size_t)ix[k + 1] * st), a, 1);
            float32x2x2_t b = vld2_dup_f32((const float *)(const void *)(d + (size_t)ix[k + 2] * st));
            b = vld2_lane_f32((const float *)(const void *)(d + (size_t)ix[k + 3] * st), b, 1);
            ST(ch.s[u], k, vcombine_f32(a.val[0], b.val[0]));
            ST(ch.t[u], k, vcombine_f32(a.val[1], b.val[1]));
        }
        return;
    }
    const float *mt = texm[u];
    for (int k = 0; k < m; k += 4) {
        float32x4_t sv, tv;
        if (tex_s16[u]) {
            int16x4x2_t h;
            h = vld2_dup_s16((const int16_t *)(const void *)(d + (size_t)ix[k] * st));
            h = vld2_lane_s16((const int16_t *)(const void *)(d + (size_t)ix[k + 1] * st), h, 1);
            h = vld2_lane_s16((const int16_t *)(const void *)(d + (size_t)ix[k + 2] * st), h, 2);
            h = vld2_lane_s16((const int16_t *)(const void *)(d + (size_t)ix[k + 3] * st), h, 3);
            sv = vcvtq_f32_s32(vmovl_s16(h.val[0])), tv = vcvtq_f32_s32(vmovl_s16(h.val[1]));
        } else {
            float32x2x2_t a = vld2_dup_f32((const float *)(const void *)(d + (size_t)ix[k] * st));
            a = vld2_lane_f32((const float *)(const void *)(d + (size_t)ix[k + 1] * st), a, 1);
            float32x2x2_t b = vld2_dup_f32((const float *)(const void *)(d + (size_t)ix[k + 2] * st));
            b = vld2_lane_f32((const float *)(const void *)(d + (size_t)ix[k + 3] * st), b, 1);
            sv = vcombine_f32(a.val[0], b.val[0]), tv = vcombine_f32(a.val[1], b.val[1]);
        }
        if (!tex_ident[u]) {
            /* fast_vertex's sums for (s, t, 0, 1), q being 1 */
            float32x4_t zero = vdupq_n_f32(0.0f), one = vdupq_n_f32(1.0f);
            float32x4_t s2 = vmlaq_n_f32(vmlaq_n_f32(vmlaq_n_f32(vmulq_n_f32(sv, mt[0]), tv, mt[4]), zero, mt[8]), one, mt[12]);
            float32x4_t t2 = vmlaq_n_f32(vmlaq_n_f32(vmlaq_n_f32(vmulq_n_f32(sv, mt[1]), tv, mt[5]), zero, mt[9]), one, mt[13]);
            sv = s2, tv = t2;
        }
        ST(ch.s[u], k, vmulq_n_f32(sv, unit_scale[u][0]));
        ST(ch.t[u], k, vmulq_n_f32(tv, unit_scale[u][1]));
    }
}

/* the chunk into the vertices v[0..m): each vertex's fields from its lane (vst4 from one lane) */
APART void ch_write(const uint32_t *ix, int m, fv *v)
{
    /* the colors without lighting: byte words as they came, else the current color, which the loop
     * below replaces where an element has its own (colfix: those groups; the loop reads nothing back
     * from what NEON stored: an ARM load waits until a NEON store to the same place has drained) */
    int bytes = !lit32 && s_col.on && s_col.type == GL_UNSIGNED_BYTE;
    int both_st = ch.st_ok[0] && ch.st_ok[1], any = !both_st;
    uint8_t colfix[CHUNK / 4];
    float32x4_t zero = vdupq_n_f32(0.0f), fog = vdupq_n_f32(255.0f);
    float32x4_t cur0 = vdupq_n_f32(cur_col[0]), cur1 = vdupq_n_f32(cur_col[1]), cur2 = vdupq_n_f32(cur_col[2]);
    float32x4_t cur3 = vdupq_n_f32(cur_col[3]);
    /* four columns c0..c3 (a value of four vertices each) as the vertices' rows at p0..p3: one
     * transpose, then each row's halves stored (named registers only: GCC 10 put arrays and
     * structures of NEON registers on the stack, a store and a load more for every value) */
#define ROWS(c0, c1, c2, c3, p0, p1, p2, p3) do { \
        float32x4x2_t a_ = vtrnq_f32(c0, c1), b_ = vtrnq_f32(c2, c3); \
        vst1_f32(p0, vget_low_f32(a_.val[0])), vst1_f32((p0) + 2, vget_low_f32(b_.val[0])); \
        vst1_f32(p1, vget_low_f32(a_.val[1])), vst1_f32((p1) + 2, vget_low_f32(b_.val[1])); \
        vst1_f32(p2, vget_high_f32(a_.val[0])), vst1_f32((p2) + 2, vget_high_f32(b_.val[0])); \
        vst1_f32(p3, vget_high_f32(a_.val[1])), vst1_f32((p3) + 2, vget_high_f32(b_.val[1])); } while (0)
#define F(p) ((float *)(void *)(p))
    /* the first group's records into the cache, then each group's next: written in whole lines,
     * the A9 streams them past its L1, and the triangles' first reads missed (all of a chunk's at
     * once stalled on the few line fills the A9 keeps) */
    for (const uint8_t *q = (const uint8_t *)v, *e = (const uint8_t *)(v + 4); q < e; q += 32)
        __builtin_prefetch(q, 1);
    for (int k = 0; k < m; k += 4) {
        fv *v0 = &v[k], *v1 = v0 + 1, *v2 = v0 + 2, *v3 = v0 + 3;
        if (k + 4 < m)
            for (const uint8_t *q = (const uint8_t *)(v + k + 4), *e = (const uint8_t *)(v + k + 8); q < e; q += 32)
                __builtin_prefetch(q, 1);
        ROWS(LD(ch.c[0], k), LD(ch.c[1], k), LD(ch.c[2], k), LD(ch.c[3], k), v0->clip, v1->clip, v2->clip, v3->clip);
        ROWS(vreinterpretq_f32_s32(vld1q_s32(ch.sx + k)), vreinterpretq_f32_s32(vld1q_s32(ch.sy + k)), LD(ch.rw, k),
             fog32 ? LD(ch.fg, k) : fog, F(v0->xy), F(v1->xy), F(v2->xy), F(v3->xy));
        if (fog32) {
            float32x4_t ez = LD(ch.ez, k);
            vst1q_lane_f32(&v0->ez, ez, 0), vst1q_lane_f32(&v1->ez, ez, 1);
            vst1q_lane_f32(&v2->ez, ez, 2), vst1q_lane_f32(&v3->ez, ez, 3);
        }
        uint32x4_t okw = vdupq_n_u32(2), cwv = vdupq_n_u32(cur_cw);
        colfix[k / 4] = !lit32 && s_col.on;
        if (lit32) {
            cwv = vld1q_u32(ch.cw + k);
            ROWS(LD(ch.col[0], k), LD(ch.col[1], k), LD(ch.col[2], k), LD(ch.col[3], k), v0->col, v1->col, v2->col, v3->col);
        } else {
            if (bytes && (long)ix[k] <= last_col && (long)ix[k + 1] <= last_col && (long)ix[k + 2] <= last_col
                && (long)ix[k + 3] <= last_col) {
                const uint8_t *d = s_col.data;
                size_t st = s_col.stride;
                cwv = vld1q_dup_u32((const uint32_t *)(const void *)(d + (size_t)ix[k] * st));
                cwv = vld1q_lane_u32((const uint32_t *)(const void *)(d + (size_t)ix[k + 1] * st), cwv, 1);
                cwv = vld1q_lane_u32((const uint32_t *)(const void *)(d + (size_t)ix[k + 2] * st), cwv, 2);
                cwv = vld1q_lane_u32((const uint32_t *)(const void *)(d + (size_t)ix[k + 3] * st), cwv, 3);
                okw = vdupq_n_u32(1);
                colfix[k / 4] = 0;
            } else
                ROWS(cur0, cur1, cur2, cur3, v0->col, v1->col, v2->col, v3->col);
        }
        any |= colfix[k / 4];
        /* cw, eyed (0 but for points with attenuation: ch_lit's or ch_eyed's), slot, batch 0 */
        ROWS(vreinterpretq_f32_u32(cwv), need_eyed ? LD(ch.ed, k) : zero, zero, zero, F(&v0->cw), F(&v1->cw),
             F(&v2->cw), F(&v3->cw));
        if (both_st)
            ROWS(LD(ch.s[0], k), LD(ch.t[0], k), LD(ch.s[1], k), LD(ch.t[1], k), &v0->st[0][0], &v1->st[0][0], &v2->st[0][0],
                 &v3->st[0][0]);
        /* cw_ok, out, has_xy, the pad byte */
        uint32x4_t out = vld1q_u32(ch.out + k), has = vandq_u32(vceqq_u32(out, vdupq_n_u32(0)), vdupq_n_u32(1));
        uint32x4_t fl = vorrq_u32(okw, vorrq_u32(vshlq_n_u32(out, 8), vshlq_n_u32(has, 16)));
        vst1q_lane_u32((uint32_t *)(void *)&v0->cw_ok, fl, 0);
        vst1q_lane_u32((uint32_t *)(void *)&v1->cw_ok, fl, 1);
        vst1q_lane_u32((uint32_t *)(void *)&v2->cw_ok, fl, 2);
        vst1q_lane_u32((uint32_t *)(void *)&v3->cw_ok, fl, 3);
    }
#undef ROWS
#undef F
    if (!any)
        return;
    for (int k = 0; k < m; k++) {
        fv *f = &v[k];
        long i = ix[k];
        if (colfix[k / 4] && i <= last_col) {
            /* a float color, or bytes in a group with an element without one */
            const uint8_t *c = s_col.data + (size_t)i * s_col.stride;
            if (s_col.type == GL_UNSIGNED_BYTE) {
                memcpy(&f->cw, c, 4);
                f->cw_ok = 1;
            } else {
                f->col[0] = clamp01f(ld_f(c)), f->col[1] = clamp01f(ld_f(c + 4)), f->col[2] = clamp01f(ld_f(c + 8));
                f->col[3] = s_col.size == 4 ? clamp01f(ld_f(c + 12)) : 1.0f;
                f->cw_ok = 0;
            }
        }
        if (!both_st)
            for (int u = 0; u < 2; u++) {
                if (ch.st_ok[u])
                    f->st[u][0] = ch.s[u][k], f->st[u][1] = ch.t[u][k];
                else
                    direct_st_u(i, f, u);
            }
    }
}
#endif

/* the direct path's vertices of elements ul[0..n) (each inside the arrays) into fvs[0..n): in
 * chunks in NEON; fvs has room for 3 more (the last four lanes' spare) */
static void direct_n(const uint32_t *ul, size_t n)
{
    size_t k = 0;
#if defined(__ARM_NEON) && defined(__arm__)
    /* (a draw of a few unlit vertices a vertex at a time: Descent's polygons, the passes' setup
     * cost more than they saved) */
    if (!SKIP(2) && (n >= 8 || lit32)) {
        uint32_t ix[CHUNK];
        for (; k < n; k += CHUNK) {
            int m = (int)(n - k < CHUNK ? n - k : CHUNK), m4 = (m + 3) & ~3;
            uint32_t top = 0;
            for (int j = 0; j < m4; j++) {
                ix[j] = ul[k + (j < m ? (size_t)j : (size_t)m - 1)];
                top = ix[j] > top ? ix[j] : top;
            }
            ch_positions(ix, m4, top);
            ch_clip(m4);
            if (lit32 && !SKIP(32))
                ch_lit(ix, m4, top);
            else if (need_eyed)
                ch_eyed(m4);
            if (fog32)
                ch_fog(m4);
            if (!SKIP(64)) {
                ch_tex(ix, m4, top, 0);
                ch_tex(ix, m4, top, 1);
            }
            ch_write(ix, m4, fvs + k);
        }
        return;
    }
#endif
    for (; k < n; k++)
        vertex_direct(ul[k], &fvs[k]);
}

/* attributes -> clip position, color, fog, texture coordinates, outcode */
HOT void fast_vertex(const fattr *r, fv *v)
{
    if (SKIP(2)) {
        v->out = 0, v->batch = 0, v->has_xy = 0;
        return;
    }
    float x = r->pos[0], y = r->pos[1], z = r->pos[2], w = r->pos[3];
    transform(x, y, z, w, v);
    if (pts_cull) {
        /* a point whose square cannot reach the viewport, its centre further out than the largest
         * size there can be: points() draws nothing of it (D53), so it is not lit, fogged or
         * textured. Super Geometry Dust draws 3,840 stars a frame, most of them off the window's
         * sides, through GL's full lighting (a specular term) */
        if (pts_mx == 0.0f) {
            double big = fmax(fmax(g->pt_max, g->pt_min), g->pt_fade);
            float rmax = (float)(big / 2.0 > 0.5 ? big / 2.0 : 0.5) * 256.0f + 512.0f;
            pts_mx = 1.0f + rmax / fabsf(kx), pts_my = 1.0f + rmax / fabsf(ky);
        }
        float cx = v->clip[0], cy = v->clip[1], cz = v->clip[2], cw = v->clip[3];
        if (!(cw > 0.0f) || !(-cw <= cz && cz <= cw) || fabsf(cx) > cw * pts_mx || fabsf(cy) > cw * pts_my) {
            v->fog = 255.0f, v->eyed = 0.0f, v->cw_ok = 0;
            memset(v->col, 0, sizeof v->col);
            memset(v->st, 0, sizeof v->st);
            outcode(v);
            return;
        }
    }
    if (need_eye) {
        double eye[4], p[4] = { x, y, z, w };
        for (int i = 0; i < 3; i++)             /* (lighting, fog and points read no w) */
            eye[i] = mv_d[i] * p[0] + mv_d[4 + i] * p[1] + mv_d[8 + i] * p[2] + mv_d[12 + i] * p[3];
        eye[3] = 1.0;
        if (ON(CAP_LIGHTING)) {
            double n[3], col[4], c[4] = { r->color[0], r->color[1], r->color[2], r->color[3] };
            for (int i = 0; i < 3; i++)
                n[i] = nm[i][0] * r->normal[0] + nm[i][1] * r->normal[1] + nm[i][2] * r->normal[2];
            if (ON(CAP_NORMALIZE) || ON(CAP_RESCALE_NORMAL)) {
                double l = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                if (l != 0.0)
                    n[0] /= l, n[1] /= l, n[2] /= l;
            }
            if (lit_fast)
                light_fast(eye, n, c, col);
            else
                light_vertex(eye, n, c, 0, col);
            for (int i = 0; i < 4; i++)
                v->col[i] = (float)col[i];
        }
        v->fog = ON(CAP_FOG) ? (float)fog_factor(eye) : 255.0f;
        v->ez = (float)eye[2];
        v->eyed = need_eyed ? (float)sqrt(eye[0] * eye[0] + eye[1] * eye[1] + eye[2] * eye[2]) : 0.0f;
    } else
        v->fog = 255.0f, v->eyed = 0.0f;
    if (!ON(CAP_LIGHTING)) {
#if defined(__ARM_NEON) && defined(__arm__)
        vst1q_f32(v->col, clamp01q(vld1q_f32(r->color)));      /* (on the bits a value at a time, each
                                                                   went to an ARM register and back) */
#else
        for (int i = 0; i < 4; i++)
            v->col[i] = clamp01f(r->color[i]);
#endif
    }
    v->cw_ok = 0;
    for (int u = 0; u < 2; u++) {
        if (use_tex[u])
            tex_st(u, r->tex[u][0], r->tex[u][1], r->tex[u][2], r->tex[u][3], v->st[u]);
        else
            v->st[u][0] = v->st[u][1] = 0.0f;
    }
    outcode(v);
}

/* ---------------------------------------------------------- packing */

/* A new batch: its vertices go straight into the frame's vertex buffer, where flush_indexed will
 * place them, when the stores are write-combined (dev_direct; or the emulated window): packing
 * into cached memory and copying cost the driver thread a memcpy of every vertex. Strongly
 * ordered stores (and the copy thread) take g->pending and the copy. */
static void batch_start(void)
{
    uint8_t *p = dev_direct(g->dev, (g->vring_ptr + 63) & ~63u);
    g->vout_direct = p != NULL;
    g->vout = p ? p : g->pending;
}

/* the batch's vertices so far into g->pending: the frame's vertex buffer has no room for it (the
 * flush finds it room in the other buffers, gl_draw.c's vring_borrow, or drops it) */
void batch_to_pending(void)
{
    if (g->pending_n > g->pending_cap) {
        g->pending_cap = g->pending_n;
        g->pending = realloc(g->pending, g->pending_cap);
    }
    memcpy(g->pending, g->vout, g->pending_n);
    g->vout_direct = 0;
    g->vout = g->pending;
}

/* room for n more vertices in the batch (a flush starts a new one) */
HOT void room(unsigned n)
{
    if (g->pending_vn + n > MAX_SLOTS) {
        flush_draw();
        g->pending_indexed = 1;         /* the draw goes on in a new batch */
        batch_start();
    }
    if (g->vout_direct && ((g->vring_ptr + 63) & ~63u) + g->pending_n + n * 40 > g->vring_limit)
        batch_to_pending();
    if (!g->vout_direct && g->pending_n + n * 40 > g->pending_cap) {
        g->pending_cap = (g->pending_cap ? 2 * g->pending_cap : 1 << 16) + n * 40;
        g->vout = g->pending = realloc(g->pending, g->pending_cap);
    }
    /* and for the indices of the triangles of n vertices (put_index checks none) */
    if (g->pidx_n + 3 * n + 4 > g->pidx_cap) {     /* slack: the flush pads to 8 bytes */
        g->pidx_cap = (g->pidx_cap ? 2 * g->pidx_cap : 1 << 14) + 3 * n;
        g->pidx = realloc(g->pidx, g->pidx_cap * sizeof *g->pidx);
    }
}

/* an index of the batch (room has made room for it) */
HOT void put_index(uint32_t i)
{
    g->pidx[g->pidx_n++] = (uint16_t)i;
}

/* the color word: (col * scale) * 255 per channel, rounded */
HOT uint32_t color_word(const float col[4], float alpha_scale)
{
#if defined(__ARM_NEON) && defined(__arm__)
    float32x4_t c = vld1q_f32(col);
    c = vmulq_f32(c, (float32x4_t){ 1.0f, 1.0f, 1.0f, alpha_scale });
    c = vmulq_n_f32(c, 255.0f);
    c = vaddq_f32(c, vdupq_n_f32(MAGIC));
    uint32x4_t u = vsubq_u32(vreinterpretq_u32_f32(c), vdupq_n_u32(0x4B400000u));
    uint16x4_t h = vmovn_u32(u);
    uint8x8_t b = vmovn_u16(vcombine_u16(h, h));
    return vget_lane_u32(vreinterpret_u32_u8(b), 0);
#else
    return ((uint32_t)rnd(col[0] * 1.0f * 255.0f) & 255) | ((uint32_t)rnd(col[1] * 1.0f * 255.0f) & 255) << 8
         | ((uint32_t)rnd(col[2] * 1.0f * 255.0f) & 255) << 16 | ((uint32_t)rnd(col[3] * alpha_scale * 255.0f) & 255) << 24;
#endif
}

/* a vertex's packed words at w: its screen position xy256 = (x, y) * 256, rounded; rw = 1 / w */
HOT void pack_words(uint32_t *w, const fv *v, float rw, const int32_t xy[2], float alpha_scale)
{
    int32_t zc = cvt_d(((double)v->clip[2] * (double)rw * kz + oz) * 16777215.0);
    uint32_t z = (uint32_t)(zc < zmin_i ? zmin_i : zc > zmax_i ? zmax_i : zc);
    uint32_t fog = clampi(rnd(v->fog), 255);
    w[0] = (uint32_t)xy[0];
    w[1] = (uint32_t)xy[1];
    w[2] = z | fog << 24;
    w[3] = bits(ftz(rw));
    float tmp[4];
    w[4] = v->cw_ok && alpha_scale == 1.0f ? v->cw : color_word(col_of(v, tmp), alpha_scale);
    w[5] = bits(ftz(v->st[0][0]));
    w[6] = bits(ftz(v->st[0][1]));
    if (g->pending_fmt == 1) {
        w[7] = bits(ftz(v->st[1][0]));
        w[8] = bits(ftz(v->st[1][1]));
        w[9] = 0;
    } else
        w[7] = 0;
}

/* pack at screen position xy256 = (x, y) * 256, rounded; rw = 1 / w */
HOT uint32_t pack_at(const fv *v, float rw, const int32_t xy[2], float alpha_scale)
{
    pack_words((uint32_t *)(void *)(g->vout + g->pending_n), v, rw, xy, alpha_scale);   /* (8-byte aligned) */
    g->pending_n += g->pending_fmt == 1 ? 40 : 32;
    return g->pending_vn++;
}

HOT uint32_t pack(const fv *v)
{
    float rw = 1.0f / v->clip[3];
    int32_t xy[2];
    screen_xy(v, rw, xy);
    return pack_at(v, rw, xy, 1.0f);
}

/* the vertex's index in the current batch, packed on first use */
HOT uint32_t slot_of(fv *v)
{
    if (SKIP(1))
        return 0;
    if (v->batch != g->batch) {
        if (!v->has_xy) {
            v->rw = 1.0f / v->clip[3];
            screen_xy(v, v->rw, v->xy);
            v->has_xy = 1;
        }
        v->slot = (int32_t)pack_at(v, v->rw, v->xy, 1.0f);
        v->batch = g->batch;
    }
    return (uint32_t)v->slot;
}

/* the screen position as pack writes it, kept for the triangles that share the vertex */
HOT const int32_t *xy_of(fv *v)
{
    if (!v->has_xy) {
        v->rw = 1.0f / v->clip[3];
        screen_xy(v, v->rw, v->xy);
        v->has_xy = 1;
    }
    return v->xy;
}

/* What the GPU's setup discards (SPEC 9.3.1, 9.3.2), decided from the same integer positions
 * and the CULL register as written for this draw: no area, or the culled side. Such a triangle
 * is not sent, and its vertices are packed only for the triangles that are (Warzone 2100: its
 * stencil shadows go twice, each pass culling half; models with back faces culled). */
HOT int discarded(fv *a, fv *b, fv *c)
{
    const int32_t *p0 = xy_of(a), *p1 = xy_of(b), *p2 = xy_of(c);
    int64_t a2 = (int64_t)(p1[0] - p0[0]) * (p2[1] - p0[1]) - (int64_t)(p2[0] - p0[0]) * (p1[1] - p0[1]);
    if (a2 == 0)
        return 1;
    int front = (a2 < 0) ^ cull_flip;
    return cull_mode == 3 || (cull_mode == 1 && !front) || (cull_mode == 2 && front);
}

/* ---------------------------------------------------------- clipping */

static void lerp(const fv *a, const fv *b, float t, fv *o)
{
    float ta[4], tb[4];
    const float *ca = col_of(a, ta), *cb = col_of(b, tb);
    for (int i = 0; i < 4; i++) {
        o->clip[i] = a->clip[i] + (b->clip[i] - a->clip[i]) * t;
        o->col[i] = ca[i] + (cb[i] - ca[i]) * t;
    }
    o->cw_ok = 0;
    /* with fog (only fast_vertex's vertices have it; by the fog coordinate a draw takes the exact
     * path) the new vertex's fog from its own eye z, not the ends' factors interpolated (D50) */
    if (ON(CAP_FOG)) {
        o->ez = a->ez + (b->ez - a->ez) * t;
        o->fog = (float)fog_factor((const double[4]){ 0.0, 0.0, o->ez, 1.0 });
    } else
        o->fog = 255.0f;
    for (int u = 0; u < 2; u++)
        for (int k = 0; k < 2; k++)
            o->st[u][k] = a->st[u][k] + (b->st[u][k] - a->st[u][k]) * t;
}

/* signed distance to clip plane k: near, far, then the guard band's four sides */
static float pdist(int k, const float c[4])
{
    switch (k) {
    case 0: return c[2] + c[3];
    case 1: return -c[2] + c[3];
    case 2: return c[0] - guard[0] * c[3];
    case 3: return -c[0] + guard[1] * c[3];
    case 4: return c[1] - guard[2] * c[3];
    default: return -c[1] + guard[3] * c[3];
    }
}

#define POLY_MAX 16

/* The polygon goes through the six planes between two buffers. A plane with every vertex on its
 * inside leaves the polygon as it is, so it is passed over: most clipped triangles cross one
 * plane (the near plane, a side of the guard band), and each plane took a copy of the polygon. */
static void clip_tri(const fv *a, const fv *b, const fv *prov)
{
    fv buf[2][POLY_MAX], *poly = buf[0], *out = buf[1];
    float d[POLY_MAX];
    poly[0] = *a, poly[1] = *b, poly[2] = *prov;
    int m = 3;
    g->st.clipped++;
    for (int k = 0; k < 6 && m; k++) {
        int inside = 1;
        for (int i = 0; i < m; i++) {
            d[i] = pdist(k, poly[i].clip);
            inside &= d[i] >= 0;
        }
        if (inside)
            continue;
        int o = 0;
        for (int i = 0; i < m; i++) {
            int j = i + 1 == m ? 0 : i + 1;
            float dp = d[i], dq = d[j];
            if (dp >= 0)
                out[o++] = poly[i];
            if ((dp >= 0) != (dq >= 0))
                lerp(&poly[i], &poly[j], dp / (dp - dq), &out[o++]);
        }
        fv *t = poly;
        poly = out, out = t;
        m = o;
    }
    if (m < 3)
        return;
    for (int i = 0; i < m; i++)
        if (!(poly[i].clip[3] > 0.0f))
            return;
    /* fresh vertices; with flat shading every one carries the provoking vertex's color */
    if (g->shade_flat)
        for (int i = 0; i < m; i++) {
            float tmp[4];
            memcpy(poly[i].col, col_of(prov, tmp), sizeof poly[i].col);
            poly[i].cw_ok = 0;
            poly[i].fog = prov->fog;
        }
    room((unsigned)m);
    uint32_t base = g->pending_vn;
    for (int i = 0; i < m; i++)
        pack(&poly[i]);
    for (int i = 1; i < m - 1; i++) {
        put_index(base), put_index(base + (uint32_t)i), put_index(base + (uint32_t)i + 1);
        g->st.triangles_out++;
    }
}

/* the two clip positions are the same bits (memcmp's equality, without a call per triangle) */
HOT int same_clip(const fv *a, const fv *b)
{
    uint32_t x[4], y[4];
    memcpy(x, a->clip, sizeof x);
    memcpy(y, b->clip, sizeof y);
    return ((x[0] ^ y[0]) | (x[1] ^ y[1]) | (x[2] ^ y[2]) | (x[3] ^ y[3])) == 0;
}

HOT void tri(fv *a, fv *b, fv *c)
{
    if (SKIP(8))
        return;
    /* three corners at one clip position cover nothing at any viewport: the GPU would discard
     * the triangle after setup, so its vertices are not packed (Warzone 2100 draws its terrain
     * arrays whole, the tiles it does not show zeroed: 13,800 of 16,800 triangles a frame) */
    if (same_clip(a, b) && same_clip(a, c))
        return;
    if (a->out | b->out | c->out) {
        clip_tri(a, b, c);
        return;
    }
    if (discarded(a, b, c))
        return;
    room(3);
    uint32_t ia = slot_of(a), ib = slot_of(b), ic = slot_of(c);
    put_index(ia), put_index(ib), put_index(ic);
    g->st.triangles_out++;
}

/* a draw from the arrays: its points take a point size array's values (SPEC 4.9; fast_draw_arrays,
 * fast_draw_elements set it, the element of a vertex fvs[k] is ulist[k]) */
static int ps_arrays;

/* a point's size in pixels and its alpha's factor (GL's attenuation by distance, the size's
 * limits, the fade of a multisampled point below the threshold), from BASE, glPointSize's or the
 * point size array's */
static void point_size(const fv *p, double base, double *size_out, double *fade_out)
{
    double size = base, fade = 1.0;
    if (g->pt_att[0] != 1.0 || g->pt_att[1] != 0.0 || g->pt_att[2] != 0.0) {
        double d = p->eyed, att = g->pt_att[0] + g->pt_att[1] * d + g->pt_att[2] * d * d;
        if (att > 0)
            size = base / sqrt(att);
    }
    double lo = size < g->pt_max ? size : g->pt_max;
    size = lo > g->pt_min ? lo : g->pt_min;
    if (g->cfg.msaa && g->gl_multisample && size < g->pt_fade) {
        fade = pow(size / g->pt_fade, 2.0);
        size = g->pt_fade;
    }
    *size_out = size, *fade_out = fade;
}

/* A point is a square of two triangles around it: four vertices that differ in their position
 * alone. The vertex is packed once and written four times with its corner's x and y (packed four
 * times it cost 0.7 microseconds a point: SDL2's renderer draws 5,000 in a call), and the size is
 * worked out once for the draw where no point's distance changes it. */
/* a point sprite's corner k (0 the top left, 1 top right, 2 bottom right, 3 bottom left, the order
 * points() writes them in): the texture coordinates of the units with GL_COORD_REPLACE_OES, 1/2 -+
 * r/size (SPEC 4.9; the exact path's draw_points) */
static void sprite_corner(uint32_t *w, int k, double lo, double hi)
{
    double s = k == 1 || k == 2 ? hi : lo, t = k >= 2 ? hi : lo;
    if (g->coord_replace[0])
        w[5] = bits(ftz((float)(s * g->unit_scale[0][0]))), w[6] = bits(ftz((float)(t * g->unit_scale[0][1])));
    if (g->pending_fmt == 1 && g->coord_replace[1])
        w[7] = bits(ftz((float)(s * g->unit_scale[1][0]))), w[8] = bits(ftz((float)(t * g->unit_scale[1][1])));
}

static void points(fv **v, size_t n)
{
    const array_ptr *pa = &g->arr_psize;
    int sized = ps_arrays && pa->enabled && pa->data;
    size_t pst = pa->stride ? (size_t)pa->stride : 4u;
    int same_size = !sized && g->pt_att[0] == 1.0 && g->pt_att[1] == 0.0 && g->pt_att[2] == 0.0;
    /* point sprites (SPEC 4.9): on, with a unit the draw textures with replacing its coordinates */
    int sprites = g->sprite_on && ((g->coord_replace[0] && (g->pending_flags & DRAW_TEX0))
                                   || (g->coord_replace[1] && (g->pending_flags & DRAW_TEX1)));
    double size = 0, fade = 1.0, lo = 0.5, hi = 0.5;
    float r = 0;
    if (same_size && n) {
        point_size(v[0], g->point_size, &size, &fade);
        double rd = size / 2.0 > 0.5 ? size / 2.0 : 0.5, q = size > 0 ? rd / size : 0.0;
        r = (float)rd * 256.0f, lo = 0.5 - q, hi = 0.5 + q;
    }
    size_t vs = g->pending_fmt == 1 ? 40 : 32;
    static int single = -1;
    if (single < 0) {
        const char *e = getenv("PND_POINT_TRI");
        single = e ? atoi(e) : 1;
    }
    int one_px = single && !g->cfg.msaa && !sprites;
    /* the viewport's edges in 1/256 px, a pixel wider each way */
    const float vxl = fminf(ox - kx, ox + kx) - 256.0f, vxh = fmaxf(ox - kx, ox + kx) + 256.0f;
    const float vyl = fminf(oy - ky, oy + ky) - 256.0f, vyh = fmaxf(oy - ky, oy + ky) + 256.0f;
    int flip = quad_cull_flip(0);                /* a point's square, clockwise as GL sees it (D31) */
    for (size_t i = 0; i < n; i++) {
        const fv *p = v[i];
        float z = p->clip[2], w = p->clip[3];
        if (!(w > 0.0f) || !(-w <= z && z <= w))
            continue;
        if (!same_size) {
            double base = g->point_size;
            if (sized) {
                /* its element's value, as the exact path's read_array takes it */
                size_t off = (size_t)ulist[p - fvs] * pst;
                if (pa->len == SIZE_MAX || off + 4 <= pa->len) {
                    float f;
                    memcpy(&f, pa->data + off, 4);
                    base = f;
                }
            }
            point_size(p, base, &size, &fade);
            double rd = size / 2.0 > 0.5 ? size / 2.0 : 0.5, q = size > 0 ? rd / size : 0.0;
            r = (float)rd * 256.0f, lo = 0.5 - q, hi = 0.5 + q;
        }
        float rw = 1.0f / w;
        float cx = p->clip[0] * rw * kx + ox, cy = p->clip[1] * rw * ky + oy;
        /* a square wholly outside the viewport (with a pixel to spare): not drawn, the viewport would
         * cut it away (D26; SPEC 4.9, D53, the exact path's draw_points) */
        if (cx + r < vxl || cx - r > vxh || cy + r < vyl || cy - r > vyh)
            continue;
        int32_t x0 = cvt_f(cx - r), x1 = cvt_f(cx + r), y0 = cvt_f(cy - r), y1 = cvt_f(cy + r);
        uint32_t one[10];
        if (one_px && x1 - x0 <= 257 && y1 - y0 <= 257 && (x0 & 255) != 128 && (x1 & 255) != 128
            && (y0 & 255) != 128 && (y1 & 255) != 128) {
            /* A square that holds one pixel's centre at most (a point of size 1, one sample a
             * pixel; with multisampling, the ports' default, the square stays: with four samples a
             * pixel no triangle held one pixel's samples and no other pixel's, and two, core
             * 1.0.0's, were not looked at): the same pixel from one triangle around that centre, half the triangles for
             * the core's setup and binner (5,000 points took them longer than the pixels took the
             * renderer); none where the square holds no centre. A side through a centre is left
             * to the square, whose fill rule decides it. */
            int32_t px = (x1 - 129) >> 8, py = (y1 - 129) >> 8;     /* the last centre before x1, y1 */
            int32_t ccx = px * 256 + 128, ccy = py * 256 + 128;
            if (ccx < x0 || ccy < y0)
                continue;                                       /* no centre inside */
            if (ccx - 256 < x0 && ccy - 256 < y0) {             /* and no second one */
                int32_t t0[2] = { ccx - 64, ccy - 64 };
                pack_words(one, p, rw, t0, (float)fade);
                room(3);
                uint32_t b = g->pending_vn;
                uint32_t *o = (uint32_t *)(void *)(g->vout + g->pending_n);
                memcpy(o, one, vs);
                one[0] = (uint32_t)(ccx + 64);
                memcpy((uint8_t *)o + vs, one, vs);
                one[0] = (uint32_t)ccx, one[1] = (uint32_t)(ccy + 64);
                memcpy((uint8_t *)o + 2 * vs, one, vs);
                g->pending_n += 3 * vs;
                g->pending_vn += 3;
                if (flip)
                    put_index(b), put_index(b + 2), put_index(b + 1);
                else
                    put_index(b), put_index(b + 1), put_index(b + 2);
                g->st.triangles_out++;
                continue;
            }
        }
        int32_t c0[2] = { x0, y0 };
        pack_words(one, p, rw, c0, (float)fade);
        room(4);
        uint32_t b = g->pending_vn;
        uint32_t *o = (uint32_t *)(void *)(g->vout + g->pending_n);     /* (8-byte aligned) */
        if (sprites)
            sprite_corner(one, 0, lo, hi);
        memcpy(o, one, vs);
        one[0] = (uint32_t)x1;
        if (sprites)
            sprite_corner(one, 1, lo, hi);
        memcpy((uint8_t *)o + vs, one, vs);
        one[1] = (uint32_t)y1;
        if (sprites)
            sprite_corner(one, 2, lo, hi);
        memcpy((uint8_t *)o + 2 * vs, one, vs);
        one[0] = (uint32_t)x0;
        if (sprites)
            sprite_corner(one, 3, lo, hi);
        memcpy((uint8_t *)o + 3 * vs, one, vs);
        g->pending_n += 4 * vs;
        g->pending_vn += 4;
        if (flip) {
            put_index(b), put_index(b + 2), put_index(b + 1);
            put_index(b), put_index(b + 3), put_index(b + 2);
        } else {
            put_index(b), put_index(b + 1), put_index(b + 2);
            put_index(b), put_index(b + 2), put_index(b + 3);
        }
        g->st.triangles_out += 2;
    }
}

/* a line as the exact path draws it (gl_draw.c draw_lines): a quad around the segment, half the
 * width (at least half a pixel) to each side, the corners with their end's attributes. Split along
 * a-n, b+n, so that both triangles' third corner is one of b's: with flat shading (the GPU's
 * vertex-2 color) the line takes its second vertex's color, as GL says. */
#define LINE_SPLIT 16            /* a slanted line's pieces: this many pixels of its shorter extent each; 0: none */
static int line_split(void)
{
    static int split = -1;
    if (split < 0) {
        const char *e = getenv("PND_LINE_SPLIT");
        split = e ? atoi(e) : LINE_SPLIT;
    }
    return split;
}

/* gl_draw.c line_pieces on the fast path (SPEC D40): a single-sampled line whose ends have the same
 * w, built from its ends in the order of the major axis and cut at the pixel boundaries after its
 * first column and before its last, the middle in the pieces a long slanted line is cut into
 * (LINE_SPLIT), all from the same end whichever way the line runs; positions in 256ths of a pixel */
static void line_pieces_fast(const fv *a, const fv *b, float rw, float ax, float ay, float bx, float by, float hw)
{
    const float pa[2] = { ax, ay }, pb[2] = { bx, by };
    float dx = bx - ax, dy = by - ay;
    int m = fabsf(dx) >= fabsf(dy) ? 0 : 1, o = 1 - m, fwd = pa[m] <= pb[m];
    const float *lo = fwd ? pa : pb, *hi = fwd ? pb : pa;
    float cl = floorf(lo[m] * (1.0f / 256.0f)) * 256.0f, cu = floorf(hi[m] * (1.0f / 256.0f)) * 256.0f;
    if (cu == cl)
        return;
    float slope = (hi[o] - lo[o]) / (hi[m] - lo[m]);
    float b0 = cl + 256.0f, b1 = cu;            /* the middle, empty where b1 == b0 */
    int k = 1, split = line_split();
    if (split > 0 && b1 > b0 && !g->shade_flat) {
        float minor = fabsf((b1 - b0) * slope) * (1.0f / 256.0f);
        if (minor > 1.5f * (float)split) {
            k = (int)ceilf(minor / (float)split);
            if (k > 128)
                k = 128;
        }
    }
    float cuts[132];
    int n = 0;
    if (fwd)
        cuts[n++] = cl;
    if (b1 > b0)
        for (int j = 0; j <= k; j++)
            cuts[n++] = j == k ? b1 : b0 + (b1 - b0) * ((float)j / (float)k);
    else if (fwd)
        cuts[n++] = b0;
    if (!fwd) {
        if (!(b1 > b0))
            cuts[n++] = cu;
        cuts[n++] = cu + 256.0f;
    }
    float side = m == 0 ? hw : -hw;             /* GL's n for the line drawn lo to hi */
    if (quad_cull_flip(1))
        side = -side;
    float span = pb[m] - pa[m], tb[4];
    const float *cb = col_of(b, tb);
    room(2u * (unsigned)n);
    uint32_t i = g->pending_vn;
    for (int j = 0; j < n; j++) {
        float c = cuts[j], mi = lo[o] + (c - lo[m]) * slope + (float)(m == 0 ? LINE_TIE : -LINE_TIE);
        fv v;
        lerp(a, b, (c - pa[m]) / span, &v);
        v.cw = 0;                               /* (cw_ok 0: the colors are the ones in col) */
        if (g->shade_flat)
            memcpy(v.col, cb, sizeof v.col);
        int32_t cp[2], cm[2];
        cp[m] = cm[m] = cvt_f(c);
        cp[o] = cvt_f(mi + side), cm[o] = cvt_f(mi - side);
        pack_at(&v, rw, cp, 1.0f);
        pack_at(&v, rw, cm, 1.0f);
    }
    for (int j = 0; j + 1 < n; j++) {
        uint32_t q = i + 2u * (uint32_t)j;      /* c + n, c - n, next + n, next - n */
        put_index(q + 1), put_index(q), put_index(q + 2);
        put_index(q + 1), put_index(q + 2), put_index(q + 3);
    }
    g->st.triangles_out += 2u * (unsigned)(n - 1);
}

APART void line_quad(const fv *a, const fv *b)
{
    float ra = 1.0f / a->clip[3], rb = 1.0f / b->clip[3];
    float ax = a->clip[0] * ra * kx + ox, ay = a->clip[1] * ra * ky + oy;
    float bx = b->clip[0] * rb * kx + ox, by = b->clip[1] * rb * ky + oy;
    float dx = bx - ax, dy = by - ay, ln = sqrtf(dx * dx + dy * dy);
    if (ln == 0.0f)
        return;
    float hw = (float)(g->line_width / 2.0 > 0.5 ? g->line_width / 2.0 : 0.5) * 256.0f;
    float nx, ny;
    if (LINE_ALIASED() && a->clip[3] == b->clip[3]) {
        line_pieces_fast(a, b, ra, ax, ay, bx, by, hw);
        return;
    }
    if (LINE_ALIASED()) {
        /* GL's rule without multisampling (SPEC D40, gl_draw.c draw_lines): a parallelogram, the
         * ends a 256th of a pixel (one unit here) back along the major axis */
        if (fabsf(dx) >= fabsf(dy)) {
            float e = dx > 0 ? -1.0f : 1.0f;
            ax += e, bx += e, ay += (float)LINE_TIE, by += (float)LINE_TIE;
            nx = 0.0f, ny = dx > 0 ? hw : -hw;
        } else {
            float e = dy > 0 ? -1.0f : 1.0f;
            ay += e, by += e, ax -= (float)LINE_TIE, bx -= (float)LINE_TIE;
            nx = dy > 0 ? -hw : hw, ny = 0.0f;
        }
    } else
        nx = -dy / ln * hw, ny = dx / ln * hw;
    if (quad_cull_flip(1))                  /* counter-clockwise as GL sees it: mirrored (D31) */
        nx = -nx, ny = -ny;
    /* A long slanted line in pieces. The binner lists a triangle in every tile its bounding box
     * touches (SPEC 9.4), and the box of a slanted line's two triangles is nearly all empty: a
     * line across a 640 x 480 screen is listed in 300 tiles and crosses 35. Cut wherever its
     * shorter extent has passed LINE_SPLIT pixels, a piece's box is a tile or two high or wide: far
     * fewer tile visits for a few triangles more (SDL2's renderer: 500 lines took the core 20
     * ms). Only where both ends have the same w (a 2D program's lines, a HUD's): everything is
     * linear along the line then, so a cut changes no value; the pieces share the cut's two
     * vertices, so no pixel is drawn twice or left out. Not with flat shading (the pieces would
     * need the second end's color in every vertex). */
    int split = line_split();
    float minor = (fabsf(dx) < fabsf(dy) ? fabsf(dx) : fabsf(dy)) * (1.0f / 256.0f);
    if (split > 0 && minor > 1.5f * (float)split && a->clip[3] == b->clip[3] && !g->shade_flat) {
        int k = (int)ceilf(minor / (float)split);
        if (k > 128)
            k = 128;
        room(2u * (unsigned)k + 2u);
        uint32_t i = g->pending_vn;
        for (int j = 0; j <= k; j++) {
            float f = (float)j / (float)k;
            float x = j == k ? bx : ax + dx * f, y = j == k ? by : ay + dy * f;
            int32_t cp[2] = { cvt_f(x + nx), cvt_f(y + ny) }, cm[2] = { cvt_f(x - nx), cvt_f(y - ny) };
            const fv *v = j == 0 ? a : b;
            fv m;
            if (j && j < k) {
                lerp(a, b, f, &m);
                v = &m;
            }
            pack_at(v, ra, cp, 1.0f);
            pack_at(v, ra, cm, 1.0f);
        }
        for (int j = 0; j < k; j++) {
            uint32_t q = i + 2u * (uint32_t)j;      /* a + n, a - n, b + n, b - n of the piece */
            put_index(q + 1), put_index(q), put_index(q + 2);
            put_index(q + 1), put_index(q + 2), put_index(q + 3);
        }
        g->st.triangles_out += 2u * (unsigned)k;
        return;
    }
    int32_t c[4][2] = { { cvt_f(ax + nx), cvt_f(ay + ny) }, { cvt_f(bx + nx), cvt_f(by + ny) },
                        { cvt_f(bx - nx), cvt_f(by - ny) }, { cvt_f(ax - nx), cvt_f(ay - ny) } };
    room(4);
    uint32_t i = g->pending_vn;
    pack_at(a, ra, c[0], 1.0f);
    pack_at(b, rb, c[1], 1.0f);
    pack_at(b, rb, c[2], 1.0f);
    pack_at(a, ra, c[3], 1.0f);
    put_index(i + 3), put_index(i), put_index(i + 1);
    put_index(i + 3), put_index(i + 1), put_index(i + 2);
    g->st.triangles_out += 2;
}

/* a segment outside a plane or the guard band: cut at each plane it crosses (the clipper's
 * arithmetic, gl_fast.c clip_tri), then its quad */
APART void line(const fv *a, const fv *b)
{
    if (!(a->out | b->out)) {
        line_quad(a, b);
        return;
    }
    fv p = *a, q = *b, t;
    g->st.clipped++;
    for (int k = 0; k < 6; k++) {
        float dp = pdist(k, p.clip), dq = pdist(k, q.clip);
        if (dp >= 0 && dq >= 0)
            continue;
        if (dp < 0 && dq < 0)
            return;
        if (dp < 0) {
            t = p;
            lerp(&p, &q, dp / (dp - dq), &t);
            p = t;
        } else {
            t = q;
            lerp(&q, &p, dq / (dq - dp), &t);
            q = t;
        }
    }
    if (!(p.clip[3] > 0.0f) || !(q.clip[3] > 0.0f))
        return;
    line_quad(&p, &q);
}

/* the triangles in the model's corner order (vertex 2 is GL's provoking vertex) */
static void assemble(GLenum mode, fv **v, size_t nn)
{
    if (!nn)
        return;
    if (mode == GL_POINTS) {
        points(v, nn);
        return;
    }
    long n = (long)nn;
    switch (mode) {
    case GL_LINES:
        for (long i = 0; i + 1 < n; i += 2)
            line(v[i], v[i + 1]);
        break;
    case GL_LINE_STRIP:
    case GL_LINE_LOOP:
        for (long i = 0; i + 1 < n; i++)
            line(v[i], v[i + 1]);
        if (mode == GL_LINE_LOOP && n > 2)
            line(v[n - 1], v[0]);
        break;
    case GL_TRIANGLES:
        for (long i = 0; i < n - n % 3; i += 3)
            tri(v[i], v[i + 1], v[i + 2]);
        break;
    case GL_TRIANGLE_STRIP:
        for (long i = 0; i < n - 2; i++) {
            if (i % 2 == 0)
                tri(v[i], v[i + 1], v[i + 2]);
            else
                tri(v[i + 1], v[i], v[i + 2]);
        }
        break;
    case GL_TRIANGLE_FAN:
        for (long i = 1; i < n - 1; i++)
            tri(v[0], v[i], v[i + 1]);
        break;
    case GL_POLYGON:
        for (long i = 1; i < n - 1; i++)
            tri(v[i], v[i + 1], v[0]);
        break;
    case GL_QUADS:
        /* along the 1st-3rd diagonal (D24). With flat shading the 4th vertex provokes the first
         * triangle too, which the GPU's flag (vertex 2's color) cannot say: its third corner is a
         * fresh copy with the 4th's color and fog, as the clipper's vertices are */
        for (long i = 0; i < n - n % 4; i += 4) {
            if (g->shade_flat) {
                fv c = *v[i + 2];
                float tmp[4];
                memcpy(c.col, col_of(v[i + 3], tmp), sizeof c.col);
                c.cw_ok = 0;
                c.fog = v[i + 3]->fog;
                c.batch = g->batch - 1;         /* packed anew, not as v[i + 2] */
                tri(v[i], v[i + 1], &c);
            } else
                tri(v[i], v[i + 1], v[i + 2]);
            tri(v[i], v[i + 2], v[i + 3]);
        }
        break;
    case GL_QUAD_STRIP:
        for (long i = 0; i < n - 3; i += 2) {
            tri(v[i], v[i + 1], v[i + 3]);
            tri(v[i], v[i + 3], v[i + 2]);
        }
        break;
    }
}

/* ------------------------------------------------------------- draws */

static fv **fptr;
static size_t fptr_cap;

static void fptr_room(size_t n)
{
    if (n > fptr_cap) {
        fptr_cap = n + 1024;
        fptr = realloc(fptr, fptr_cap * sizeof *fptr);
    }
}

static void count_triangles(GLenum mode, size_t n)
{
    long k = 0, m = (long)n;
    switch (mode) {
    case GL_TRIANGLES: k = m / 3; break;
    case GL_TRIANGLE_STRIP: case GL_TRIANGLE_FAN: case GL_POLYGON: k = m > 2 ? m - 2 : 0; break;
    case GL_QUADS: k = m / 4 * 2; break;
    case GL_QUAD_STRIP: k = m >= 4 ? (m - 2) / 2 * 2 : 0; break;
    }
    g->st.triangles_in += (uint64_t)k;
}

/* the draw's vertices, elements ul[0..n) (each with a whole position) into fvs[0..n) */
static size_t ulist_cap;

static void ulist_room(size_t n)
{
    if (n > ulist_cap) {
        ulist_cap = n + 1024;
        ulist = realloc(ulist, ulist_cap * sizeof *ulist);
    }
}

static void vertices(const uint32_t *ul, size_t n)
{
    if (direct) {
        direct_n(ul, n);
        return;
    }
    fattr r;
    for (size_t k = 0; k < n; k++) {
        fetch(ul[k], &r);
        fast_vertex(&r, &fvs[k]);
    }
}

/* the last element with a whole position: what fetch and vertex_direct read */
static long last_position(void)
{
    return direct ? last_vtx : last_elem(&s_vtx, (size_t)(s_vtx.size * s_vtx.tsize));
}

/* room in the batch for nv more vertices and the indices of nt triangles, as room() makes it, but
 * no new batch (the range path places its vertices one by one, as slot_of does) */
static void soa_reserve(size_t nv, size_t nt)
{
    if (g->vout_direct && ((g->vring_ptr + 63) & ~63u) + g->pending_n + nv * 40 > g->vring_limit)
        batch_to_pending();
    if (!g->vout_direct && g->pending_n + nv * 40 > g->pending_cap) {
        g->pending_cap = (g->pending_cap ? 2 * g->pending_cap : 1 << 16) + nv * 40;
        g->vout = g->pending = realloc(g->pending, g->pending_cap);
    }
    if (g->pidx_n + 3 * nt + 4 > g->pidx_cap) {
        g->pidx_cap = (g->pidx_cap ? 2 * g->pidx_cap : 1 << 14) + 3 * nt;
        g->pidx = realloc(g->pidx, g->pidx_cap * sizeof *g->pidx);
    }
}

/* The range path. An indexed draw of triangles whose indices cover their range, on the direct
 * path, in three steps. (1) Every vertex of the range to its clip and screen position (the NEON
 * passes), kept in a few small arrays. (2) The triangles: tri()'s tests on those arrays; a vertex a
 * triangle that is drawn takes first gets the batch's next place then, as slot_of gives it, but is
 * not packed yet. (3) Only those vertices are lit, get their texture coordinates and are packed, in
 * chunks, straight from the passes into their places. The packets are the same as from the records
 * (fv), which this path makes only for the clipper: written field by field from NEON registers and
 * read back by the triangles they took OpenLara 163 clocks a vertex and 310 a triangle, and a third
 * of its triangles are culled, their vertices lit and textured for nothing. */
static uint8_t *so_code;        /* 0x80: outside; 0x3F: the planes it is outside of, as the clipper tests
                                   them; 0x40: its record (fvs) is made */
static int32_t *so_x, *so_y;    /* the screen position (pack_at's) */
static float *so_rw, *so_cz;    /* 1 / w and the clip z, for the depth */
static uint32_t *so_fogw;       /* fog32: the fog factor << 24, as the packed vertex holds it (ch_pack) */
static uint16_t *so_slot;       /* its place in the batch, NO_SLOT before a triangle takes it */
static uint32_t *def_k;         /* the vertices placed but not packed yet (of the range), in their order */
static uint16_t *def_s;         /* and their places */
static size_t so_cap, def_n;
#define NO_SLOT 0xFFFFu

static void so_room(size_t n)
{
    if (n > so_cap) {
        so_cap = n + 1024;
        so_code = realloc(so_code, so_cap);
        so_x = realloc(so_x, so_cap * sizeof *so_x);
        so_y = realloc(so_y, so_cap * sizeof *so_y);
        so_rw = realloc(so_rw, so_cap * sizeof *so_rw);
        so_cz = realloc(so_cz, so_cap * sizeof *so_cz);
        so_fogw = realloc(so_fogw, so_cap * sizeof *so_fogw);
        so_slot = realloc(so_slot, so_cap * sizeof *so_slot);
        def_k = realloc(def_k, so_cap * sizeof *def_k);
        def_s = realloc(def_s, so_cap * sizeof *def_s);
    }
}

/* the draw's range [.., hi] of span elements can take the range path: what the passes compute for
 * every element (ch_tex's and ch_write's own conditions) */
static int soa_ok(uint32_t hi, size_t span)
{
    if (SKIP(1) || SKIP(2) || SKIP(8) || SKIP(32) || SKIP(64) || SKIP(128))
        return 0;
    if (!direct || !(span >= 8 || lit32) || span > 32768)
        return 0;
    if (!lit32 && s_col.on && !(s_col.type == GL_UNSIGNED_BYTE && (long)hi <= last_col))
        return 0;
    for (int u = 0; u < 2; u++)
        if (last_tex[u] >= 0 && !((long)hi <= last_tex[u] && (tex_ident[u] || (tex_s16[u] && tex_affine[u]))))
            return 0;
    return 1;
}

#if defined(__ARM_NEON) && defined(__arm__)
/* ftz on four values: 0 for a subnormal, a zero or a NaN */
static inline uint32x4_t ftzq(float32x4_t x)
{
    uint32x4_t u = vreinterpretq_u32_f32(x), e = vandq_u32(u, vdupq_n_u32(0x7F800000u));
    uint32x4_t z = vorrq_u32(vceqq_u32(e, vdupq_n_u32(0)),
                             vandq_u32(vceqq_u32(e, vdupq_n_u32(0x7F800000u)), vtstq_u32(u, vdupq_n_u32(0x7FFFFFu))));
    return vbicq_u32(u, z);
}

/* step 1: ch_clip for the range path, its results into so_*[k0 ..]: the outcode with the clipper's
 * planes (pdist: a bit for each the vertex is not inside of, from the distances the outcode takes
 * the signs of), the screen position, 1 / w and the clip z */
APART void ch_clip_side(int m, size_t k0)
{
    float32x4_t m0 = vld1q_f32(mvp), m1 = vld1q_f32(mvp + 4), m2 = vld1q_f32(mvp + 8), m3 = vld1q_f32(mvp + 12);
    float32x4_t g0 = vdupq_n_f32(guard[0]), g1 = vdupq_n_f32(guard[1]), g2 = vdupq_n_f32(guard[2]), g3 = vdupq_n_f32(guard[3]);
    float32x4_t fz = vdupq_n_f32(0.0f);
    for (int k = 0; k < m; k += 4) {
        float32x4_t x = LD(ch.p[0], k), y = LD(ch.p[1], k), z = LD(ch.p[2], k), w = LD(ch.p[3], k);
        float32x4_t cx = vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(x, vget_low_f32(m0), 0), y, vget_low_f32(m1), 0),
                                                       z, vget_low_f32(m2), 0), w, vget_low_f32(m3), 0);
        float32x4_t cy = vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(x, vget_low_f32(m0), 1), y, vget_low_f32(m1), 1),
                                                       z, vget_low_f32(m2), 1), w, vget_low_f32(m3), 1);
        float32x4_t cz = vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(x, vget_high_f32(m0), 0), y, vget_high_f32(m1), 0),
                                                       z, vget_high_f32(m2), 0), w, vget_high_f32(m3), 0);
        float32x4_t cw = vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(x, vget_high_f32(m0), 1), y, vget_high_f32(m1), 1),
                                                       z, vget_high_f32(m2), 1), w, vget_high_f32(m3), 1);
        ST(ch.c[0], k, cx), ST(ch.c[1], k, cy), ST(ch.c[3], k, cw);
        vst1q_f32(so_cz + k0 + k, cz);
        float32x4_t d0 = vaddq_f32(cw, cz), d1 = vsubq_f32(cw, cz), d2 = vsubq_f32(cx, vmulq_f32(cw, g0));
        float32x4_t d3 = vsubq_f32(vmulq_f32(cw, g1), cx), d4 = vsubq_f32(cy, vmulq_f32(cw, g2)), d5 = vsubq_f32(vmulq_f32(cw, g3), cy);
        /* ch_clip's outcode: the sign bits of w and the distances, w zero */
        uint32x4_t sg = vorrq_u32(vreinterpretq_u32_f32(cw), vreinterpretq_u32_f32(d0));
        sg = vorrq_u32(sg, vorrq_u32(vreinterpretq_u32_f32(d1), vreinterpretq_u32_f32(d2)));
        sg = vorrq_u32(sg, vorrq_u32(vreinterpretq_u32_f32(d3), vorrq_u32(vreinterpretq_u32_f32(d4), vreinterpretq_u32_f32(d5))));
        uint32x4_t code = vorrq_u32(vshrq_n_u32(sg, 31), vshrq_n_u32(vceqq_u32(vreinterpretq_u32_f32(cw), vdupq_n_u32(0)), 31));
        code = vshlq_n_u32(code, 7);
        code = vorrq_u32(code, vbicq_u32(vdupq_n_u32(1), vcgeq_f32(d0, fz)));
        code = vorrq_u32(code, vbicq_u32(vdupq_n_u32(2), vcgeq_f32(d1, fz)));
        code = vorrq_u32(code, vbicq_u32(vdupq_n_u32(4), vcgeq_f32(d2, fz)));
        code = vorrq_u32(code, vbicq_u32(vdupq_n_u32(8), vcgeq_f32(d3, fz)));
        code = vorrq_u32(code, vbicq_u32(vdupq_n_u32(16), vcgeq_f32(d4, fz)));
        code = vorrq_u32(code, vbicq_u32(vdupq_n_u32(32), vcgeq_f32(d5, fz)));
        uint16x4_t c16 = vmovn_u32(code);
        vst1_lane_u32((uint32_t *)(void *)(so_code + k0 + k), vreinterpret_u32_u8(vmovn_u16(vcombine_u16(c16, c16))), 0);
    }
    /* 1 / w by the VFP's division */
    float *rwp = so_rw + k0;
    for (int k = 0; k < m; k++)
        rwp[k] = 1.0f / ch.c[3][k];
    float32x4_t vkx = vdupq_n_f32(kx), vky = vdupq_n_f32(ky), vox = vdupq_n_f32(ox), voy = vdupq_n_f32(oy);
    float32x4_t mg = vdupq_n_f32(MAGIC);
    uint32x4_t mb = vdupq_n_u32(0x4B400000u);
    for (int k = 0; k < m; k += 4) {
        float32x4_t r = vld1q_f32(rwp + k);
        float32x4_t sx = vaddq_f32(vaddq_f32(vmulq_f32(vmulq_f32(LD(ch.c[0], k), r), vkx), vox), mg);
        float32x4_t sy = vaddq_f32(vaddq_f32(vmulq_f32(vmulq_f32(LD(ch.c[1], k), r), vky), voy), mg);
        vst1q_s32(so_x + k0 + k, vreinterpretq_s32_u32(vsubq_u32(vreinterpretq_u32_f32(sx), mb)));
        vst1q_s32(so_y + k0 + k, vreinterpretq_s32_u32(vsubq_u32(vreinterpretq_u32_f32(sy), mb)));
    }
}

/* step 3: m vertices (m4 lanes, the last repeated), vertices ks[] of the range at the batch's places
 * sl[], packed as pack_at packs them: colors and texture coordinates from the chunk (ch_lit,
 * ch_tex over ix), the rest from so_* */
APART void ch_pack(const uint32_t *ix, const uint32_t *ks, const uint16_t *sl, int m, int m4, uint8_t *vb, int fmt1)
{
    float zi[CHUNK] __attribute__((aligned(16)));       /* the depths: integers, as the VFP left them */
    uint32_t *dp[CHUNK], kk[CHUNK];
    size_t stride = fmt1 ? 40 : 32;
    double dz[CHUNK];
    for (int j = 0; j < m4; j++) {
        int i = j < m ? j : m - 1;
        uint32_t k = ks[i];
        kk[j] = k;
        dz[j] = (double)so_cz[k] * (double)so_rw[k];
        dp[j] = (uint32_t *)(void *)(vb + sl[i] * stride);
    }
    /* pack_at's depth in steps over the chunk: a vertex's chain of binary64 operations one after
     * the other waited for each result (the A9's VFP takes the next operation meanwhile). The
     * integers stay on the VFP's side until NEON clamps them (through an ARM register and memory
     * each waited twice: the transfer, and NEON's load of what the ARM had just stored; so_x, so_y
     * and so_rw come into their lanes straight from the arrays for the same reason) */
    for (int j = 0; j < m4; j++)
        dz[j] = dz[j] * kz + oz;
    for (int j = 0; j < m4; j++)
        zi[j] = cvt_d_vfp(dz[j] * 16777215.0);
    int bytes = !lit32 && s_col.on;
    const uint8_t *cd = s_col.data;
    size_t cs = s_col.stride;
    uint32x4_t zero = vdupq_n_u32(0);
    for (int k = 0; k < m4; k += 4) {
        /* the columns: x, y, depth and fog, 1/w; the color word, s, t (and the second stage's) */
        uint32_t k0 = kk[k], k1 = kk[k + 1], k2 = kk[k + 2], k3 = kk[k + 3];
        int32x4_t xs = vld1q_dup_s32(so_x + k0), ys = vld1q_dup_s32(so_y + k0);
        float32x4_t rs = vld1q_dup_f32(so_rw + k0);
        xs = vld1q_lane_s32(so_x + k1, xs, 1), ys = vld1q_lane_s32(so_y + k1, ys, 1), rs = vld1q_lane_f32(so_rw + k1, rs, 1);
        xs = vld1q_lane_s32(so_x + k2, xs, 2), ys = vld1q_lane_s32(so_y + k2, ys, 2), rs = vld1q_lane_f32(so_rw + k2, rs, 2);
        xs = vld1q_lane_s32(so_x + k3, xs, 3), ys = vld1q_lane_s32(so_y + k3, ys, 3), rs = vld1q_lane_f32(so_rw + k3, rs, 3);
        uint32x4_t x = vreinterpretq_u32_s32(xs), y = vreinterpretq_u32_s32(ys), r = ftzq(rs);
        /* the depth into its layer's codes (0 to 0xFFFFFF with one), the fog above it (255 but with
         * fog32: so_fogw's) */
        int32x4_t zc = vminq_s32(vmaxq_s32(vreinterpretq_s32_f32(vld1q_f32(zi + k)), vdupq_n_s32(zmin_i)), vdupq_n_s32(zmax_i));
        uint32x4_t fw = vdupq_n_u32(0xFF000000u);
        if (fog32) {
            fw = vld1q_dup_u32(so_fogw + k0);
            fw = vld1q_lane_u32(so_fogw + k1, fw, 1), fw = vld1q_lane_u32(so_fogw + k2, fw, 2);
            fw = vld1q_lane_u32(so_fogw + k3, fw, 3);
        }
        uint32x4_t z = vorrq_u32(vreinterpretq_u32_s32(zc), fw);
        uint32x4_t cwd;
        if (lit32)
            cwd = vld1q_u32(ch.cw + k);
        else if (bytes) {
            cwd = vld1q_dup_u32((const uint32_t *)(const void *)(cd + (size_t)ix[k] * cs));
            cwd = vld1q_lane_u32((const uint32_t *)(const void *)(cd + (size_t)ix[k + 1] * cs), cwd, 1);
            cwd = vld1q_lane_u32((const uint32_t *)(const void *)(cd + (size_t)ix[k + 2] * cs), cwd, 2);
            cwd = vld1q_lane_u32((const uint32_t *)(const void *)(cd + (size_t)ix[k + 3] * cs), cwd, 3);
        } else
            cwd = vdupq_n_u32(cur_cw);
        uint32x4_t s0 = ftzq(LD(ch.s[0], k)), t0 = ftzq(LD(ch.t[0], k));
        uint32x4_t s1 = fmt1 ? ftzq(LD(ch.s[1], k)) : zero;
        uint32x4x2_t ta = vtrnq_u32(x, y), tb = vtrnq_u32(z, r), tc = vtrnq_u32(cwd, s0), td = vtrnq_u32(t0, s1);
        uint32x4_t a0 = vcombine_u32(vget_low_u32(ta.val[0]), vget_low_u32(tb.val[0]));
        uint32x4_t a1 = vcombine_u32(vget_low_u32(ta.val[1]), vget_low_u32(tb.val[1]));
        uint32x4_t a2 = vcombine_u32(vget_high_u32(ta.val[0]), vget_high_u32(tb.val[0]));
        uint32x4_t a3 = vcombine_u32(vget_high_u32(ta.val[1]), vget_high_u32(tb.val[1]));
        uint32x4_t b0 = vcombine_u32(vget_low_u32(tc.val[0]), vget_low_u32(td.val[0]));
        uint32x4_t b1 = vcombine_u32(vget_low_u32(tc.val[1]), vget_low_u32(td.val[1]));
        uint32x4_t b2 = vcombine_u32(vget_high_u32(tc.val[0]), vget_high_u32(td.val[0]));
        uint32x4_t b3 = vcombine_u32(vget_high_u32(tc.val[1]), vget_high_u32(td.val[1]));
        uint32_t *d0 = dp[k], *d1 = dp[k + 1], *d2 = dp[k + 2], *d3 = dp[k + 3];
        if (fmt1) {
            uint32x4x2_t te = vzipq_u32(ftzq(LD(ch.t[1], k)), zero);        /* t, 0 for each */
            vst1q_u32(d0, a0), vst1q_u32(d0 + 4, b0), vst1_u32(d0 + 8, vget_low_u32(te.val[0]));
            vst1q_u32(d1, a1), vst1q_u32(d1 + 4, b1), vst1_u32(d1 + 8, vget_high_u32(te.val[0]));
            vst1q_u32(d2, a2), vst1q_u32(d2 + 4, b2), vst1_u32(d2 + 8, vget_low_u32(te.val[1]));
            vst1q_u32(d3, a3), vst1q_u32(d3 + 4, b3), vst1_u32(d3 + 8, vget_high_u32(te.val[1]));
        } else {
            vst1q_u32(d0, a0), vst1q_u32(d0 + 4, b0), vst1q_u32(d1, a1), vst1q_u32(d1 + 4, b1);
            vst1q_u32(d2, a2), vst1q_u32(d2 + 4, b2), vst1q_u32(d3, a3), vst1q_u32(d3 + 4, b3);
        }
    }
}
#endif

/* step 1: the range's vertices, elements lo .. lo + span - 1 */
static void soa_positions(uint32_t lo, size_t span)
{
#if defined(__ARM_NEON) && defined(__arm__)
    uint32_t ix[CHUNK];
    for (size_t k = 0; k < span; k += CHUNK) {
        int m = (int)(span - k < CHUNK ? span - k : CHUNK), m4 = (m + 3) & ~3;
        for (int j = 0; j < m4; j++)
            ix[j] = lo + (uint32_t)k + (uint32_t)(j < m ? j : m - 1);
        ch_positions(ix, m4, lo + (uint32_t)k + (uint32_t)m - 1);
        ch_clip_side(m4, k);
        if (fog32) {
            ch_fog(m4);
            for (int j = 0; j < m4; j++)
                so_fogw[k + (size_t)j] = (uint32_t)ch.fg[j] << 24;
        }
    }
#else
    /* a vertex at a time, whole (the PC: the reference the ARM build's logs are compared with) */
    for (size_t k = 0; k < span; k++) {
        fv *v = &fvs[k];
        vertex_direct((long)(lo + k), v);
        unsigned code = v->out ? 0xC0 : 0x40;
        for (int p = 0; p < 6; p++)
            if (!(pdist(p, v->clip) >= 0))
                code |= 1u << p;
        so_code[k] = (uint8_t)code;
        so_x[k] = v->xy[0], so_y[k] = v->xy[1];
    }
#endif
}

/* step 3: the vertices placed since the last time are packed; before anything can flush the batch */
static void soa_finish(uint32_t lo, int stride)
{
#if defined(__ARM_NEON) && defined(__arm__)
    uint32_t ix[CHUNK];
    for (size_t at = 0; at < def_n; at += CHUNK) {
        int m = (int)(def_n - at < CHUNK ? def_n - at : CHUNK), m4 = (m + 3) & ~3;
        uint32_t top = 0;
        for (int j = 0; j < m4; j++) {
            ix[j] = lo + def_k[at + (size_t)(j < m ? j : m - 1)];
            top = ix[j] > top ? ix[j] : top;
        }
        if (lit32) {
            ch_positions(ix, m4, top);
            ch_lit(ix, m4, top);
        }
        ch_tex(ix, m4, top, 0);
        ch_tex(ix, m4, top, 1);
        ch_pack(ix, def_k + at, def_s + at, m, m4, g->vout, stride == 40);
    }
#else
    for (size_t i = 0; i < def_n; i++) {
        const fv *v = &fvs[def_k[i]];
        pack_words((uint32_t *)(void *)(g->vout + (size_t)def_s[i] * (size_t)stride), v, v->rw, v->xy, 1.0f);
    }
    (void)lo;
#endif
    def_n = 0;
}

/* vertex k of the range as a record, for the clipper: made when first asked for */
static fv *soa_fv(uint32_t k, uint32_t lo)
{
    fv *v = &fvs[k];
    if (!(so_code[k] & 0x40)) {
        vertex_direct((long)(lo + k), v);
        so_code[k] |= 0x40;
    }
    return v;
}

/* vertex k's place in the batch: the next one when a triangle first takes it (slot_of); vn and dn
 * are the loop's copies of g->pending_vn and def_n (SOA_SYNC writes them back) */
#define SOA_SLOT(k, out) do { \
        uint32_t s_ = slot[k]; \
        if (s_ == NO_SLOT) { \
            s_ = vn++; \
            slot[k] = (uint16_t)s_; \
            dk[dn] = (k), ds[dn] = (uint16_t)s_, dn++; \
        } \
        (out) = (uint16_t)s_; \
    } while (0)
#define SOA_SYNC() do { \
        g->pending_n += (size_t)(vn - g->pending_vn) * (size_t)stride, g->pending_vn = vn, def_n = dn; \
        g->pidx_n = (size_t)(px - g->pidx); \
    } while (0)
#define SOA_LOAD() do { vn = g->pending_vn, dn = def_n, px = g->pidx + g->pidx_n; } while (0)

typedef struct {
    int32_t left, top, right, bottom;
    int empty;
} soa_screen_scissor;

enum { SOA_SCISSOR_OFF, SOA_SCISSOR_COUNT, SOA_SCISSOR_CULL };
static int soa_scissor_mode = -1;
static uint64_t soa_scissor_draws, soa_scissor_eligible, soa_scissor_outside;

static int soa_get_scissor(int ts, soa_screen_scissor *bounds)
{
    if (soa_scissor_mode < 0) {
        const char *setting = getenv("PND_SOA_SCISSOR");
        soa_scissor_mode = setting && !strcmp(setting, "count") ? SOA_SCISSOR_COUNT
                          : setting && !strcmp(setting, "cull") ? SOA_SCISSOR_CULL
                          : SOA_SCISSOR_OFF;
    }
    const uint32_t bits = (1u << R_SCISSOR_MIN) | (1u << R_SCISSOR_MAX);
    if (!soa_scissor_mode || ts != 2 || g->rt_tex || !ON(CAP_SCISSOR_TEST)
        || (g->shadow_valid & bits) != bits)
        return 0;

    const uint32_t low = g->shadow[R_SCISSOR_MIN], high = g->shadow[R_SCISSOR_MAX];
    const int x0 = (int)(low & 0xffffu), y0 = (int)(low >> 16);
    const int x1 = (int)(high & 0xffffu), y1 = (int)(high >> 16);
    if (x0 > x1 || y0 > y1 || x1 > g->width || y1 > g->height)
        return 0;

    /* Use the same window-space y-down coordinates as so_x/so_y and the core.
     * For nonempty rectangles, keep a whole pixel beyond each sample boundary. */
    bounds->left = (x0 - 1) * 256;
    bounds->top = (y0 - 1) * 256;
    bounds->right = (x1 + 1) * 256;
    bounds->bottom = (y1 + 1) * 256;
    bounds->empty = x0 == x1 || y0 == y1;
    return soa_scissor_mode;
}

static inline int soa_outside_scissor(const soa_screen_scissor *rect,
                                      int32_t ax, int32_t ay, int32_t bx, int32_t by,
                                      int32_t cx, int32_t cy)
{
    return rect->empty
        || (ax < rect->left && bx < rect->left && cx < rect->left)
        || (ax > rect->right && bx > rect->right && cx > rect->right)
        || (ay < rect->top && by < rect->top && cy < rect->top)
        || (ay > rect->bottom && by > rect->bottom && cy > rect->bottom);
}

void fast_scissor_report(void)
{
    if (soa_scissor_mode > 0)
        fprintf(stderr, "pinedra: SOA scissor mode=%s draws=%llu eligible=%llu outside=%llu\n",
                soa_scissor_mode == SOA_SCISSOR_CULL ? "cull" : "count",
                (unsigned long long)soa_scissor_draws, (unsigned long long)soa_scissor_eligible,
                (unsigned long long)soa_scissor_outside);
    soa_scissor_mode = -1;
    soa_scissor_draws = soa_scissor_eligible = soa_scissor_outside = 0;
}

/* step 2: the draw's triangles, n indices at ip of ts bytes each (ts 0: lo, lo + 1, ...), as tri()
 * takes them one after the other */
static void soa_tris(const uint8_t *ip, size_t n, int ts, uint32_t lo, size_t span, int stride)
{
    size_t nt = n / 3;
    uint64_t emitted = 0;
    soa_screen_scissor scissor;
    const int scissor_mode = soa_get_scissor(ts, &scissor);
    uint32_t scissor_eligible = 0, scissor_outside = 0;
    uint16_t *px;
    uint32_t vn;
    size_t dn;
    const uint8_t *code = so_code;
    const int32_t *sx = so_x, *sy = so_y;
    uint16_t *slot = so_slot, *ds = def_s;
    uint32_t *dk = def_k;
    int cm = cull_mode, cf = cull_flip;
    SOA_LOAD();
    for (size_t t = 0; t < nt; t++) {
        uint32_t a, b, c;
        if (ts == 2)
            a = le16(ip + 6 * t), b = le16(ip + 6 * t + 2), c = le16(ip + 6 * t + 4);
        else if (ts == 1)
            a = ip[3 * t], b = ip[3 * t + 1], c = ip[3 * t + 2];
        else if (ts == 4)
            a = le32(ip + 12 * t), b = le32(ip + 12 * t + 4), c = le32(ip + 12 * t + 8);
        else
            a = lo + (uint32_t)(3 * t), b = a + 1, c = a + 2;
        a -= lo, b -= lo, c -= lo;
        unsigned ca = code[a], cb = code[b], cc = code[c];
        if (!((ca | cb | cc) & 0x80)) {
            /* tri()'s tests on the screen positions (three corners at one place have no area) */
            int32_t x0 = sx[a], y0 = sy[a];
            int64_t a2 = (int64_t)(sx[b] - x0) * (sy[c] - y0) - (int64_t)(sx[c] - x0) * (sy[b] - y0);
            if (a2 == 0)
                continue;
            int front = (a2 < 0) ^ cf;
            if (cm == 3 || (cm == 1 && !front) || (cm == 2 && front))
                continue;
            if (scissor_mode && !(ca | cb | cc)) {
                scissor_eligible++;
                if (soa_outside_scissor(&scissor, x0, y0, sx[b], sy[b], sx[c], sy[c])) {
                    scissor_outside++;
                    if (scissor_mode == SOA_SCISSOR_CULL)
                        continue;
                }
            }
            if (vn + 3 > MAX_SLOTS) {
                /* room(3) starts a new batch here: the old one's vertices packed first */
                SOA_SYNC();
                soa_finish(lo, stride);
                room(3);
                soa_reserve(span, nt - t);
                memset(so_slot, 0xFF, span * sizeof *so_slot);
                SOA_LOAD();
            }
            SOA_SLOT(a, px[0]);
            SOA_SLOT(b, px[1]);
            SOA_SLOT(c, px[2]);
            px += 3, emitted++;
            continue;
        }
        /* the clipper drops a triangle whose corners are all outside of the first plane that any of
         * them is outside of: without their records */
        unsigned any = (ca | cb | cc) & 0x3F, all = ca & cb & cc & 0x3F;
        if (all & any & (0u - any)) {
            g->st.clipped++;
            continue;
        }
        SOA_SYNC();
        if (g->pending_vn + POLY_MAX > MAX_SLOTS)
            soa_finish(lo, stride);     /* its room() may start a new batch */
        uint32_t batch = g->batch;
        tri(soa_fv(a, lo), soa_fv(b, lo), soa_fv(c, lo));
        if (g->batch != batch)
            memset(so_slot, 0xFF, span * sizeof *so_slot);
        soa_reserve(span, nt - t);
        SOA_LOAD();
    }
    SOA_SYNC();
    g->st.triangles_out += emitted;
    if (scissor_mode) {
        soa_scissor_draws++;
        soa_scissor_eligible += scissor_eligible;
        soa_scissor_outside += scissor_outside;
    }
}

/* a draw of triangles through the range path: elements lo .. lo + span - 1, n indices */
static void soa_draw(const uint8_t *ip, size_t n, int ts, uint32_t lo, size_t span)
{
    int stride = g->pending_fmt == 1 ? 40 : 32;
    so_room(span + 4);
    soa_positions(lo, span);
    memset(so_slot, 0xFF, span * sizeof *so_slot);
    def_n = 0;
    soa_reserve(span, n / 3);
    soa_tris(ip, n, ts, lo, span, stride);
    soa_finish(lo, stride);
}

/* Texture coordinates of three or four values are read as two (the direct path's form) when the
 * third is 0 and the fourth 1 in every element a draw reads: what the others' arithmetic comes to
 * then, bit for bit. Descent 3 hands over s, t, 0, 1 for every vertex of every polygon, which kept
 * its draws off the direct path. rq1[u] is the answer for the draw about to begin; fast_begin
 * takes it and clears it, so a draw that was not looked at has none. */
static void rq_scan(long first, long count)
{
    for (int u = 0; u < 2; u++) {
        const array_ptr *a = &g->arr_tex[u];
        rq1[u] = 0;
        if (!a->enabled || !a->data || a->type != GL_FLOAT || a->size < 3 || a->size > 4 || first < 0 || count <= 0)
            continue;
        size_t es = (size_t)a->size * 4, st = a->stride ? (size_t)a->stride : es;
        if (a->len != SIZE_MAX && (size_t)(first + count - 1) * st + es > a->len)
            continue;                   /* elements behind the array's end: the other path reads those */
        const uint8_t *p = a->data + (size_t)first * st;
        int ok = 1;
        for (long i = 0; i < count && ok; i++, p += st) {
            uint32_t r, q = 0x3F800000u;
            memcpy(&r, p + 8, 4);
            if (a->size == 4)
                memcpy(&q, p + 12, 4);
            ok = r == 0 && q == 0x3F800000u;
        }
        rq1[u] = ok;
    }
}

void fast_draw_arrays(GLenum mode, GLint first, GLsizei count)
{
    fv_room((size_t)count + 4);
    fptr_room((size_t)count);
    ulist_room((size_t)count + 4);
    rq_scan(first, count);
    fast_begin(mode, 1);
    if (SKIP(16))
        return;
    flush_on();
    /* the elements up to the first without a position */
    long last = last_position();
    size_t n = 0;
    for (long i = first; i < (long)first + count && i >= 0 && i <= last; i++)
        ulist[n++] = (uint32_t)i;
    if (mode == GL_TRIANGLES && n >= 3 && soa_ok(ulist[n - 1], n)) {
        count_triangles(mode, n);
        soa_draw(NULL, n, 0, ulist[0], n);
        flush_off();
        return;
    }
    vertices(ulist, n);
    for (size_t k = 0; k < n; k++)
        fptr[k] = &fvs[k];
    count_triangles(mode, n);
    ps_arrays = 1;
    assemble(mode, fptr, n);
    ps_arrays = 0;
    flush_off();
}

/* the draw's vertex of element i, transformed once a draw: its entry in the cache (stamp: this
 * draw; slot: its fvs entry, -1 none), stamp and slot side by side (two arrays of 256 KB, one
 * apart from the other, missed twice in the A9's L2 for an index) */
typedef struct {
    uint32_t stamp;
    int32_t slot;
} vcache;
static vcache *vc;
static uint32_t vc_cur;

/* The elements in the draw's order: each new one gets the next of the draw's vertices, the first
 * use's order (the vertices are computed afterwards, in groups) */
HOT void elem(uint32_t i, long last, size_t *nv, size_t *nu)
{
    long li = (long)i;
    if (i < 65536) {
        vcache *e = &vc[i];
        if (e->stamp != vc_cur) {
            e->stamp = vc_cur;
            e->slot = li >= 0 && li <= last ? (ulist[*nu] = i, (int32_t)(*nu)++) : -1;
        }
        if (e->slot >= 0)
            fptr[(*nv)++] = &fvs[e->slot];
    } else if (li >= 0 && li <= last) {
        ulist[*nu] = i;
        fptr[(*nv)++] = &fvs[(*nu)++];
    }
}

void fast_draw_elements(GLenum mode, const uint8_t *ip, size_t n, int ts)
{
    if (!vc)
        vc = calloc(65536, sizeof *vc);
    /* A draw whose indices cover their range (OpenLara's and Quake II's all, Quake III's but 2 %)
     * computes the range's vertices in order, element lo + k into fvs[k], without the cache:
     * its lookups, one random access into 512 KB for every index, missed the A9's caches (the
     * packets do not change: a vertex is packed where a triangle first takes it) */
    uint32_t lo = 0, hi = 0;
    if (n)
        index_range(ip, n, ts, &lo, &hi);
    size_t span = n ? (size_t)(hi - lo) + 1 : 0;
    int ranged = n && hi < 65536 && span <= n + n / 2 + 16;
    size_t room = ranged && span > n ? span : n;
    fv_room(room + 4);
    fptr_room(n);
    ulist_room(room + 4);
    fast_begin(mode, 1);
    if (SKIP(16))
        return;
    flush_on();
    long last = last_position();
    if (ranged && (long)hi <= last) {
        if (mode == GL_TRIANGLES && soa_ok(hi, span)) {
            count_triangles(mode, n);
            soa_draw(ip, n, ts, lo, span);
            flush_off();
            return;
        }
        for (size_t k = 0; k < span; k++)
            ulist[k] = lo + (uint32_t)k;
        vertices(ulist, span);
        fv *base = fvs - lo;
        if (ts == 2)
            for (size_t k = 0; k < n; k++)
                fptr[k] = base + le16(ip + 2 * k);
        else if (ts == 1)
            for (size_t k = 0; k < n; k++)
                fptr[k] = base + ip[k];
        else
            for (size_t k = 0; k < n; k++)
                fptr[k] = base + le32(ip + 4 * k);
        count_triangles(mode, n);
        ps_arrays = 1;
        assemble(mode, fptr, n);
        ps_arrays = 0;
        flush_off();
        return;
    }
    if (++vc_cur == 0) {
        memset(vc, 0, 65536 * sizeof *vc);
        vc_cur = 1;
    }
    size_t nv = 0, nu = 0;
    /* a loop for each index size, the indices little-endian at any alignment */
    if (ts == 2)
        for (size_t k = 0; k < n; k++)
            elem(le16(ip + 2 * k), last, &nv, &nu);
    else if (ts == 1)
        for (size_t k = 0; k < n; k++)
            elem(ip[k], last, &nv, &nu);
    else
        for (size_t k = 0; k < n; k++)
            elem(le32(ip + 4 * k), last, &nv, &nu);
    vertices(ulist, nu);
    count_triangles(mode, nv);
    ps_arrays = 1;
    assemble(mode, fptr, nv);
    ps_arrays = 0;
    flush_off();
}

/* immediate mode with the attributes in binary32 (g->fbegin: no generated coordinates) */
void fast_draw_f(GLenum mode, const fattr *f, size_t n)
{
    fv_room(n);
    fptr_room(n);
    fast_begin(mode, 0);
    if (SKIP(16))
        return;
    flush_on();
    for (size_t i = 0; i < n; i++) {
        fast_vertex(&f[i], &fvs[i]);
        fptr[i] = &fvs[i];
    }
    count_triangles(mode, n);
    assemble(mode, fptr, n);
    flush_off();
}

void fast_draw_raw(GLenum mode, const rawv *r, size_t n)
{
    fv_room(n);
    fptr_room(n);
    fast_begin(mode, 0);
    if (SKIP(16))
        return;
    flush_on();
    if (TEXGEN_ON(0) || TEXGEN_ON(1)) {
        /* generated texture coordinates: the exact path's, in binary64, then as the rest */
        texgen_begin();
        for (size_t i = 0; i < n; i++) {
            fattr f;
            double tex[2][4];
            raw_to_f(&r[i], &f);
            memcpy(tex, r[i].tex, sizeof tex);
            texgen_vertex(r[i].pos, r[i].normal, tex);
            for (int u = 0; u < 2; u++)
                for (int c = 0; c < 4; c++)
                    f.tex[u][c] = (float)tex[u][c];
            fast_vertex(&f, &fvs[i]);
            fptr[i] = &fvs[i];
        }
    } else
        for (size_t i = 0; i < n; i++) {
            fattr f;
            raw_to_f(&r[i], &f);
            fast_vertex(&f, &fvs[i]);
            fptr[i] = &fvs[i];
        }
    count_triangles(mode, n);
    assemble(mode, fptr, n);
    flush_off();
}
