/* gl_order.c - Ordered translucency by the host (SPEC 4.6, D45): the triangles drawn while
 * GL_ORDERED_TRANSLUCENCY_PND is on are kept here, each with the state it was drawn with, and
 * drawn in the order of their keys when the capability goes off, at a read, glFinish, a swap and a
 * change of the surface; translucent ones deep in depth are cut at the depths of the groups of flat
 * ones in front of them. The model's order.py and driver.py (_ord_add, _ord_flush), to the bit.
 *
 * The work runs in the driver's thread, at the set's end, while the program makes its next frame.
 * Everything lives in flat arrays that grow to the largest set and stay (no allocation a triangle):
 * the triangles' corners as packed (gl_draw.c, ord_add), the states, and the order's working arrays.
 * The order's arithmetic is binary32 (scalar: NEON would flush subnormal keys to zero), its sorts
 * radix sorts on the values' bits (positive binary32 values order as their bits), stable. */
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gl_int.h"
#if defined(__ARM_NEON) && defined(__arm__)
#include <arm_neon.h>
#endif

#define ORD_REGS 0x18                   /* the registers a draw goes by: SCISSOR_MIN .. TEXENV1's color */
#define KEY_LIMIT 1e30f                 /* a usable key is greater than 0 and less than 10^30 */

/* the state a triangle is drawn with: the registers, its batch's flags and format, and of each
 * stage it textures the texture bound (its descriptor's serial and words, its checksums and block
 * for the canonical log and the capture); the fields of a stage it does not texture are 0 */
typedef struct {
    uint32_t reg[ORD_REGS];
    int flags, fmt;
    uint32_t serial[2], desc[2][8], crc[2][2], blk[2][2];
} ostate;

static oset *tris;                      /* the set, in the order drawn */
static size_t ntris, cap_tris;
static size_t nfar;                     /* its triangles with a window-space corner outside the guard band */
static ostate *states;
static size_t nstates, cap_states;
static uint32_t cur_st;                 /* the state of the triangles being reserved */
/* each triangle's keys and box, taken when it comes (ord_commit), while its corners are at hand: the
 * least and greatest key, the order value, the box (x0, y0, x1, y1), whether its keys are usable.
 * Arrays apart: each pass of the order reads only what it needs (the A9's memory is the limit). */
static float *kmin_, *kmax_, *ov_, (*box_)[4];
static uint8_t *use_;                   /* bit 0: its keys usable; bit 1: wholly beyond an edge of the
                                           surface grown by a pixel, not drawn (D48) */

/* ---- the driver's own calls (gl_int.h, OWN_CALLS_BEGIN): drawn at once, as the program's
 * clip coordinates would be, without a minimum area */

own_state own_begin(void)
{
    own_state s = { g->ord_on, g->win_on, g->min_area };
    if (g->ext_on) {
        g->ord_on = g->win_on = 0, g->min_area = 0.0;
        ext_update();
    }
    return s;
}

void own_end(own_state s)
{
    g->ord_on = s.ord_on, g->win_on = s.win_on, g->min_area = s.min_area;
    ext_update();
}

/* ---- the set */

static void *grow_slow(void *p, size_t *cap, size_t need, size_t size)
{
    size_t c = *cap ? *cap : 1024;
    while (c < need)
        c *= 2;
    p = realloc(p, c * size);
    if (!p) {
        fprintf(stderr, "pinedra: out of memory for an ordered set of %zu\n", need);
        abort();
    }
    *cap = c;
    return p;
}

static inline void *grow(void *p, size_t *cap, size_t need, size_t size)
{
    return need <= *cap ? p : grow_slow(p, cap, need, size);
}

static inline uint32_t fbits(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}
/* a float's bits read from memory (no VFP register in between: the A9 moves them over slowly) */
static inline uint32_t ldbits(const float *p)
{
    uint32_t u;
    memcpy(&u, p, 4);
    return u;
}

/* a finite float's bits as an int32 in the floats' order, -0 as +0 (equal, as the floats), and back:
 * the box's minima and maxima in the ARM's registers (the A9 waits for a float compare's flags) */
static inline int32_t fkey(uint32_t u)
{
    u = u == 0x80000000u ? 0 : u;
    return (int32_t)(u ^ ((uint32_t)((int32_t)u >> 31) & 0x7FFFFFFFu));
}
static inline uint32_t funkey(int32_t k)
{
    return (uint32_t)k ^ ((uint32_t)(k >> 31) & 0x7FFFFFFFu);
}

oset *ord_reserve(size_t max)
{
    if (ntris + max > cap_tris) {
        size_t c = cap_tris ? cap_tris : 1024;
        while (c < ntris + max)
            c *= 2;
        oset *t = NULL;
        if (posix_memalign((void **)&t, 128, c * sizeof *t)) {
            fprintf(stderr, "pinedra: out of memory for an ordered set of %zu\n", c);
            abort();
        }
        if (tris)
            memcpy(t, tris, ntris * sizeof *t);
        free(tris);
        tris = t;
        kmin_ = realloc(kmin_, c * sizeof *kmin_), kmax_ = realloc(kmax_, c * sizeof *kmax_);
        ov_ = realloc(ov_, c * sizeof *ov_), box_ = realloc(box_, c * sizeof *box_), use_ = realloc(use_, c);
        if (!kmin_ || !kmax_ || !ov_ || !box_ || !use_) {
            fprintf(stderr, "pinedra: out of memory for an ordered set of %zu\n", c);
            abort();
        }
        cap_tris = c;
    }
    int f = g->pending_flags, fmt = g->pending_fmt;
    if (!nstates || g->ord_dirty || states[nstates - 1].flags != f || states[nstates - 1].fmt != fmt) {
        /* the state now, shared with the triangle before when the same */
        ostate st;
        memset(&st, 0, sizeof st);
        memcpy(st.reg, g->shadow, sizeof st.reg);
        st.flags = f, st.fmt = fmt;
        for (int u = 0; u < 2; u++)
            if (f & (u ? DRAW_TEX1 : DRAW_TEX0)) {
                st.serial[u] = g->bound_serial[u];
                memcpy(st.desc[u], g->bound_desc[u], sizeof st.desc[u]);
                memcpy(st.crc[u], g->bound_crc[u], sizeof st.crc[u]);
                memcpy(st.blk[u], g->bound_blk[u], sizeof st.blk[u]);
            }
        if (!nstates || memcmp(&st, &states[nstates - 1], sizeof st)) {
            states = grow(states, &cap_states, nstates + 1, sizeof *states);
            states[nstates++] = st;
        }
        g->ord_dirty = 0;
    }
    cur_st = (uint32_t)(nstates - 1);
    return &tris[ntris];
}

/* The surface's edges on the framebuffer, as binary32 (x0, y0, x1, y1; SPEC 4.6 step 5, D48): a
 * triangle or part with all three corners beyond one of them covers no sample (every sample lies a
 * quarter pixel inside its pixel) and is not drawn. The window's rectangle where a visible area
 * places it, else the surface drawn into. The model's driver.py _ord_flush (without the visible
 * area). */
static float bnd_[4];
static int32_t bndk_[4];                /* the same as fkey */
static void ord_bounds(void)
{
    double x0 = 0.0, y0 = 0.0, x1 = g->width, y1 = g->height;
    if (!g->rt_tex && g->sa[2])
        x0 = g->sa[0], y0 = g->sa[1], x1 = (double)g->sa[0] + g->sa[2], y1 = (double)g->sa[1] + g->sa[3];
    bnd_[0] = (float)x0, bnd_[1] = (float)y0, bnd_[2] = (float)x1, bnd_[3] = (float)y1;
    for (int j = 0; j < 4; j++)
        bndk_[j] = fkey(fbits(bnd_[j]));
}

/* SPEC 4.6 step 1 for the K triangles filled since ord_reserve: usable keys (greater than 0, less
 * than 10^30), the range, the order value (kmin + kmax) x 0.5 (0 without usable keys), the box. On
 * the bits: a usable key's are 1 .. 0x7149F2C9 (f32(1e30), the first binary32 not below 10^30, is
 * 0x7149F2CA), positive floats order as their bits do, and finite ones as fkey (the box's corners
 * are; a -0 in the box comes out +0, the same in every compare and cell the box takes). A triangle
 * wholly beyond an edge of the bounds (ord_bounds) is marked so (use_'s bit 1): it takes part in the
 * order and is not drawn (D48). (A set's corners are finite: a NaN, beyond none, does not come.) */
void ord_commit(size_t k)
{
    ord_bounds();
    for (size_t i = ntris; i < ntris + k; i++) {
        oset *t = &tris[i];
        t->far = 0, t->st = cur_st;
        int32_t xa = fkey(ldbits(&t->x[0])), xb = fkey(ldbits(&t->x[1])), xc = fkey(ldbits(&t->x[2]));
        int32_t ya = fkey(ldbits(&t->y[0])), yb = fkey(ldbits(&t->y[1])), yc = fkey(ldbits(&t->y[2]));
        int32_t x0 = xa < xb ? xa : xb, x1 = xa < xb ? xb : xa, y0 = ya < yb ? ya : yb, y1 = ya < yb ? yb : ya;
        x0 = xc < x0 ? xc : x0, x1 = xc > x1 ? xc : x1, y0 = yc < y0 ? yc : y0, y1 = yc > y1 ? yc : y1;
        uint8_t gone = (uint8_t)(((x1 < bndk_[0]) | (y1 < bndk_[1]) | (x0 > bndk_[2]) | (y0 > bndk_[3])) << 1);
        uint32_t k0 = ldbits(&t->k[0]), k1 = ldbits(&t->k[1]), k2 = ldbits(&t->k[2]);
        if (k0 - 1 >= 0x7149F2C9u || k1 - 1 >= 0x7149F2C9u || k2 - 1 >= 0x7149F2C9u) {
            use_[i] = gone, ov_[i] = 0.0f;
            continue;
        }
        uint32_t lo = k0 < k1 ? k0 : k1, hi = k0 < k1 ? k1 : k0;
        lo = k2 < lo ? k2 : lo, hi = k2 > hi ? k2 : hi;
        float flo, fhi;
        memcpy(&flo, &lo, 4), memcpy(&fhi, &hi, 4);
        use_[i] = 1 | gone, kmin_[i] = flo, kmax_[i] = fhi, ov_[i] = (flo + fhi) * 0.5f;
        uint32_t b[4] = { funkey(x0), funkey(y0), funkey(x1), funkey(y1) };
        memcpy(box_[i], b, sizeof b);
    }
    ntris += k;
}

void ord_reset(void)
{
    ntris = nstates = nfar = 0;
}

/* triangle T, just committed, has a window-space corner outside the guard band: it and its parts
 * are cut at the band as they are drawn (D47) */
void ord_far(oset *t)
{
    t->far = 1;
    nfar++;
}

/* ---- the order (SPEC 4.6 steps 1 to 5; order.py) */

/* Stable LSD radix sort of N 32-bit keys with an index each, 8 bits a pass; a pass whose digit all
 * keys share is left out (the high digits of keys of one magnitude). K and I are sorted in place
 * through TK and TI (N each). 32-bit words throughout: the A9's 64-bit shifts cost twice. */
static void radix_sort(uint32_t *k, uint32_t *ix, uint32_t *tk, uint32_t *ti, size_t n)
{
    static uint32_t hist[4][256];
    if (n < 2)
        return;
    memset(hist, 0, sizeof hist);
    for (size_t i = 0; i < n; i++) {
        uint32_t v = k[i];
        hist[0][v & 0xFF]++, hist[1][v >> 8 & 0xFF]++, hist[2][v >> 16 & 0xFF]++, hist[3][v >> 24]++;
    }
    uint32_t *sk = k, *dk = tk, *si = ix, *di = ti;
    for (int d = 0; d < 4; d++) {
        uint32_t *h = hist[d];
        int sh = 8 * d;
        if (h[sk[0] >> sh & 0xFF] == n)
            continue;                   /* one bucket: the order stays */
        uint32_t sum = 0;
        for (int b = 0; b < 256; b++) {
            uint32_t c = h[b];
            h[b] = sum, sum += c;
        }
        for (size_t i = 0; i < n; i++) {
            uint32_t v = sk[i], p = h[v >> sh & 0xFF]++;
            dk[p] = v, di[p] = si[i];
        }
        uint32_t *t1 = sk; sk = dk, dk = t1;
        t1 = si, si = di, di = t1;
    }
    if (sk != k) {
        memcpy(k, sk, n * sizeof *k);
        memcpy(ix, si, n * sizeof *ix);
    }
}

/* the order's working arrays, grown to the largest set */
static uint8_t *deep_;
static size_t cap_n;
static uint32_t *sk_, *tk_;             /* sort keys, n + parts */
static uint32_t *si_, *ti_;
static size_t cap_sort;
static float *gk_, *gm_, (*gb_)[4];     /* the groups: kmin, kmax, box */
static int32_t (*gbk_)[4];              /* their boxes as fkey (the box test in the ARM's registers) */
static uint32_t *gq_;                   /* their boxes coarse (box_coarse) */
static float *cand_;                    /* a triangle's cuts */
static size_t cap_cand;
static otri *parts_;                    /* the parts' triangles, in the order made */
static float *pov_;                     /* their order values */
static size_t nparts, cap_parts, cap_pov;
static uint32_t *pfirst_, *pcount_;     /* each triangle's parts: the first, how many drawn + 1 (0: not cut) */

static const float C1001 = 1.001f, C0001 = 0.001f;

/* A box (x0, y0, x1, y1) coarse: each coordinate's cell of a 128 x 128 grid over the surface (the
 * index monotonic in the coordinate, clamped to 0..127), in the bytes of a word, so that one
 * subtraction tests two boxes: a group's x0, y0, 127 - x1, 127 - y1 (box_coarse(b, 0)), a
 * triangle's x1, y1, 127 - x0, 127 - y0 (box_coarse(b, 1)); boxes that meet (closed intervals)
 * have each byte of the group's word no greater than the triangle's (coarse_next: 128 + t - g in
 * each byte, no borrow, its top bit set), so where a byte is greater they do not meet; the box test
 * proper follows where they may. The A9 reads 4 bytes a group from its first-level cache, where
 * the cells of a finer grid took 32 from the second (and its float compares wait for the flags). */
static float cell_iw, cell_ih;          /* the cells per pixel (a product is as monotonic as a quotient) */
static inline uint32_t cell_of(float v, float per)
{
    float c = v * per;
    return !(c >= 1.0f) ? 0 : c >= 127.0f ? 127 : (uint32_t)c;
}
static inline uint32_t box_coarse(const float *b, int tri)
{
    uint32_t x0 = cell_of(b[0], cell_iw), y0 = cell_of(b[1], cell_ih), x1 = cell_of(b[2], cell_iw), y1 = cell_of(b[3], cell_ih);
    return tri ? x1 | y1 << 8 | (127 - x0) << 16 | (127 - y0) << 24 : x0 | y0 << 8 | (127 - x1) << 16 | (127 - y1) << 24;
}
/* the first group from Q on (before E) whose coarse box may meet the triangle's TQ; four at a time */
static inline size_t coarse_next(const uint32_t *gq, size_t q, size_t e, uint32_t tq)
{
    const uint32_t t = tq | 0x80808080u, h = 0x80808080u;
    for (; q + 4 <= e; q += 4) {
        uint32_t a0 = (t - gq[q]) & h, a1 = (t - gq[q + 1]) & h, a2 = (t - gq[q + 2]) & h, a3 = (t - gq[q + 3]) & h;
        if ((a0 == h) | (a1 == h) | (a2 == h) | (a3 == h))
            break;
    }
    while (q < e && ((t - gq[q]) & h) != h)
        q++;
    return q;
}

/* floor(v + 0.5) clamped to 0 .. 255, without the library's floor (v near 0 .. 255: s is about 0 .. 1) */
static inline uint8_t round_byte(double v)
{
    double f = v + 0.5;
    if (!(f > -1e9 && f < 1e9))
        f = floor(f);                   /* (a NaN, or far out: as before) */
    else {
        long i = (long)f;               /* (toward zero, one less below it for a negative) */
        f = (double)(i - ((double)i > f));
    }
    return (uint8_t)(f < 0.0 ? 0.0 : f > 255.0 ? 255.0 : f);
}

/* the vertex where the edge p-q meets key c: from the end of the smaller key (at equal keys the
 * smaller window x, then y), in binary64, each result rounded to binary32, t and s not (D48) */
static void cut_edge(const ocorner *p, const ocorner *q, float c, ocorner *o)
{
    const ocorner *a = p, *b = q;
    if (!(p->k < q->k || (p->k == q->k && (p->x < q->x || (p->x == q->x && p->y < q->y)))))
        a = q, b = p;
    double ka = a->k, kb = b->k, cc = c;
    double t = (cc - ka) / (kb - ka), s = t * kb / cc;      /* (D48: t and s not rounded) */
    o->x = (float)(a->x + t * ((double)b->x - a->x));
    o->y = (float)(a->y + t * ((double)b->y - a->y));
    o->z = (float)(a->z + t * ((double)b->z - a->z));
    o->w = (float)(a->w + t * ((double)b->w - a->w));
    o->k = c;
    for (int j = 0; j < 4; j++)
        o->c[j] = round_byte(a->c[j] * (1.0 - s) + b->c[j] * s);
    o->fog = round_byte(a->fog * (1.0 - s) + b->fog * s);
    o->s0 = (float)(a->s0 * (1.0 - s) + b->s0 * s);
    o->t0 = (float)(a->t0 * (1.0 - s) + b->t0 * s);
    o->s1 = (float)(a->s1 * (1.0 - s) + b->s1 * s);
    o->t1 = (float)(a->t1 * (1.0 - s) + b->t1 * s);
    o->pad_[0] = o->pad_[1] = o->pad_[2] = 0;
}

/* all three corners beyond one edge of the bounds (ord_bounds; D48) */
static inline int beyond3(const ocorner *a, const ocorner *b, const ocorner *c)
{
    const float x0 = bnd_[0], y0 = bnd_[1], x1 = bnd_[2], y1 = bnd_[3];
    return (a->x < x0 && b->x < x0 && c->x < x0) || (a->x > x1 && b->x > x1 && c->x > x1)
           || (a->y < y0 && b->y < y0 && c->y < y0) || (a->y > y1 && b->y > y1 && c->y > y1);
}

/* a triangle cut at its NC ascending cuts into parts, each part's fan into parts_ and its order
 * value into pov_, in the order made, but those wholly beyond an edge of the bounds (D48); the
 * count of triangles made, those too. FAR: the triangle has a window-space corner outside the guard band, and so do its parts (their
 * first corner's pad_[0]: cut at the band as they are drawn, D47). */
#define PMAX 64                         /* a convex polygon cut by lines: at most its corners and two more */
static size_t cut_triangle(const otri *t, const float *cuts, int nc, int far)
{
    ocorner a[PMAX], b[PMAX], *poly = a, *rest = b;
    int m = 3;
    size_t made = 0;
    memcpy(poly, t->v, 3 * sizeof *poly);
    for (int ci = 0; ci <= nc; ci++) {
        ocorner below[PMAX];
        int nb = 0, na = 0;
        const ocorner *part = poly;
        int np = m;
        /* (the keys compared as bits: a deep triangle's are usable, positive and finite, as are the
         * cuts, which a vertex made by cutting takes) */
        if (ci < nc) {
            float c = cuts[ci];
            uint32_t cb = fbits(c);
            for (int j = 0; j < m; j++) {
                const ocorner *p = &poly[j], *q = &poly[(j + 1) % m];
                uint32_t pk = ldbits(&p->k), qk = ldbits(&q->k);
                if (pk <= cb)
                    below[nb++] = *p;
                if (pk >= cb)
                    rest[na++] = *p;
                if ((pk < cb && cb < qk) || (qk < cb && cb < pk)) {
                    cut_edge(p, q, c, &below[nb]);
                    rest[na++] = below[nb++];
                }
            }
            part = below, np = nb;
        }
        if (np >= 3) {
            uint32_t kmn = ldbits(&part[0].k), kmx = kmn;
            for (int j = 1; j < np; j++) {
                uint32_t kj = ldbits(&part[j].k);
                kmn = kj < kmn ? kj : kmn, kmx = kj > kmx ? kj : kmx;
            }
            float fmn, fmx;
            memcpy(&fmn, &kmn, 4), memcpy(&fmx, &kmx, 4);
            float ov = (fmn + fmx) * 0.5f;
            parts_ = grow(parts_, &cap_parts, nparts + (size_t)np, sizeof *parts_);
            pov_ = grow(pov_, &cap_pov, nparts + (size_t)np, sizeof *pov_);
            for (int j = 1; j + 1 < np; j++, made++) {
                if (beyond3(&part[0], &part[j], &part[j + 1]))
                    continue;
                otri *o = &parts_[nparts];
                o->v[0] = part[0], o->v[1] = part[j], o->v[2] = part[j + 1], o->st = t->st;
                o->v[0].pad_[0] = (uint8_t)far;
                pov_[nparts++] = ov;
            }
        }
        if (ci < nc) {
            ocorner *x = poly;
            poly = rest, rest = x, m = na;
        }
    }
    return made;
}

/* a set record's triangle as the collectors gave it */
static void unpack(const oset *o, otri *t)
{
    memset(t, 0, sizeof *t);
    for (int j = 0; j < 3; j++) {
        ocorner *v = &t->v[j];
        v->x = o->x[j], v->y = o->y[j], v->z = o->z[j], v->w = o->w[j], v->k = o->k[j];
        v->s0 = o->s0[j], v->t0 = o->t0[j], v->s1 = o->s1[j], v->t1 = o->t1[j];
        memcpy(v->c, o->c[j], 4);
        v->fog = o->fog[j];
    }
    t->st = o->st;
}

/* v x 256 rounded half to even, as a binary64 integer, for any finite binary32 v: below 2^51 by
 * adding 1.5 x 2^52 and taking it away (gl_int.h's rne without the conversion to long, which is 32
 * bits on the ARM); from |v| >= 2^23 on, v is an integer and v x 256 exact */
static inline double grid_d(float v)
{
    double x = (double)v * 256;
    return fabs(x) < 2251799813685248.0 ? (x + 6755399441055744.0) - 6755399441055744.0 : x;
}

/* The sign of a sum of N binary64 values (N <= 8), exactly: each added to an expansion of
 * non-overlapping parts in increasing magnitude by Knuth's two-sum (Shewchuk's grow-expansion,
 * zeros left out); the sum's sign is its largest part's. */
static __attribute__((noinline)) int sum_sign(const double *v, int n)
{
    double e[8];
    int m = 0;
    for (int i = 0; i < n; i++) {
        double q = v[i];
        int k = 0;
        for (int j = 0; j < m; j++) {
            double s = q + e[j], bv = s - q, av = s - bv, r = (q - av) + (e[j] - bv);
            if (r != 0.0)
                e[k++] = r;
            q = s;
        }
        if (q != 0.0)
            e[k++] = q;
        m = k;
    }
    return !m ? 0 : e[m - 1] > 0.0 ? 1 : -1;
}

/* triangle t draws nothing: its area on the 1/256 grid 0 (or a corner off the grid), or culled by
 * its state's CULL register (SPEC 9.3). FAR: a window-space triangle with a corner outside the guard
 * band (D47), whose grid positions can need up to 136 bits: the area's sign exactly, as the model's
 * integers have it, from (x1 - x0)(y2 - y0) - (x2 - x0)(y1 - y0) = x1 y2 - x1 y0 - x0 y2 - x2 y1 +
 * x2 y0 + x0 y1, each product of two positions of at most 24 significant bits exact in binary64. */
static int draws_nothing(const otri *t, int far)
{
    int sg;
    if (far) {
        double x[3], y[3];
        for (int i = 0; i < 3; i++) {
            if (!isfinite(t->v[i].x) || !isfinite(t->v[i].y))
                return 1;
            x[i] = grid_d(t->v[i].x), y[i] = grid_d(t->v[i].y);
        }
        const double p[6] = { x[1] * y[2], -(x[1] * y[0]), -(x[0] * y[2]), -(x[2] * y[1]), x[2] * y[0], x[0] * y[1] };
        sg = sum_sign(p, 6);
    } else {
        int64_t x[3], y[3];
        for (int i = 0; i < 3; i++) {
            if (!isfinite(t->v[i].x) || !isfinite(t->v[i].y))
                return 1;
            x[i] = rne((double)t->v[i].x * 256), y[i] = rne((double)t->v[i].y * 256);
        }
        int64_t a2 = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
        sg = (a2 > 0) - (a2 < 0);
    }
    if (!sg)
        return 1;
    uint32_t cull = states[t->st].reg[R_CULL], mode = cull & 3;
    int front = (sg < 0) != ((cull & 4) != 0);
    return mode == 3 || (mode == 1 && !front) || (mode == 2 && front);
}

/* a min-heap of positive binary32 values as their bits (the cut search's kmax waiting for their
 * place: usable keys, which order as their bits do) */
static uint32_t *heap_;
static size_t cap_heap;
static inline void heap_push(uint32_t *h, size_t *n, uint32_t v)
{
    size_t i = (*n)++;
    while (i > 0 && h[(i - 1) / 2] > v) {
        h[i] = h[(i - 1) / 2];
        i = (i - 1) / 2;
    }
    h[i] = v;
}
static inline uint32_t heap_pop(uint32_t *h, size_t *n)
{
    uint32_t top = h[0], v = h[--*n];
    size_t i = 0, k = *n;
    for (;;) {
        size_t c = 2 * i + 1;
        if (c >= k)
            break;
        if (c + 1 < k && h[c + 1] < h[c])
            c++;
        if (!(h[c] < v))
            break;
        h[i] = h[c];
        i = c;
    }
    h[i] = v;
    return top;
}

/* the drawing order: into sk_ (order values' bits) and si_ (a triangle's index, or n + a part's),
 * sorted; the count */
static size_t order(void)
{
    size_t n = ntris;
    if (n > cap_n) {
        size_t c = cap_n ? cap_n : 1024;
        while (c < n)
            c *= 2;
        deep_ = realloc(deep_, c);
        gk_ = realloc(gk_, c * sizeof *gk_), gm_ = realloc(gm_, c * sizeof *gm_), gb_ = realloc(gb_, c * sizeof *gb_);
        gbk_ = realloc(gbk_, c * sizeof *gbk_);
        gq_ = realloc(gq_, c * sizeof *gq_);
        pfirst_ = realloc(pfirst_, c * sizeof *pfirst_), pcount_ = realloc(pcount_, c * sizeof *pcount_);
        cap_n = c;
    }
    if (n > cap_sort) {
        sk_ = grow(sk_, &cap_sort, n, sizeof *sk_);
        tk_ = realloc(tk_, cap_sort * sizeof *tk_);
        si_ = realloc(si_, cap_sort * sizeof *si_), ti_ = realloc(ti_, cap_sort * sizeof *ti_);
    }
    const float shallow = g->ord_shallow, deep = g->ord_deep, cuts = g->ord_cuts, parts_floor = g->ord_parts;
    /* 1. shallow and deep (the keys, order values and boxes were taken at ord_commit) */
    size_t ns = 0, nd = 0, ng = 0;
    for (size_t i = 0; i < n; i++) {
        deep_[i] = 0;
        if (!(use_[i] & 1))
            continue;
        float lo = kmin_[i], hi = kmax_[i];
        if (hi <= lo * shallow)
            sk_[ns] = fbits(lo), si_[ns++] = (uint32_t)i;
        if (hi > lo * deep)
            deep_[i] = 1, nd++;
    }
    /* 2. groups of the shallow triangles, by kmin, then kmax, stable: a radix sort by kmin, then the
     * runs of one kmin by kmax (by insertion: such runs are short, and flat triangles' kmax equal).
     * Only the deep triangles' cuts need them. */
    if (nd) {
        radix_sort(sk_, si_, tk_, ti_, ns);
        for (size_t j = 0; j < ns;) {
            size_t e = j + 1;
            while (e < ns && sk_[e] == sk_[j])
                e++;
            for (size_t x = j + 1; x < e; x++) {
                uint32_t ix = si_[x];
                float m = kmax_[ix];
                size_t y = x;
                for (; y > j && kmax_[si_[y - 1]] > m; y--)
                    si_[y] = si_[y - 1];
                si_[y] = ix;
            }
            j = e;
        }
        for (size_t j = 0; j < ns; j++) {
            uint32_t i = si_[j];
            float lo = kmin_[i], hi = kmax_[i];
            const float *b = box_[i];
            if (ng) {
                size_t q = ng - 1;
                if (lo <= gk_[q] * C1001 && fabsf(hi - gm_[q]) <= gm_[q] * C0001) {
                    float *gb = gb_[q];
                    if (b[0] < gb[0]) gb[0] = b[0];
                    if (b[1] < gb[1]) gb[1] = b[1];
                    if (b[2] > gb[2]) gb[2] = b[2];
                    if (b[3] > gb[3]) gb[3] = b[3];
                    if (hi > gm_[q]) gm_[q] = hi;
                    continue;
                }
            }
            gk_[ng] = lo, gm_[ng] = hi;
            memcpy(gb_[ng], b, sizeof gb_[ng]);
            ng++;
        }
        cell_iw = 128.0f / (float)(g->width > 16 ? g->width : 16), cell_ih = 128.0f / (float)(g->height > 16 ? g->height : 16);
        for (size_t q = 0; q < ng; q++) {
            gq_[q] = box_coarse(gb_[q], 0);
            for (int c = 0; c < 4; c++)
                gbk_[q][c] = fkey(ldbits(&gb_[q][c]));
        }
    }
    /* 3. and 4. the deep triangles' cuts, cut in the order drawn within the parts' budget: the
     * limit L the larger of GL_ORDER_PARTS_PND and n / 2 + 256 (D48), a triangle with m cuts cut
     * when parts + 2m + 1 <= L, the parts counted as the triangles of their fans (those not drawn
     * too); while the parts are fewer than L. As integers: cut while parts + 2m + 1 <= floor(L),
     * go on while parts < ceil(L). */
    const size_t cap = 2 * n - 1;
    size_t limit = (n + 512) / 2, stop = (n + 513) / 2;
    if (parts_floor > (double)n * 0.5 + 256.0) {    /* (not for a NaN) */
        double pf = parts_floor < 1e15f ? (double)parts_floor : 1e15;
        limit = (size_t)pf, stop = (size_t)ceil(pf);
    }
    /* (float)m <= GL_ORDER_CUTS_PND for the cuts' count m >= 1: m <= mlim (none for a NaN) */
    const size_t mlim = !(cuts >= 1.0f) ? 0 : cuts >= 1073741824.0f ? (size_t)1 << 30 : (size_t)cuts;
    size_t made = 0;
    nparts = 0;
    for (size_t i = 0; i < n; i++) {
        pcount_[i] = 0;
        if (!nd || !deep_[i] || made >= stop)
            continue;
        otri tw;                        /* (the triangle as given) */
        unpack(&tris[i], &tw);
        if (draws_nothing(&tw, tris[i].far))
            continue;
        float lo = kmin_[i], hi = kmax_[i], kl = lo / shallow;
        const float *b = box_[i];
        /* the first group whose kmin is greater than kmin / shallow (none for a NaN) */
        size_t a = 0, z = ng;
        while (a < z) {
            size_t mid = (a + z) / 2;
            if (gk_[mid] > kl)
                z = mid;
            else
                a = mid + 1;
        }
        /* ... and the first whose kmin is not less than kmax */
        size_t e = ng;
        for (size_t lo2 = a; lo2 < e;) {
            size_t mid = (lo2 + e) / 2;
            if (gk_[mid] < hi)
                lo2 = mid + 1;
            else
                e = mid;
        }
        /* The cuts sorted and thinned as they come, without a sort: the groups' kmin come in
         * ascending order, and a group's kmax waits in a min-heap until a kmin not below it comes
         * (or the scan's end); so the stream is the sorted cuts, thinned at once into cand_. The
         * thinned cuts of a stream's start are those of all the cuts' start, so once they are more
         * than GL_ORDER_CUTS_PND or the budget takes, the triangle stays whole and the scan ends.
         * The first 2n - 1 cuts taken (in the groups' order) are all there are anyway: n - 1 groups
         * at most bring cuts, the triangle's own none. */
        /* (Compared as bits in the ARM's registers: the keys are usable, positive and finite, so
         * they order as their bits do, last x 1.001 too; the boxes as fkey. The A9 waits for each
         * float compare's flags.) */
        size_t nraw = 0, m = 0, nh = 0;
        uint32_t lim = 0, lob = fbits(lo), hib = fbits(hi);
        int whole = 0;
        const uint32_t tq = box_coarse(b, 1);
        const int32_t b0 = fkey(ldbits(&b[0])), b1 = fkey(ldbits(&b[1])), b2 = fkey(ldbits(&b[2])), b3 = fkey(ldbits(&b[3]));
        cand_ = grow(cand_, &cap_cand, 2 * ng + 2, sizeof *cand_);
        heap_ = grow(heap_, &cap_heap, 2 * ng + 2, sizeof *heap_);
#define FEED(v) do { uint32_t v_ = (v); if (!m || v_ > lim) { float f_; memcpy(&f_, &v_, 4); \
            cand_[m++] = f_, lim = fbits(f_ * C1001); \
            if (m > mlim || made + 2 * m + 1 > limit) whole = 1; } } while (0)
        for (size_t q = a; q < e && nraw < cap && !whole; q++) {
            q = coarse_next(gq_, q, e, tq);
            if (q == e)
                break;
            const int32_t *gb = gbk_[q];
            if (!(gb[0] <= b2 && b0 <= gb[2] && gb[1] <= b3 && b1 <= gb[3]))
                continue;
            uint32_t xk = ldbits(&gk_[q]), xm = ldbits(&gm_[q]);
            if (lob < xk) {
                while (nh && heap_[0] <= xk && !whole)
                    FEED(heap_pop(heap_, &nh));
                if (whole)
                    break;
                FEED(xk);
                nraw++;
            }
            if (!whole && nraw < cap && xm != xk && lob < xm && xm < hib) {
                heap_push(heap_, &nh, xm);
                nraw++;
            }
        }
        while (nh && !whole)
            FEED(heap_pop(heap_, &nh));
#undef FEED
        if (!m || whole)
            continue;
        size_t first = nparts, k = cut_triangle(&tw, cand_, (int)m, tris[i].far);
        pfirst_[i] = (uint32_t)first, pcount_[i] = (uint32_t)(nparts - first) + 1;     /* (the parts drawn, + 1) */
        made += k;
    }
    g->st.ord_parts += made;
    /* 5. by order value, stable: a triangle's parts in its place, in the order made */
    size_t ni = 0, need = n + nparts;
    if (need > cap_sort) {
        sk_ = grow(sk_, &cap_sort, need, sizeof *sk_);
        tk_ = realloc(tk_, cap_sort * sizeof *tk_);
        si_ = realloc(si_, cap_sort * sizeof *si_), ti_ = realloc(ti_, cap_sort * sizeof *ti_);
    }
    for (size_t i = 0; i < n; i++) {
        if (!pcount_[i]) {
            if (!(use_[i] & 2))         /* (one wholly beyond an edge not drawn, D48) */
                sk_[ni] = fbits(ov_[i]), si_[ni++] = (uint32_t)i;
            continue;
        }
        for (uint32_t x = 0; x + 1 < pcount_[i]; x++)
            sk_[ni] = fbits(pov_[pfirst_[i] + x]), si_[ni++] = (uint32_t)(n + pfirst_[i] + x);
    }
    radix_sort(sk_, si_, tk_, ti_, ni);
    return ni;
}

/* ---- drawing */

/* corner J of a set record, the same */
static inline __attribute__((always_inline)) void pack_set(uint8_t *p, const oset *o, int j, int fmt)
{
    pack_vtx(p, &o->x[j], &o->y[j], &o->z[j], &o->w[j], o->c[j], o->fog[j], &o->s0[j], &o->t0[j], &o->s1[j], &o->t1[j], fmt);
}

#if defined(__ARM_NEON) && defined(__arm__)
/* fz32 of four floats' bits: a zero, a subnormal or a NaN 0 */
static inline uint32x4_t fz4(uint32x4_t u)
{
    uint32x4_t e = vandq_u32(u, vdupq_n_u32(0x7F800000u));
    uint32x4_t nan = vandq_u32(vceqq_u32(e, vdupq_n_u32(0x7F800000u)), vtstq_u32(u, vdupq_n_u32(0x7FFFFFu)));
    return vbicq_u32(u, vorrq_u32(vceqq_u32(e, vdupq_n_u32(0)), nan));
}

/* The three corners of a set record of one texture unit (32 bytes each), the same as pack_set packs
 * them, in NEON, the record's fields three lanes at a time: x and y x 256 rounded half to even by
 * 1.5 x 2^23 added and taken away (exact: the corners it packs lie inside the guard band, |x x 256|
 * < 2^21, a triangle with one outside it takes draw_band; NEON rounds to nearest even, and a
 * subnormal it flushes rounds to 0 either way), rhw, s and t flushed on their bits, the color words;
 * the lanes turned into corners; the depth and fog words by pz24 after. */
static inline void pack_set3(uint8_t *p, const oset *o)
{
    const float *f = o->x;
    const uint32_t *u = (const uint32_t *)(const void *)o;
    const float32x4_t k256 = vdupq_n_f32(256.0f), mg = vdupq_n_f32(12582912.0f);
    uint32x4_t px = vreinterpretq_u32_s32(vcvtq_s32_f32(vsubq_f32(vaddq_f32(vmulq_f32(vld1q_f32(f), k256), mg), mg)));
    uint32x4_t py = vreinterpretq_u32_s32(vcvtq_s32_f32(vsubq_f32(vaddq_f32(vmulq_f32(vld1q_f32(f + 3), k256), mg), mg)));
    uint32x4_t w = fz4(vld1q_u32(u + 9)), s = fz4(vld1q_u32(u + 12)), t = fz4(vld1q_u32(u + 15));
    uint32x4_t c = vld1q_u32(u + 18), zero = vdupq_n_u32(0);
    uint32x4x2_t a01 = vtrnq_u32(px, py), a23 = vtrnq_u32(zero, w);
    uint32x4x2_t b01 = vtrnq_u32(c, s), b23 = vtrnq_u32(t, zero);
    uint32_t *q = (uint32_t *)(void *)p;
    vst1q_u32(q, vcombine_u32(vget_low_u32(a01.val[0]), vget_low_u32(a23.val[0])));
    vst1q_u32(q + 4, vcombine_u32(vget_low_u32(b01.val[0]), vget_low_u32(b23.val[0])));
    vst1q_u32(q + 8, vcombine_u32(vget_low_u32(a01.val[1]), vget_low_u32(a23.val[1])));
    vst1q_u32(q + 12, vcombine_u32(vget_low_u32(b01.val[1]), vget_low_u32(b23.val[1])));
    vst1q_u32(q + 16, vcombine_u32(vget_high_u32(a01.val[0]), vget_high_u32(a23.val[0])));
    vst1q_u32(q + 20, vcombine_u32(vget_high_u32(b01.val[0]), vget_high_u32(b23.val[0])));
    q[2] = pz24(o->z[0]) | (uint32_t)o->fog[0] << 24;
    q[10] = pz24(o->z[1]) | (uint32_t)o->fog[1] << 24;
    q[18] = pz24(o->z[2]) | (uint32_t)o->fog[2] << 24;
}
#endif

/* a corner as gl_draw.c's pack_vertex packs it, at P (room reserved) */
static inline __attribute__((always_inline)) void pack_corner(uint8_t *p, const ocorner *c, int fmt)
{
    pack_vtx(p, &c->x, &c->y, &c->z, &c->w, c->c, c->fog, &c->s0, &c->t0, &c->s1, &c->t1, fmt);
}

/* ---- triangles with a window-space corner outside the guard band, cut at it as they are drawn
 * (SPEC 4.7, D47; order.py's band_cut) */

#define GUARD 8000.0                    /* the band's planes on the framebuffer, as clip coordinates are cut */
#define BAND_ATTRS 9                    /* the color and fog bytes, the texture coordinates of both units */

/* a polygon's corner while it is cut: its homogeneous point (x W, y W, z W, W), its attributes, and
 * the corner of the set it is (NULL: a corner the cut made) */
typedef struct {
    double h[4], a[BAND_ATTRS];
    const ocorner *keep;
} bcorner;

/* how far inside plane k a homogeneous point lies: x >= -8000, x <= 8000, y >= -8000, y <= 8000 */
static inline double band_dist(int k, const double h[4])
{
    switch (k) {
    case 0: return h[0] + GUARD * h[3];
    case 1: return GUARD * h[3] - h[0];
    case 2: return h[1] + GUARD * h[3];
    default: return GUARD * h[3] - h[1];
    }
}

/* Triangle T of the set (or a part) cut at the band and drawn as a fan from its first corner, from
 * the values the set keeps of its corners: their homogeneous points with W = 1/rhw of the rhw as
 * packed, in binary64; the four planes in turn, as gl_draw.c's clip_polygon cuts clip coordinates
 * (t = dp / (dp - dq), every value a (1 - t) + b t in binary64, as gl_draw.c's band_lerp: the
 * point, the color and fog bytes, the texture coordinates as packed); a corner inside a plane kept
 * as it is. A new corner's x, y
 * and z are its point divided by its W, its rhw 1/W, each rounded to binary32 as the texture
 * coordinates are, its bytes rounded to the nearest (halves up) and clamped (round_byte); its key
 * is not kept (the order is made). Packed with the state set (ord_state). */
static __attribute__((noinline)) void draw_band(const otri *t, int fmt)
{
    bcorner pa[8], pb[8], *poly = pa, *out = pb;
    int m = 3;
    for (int i = 0; i < 3; i++) {
        const ocorner *c = &t->v[i];
        bcorner *b = &poly[i];
        double w = 1.0 / (double)c->w;
        b->h[0] = (double)c->x * w, b->h[1] = (double)c->y * w, b->h[2] = (double)c->z * w, b->h[3] = w;
        b->a[0] = c->c[0], b->a[1] = c->c[1], b->a[2] = c->c[2], b->a[3] = c->c[3], b->a[4] = c->fog;
        b->a[5] = c->s0, b->a[6] = c->t0, b->a[7] = c->s1, b->a[8] = c->t1;
        b->keep = c;
    }
    for (int k = 0; k < 4 && m; k++) {
        int o = 0;
        for (int i = 0; i < m; i++) {
            const bcorner *p = &poly[i], *q = &poly[(i + 1) % m];
            double dp = band_dist(k, p->h), dq = band_dist(k, q->h);
            if (dp >= 0)
                out[o++] = *p;
            if ((dp >= 0) != (dq >= 0)) {
                double tt = dp / (dp - dq), uu = 1.0 - tt;
                bcorner *n = &out[o++];
                for (int j = 0; j < 4; j++)
                    n->h[j] = p->h[j] * uu + q->h[j] * tt;
                for (int j = 0; j < BAND_ATTRS; j++)
                    n->a[j] = p->a[j] * uu + q->a[j] * tt;
                n->keep = NULL;
            }
        }
        bcorner *x = poly;
        poly = out, out = x, m = o;
    }
    if (m < 3)
        return;
    ocorner cs[8];
    for (int i = 0; i < m; i++) {
        const bcorner *b = &poly[i];
        if (b->keep) {
            cs[i] = *b->keep;
            continue;
        }
        ocorner *c = &cs[i];
        double w = b->h[3];
        c->x = (float)(b->h[0] / w), c->y = (float)(b->h[1] / w), c->z = (float)(b->h[2] / w);
        c->w = (float)(1.0 / w), c->k = 0.0f;
        for (int j = 0; j < 4; j++)
            c->c[j] = round_byte(b->a[j]);
        c->fog = round_byte(b->a[4]);
        c->s0 = (float)b->a[5], c->t0 = (float)b->a[6], c->s1 = (float)b->a[7], c->t1 = (float)b->a[8];
        c->pad_[0] = c->pad_[1] = c->pad_[2] = 0;
    }
    size_t vs = fmt == 1 ? 40 : 32;
    for (int j = 1; j + 1 < m; j++) {
        if (g->pending_n >= (4u << 20))
            batch_cap();
        if (g->pending_n + 3 * vs > g->pending_cap)
            pending_reserve(g->pending_n + 3 * vs);
        uint8_t *p = g->pending + g->pending_n;
        pack_corner(p, &cs[0], fmt);
        pack_corner(p + vs, &cs[j], fmt);
        pack_corner(p + 2 * vs, &cs[j + 1], fmt);
        g->pending_n += 3 * vs;
        g->st.triangles_out++;
    }
}

/* a triangle's state: its registers, its textures, its batch (the model's _ord_state) */
static void ord_state(const ostate *st)
{
    for (int i = 0; i < ORD_REGS; i++)
        if (g->shadow[i] != st->reg[i])     /* (set_reg's own test, without the call where equal) */
            set_reg(i, st->reg[i]);
    for (int u = 0; u < 2; u++)
        if ((st->flags & (u ? DRAW_TEX1 : DRAW_TEX0)) && g->bound_serial[u] != st->serial[u]) {
            flush_draw();
            cmd_bind_desc(u, st->desc[u], st->crc[u][0], st->crc[u][1], st->blk[u][0], st->blk[u][1]);
            g->st.tex_binds++;
            g->bound_serial[u] = st->serial[u];
        }
    if (g->pending_indexed || (g->pending_n && (g->pending_flags != st->flags || g->pending_fmt != st->fmt)))
        flush_draw();
    g->pending_flags = st->flags, g->pending_fmt = st->fmt;
}

/* The set's N triangles and parts in the order drawn (NI of them, order()), each with its state.
 * FAR: the set has triangles with a window-space corner outside the guard band (nfar), each of which
 * and of whose parts draw_band cuts at the band; without (a constant: the loop the sets of 0.5.45
 * took) none is looked for. */
static inline __attribute__((always_inline)) void ord_draw(size_t n, size_t ni, const int far)
{
    uint32_t cur = UINT32_MAX;
    /* The triangles in the order drawn lie anywhere in the set: each is fetched a few triangles
     * ahead, the lines it is drawn with (a record's first three, its fourth with two units; a part's
     * five, the parts being few). */
#define ORD_AHEAD 6
    for (size_t j = 0; j < ni; j++) {
        if (j + ORD_AHEAD < ni) {
            uint32_t r2 = si_[j + ORD_AHEAD];
            if (r2 < n) {
                const char *a = (const char *)&tris[r2];
                __builtin_prefetch(a), __builtin_prefetch(a + 32), __builtin_prefetch(a + 64);
                if (states[tris[r2].st].fmt == 1)
                    __builtin_prefetch(a + 96);
            } else {
                const char *a = (const char *)&parts_[r2 - n];
                __builtin_prefetch(a), __builtin_prefetch(a + 32), __builtin_prefetch(a + 64);
                __builtin_prefetch(a + 96), __builtin_prefetch(a + 128);
            }
        }
        uint32_t r = si_[j];
        const oset *o = r < n ? &tris[r] : NULL;
        const otri *t = r < n ? NULL : &parts_[r - n];
        uint32_t st = o ? o->st : t->st;
        if (st != cur) {
            ord_state(&states[st]);
            cur = st;
        }
        int fmt = g->pending_fmt;
        size_t vs = fmt == 1 ? 40 : 32;
        if (far && (o ? o->far : t->v[0].pad_[0])) {
            /* a window-space corner outside the guard band: cut at it (D47) */
            if (o) {
                otri tw;
                unpack(o, &tw);
                draw_band(&tw, fmt);
            } else
                draw_band(t, fmt);
            continue;
        }
        if (g->pending_n >= (4u << 20))
            batch_cap();                /* (a batch ends at 4 MB, before the next primitive) */
        if (g->pending_n + 3 * vs > g->pending_cap)
            pending_reserve(g->pending_n + 3 * vs);
        uint8_t *p = g->pending + g->pending_n;
        if (o) {
#if defined(__ARM_NEON) && defined(__arm__)
            if (fmt != 1) {
                pack_set3(p, o);
                g->pending_n += 3 * vs;
                g->st.triangles_out++;
                continue;
            }
#endif
            pack_set(p, o, 0, fmt);
            pack_set(p + vs, o, 1, fmt);
            pack_set(p + 2 * vs, o, 2, fmt);
        } else {
            pack_corner(p, &t->v[0], fmt);
            pack_corner(p + vs, &t->v[1], fmt);
            pack_corner(p + 2 * vs, &t->v[2], fmt);
        }
        g->pending_n += 3 * vs;
        g->st.triangles_out++;
    }
#undef ORD_AHEAD
}

void ord_flush(void)
{
    if (!ntris)
        return;
    size_t n = ntris, ni = order();
    g->st.ord_triangles += n;
    uint32_t saved[ORD_REGS];
    memcpy(saved, g->shadow, sizeof saved);
    if (nfar)
        ord_draw(n, ni, 1);
    else
        ord_draw(n, ni, 0);
    ntris = nstates = nparts = nfar = 0;
    for (int i = 0; i < ORD_REGS; i++)
        set_reg(i, saved[i]);
}
