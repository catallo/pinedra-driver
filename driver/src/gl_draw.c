/* gl_draw.c - Vertex processing, primitives, clipping, packing and the packets
 * (model/pinedra/gl/driver.py from "vertex arrays" on, and host.pack_vertex). */
#include <unistd.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "prof.h"
#include "gl_int.h"

#define GUARD_PX 8000.0         /* screen coordinates stay inside the ±8192 px guard band */
#define SUBMIT_WORDS 512        /* hand packets to the core once this many are waiting */

/* ---------------------------------------------------------- packets */

static uint32_t crc_table[256];

uint32_t crc32_buf(uint32_t crc, const void *p, size_t n)
{
    const uint8_t *b = p;
    if (!crc_table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crc_table[i] = c;
        }
    crc = ~crc;
    while (n--)
        crc = crc_table[(crc ^ *b++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

/* On the device a frame is captured when asked for by a file (PND_CAPTURE=DIR in glue.c; the file
 * DIR.go, looked for at every swap and removed): the frame after it keeps all its words until its
 * end (no part of it is handed to the core early) and is written out before it is submitted. */
static int capture_armed;

static void capture_arm(void)
{
    char go[1024];
    if (!g->cfg.capture_dir || dev_emulated(g->dev))
        return;
    snprintf(go, sizeof go, "%s.go", g->cfg.capture_dir);
    if (access(go, F_OK) == 0) {
        unlink(go);
        capture_armed = 1;
    }
}

static void clear_tail_flush(void);

static void cw_push(const uint32_t *w, unsigned n)
{
    if (g->clear_def.on && g->clear_def.tail) {
        /* the clear held back comes before whatever draws or ends the frame; a register (but the
         * framebuffer's) and a texture pass it: it has the registers it goes by with it */
        uint32_t op = w[0] >> 24;
        if (!(op == OP_BIND_TEXTURE || (op == OP_SET_REG && (w[0] & 0xFF) != R_FB_CONFIG)))
            clear_tail_flush();
    }
    if (g->cw_n + n > g->cw_cap) {
        g->cw_cap = g->cw_cap ? 2 * g->cw_cap : 4096;
        g->cw = realloc(g->cw, g->cw_cap * sizeof(uint32_t));
    }
    memcpy(g->cw + g->cw_n, w, n * sizeof(uint32_t));
    g->cw_n += n;
}

static void submit(void)
{
    if (g->cw_n) {
        dev_submit(g->dev, g->cw, g->cw_n);
        g->cw_n = 0;
    }
}

/* PND_CANON_TRIS=1: the canonical log's indexed draws by what they draw, not by how their batches
 * lie in memory: one line for consecutive DRAWs of the same format and flags, with the checksum
 * of their triangles' vertices in the indices' order ("T") and the count of indices. Two builds
 * that pack or batch the vertices differently give the same log when they draw the same triangles. */
static struct {
    int on, pending;
    uint32_t w0, crc, count;
} tc = { -1, 0, 0, 0, 0 };

static void tc_emit(void)
{
    if (tc.pending)
        fprintf(g->canon, "%08x T%08x %08x\n", tc.w0, tc.crc, tc.count);
    tc.pending = 0;
}

/* a packet without addresses to replace, or SET_FB / FENCE (their address is left out) */
void cmd_simple(const uint32_t *w, unsigned n)
{
    cw_push(w, n);
    if ((w[0] >> 24) == OP_SET_FB)
        memcpy(g->fb_words, w, sizeof g->fb_words);
    if (!g->canon)
        return;
    tc_emit();
    int op = w[0] >> 24;
    for (unsigned i = 0; i < n; i++) {
        if (i == 1 && op == OP_SET_FB)
            fprintf(g->canon, " fb");
        else if (i == 1 && op == OP_FENCE)
            fprintf(g->canon, " fence");
        else
            fprintf(g->canon, i ? " %08x" : "%08x", w[i]);
    }
    fputc('\n', g->canon);
}

/* ---- the window's first clear, held back ------------------------------------------------------
 *
 * A 2D program clears the window, draws into a render target and then draws the window with it
 * (SDL2: RenderClear, SetRenderTarget, ..., SetRenderTarget(NULL), RenderCopy). Every change of the
 * color buffer ends a GPU frame (rt_set), so the clear alone was one: a frame of the window's
 * size that the next part of the window then had to load again. Once a texture was a color buffer,
 * a clear of the window before anything else of its frame is kept here instead, with the registers
 * a clear goes by (SPEC 9.11: the clear values, the scissor, the write masks), and issued before
 * the window's first draw, its next clear or the swap: after the target's part, in the frame that
 * is shown. Without one (every game; Descent 3, whose framebuffer object stands for the window)
 * nothing is held back for that.
 *
 * A clear of depth and stencil alone into the window is held back too (clear_def.tail), whatever
 * the program, until the next draw, clear or end of a frame (cw_push): then it is issued first,
 * with the registers it goes by as they were, and those put back (register and texture packets
 * that came since stay before it: the core takes a draw's and a clear's state when they come).
 * Two things take it away instead: the same buffers cleared again by the same registers with
 * nothing drawn between, and the swap, since depth and stencil end with the frame and nothing was
 * drawn that they could have shown. Descent 3 clears the depth four times a frame, twice after its
 * last polygon with the depth test switched off and on between (a register packet: until 0.5.9 it
 * sent the first of the two on its way), and a clear in the middle of a frame is a pass over every
 * tile: 1.7 to 2 ms each at 640 x 480 (doc/BUDGET.md). PND_CLEAR_TAIL=0 issues them at once.
 *
 * Depth layers. A clear of the whole depth buffer to 1 after something was drawn (Descent 3 before
 * its cockpit, 67 of a frame's 108 draws done) is that pass over every tile, and what it is for
 * needs no pass: everything drawn after it is to count as nearer than everything before. So a
 * frame's depth range is cut into layers, the first the farthest, and such a clear is a step to
 * the next: what is drawn from then on has its depth in a range below all that was, and the tests
 * come out as after the clear (less, less or equal, always and never alike; equal and the greater
 * ones differ only for a depth of exactly 1). The application's depth range and the values of the
 * other clears go into the layer (zl_map). A frame has as many layers as the frame before would
 * have used, 1, 2 or 4 (a layer has the 24 bits less one or two), fewer again after 30 frames that
 * wanted fewer; a clear that finds no layer left is a clear, and the layers start over behind it.
 * Depth starts at 1 in every frame (SPEC 9.11), so a frame's first clear stays what it was, a
 * packet that costs nothing there. PND_ZLAYERS=0: none; with PND_CLEAR_TAIL=0 as well the packets
 * are those of 0.5.7. */
static const uint8_t clear_regs[8] = { R_CLEAR_COLOR, R_CLEAR_DEPTH, R_CLEAR_STENCIL, R_SCISSOR_MIN, R_SCISSOR_MAX,
                                       R_COLOR_MASK, R_DEPTH, R_STENCIL_FUNC };

/* a register a clear goes by as a clear now would find it: the scissor's two without the viewport
 * (the registers themselves are cut to it for the draws: gl_state.c, sync_scissor) */
static uint32_t clear_reg_now(int i)
{
    return i == 3 ? g->sc_plain[0] : i == 4 ? g->sc_plain[1] : g->shadow[clear_regs[i]];
}

int clear_defer(uint32_t mask, uint32_t color, uint32_t depth, uint32_t stencil)
{
    static int on = -1;                 /* PND_CLEAR_DEFER=0: none (comparisons) */
    static int tail_on = -1;            /* PND_CLEAR_TAIL=0: clears of depth and stencil alone at once */
    if (on < 0) {
        on = !(getenv("PND_CLEAR_DEFER") && getenv("PND_CLEAR_DEFER")[0] == '0');
        tail_on = !(getenv("PND_CLEAR_TAIL") && getenv("PND_CLEAR_TAIL")[0] == '0');
    }
    int regs_ok = 1;
    for (int i = 3; i < 8; i++)
        if (!(g->shadow_valid >> clear_regs[i] & 1))
            regs_ok = 0;
    if (g->clear_def.on) {
        if (!g->clear_def.tail)
            clear_flush();
        else {
            /* the same buffers again by the same registers and nothing drawn between: the held
             * one is gone; any other leaves something of the held one's alone */
            int same = !(g->clear_def.mask & ~mask) && regs_ok;
            for (int i = 3; same && i < 8; i++)
                same = clear_reg_now(i) == g->clear_def.reg[i];
            if (same)
                g->clear_def.on = 0;
            else
                clear_tail_flush();
        }
    }
    /* depth and stencil alone, into the window: held back (below) */
    if (tail_on && !(mask & 1) && !g->rt_tex && regs_ok) {
        g->clear_def.on = 1, g->clear_def.tail = 1, g->clear_def.mask = mask;
        g->clear_def.reg[0] = color, g->clear_def.reg[1] = depth, g->clear_def.reg[2] = stencil;
        for (int i = 3; i < 8; i++)
            g->clear_def.reg[i] = clear_reg_now(i);
        return 1;
    }
    if (!on || !g->fbo_tex_seen || g->rt_tex || g->rt_part || g->snaps || g->pending_n || g->pidx_n || !regs_ok)
        return 0;
    g->clear_def.on = 1, g->clear_def.tail = 0, g->clear_def.mask = mask;
    g->clear_def.reg[0] = color, g->clear_def.reg[1] = depth, g->clear_def.reg[2] = stencil;
    for (int i = 3; i < 8; i++)
        g->clear_def.reg[i] = clear_reg_now(i);
    return 1;
}

/* the held clear's packets: the registers it goes by where they are others now, the clear, the
 * registers back (the packets themselves, not set_reg: this runs inside flush_draw too, before a
 * draw's packet) */
static void clear_issue(void);

static void clear_tail_flush(void)
{
    g->clear_def.on = 0;
    clear_issue();
}

void clear_flush(void)
{
    if (g->clear_def.on && g->clear_def.tail) {
        clear_tail_flush();
        return;
    }
    if (!g->clear_def.on || g->rt_tex)
        return;
    g->clear_def.on = 0;
    clear_issue();
}

static void clear_issue(void)
{
    for (int i = 0; i < 8; i++) {
        int r = clear_regs[i];
        if ((g->shadow_valid >> r & 1) && g->shadow[r] == g->clear_def.reg[i])
            continue;
        uint32_t w[2] = { (OP_SET_REG << 24) | (uint32_t)r, g->clear_def.reg[i] };
        cmd_simple(w, 2);
        g->st.state_packets++;
    }
    uint32_t c = (OP_CLEAR << 24) | (g->clear_def.mask << 16);
    cmd_simple(&c, 1);
    for (int i = 0; i < 8; i++) {
        int r = clear_regs[i];
        if (!(g->shadow_valid >> r & 1)) {
            g->shadow[r] = g->clear_def.reg[i], g->shadow_valid |= 1u << r;
            continue;
        }
        if (g->shadow[r] == g->clear_def.reg[i])
            continue;
        uint32_t w[2] = { (OP_SET_REG << 24) | (uint32_t)r, g->shadow[r] };
        cmd_simple(w, 2);
        g->st.state_packets++;
    }
    g->snaps++;                         /* the clear's state, and the draw after it has its own */
    g->snap_dirty = 1;
}

/* ---- depth layers (the comment above clear_defer) ---- */
static void zl_set(int k)
{
    g->zl_k = k;
    g->zl_hi = 1.0 - (double)k / g->zl_n;
    g->zl_lo = 1.0 - (double)(k + 1) / g->zl_n;
}

/* glClear, the whole depth buffer to 1, the draws before it issued: 1 when a layer stands for it */
int zl_clear(void)
{
    if (!g->zl_drawn)                   /* nothing drawn since the frame's start (a clear: it costs nothing */
        return g->zl_sw;                /* there) or since a step (the layer is as the step left it) */
    g->zl_drawn = 0, g->zl_last = 1;
    if (g->zl_k + 1 < g->zl_n) {
        zl_set(g->zl_k + 1);
        g->zl_sw = 1;
        return 1;
    }
    zl_set(0);                          /* no layer left: a clear, and the layers start over behind it */
    g->zl_sw = 0;
    return 0;
}

/* the whole depth buffer is cleared to 1 by a packet: every layer is free again */
void zl_whole(void)
{
    zl_set(0);
    g->zl_drawn = 0, g->zl_sw = 0, g->zl_last = 0;
}

/* the swap: the next frame's layers, by the clears of this one that a draw followed */
static void zl_frame(void)
{
    int n = g->zl_want >= 2 ? 4 : g->zl_want == 1 ? 2 : 1;
    if (n > g->zl_max)
        n = g->zl_max;
    if (n >= g->zl_n)
        g->zl_n = n, g->zl_low = 0;
    else if (++g->zl_low >= 30)
        g->zl_n = n, g->zl_low = 0;
    g->zl_want = 0, g->zl_last = 0, g->zl_drawn = 0, g->zl_sw = 0;
    zl_set(0);
}

void cmd_draw(uint32_t base, uint32_t count, int fmt, int flags, uint32_t crc, uint32_t ibase, uint32_t icrc)
{
    clear_flush();
    g->zl_drawn = 1;
    /* depth or stencil values a later draw could test against (read_surface): the registers this
     * draw goes by (set_reg sends a batch before it changes one) */
    if ((g->shadow[R_DEPTH] & 0x11u) == 0x11u)
        g->z_live = 1;
    if (g->shadow[R_STENCIL_FUNC] & 1u)
        g->s_live = 1;
    if (g->zl_last)
        g->zl_want++, g->zl_last = 0;
    uint32_t w[4] = { (OP_DRAW << 24) | ((uint32_t)fmt << 16) | (uint32_t)flags, base, count, ibase };
    cw_push(w, 4);
    if (g->snap_dirty)
        g->snaps++, g->snap_dirty = 0;
    if (tc.on < 0)
        tc.on = getenv("PND_CANON_TRIS") && getenv("PND_CANON_TRIS")[0] == '1';
    if (g->canon && tc.on && ibase) {
        if (tc.pending && tc.w0 != w[0])
            tc_emit();
        if (!tc.pending)
            tc.pending = 1, tc.w0 = w[0], tc.crc = 0, tc.count = 0;
        const uint8_t *vb = g->vout_direct ? g->vout : g->pending;
        size_t stride = fmt == 1 ? 40 : 32;
        for (size_t i = 0; i < g->pidx_n; i++)
            tc.crc = crc32_buf(tc.crc, vb + g->pidx[i] * stride, stride);
        tc.count += (uint32_t)g->pidx_n;
    } else if (g->canon) {
        tc_emit();
        fprintf(g->canon, "%08x v%08x %08x ", w[0], crc, count);
        if (ibase)
            fprintf(g->canon, "i%08x\n", icrc);
        else
            fprintf(g->canon, "00000000\n");
    }
    if (!dev_emulated(g->dev) && g->cw_n >= SUBMIT_WORDS && !capture_armed)
        submit();
}

static int tex_check_on(void);
static void tex_check_bind(uint32_t base, uint32_t size);

/* a texture's descriptor on a stage; with it what the capture and the canonical log need of the
 * texture (its block, its checksums), which an ordered set's state keeps too (gl_order.c) */
void cmd_bind_desc(int stage, const uint32_t desc[8], uint32_t crc_tex, uint32_t crc_pal, uint32_t mem_base,
                   uint32_t mem_size)
{
    uint32_t w[9];
    w[0] = (OP_BIND_TEXTURE << 24) | ((uint32_t)stage << 16);
    memcpy(w + 1, desc, 32);
    cw_push(w, 9);
    g->snap_dirty = 1;
    g->ord_dirty = 1;
    memcpy(g->bound_desc[stage], desc, 32);
    g->bound_blk[stage][0] = mem_base, g->bound_blk[stage][1] = mem_size;
    g->bound_crc[stage][0] = crc_tex, g->bound_crc[stage][1] = crc_pal;
    g->bound_ok[stage] = 1;
    if (tex_check_on())
        tex_check_bind(mem_base, mem_size);
    if (g->cfg.capture_dir) {
        if (g->fblk_n == g->fblk_cap) {
            g->fblk_cap = g->fblk_cap ? 2 * g->fblk_cap : 256;
            g->fblk = realloc(g->fblk, g->fblk_cap * sizeof *g->fblk);
        }
        g->fblk[g->fblk_n][0] = mem_base, g->fblk[g->fblk_n][1] = mem_size;
        g->fblk_n++;
    }
    if (g->canon) {
        tc_emit();
        fprintf(g->canon, "%08x t%08x %08x ", w[0], crc_tex, w[2]);
        if (w[3])
            fprintf(g->canon, "p%08x", crc_pal);
        else
            fprintf(g->canon, "00000000");
        for (int i = 4; i < 9; i++)
            fprintf(g->canon, " %08x", w[i]);
        fputc('\n', g->canon);
    }
}

void cmd_bind_texture(int stage, const gltex *t)
{
    cmd_bind_desc(stage, t->desc, t->crc_tex, t->crc_pal, t->mem_base, t->mem_size);
}

/* ---------------------------------------------------------- capture */

static const uint32_t reset_values[R_NUM] = {
    [R_SCISSOR_MAX] = 0xFFFFFFFF, [R_DEPTH] = 0x10, [R_STENCIL_FUNC] = 0xFFFF0000, [R_BLEND] = 0x22,
    [R_LOGIC_OP] = 0x06, [R_COLOR_MASK] = 0xF, [R_CLEAR_DEPTH] = 0xFFFFFF, [R_FB_CONFIG] = 1,
};

/* the core's state now: what the next frame starts from */
void capture_mark(void)
{
    for (int i = 0; i < R_NUM; i++)
        g->start_regs[i] = (g->shadow_valid >> i & 1) ? g->shadow[i] : reset_values[i];
    memcpy(g->start_fb, g->fb_words, sizeof g->start_fb);
    memcpy(g->start_desc, g->bound_desc, sizeof g->start_desc);
    memcpy(g->start_blk, g->bound_blk, sizeof g->start_blk);
    g->start_ok[0] = g->bound_ok[0], g->start_ok[1] = g->bound_ok[1];
    g->fblk_n = 0;
}

static int cmp_blk(const void *a, const void *b)
{
    const uint32_t *x = a, *y = b;
    return x[0] < y[0] ? -1 : x[0] > y[0];
}

static void put_words(FILE *f, uint32_t lo, uint32_t hi)
{
    for (uint32_t a = lo & ~7u; a < hi; a += 8) {
        uint64_t v;
        memcpy(&v, (const void *)dev_ptr(g->dev, a), 8);
        fprintf(f, "%07x %016llx\n", a / 8, (unsigned long long)v);
    }
}

/* The frame as tb_core_ring reads it (sim/core_ring/gen_trace_ring.py's files): a ring that
 * restores the state the frame starts from, then its packets; the memory it reads. */
static void capture_write(void)
{
    char path[1024];
    const char *dir = g->cfg.capture_dir;
    unsigned n = 0;
    uint32_t *r = malloc((4 + 2 * R_NUM + 18 + g->cw_n) * sizeof(uint32_t));
    r[n++] = OP_SET_FB << 24;
    r[n++] = g->start_fb[1], r[n++] = g->start_fb[2], r[n++] = g->start_fb[3];
    for (int i = 0; i < R_NUM; i++)
        r[n++] = (OP_SET_REG << 24) | (uint32_t)i, r[n++] = g->start_regs[i];
    for (int u = 0; u < 2; u++)
        if (g->start_ok[u]) {
            r[n++] = (OP_BIND_TEXTURE << 24) | ((uint32_t)u << 16);
            memcpy(r + n, g->start_desc[u], 32);
            n += 8;
        }
    memcpy(r + n, g->cw, g->cw_n * sizeof(uint32_t));
    n += g->cw_n;

    mkdir(dir, 0777);
    snprintf(path, sizeof path, "%s/ring.txt", dir);
    FILE *f = fopen(path, "w");
    for (unsigned i = 0; i < n; i++)
        fprintf(f, "%08x\n", r[i]);
    fclose(f);
    snprintf(path, sizeof path, "%s/info.txt", dir);
    f = fopen(path, "w");
    fprintf(f, "%u %x %x\n", n, PND_FENCE, g->fence_value);
    fclose(f);

    /* memory, by address: the ring, the frame's vertex data, every texture block it binds */
    snprintf(path, sizeof path, "%s/mem.txt", dir);
    f = fopen(path, "w");
    for (unsigned i = 0; i < n; i += 2)
        fprintf(f, "%07x %016llx\n", (PND_RING + 4 * i) / 8,
                (unsigned long long)(r[i] | (uint64_t)(i + 1 < n ? r[i + 1] : 0) << 32));
    if (g->vring_borrowed)              /* the frame's vertex data in the other buffers too */
        put_words(f, PND_VTX, PND_VTX + PND_VTX_BUFS * PND_VTX_SIZE);
    else
        put_words(f, g->vring_base, g->vring_ptr);
    for (int u = 0; u < 2; u++)
        if (g->start_ok[u]) {
            if (g->fblk_n == g->fblk_cap) {
                g->fblk_cap = g->fblk_cap ? 2 * g->fblk_cap : 256;
                g->fblk = realloc(g->fblk, g->fblk_cap * sizeof *g->fblk);
            }
            g->fblk[g->fblk_n][0] = g->start_blk[u][0], g->fblk[g->fblk_n][1] = g->start_blk[u][1];
            g->fblk_n++;
        }
    qsort(g->fblk, g->fblk_n, sizeof *g->fblk, cmp_blk);
    uint32_t done = 0;
    for (size_t i = 0; i < g->fblk_n; i++) {
        uint32_t lo = g->fblk[i][0], hi = lo + g->fblk[i][1];
        if (lo < done)
            lo = done;
        if (lo < hi)
            put_words(f, lo, hi);
        if (hi > done)
            done = hi;
    }
    uint32_t rs = 16;
    while (rs < n + 1)
        rs *= 2;
    fprintf(f, "%07x %016llx\n", (PND_CTRL + 0x20) / 8, (unsigned long long)(PND_RING | (uint64_t)rs << 32));
    fprintf(f, "%07x %016llx\n", (PND_CTRL + 0x28) / 8, (unsigned long long)(pnd_bin_base() | (uint64_t)pnd_bin_size() << 32));
    fclose(f);
    free(r);
    fprintf(stderr, "pinedra: frame %u captured into %s (%u ring words)\n", g->frame, dir, n);
}

/* ------------------------------------------------------------ flush */

/* A frame's vertex data outgrows its buffer's 8 MB (0.5.27): the frames before it are let finish,
 * so that nothing reads the other two buffers any more, and the frame goes on in them, up to the
 * area's end, then from the area's start up to its own buffer; the next frame waits for this one
 * (pnd_gl_swap_now). Only such frames give up their overlap with the frames around them, and they
 * are slow ones; a game's frames stay below 2 MB (Jedi Academy's heaviest 1.4). 1: room for `need`
 * bytes (64-byte aligned) now. */
static int vring_borrow(uint32_t need)
{
    const uint32_t end = PND_VTX + PND_VTX_BUFS * PND_VTX_SIZE;
    if (!g->vring_borrowed) {
        dev_fence_wait(g->dev, g->frame);   /* frame F-1's fence is F: every frame before this one done */
        g->vring_borrowed = 1;
        g->st.vtx_borrows++;
        g->vring_limit = end;
        if (((g->vring_ptr + 63) & ~63u) + need <= g->vring_limit)
            return 1;
    }
    if (g->vring_borrowed == 1 && g->vring_base > PND_VTX) {
        g->vring_borrowed = 2;
        g->vring_ptr = PND_VTX;
        g->vring_limit = g->vring_base;
        return PND_VTX + need <= g->vring_limit;
    }
    return 0;
}

/* PND_VTX_CHECK=1 (emulation; tools/vbtest.sh): the bytes at the address a DRAW packet names
 * compared with the draw's own, so that data placed in the wrong buffer shows */
static void vtx_check(uint32_t addr, const void *src, size_t n)
{
    static int on = -1;
    if (on < 0)
        on = getenv("PND_VTX_CHECK") != NULL;
    if (!on || !n || !dev_emulated(g->dev))
        return;
    const uint8_t *m = dev_direct(g->dev, addr);
    if (!m || memcmp(m, src, n))
        fprintf(stderr, "pinedra: the vertex data at %08x is not the draw's (%zu bytes)\n", addr, n);
}

/* PND_TEX_CHECK=1 (emulation; tools/ordtest.sh): each texture block a frame binds is checked at the
 * frame's end against its bytes when it was bound, so that a texture image changed in place while a
 * draw of the frame (an ordered set's triangle among them) still takes it shows */
static struct { uint32_t base, size, crc; } *tcheck;
static size_t ntcheck, cap_tcheck;
static int tex_check_on(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("PND_TEX_CHECK") != NULL;
    return on && dev_emulated(g->dev);
}
static void tex_check_bind(uint32_t base, uint32_t size)
{
    const uint8_t *m = size ? dev_direct(g->dev, base) : NULL;
    if (!m)
        return;
    if (ntcheck == cap_tcheck) {
        cap_tcheck = cap_tcheck ? 2 * cap_tcheck : 256;
        tcheck = realloc(tcheck, cap_tcheck * sizeof *tcheck);
    }
    tcheck[ntcheck].base = base, tcheck[ntcheck].size = size, tcheck[ntcheck].crc = crc32_buf(0, m, size);
    ntcheck++;
}
static void tex_check_frame(void)
{
    for (size_t i = 0; i < ntcheck; i++) {
        const uint8_t *m = dev_direct(g->dev, tcheck[i].base);
        if (!m || crc32_buf(0, m, tcheck[i].size) != tcheck[i].crc)
            fprintf(stderr, "pinedra: frame %u's texture block at %08x (%u bytes) changed after it was bound\n",
                    g->frame, tcheck[i].base, tcheck[i].size);
    }
    ntcheck = 0;
}

/* a draw that found no room in all three buffers: dropped, said once a frame */
static void vring_drop(uint32_t need)
{
    g->st.vtx_dropped++;
    if (g->vtx_drop_said != g->frame + 1) {
        g->vtx_drop_said = g->frame + 1;
        fprintf(stderr, "pinedra: frame %u's vertex data passed the vertex buffers' %u MB: draws dropped "
                "(this one %u bytes)\n", g->frame, (PND_VTX_BUFS * PND_VTX_SIZE) >> 20, need);
    }
}

/* an indexed batch: its vertices, then its indices behind them */
static void flush_indexed(void)
{
    size_t ib = (g->pidx_n * 2 + 7) & ~(size_t)7;
    uint32_t base = (g->vring_ptr + 63) & ~63u, ibase = base + (((uint32_t)g->pending_n + 7) & ~7u);
    uint32_t need = (((uint32_t)g->pending_n + 7) & ~7u) + (uint32_t)ib;
    if (ibase + ib > g->vring_limit && g->pidx_n) {
        if (g->vout_direct)
            batch_to_pending();          /* written in place: into g->pending, should it have to move */
        if (vring_borrow(need)) {
            base = (g->vring_ptr + 63) & ~63u;
            ibase = base + (((uint32_t)g->pending_n + 7) & ~7u);
        }
    }
    if (ibase + ib > g->vring_limit) {
        if (g->pidx_n)
            vring_drop(need);
    } else if (g->pidx_n) {
        if (g->pidx_n & 3)
            memset(g->pidx + g->pidx_n, 0, (4 - (g->pidx_n & 3)) * sizeof *g->pidx);
        if (g->vout_direct)
            dev_direct_done(g->dev);    /* the vertices are there already (gl_fast.c, batch_start) */
        else
            dev_write(g->dev, base, g->pending, (g->pending_n + 7) & ~(size_t)7);
        dev_write(g->dev, ibase, g->pidx, ib);
        vtx_check(base, g->vout_direct ? g->vout : g->pending, g->pending_n);
        vtx_check(ibase, g->pidx, g->pidx_n * 2);
        g->vring_ptr = ibase + (uint32_t)ib;
        cmd_draw(base, (uint32_t)g->pidx_n, g->pending_fmt, g->pending_flags,
                 g->canon ? crc32_buf(0, g->vout_direct ? g->vout : g->pending, g->pending_n) : 0, ibase,
                 g->canon ? crc32_buf(0, g->pidx, g->pidx_n * 2) : 0);
        g->st.draws++;
        g->st.vertex_bytes += g->pending_n + g->pidx_n * 2;
    }
    g->pending_n = 0, g->pending_vn = 0, g->pidx_n = 0;
    g->vout_direct = 0, g->vout = g->pending;
    g->batch++;
}

void flush_draw(void)
{
    if (g->pending_indexed) {
        if (g->pending_n || g->pidx_n)
            flush_indexed();
        g->pending_indexed = 0;
        g->vout_direct = 0, g->vout = g->pending;
        return;
    }
    if (!g->pending_n)
        return;
    int stride = g->pending_fmt == 1 ? 40 : 32;
    uint32_t count = (uint32_t)(g->pending_n / stride);
    uint32_t base = (g->vring_ptr + 63) & ~63u;
    if (base + g->pending_n > g->vring_limit) {
        if (vring_borrow((uint32_t)g->pending_n))
            base = (g->vring_ptr + 63) & ~63u;
        if (base + g->pending_n > g->vring_limit) {
            vring_drop((uint32_t)g->pending_n);
            g->pending_n = 0;
            return;
        }
    }
    /* (Through g->pending and dev_write's copy, not packed in place: on the device's write-combined
     * mapping the ordered set's and window-space draws' stores, spread over their packing, cost the
     * game's thread on the other core more than the copy costs this one; 0.5.44, the port's select.
     * gl_fast.c's indexed batches go in place.) */
    dev_write(g->dev, base, g->pending, g->pending_n);
    vtx_check(base, g->pending, g->pending_n);
    g->vring_ptr = base + (uint32_t)g->pending_n;
    cmd_draw(base, count, g->pending_fmt, g->pending_flags, g->canon ? crc32_buf(0, g->pending, g->pending_n) : 0, 0, 0);
    g->st.draws++;
    g->st.vertex_bytes += g->pending_n;
    g->pending_n = 0;
}

/* The frames queued between a game's input and the screen: up to FRAMES_AHEAD between the game's
 * thread and the driver's (thread.c) and two more for the core. Deep queues keep the CPU's threads
 * and the core busy; when the core holds the game up they fill, and an input waits behind them (a
 * mouse turn to the screen in Serious Sam, the core at 33 ms a frame: 249 ms with both deep, 151 ms
 * with none to the driver's thread and one for the core; doc/BENCHMARKS.md). When the CPU holds the
 * game up they stay empty, and short ones would only cost frames (Quake II at 640 x 480: -15 %).
 * So: short when the core's time a frame reaches 98 % of the time between swaps (the core busy all
 * the time), deep again below 90 %, both averaged over about 32 frames: in Quake II and III at
 * 640 x 480 the core takes 80 to 93 % of a frame, and over eight frames at 95 % single heavy stretches
 * made the queues short in a fifth to a half of the frames, -4 to -6 % of the frames.
 *
 * Where the core and the CPU take about the same time, short queues are their own undoing: without
 * the overlap the frames take over a tenth longer, the core's share falls below 90 %, the queues go
 * deep, the share is back at 98 %, and so on. Each change to short lets one frame wait a whole frame
 * of the core's (Quake II playing a demo at 640 x 480, 116 frames a second: every 0.6 s a frame of
 * 16.5 ms among those of 8.7; 2.6 long frames a second, 0.4 with the queues deep). So a short
 * stretch that ends within Q_TRIAL frames (the averages' reach) was a failed try, and the next
 * waits 2 s, twice as long after every further one up to 32 s: time, not frames, so that a game at
 * 30 frames a second, where the queues' delay counts most, waits no longer than one at 120. A scene
 * that got heavier since (the core's time a frame up by a quarter) ends the wait at once; a short
 * stretch that lasts clears it. PND_FRAMES_AHEAD and PND_CORE_AHEAD fix the queues.
 *
 * Short too while the frames wait for the screen (0.5.66): with the vertical sync holding a game that is faster than the screen, the queues fill as well, and each
 * frame in them is a refresh more between an input and the screen (Quake II at 60 Hz: 100 ms from a
 * key to the screen with them deep, 50 ms at 640 x 480 and 66 ms at 1280 x 720 short, 60 frames a
 * second either way; doc/BENCHMARKS.md). So: short when the swaps wait for the screen a fifth of the
 * time between them and more (the same averages), deep again as soon as the swaps come further apart
 * than when that stretch began (by 4 %: a refresh missed in the averages' reach), where the deep
 * queues' overlap would have kept the frames on time; a try that ends so within Q_TRIAL frames waits
 * as the core's does. */
enum { Q_TRIAL = 128 };
#define Q_HOLD_MIN_US 2e6
#define Q_HOLD_MAX_US 32e6
#define Q_HEAVIER 1.25
static void queue_depth(void)
{
    if (dev_emulated(g->dev))
        return;
    double now = dev_now_us();
    uint32_t frames, cycles;
    dev_status(g->dev, &frames, &cycles);
    if (g->q_swaps++ > 0)
        g->q_period_us += (now - g->q_swap_us - g->q_period_us) / 32;
    g->q_swap_us = now;
    if (frames == g->q_core_frames + 1)
        g->q_core_us += ((double)cycles / dev_core_mhz(g->dev) - g->q_core_us) / 32;   /* the core's clocks */
    g->q_core_frames = frames;
    g->q_wait_us += (dev_screen_us - g->q_screen_seen - g->q_wait_us) / 32;  /* the swap before's wait */
    g->q_screen_seen = dev_screen_us;
    if (g->q_swaps < 64)
        return;
    if (!g->q_short) {
        if (g->q_hold_us && (now >= g->q_hold_us || g->q_core_us > Q_HEAVIER * g->q_fail_core_us))
            g->q_hold_us = 0;
        if (!g->q_hold_us && g->q_core_us >= 0.98 * g->q_period_us)
            g->q_short = 1, g->q_run = 0, g->q_why = 1;
        else if (!g->q_hold_us && g->swap_interval > 0 && g->q_wait_us >= 0.2 * g->q_period_us)
            g->q_short = 1, g->q_run = 0, g->q_why = 2, g->q_screen_period_us = g->q_period_us;
    } else if (++g->q_run, g->q_why == 2 ? g->swap_interval <= 0 || g->q_period_us > 1.04 * g->q_screen_period_us
                                          : g->q_core_us < 0.90 * g->q_period_us) {
        g->q_short = 0;
        g->q_backoff_us = g->q_run >= Q_TRIAL ? 0 : g->q_backoff_us == 0 ? Q_HOLD_MIN_US
                          : g->q_backoff_us < Q_HOLD_MAX_US ? g->q_backoff_us * 2 : Q_HOLD_MAX_US;
        g->q_hold_us = g->q_backoff_us > 0 ? now + g->q_backoff_us : 0;
        g->q_fail_core_us = g->q_core_us;
    }
    if (!g->cfg.core_ahead)
        g->st.short_queues += (uint32_t)g->q_short;     /* frames the choice applies to */
    thread_frames_ahead(g->q_short ? 0 : FRAMES_AHEAD);
}

/* ---- render targets (GL_EXT_framebuffer_object, as far as a 2D renderer goes: SDL2's) ---------
 *
 * A texture attached to the bound framebuffer object is the color buffer: the GPU renders into a
 * surface of the texture's own (SET_FB), which is the texture's image as it is (format 8, SPEC
 * §8.2 and D25; a core of identity level 10). The GPU renders a frame at its FRAME_END, so every
 * change of the color buffer ends the frame so far, not shown (OFFSCREEN): what was drawn into
 * the window, then what was drawn into a target, and so on, each one GPU frame; the swap's
 * FRAME_END is the one that is shown, and its fence stands for them all. A target is drawn with
 * y up (the viewport, the scissor and the winding: gl_fast.c, gl_state.c), so that its row 0 is
 * the texture's t = 0, as GL has it. Depth and stencil do not outlast a part (SPEC §4.3): a 3D
 * scene that changes its target in the middle would lose them. */

/* the window's frame starts black (DISCARD, SPEC D18): not where a frame goes on after a render
 * target's part, nor with one framebuffer and the back buffer kept (its tiles load what the frame
 * before left there; with more, pv_copy draws it in) */
static int win_discard(void)
{
    return g->cfg.discard_on_swap && !g->rt_part && !(g->cfg.preserve && g->cfg.framebuffers < 2);
}

/* what was drawn so far ends as a frame that is not shown; nothing when nothing was drawn */
static void pass_end(void)
{
    int had = g->snaps || g->pending_n || g->pidx_n;
    flush_draw();
    if (!had)
        return;
    gltex *t = g->rt_tex ? tex_get(g->rt_tex, 0) : NULL;
    int discard = t ? t->target_fresh : win_discard();
    uint32_t fe = (OP_FRAME_END << 24) | ((2u | (discard ? 1u : 0u)) << 16);
    cmd_simple(&fe, 1);
    g->snaps = 0, g->snap_dirty = 1;
    g->zl_drawn = 0, g->zl_sw = 0;      /* depth starts anew: the next clear of it costs nothing */
    g->z_live = g->s_live = 0;
    if (t)
        t->target_fresh = 0;
    else
        g->rt_part = 1;
}

void rt_set(GLuint texture)
{
    if (texture == g->rt_tex)
        return;
    gltex *t = texture ? tex_get(texture, 0) : NULL;
    if (texture && !tex_target_make(t))
        return;                         /* no texture to render into: the color buffer stays */
    ord_flush();                        /* the ordered set goes into the surface it was drawn for */
    pass_end();
    gltex *old = g->rt_tex ? tex_get(g->rt_tex, 0) : NULL;
    if (old) {
        /* what was rendered is the texture's image now: bound anew where it is bound, and kept
         * until the frames that take it are through */
        old->serial = ++g->desc_serial;
        old->used_in_frame = (int32_t)g->frame;
    } else {
        g->win.width = g->width, g->win.height = g->height, g->win.fb_base = g->fb_base, g->win.fb_stride = g->fb_stride;
        memcpy(g->win.sa, g->sa, sizeof g->sa);
        g->win.vp_scale[0] = g->cfg.vp_scale[0], g->win.vp_scale[1] = g->cfg.vp_scale[1];
    }
    g->rt_tex = texture;
    if (t) {
        g->width = t->tw, g->height = t->th, g->fb_base = t->mem_base, g->fb_stride = (uint32_t)t->twp * 4u;
        memset(g->sa, 0, sizeof g->sa);
        g->cfg.vp_scale[0] = g->cfg.vp_scale[1] = 1.0;
        t->used_in_frame = (int32_t)g->frame;
    } else {
        g->width = g->win.width, g->height = g->win.height, g->fb_base = g->win.fb_base, g->fb_stride = g->win.fb_stride;
        memcpy(g->sa, g->win.sa, sizeof g->sa);
        g->cfg.vp_scale[0] = g->win.vp_scale[0], g->cfg.vp_scale[1] = g->win.vp_scale[1];
    }
    uint32_t fb[4] = { OP_SET_FB << 24, g->fb_base, (g->width & 0xFFFF) | ((uint32_t)g->height << 16), g->fb_stride };
    cmd_simple(fb, 4);
    fb_surface_changed();
}

void glGenFramebuffersEXT(GLsizei n, GLuint *ids)
{
    for (GLsizei i = 0; i < n; i++) {
        ids[i] = 0;
        for (GLuint k = 1; k < 64; k++)
            if (!(g->fbo_used >> k & 1)) {
                g->fbo_used |= 1ull << k;
                g->fbo_tex[k] = 0;
                g->fbo_rb[k] = g->fbo_drb[k] = g->fbo_srb[k] = 0;
                ids[i] = k;
                break;
            }
    }
}

void glDeleteFramebuffersEXT(GLsizei n, const GLuint *ids)
{
    for (GLsizei i = 0; i < n; i++) {
        if (!ids[i] || ids[i] > 63)
            continue;
        if (g->fbo_bound == ids[i])
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
        if (g->fbo_read == ids[i])
            g->fbo_read = 0;
        g->fbo_used &= ~(1ull << ids[i]);
        g->fbo_tex[ids[i]] = 0;
        g->fbo_rb[ids[i]] = g->fbo_drb[ids[i]] = g->fbo_srb[ids[i]] = 0;
    }
}

/* ---- renderbuffers and GL_EXT_framebuffer_blit -------------------------------------------------
 *
 * A renderbuffer attached as an object's color buffer is a surface of its own: a texture of the
 * driver's (RB_TEX, made at its first use, of the renderbuffer's size) that is a render target
 * like a program's own texture (rt_set). glBlitFramebufferEXT from such a surface, or from a
 * texture's, into the color buffer (the window, or another surface) is that texture drawn as one
 * rectangle: any part to any part, scaled, mirrored, with the filter asked for and with the
 * state a copy goes by (no test but the scissor's, no blending, every channel written), and
 * everything put back afterwards. Depth and stencil renderbuffers are taken and need nothing:
 * every GPU frame has its depth and stencil (and they do not outlast it: nothing copies them).
 *
 * One object may stand for the window instead (fbo_alias). Descent 3 (release 1.5.0), which this
 * was made for, draws every frame of the game into an object of the window's size and copies the
 * whole of it to the window before the swap; as a surface of its own that is a second GPU frame
 * a picture, the window's size again in pixels and texels (20 ms at 1920 x 1080). So the first
 * object whose color buffer is a renderbuffer of the window's size is the window: drawing into
 * it is drawing into the window, and the copy of the whole of it to the window, one to one, is
 * nothing to do. That holds while the program does what such a copy is for, and the driver
 * watches for the rest:
 *   - a clear of the window's color between binding the window and the copy (Descent 3, for what
 *     a smaller copy would leave uncovered) is left out: it would clear the picture;
 *   - draws into the window before the copy, a copy of a part or to another size, a copy into
 *     another object, a swap of a window drawn into without the copy: the object is no longer
 *     the window (alias_end, one line on stderr) and neither is any object after it; from the
 *     next frame on it is a surface of its own. The frame in which that is found out is not
 *     right, and the call is counted as unsupported.
 * PND_FBO_ALIAS=0 has every renderbuffer a surface of its own from the start.
 *
 * What there is not (counted as unsupported calls): a copy out of the window into a surface, a
 * copy within one surface other than the whole onto itself, depth or stencil copied, a depth or
 * stencil texture attached, one- and three-dimensional textures. */

/* the texture of a renderbuffer that is a surface of its own: a name no program gets (theirs
 * count up from 1) */
#define RB_TEX(rb) (0xFFFFFF00u + (rb))


/* the window's size, whatever is drawn into now */
static void win_size(int *w, int *h)
{
    *w = g->rt_tex ? g->win.width : g->width;
    *h = g->rt_tex ? g->win.height : g->height;
    if (g->cfg.half_lines)              /* the program's own size: its window's lines are halved */
        *w = g->win_w, *h = g->win_h;
}

/* what was drawn so far, the batch not yet sent with it: every draw raises it */
static uint64_t drawn(void)
{
    return g->st.vertex_bytes + g->pending_n + (uint64_t)g->pidx_n * 2;
}

/* what was drawn and cleared so far, into any surface (gl_pixel.c: the copies' snapshot) */
uint64_t pnd_drawn(void)
{
    return drawn() + g->st.clears;
}

/* the object's color buffer is a renderbuffer of the window's size */
static int fbo_window_sized(GLuint fb)
{
    int w, h;
    GLuint rb = fb ? g->fbo_rb[fb] : 0;
    win_size(&w, &h);
    return rb && !g->fbo_tex[fb] && g->rb_w[rb] == w && g->rb_h[rb] == h;
}

/* the renderbuffer's texture, of its size and without an image, made when there is none; 0 when
 * it cannot be made */
static GLuint rb_texture(GLuint rb)
{
    GLuint name = RB_TEX(rb);
    gltex *t = tex_get(name, 0);
    if (t && (t->has & 1))
        return name;
    OWN_CALLS_BEGIN;
    GLuint old = g->unit_tex[g->active_unit];
    glBindTexture(GL_TEXTURE_2D, name);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, g->rb_w[rb], g->rb_h[rb], 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, old);
    OWN_CALLS_END;
    t = tex_get(name, 0);
    return t && (t->has & 1) ? name : 0;
}

/* the renderbuffer's texture goes (another size, or the renderbuffer deleted) */
static void rb_texture_drop(GLuint rb)
{
    GLuint name = RB_TEX(rb);
    if (!tex_get(name, 0))
        return;
    if (g->rt_tex == name)
        rt_set(0);
    OWN_CALLS_BEGIN;
    glDeleteTextures(1, &name);
    OWN_CALLS_END;
}

/* What the object's color buffer is: the texture attached, a renderbuffer's own texture, or 0, the
 * window (no object, the object that stands for the window, nothing attached yet). The first
 * object asked about that can stand for the window does from then on. */
static GLuint fbo_target(GLuint fb)
{
    static int on = -1;
    if (on < 0)
        on = !(getenv("PND_FBO_ALIAS") && getenv("PND_FBO_ALIAS")[0] == '0');
    if (g->fbo_alias && !fbo_window_sized(g->fbo_alias))
        g->fbo_alias = 0, g->fbo_alias_drawn = 0;       /* its renderbuffer changed, or the window's size */
    if (!fb)
        return 0;
    if (g->fbo_tex[fb])
        return g->fbo_tex[fb];
    GLuint rb = g->fbo_rb[fb];
    if (!rb || !g->rb_w[rb] || !g->rb_h[rb])
        return 0;
    if (on && !g->fbo_alias_off && (!g->fbo_alias || g->fbo_alias == fb) && fbo_window_sized(fb)) {
        g->fbo_alias = fb;
        return 0;
    }
    return rb_texture(rb);
}

/* the object that stood for the window is a surface of its own from now on, and so is every one
 * after it: the program does something the window cannot be for */
static void alias_end(const char *why)
{
    GLuint fb = g->fbo_alias;
    if (!fb)
        return;
    fprintf(stderr, "pinedra: framebuffer object %u, of the window's size, is a surface of its own from now on (%s)\n",
            fb, why);
    g->fbo_alias = 0, g->fbo_alias_off = 1, g->fbo_alias_drawn = 0;
    if (g->fbo_bound == fb)
        rt_set(fbo_target(fb));
}

/* the bound object's color buffer is the one drawn into from here on (after every change of what
 * is bound or attached); the object that stands for the window has a picture to be copied then */
static void fbo_color_buffer(void)
{
    rt_set(fbo_target(g->fbo_bound));
    if (g->fbo_alias && g->fbo_bound == g->fbo_alias)
        g->fbo_alias_drawn = 1;
}

/* The window is bound to draw into while the object that stands for it holds the picture that is
 * not copied yet. Both are one surface, so a clear of the window's color now (Descent 3: before
 * every copy) would clear that picture; glClear leaves the color out then. */
int fbo_presenting(void)
{
    return g->fbo_alias && g->fbo_bound == 0 && g->fbo_alias_drawn;
}

/* at the swap: a window that was drawn into and is shown without the copy is no picture of the
 * object's */
static void alias_swap(void)
{
    if (g->fbo_alias && g->fbo_alias_drawn && g->fbo_bound == 0 && drawn() != g->fbo_alias_mark)
        alias_end("the window is drawn into and shown without the copy");
}

void glGenRenderbuffersEXT(GLsizei n, GLuint *ids)
{
    for (GLsizei i = 0; i < n; i++) {
        ids[i] = 0;
        for (GLuint k = 1; k < 64; k++)
            if (!(g->rb_used >> k & 1)) {
                g->rb_used |= 1ull << k;
                g->rb_w[k] = g->rb_h[k] = g->rb_fmt[k] = 0;
                ids[i] = k;
                break;
            }
    }
}

void glDeleteRenderbuffersEXT(GLsizei n, const GLuint *ids)
{
    for (GLsizei i = 0; i < n; i++) {
        GLuint rb = ids[i];
        if (!rb || rb > 63)
            continue;
        rb_texture_drop(rb);
        g->rb_used &= ~(1ull << rb);
        g->rb_w[rb] = g->rb_h[rb] = g->rb_fmt[rb] = 0;
        if (g->rb_bound == rb)
            g->rb_bound = 0;
        for (int k = 1; k < 64; k++) {
            if (g->fbo_rb[k] == rb)
                g->fbo_rb[k] = 0;
            if (g->fbo_drb[k] == rb)
                g->fbo_drb[k] = 0;
            if (g->fbo_srb[k] == rb)
                g->fbo_srb[k] = 0;
        }
        if (g->fbo_bound)
            fbo_color_buffer();
    }
}

void glBindRenderbufferEXT(GLenum target, GLuint renderbuffer)
{
    (void)target;
    if (renderbuffer > 63)
        return;
    if (renderbuffer)
        g->rb_used |= 1ull << renderbuffer;     /* a name of the program's own */
    g->rb_bound = renderbuffer;
}

GLboolean glIsRenderbufferEXT(GLuint renderbuffer)
{
    return renderbuffer && renderbuffer < 64 && (g->rb_used >> renderbuffer & 1) ? GL_TRUE : GL_FALSE;
}

void glRenderbufferStorageEXT(GLenum target, GLenum internalformat, GLsizei width, GLsizei height)
{
    (void)target;
    GLuint rb = g->rb_bound;
    if (!rb || width < 0 || height < 0 || width > 65535 || height > 65535)
        return;
    g->rb_fmt[rb] = (uint16_t)internalformat;
    if (g->rb_w[rb] == width && g->rb_h[rb] == height)
        return;
    rb_texture_drop(rb);                /* (the window is the color buffer for the moment, if this was) */
    g->rb_w[rb] = (uint16_t)width, g->rb_h[rb] = (uint16_t)height;
    if (g->fbo_bound)
        fbo_color_buffer();
}

/* depth and stencil formats (GL_DEPTH_COMPONENT and its sizes, GL_STENCIL_INDEX and its sizes, the
 * packed pair): the bits the core has, 24 and 8 */
static int fmt_depth(GLenum f) { return f == 0x1902 || (f >= 0x81A5 && f <= 0x81A7) || f == 0x84F9 || f == 0x88F0; }
static int fmt_stencil(GLenum f) { return f == 0x1901 || (f >= 0x8D46 && f <= 0x8D49) || f == 0x84F9 || f == 0x88F0; }
static int fmt_alpha(GLenum f) { return f == GL_RGBA || f == 4 || f == 0x8056 || f == 0x8057 || f == 0x8058; }

void glGetRenderbufferParameterivEXT(GLenum target, GLenum pname, GLint *params)
{
    (void)target;
    GLuint rb = g->rb_bound;
    GLenum f = g->rb_fmt[rb];
    int color = rb && f && !fmt_depth(f) && !fmt_stencil(f);
    switch (pname) {
    case GL_RENDERBUFFER_WIDTH_EXT: *params = g->rb_w[rb]; break;
    case GL_RENDERBUFFER_HEIGHT_EXT: *params = g->rb_h[rb]; break;
    case GL_RENDERBUFFER_INTERNAL_FORMAT_EXT: *params = f ? (GLint)f : GL_RGBA; break;
    case GL_RENDERBUFFER_RED_SIZE_EXT:
    case GL_RENDERBUFFER_GREEN_SIZE_EXT:
    case GL_RENDERBUFFER_BLUE_SIZE_EXT: *params = color ? 8 : 0; break;
    case GL_RENDERBUFFER_ALPHA_SIZE_EXT: *params = color && fmt_alpha(f) ? 8 : 0; break;
    case GL_RENDERBUFFER_DEPTH_SIZE_EXT: *params = rb && fmt_depth(f) ? 24 : 0; break;
    case GL_RENDERBUFFER_STENCIL_SIZE_EXT: *params = rb && fmt_stencil(f) ? 8 : 0; break;
    default: pnd_gl_unsupported("glGetRenderbufferParameterivEXT: parameter");
    }
}

void glFramebufferRenderbufferEXT(GLenum target, GLenum attachment, GLenum renderbuffertarget, GLuint renderbuffer)
{
    (void)renderbuffertarget;
    GLuint fb = target == GL_READ_FRAMEBUFFER_EXT ? g->fbo_read : g->fbo_bound;
    if (!fb || renderbuffer > 63)
        return;
    if (attachment == GL_DEPTH_ATTACHMENT_EXT) {
        g->fbo_drb[fb] = (uint8_t)renderbuffer;         /* every frame has its depth and stencil */
        return;
    }
    if (attachment == GL_STENCIL_ATTACHMENT_EXT) {
        g->fbo_srb[fb] = (uint8_t)renderbuffer;
        return;
    }
    if (attachment != GL_COLOR_ATTACHMENT0_EXT) {
        pnd_gl_unsupported("glFramebufferRenderbufferEXT: a second color buffer");
        return;
    }
    g->fbo_rb[fb] = (uint8_t)renderbuffer;
    if (renderbuffer)
        g->fbo_tex[fb] = 0;
    if (fb == g->fbo_bound)
        fbo_color_buffer();             /* the window, or the renderbuffer's own surface */
}

void glBindFramebufferEXT(GLenum target, GLuint framebuffer)
{
    if (framebuffer > 63)
        return;
    if (framebuffer)
        g->fbo_used |= 1ull << framebuffer;     /* a name of the program's own */
    if (target != GL_DRAW_FRAMEBUFFER_EXT)
        g->fbo_read = framebuffer;
    if (target == GL_READ_FRAMEBUFFER_EXT)
        return;
    GLuint was = g->fbo_bound;
    g->fbo_bound = framebuffer;
    fbo_color_buffer();
    if (!was != !framebuffer)
        sync_blend_target();                    /* the window without alpha, or a render target with it */
    if (g->fbo_alias && !framebuffer && was)
        g->fbo_alias_mark = drawn();            /* the window: what is drawn from here on is its own */
}

GLboolean glIsFramebufferEXT(GLuint framebuffer)
{
    return framebuffer && framebuffer < 64 && (g->fbo_used >> framebuffer & 1) ? GL_TRUE : GL_FALSE;
}

void glFramebufferTexture2DEXT(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level)
{
    (void)textarget;
    GLuint fb = target == GL_READ_FRAMEBUFFER_EXT ? g->fbo_read : g->fbo_bound;
    if (!fb)
        return;
    if (attachment != GL_COLOR_ATTACHMENT0_EXT || level != 0) {
        if (texture)                    /* a depth or stencil texture, a second color buffer, a smaller level */
            pnd_gl_unsupported("glFramebufferTexture2DEXT: other than a texture's level 0 as the color buffer");
        return;
    }
    g->fbo_tex[fb] = texture;
    if (texture)
        g->fbo_rb[fb] = 0, g->fbo_tex_seen = 1;
    if (fb == g->fbo_bound)
        fbo_color_buffer();
}

void glFramebufferTexture1DEXT(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level)
{
    (void)target, (void)attachment, (void)textarget, (void)level;
    if (texture)
        pnd_gl_unsupported("glFramebufferTexture1DEXT");
}

void glFramebufferTexture3DEXT(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level, GLint zoffset)
{
    (void)target, (void)attachment, (void)textarget, (void)level, (void)zoffset;
    if (texture)
        pnd_gl_unsupported("glFramebufferTexture3DEXT");
}

void glGetFramebufferAttachmentParameterivEXT(GLenum target, GLenum attachment, GLenum pname, GLint *params)
{
    GLuint fb = target == GL_READ_FRAMEBUFFER_EXT ? g->fbo_read : g->fbo_bound;
    GLuint tex = 0, rb = 0;
    if (fb && attachment == GL_COLOR_ATTACHMENT0_EXT)
        tex = g->fbo_tex[fb], rb = g->fbo_rb[fb];
    else if (fb && attachment == GL_DEPTH_ATTACHMENT_EXT)
        rb = g->fbo_drb[fb];
    else if (fb && attachment == GL_STENCIL_ATTACHMENT_EXT)
        rb = g->fbo_srb[fb];
    switch (pname) {
    case GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE_EXT: *params = tex ? GL_TEXTURE : rb ? GL_RENDERBUFFER_EXT : 0; break;
    case GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME_EXT: *params = (GLint)(tex ? tex : rb); break;
    case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL_EXT:
    case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE_EXT:
    case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_3D_ZOFFSET_EXT: *params = 0; break;
    default: pnd_gl_unsupported("glGetFramebufferAttachmentParameterivEXT: parameter");
    }
}

/* The smaller levels of the bound texture from its level 0: the texture's GL_GENERATE_MIPMAP, which
 * makes them at every upload from now on (more often than asked for, never less). Not of a render
 * target: what was rendered is one level in the core's memory. */
void glGenerateMipmapEXT(GLenum target)
{
    gltex *t = tex_get(g->unit_tex[g->active_unit], 0);
    if (!t)
        return;
    if (t->target) {
        pnd_gl_unsupported("glGenerateMipmapEXT of a render target");
        return;
    }
    OWN_CALLS_BEGIN;
    glTexParameteri(target, GL_GENERATE_MIPMAP, GL_TRUE);
    OWN_CALLS_END;
}

GLenum glCheckFramebufferStatusEXT(GLenum target)
{
    GLuint fb = target == GL_READ_FRAMEBUFFER_EXT ? g->fbo_read : g->fbo_bound;
    if (!fb)
        return GL_FRAMEBUFFER_COMPLETE_EXT;
    GLuint rb = g->fbo_rb[fb];
    if (!g->fbo_tex[fb] && (!rb || !g->rb_w[rb] || !g->rb_h[rb]))
        return GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT_EXT;       /* no color buffer: depth alone is none */
    /* complete when its surface is, or can be made, the color buffer (the bound one's is by now) */
    GLuint t = fbo_target(fb);
    if (fb == g->fbo_bound)
        return g->rt_tex == t ? GL_FRAMEBUFFER_COMPLETE_EXT : GL_FRAMEBUFFER_UNSUPPORTED_EXT;
    return t || g->fbo_alias == fb ? GL_FRAMEBUFFER_COMPLETE_EXT : GL_FRAMEBUFFER_UNSUPPORTED_EXT;
}

/* The texture's rectangle drawn into the color buffer's rectangle, both in GL's coordinates (y up),
 * as a copy has it: no test but the scissor's, no blending, every channel written. All the state
 * it touches is put back (the attribute stack and the three matrices). */
static void blit_draw(GLuint tex, const gltex *t, const GLint *s, const GLint *d, GLenum filter)
{
    OWN_CALLS_BEGIN;
    int w = g->width, h = g->height;
    if (g->cfg.half_lines && !g->rt_tex)
        w = g->win_w, h = g->win_h;     /* into the window: the program's pixels, mapped as its own draws */
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glMatrixMode(GL_PROJECTION), glPushMatrix(), glLoadIdentity(), glOrtho(0, w, 0, h, -1, 1);
    glMatrixMode(GL_MODELVIEW), glPushMatrix(), glLoadIdentity();
    glActiveTexture(GL_TEXTURE1), glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    glMatrixMode(GL_TEXTURE), glPushMatrix(), glLoadIdentity();
    glViewport(0, 0, w, h);
    static const GLenum off[] = { GL_DEPTH_TEST, GL_ALPHA_TEST, GL_BLEND, GL_LIGHTING, GL_FOG, GL_CULL_FACE, GL_STENCIL_TEST,
                                  GL_COLOR_LOGIC_OP, GL_TEXTURE_GEN_S, GL_TEXTURE_GEN_S + 1, GL_TEXTURE_GEN_S + 2,
                                  GL_TEXTURE_GEN_S + 3, GL_CLIP_PLANE0, GL_CLIP_PLANE0 + 1, GL_CLIP_PLANE0 + 2,
                                  GL_CLIP_PLANE0 + 3, GL_CLIP_PLANE0 + 4, GL_CLIP_PLANE0 + 5 };
    for (unsigned i = 0; i < sizeof off / sizeof off[0]; i++)
        glDisable(off[i]);
    glColorMask(1, 1, 1, 1);
    glDepthMask(0);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter == GL_LINEAR ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter == GL_LINEAR ? GL_LINEAR : GL_NEAREST);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    float s0 = (float)s[0] / t->tw, t0 = (float)s[1] / t->th, s1 = (float)s[2] / t->tw, t1 = (float)s[3] / t->th;
    glBegin(GL_QUADS);
    glTexCoord2f(s0, t0), glVertex2f((float)d[0], (float)d[1]);
    glTexCoord2f(s1, t0), glVertex2f((float)d[2], (float)d[1]);
    glTexCoord2f(s1, t1), glVertex2f((float)d[2], (float)d[3]);
    glTexCoord2f(s0, t1), glVertex2f((float)d[0], (float)d[3]);
    glEnd();
    glMatrixMode(GL_TEXTURE), glPopMatrix();
    glMatrixMode(GL_MODELVIEW), glPopMatrix();
    glMatrixMode(GL_PROJECTION), glPopMatrix();
    glPopAttrib();
    OWN_CALLS_END;
}

void glBlitFramebufferEXT(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLbitfield mask, GLenum filter)
{
    if (!(mask & GL_COLOR_BUFFER_BIT))
        return;                         /* depth and stencil alone: nothing that is kept */
    ord_flush();                        /* a read: the ordered set first (SPEC 4.6) */
    GLuint src = fbo_target(g->fbo_read), dst = g->rt_tex;
    if (src && src != dst) {
        /* from a surface of its own (a renderbuffer's, a texture's) into the color buffer */
        gltex *t = tex_get(src, 0);
        if (t && t->target && t->tw && t->th) {
            const GLint s[4] = { sx0, sy0, sx1, sy1 }, d[4] = { dx0, dy0, dx1, dy1 };
            blit_draw(src, t, s, d, filter);
            return;
        }
    } else if (!src && !dst) {
        /* the window and what stands for it: one surface, so the whole of it onto itself, one to
         * one, is nothing to do */
        int w, h;
        win_size(&w, &h);
        int whole = sx0 == dx0 && sy0 == dy0 && sx1 == dx1 && sy1 == dy1 && sx0 <= 0 && sy0 <= 0 && sx1 >= w && sy1 >= h;
        int from_alias = g->fbo_alias && g->fbo_read == g->fbo_alias && g->fbo_bound == 0;
        if (whole && from_alias && g->fbo_alias_drawn && drawn() != g->fbo_alias_mark)
            alias_end("the window is drawn into before the copy");
        else if (whole) {
            if (from_alias)
                g->fbo_alias_drawn = 0; /* the picture is the window's now */
            return;
        } else if (g->fbo_alias && (g->fbo_read == g->fbo_alias || g->fbo_bound == g->fbo_alias))
            alias_end("a copy of a part, or to another size");
    } else if (!src && g->fbo_alias && g->fbo_read == g->fbo_alias)
        alias_end("a copy into another framebuffer object");
    pnd_gl_unsupported("glBlitFramebufferEXT");
}

/* ---- reads of the frame being drawn (SPEC §4.4, D41) -------------------------------------------
 *
 * glReadPixels, glCopyTexImage2D, glCopyTexSubImage2D and glCopyPixels read what the program has
 * drawn, as GL has it: the part of the frame drawn into the surface read ends there (a FRAME_END
 * that is not shown), the frame goes on with tiles that load what that part left, and a read by
 * the CPU waits at a fence of its own (PND_RFENCE; the swap's fence counts frames) until the core
 * has written it. Up to 0.5.39 every read took the last finished frame, one frame late. The core
 * keeps no depth or stencil across such an end (§4.3): while the part being drawn into the window
 * holds depth or stencil values that a later draw could test against (z_live, s_live), a read of
 * the window still takes the frame before (Jedi Outcast takes the background of its distortion
 * effects between the world and the effects, which are tested against the world's depth). So does
 * a read of the front buffer (glReadBuffer), and one after a swap before anything of the new
 * frame was drawn (a screenshot: GL leaves the back buffer undefined there; with the back buffer
 * kept, the copy of the frame before is the new frame's first draw, and the read takes that). A
 * render target is read as it is, whatever its depth. */
void pnd_read_wait(void)
{
    g->rfence++;
    uint32_t fw[3] = { OP_FENCE << 24, PND_RFENCE, g->rfence };
    cmd_simple(fw, 3);
    submit();
    if (dev_emulated(g->dev))
        dev_rfence_emulate(g->dev, g->rfence);
    dev_rfence_wait(g->dev, g->rfence);
}

/* the part being drawn holds depth or stencil values a later draw could test against: of the draws
 * sent (z_live, s_live), and of the batch not sent yet by the registers it goes by. An end of the
 * part (a read's, a pass into a texture) would lose them. */
int pnd_part_depth(void)
{
    int batch = g->pending_n || g->pidx_n;
    return g->z_live || g->s_live
        || (batch && ((g->shadow[R_DEPTH] & 0x11u) == 0x11u || (g->shadow[R_STENCIL_FUNC] & 1u)));
}

int read_surface(rsurf *r, int how)
{
    ord_flush();                        /* what the ordered set holds is drawn before (SPEC 4.6) */
    memset(r, 0, sizeof *r);
    GLuint src = fbo_target(g->fbo_read);
    if (src) {
        /* a render target: its texture's rows, bottom up */
        gltex *t = tex_get(src, 0);
        if (!t || !t->target || !t->tw || !t->th)
            return 0;
        r->same = g->rt_tex == src;
        if (how && r->same)
            pass_end();
        if (how == RS_CPU)
            pnd_read_wait();
        r->base = t->mem_base, r->stride = (uint32_t)t->twp * 4u, r->w = t->tw, r->h = t->th, r->yup = 1;
        r->win_w = t->tw, r->win_h = t->th;
        return 1;
    }
    /* drawn into the window's part: draws sent, the batch not sent yet, a clear held back */
    int batch = g->pending_n || g->pidx_n;
    int now = !g->rt_tex && (g->snaps || batch || g->clear_def.on);
    if (g->read_front || (!now && !g->rt_part) || (now && pnd_part_depth() && !g->read_exact)) {
        /* the frame before: the last one finished */
        if (!g->frame)
            return 0;
        unsigned n = (unsigned)g->cfg.framebuffers;
        r->base = pnd_fb((g->fb_n + n - 1) % n);
        r->stride = g->read_stride, r->w = g->read_w, r->h = g->read_h;
        memcpy(r->sa, g->read_sa, sizeof r->sa);
        r->win_w = g->read_win_w, r->win_h = g->read_win_h, r->prev = 1;
        if (how == RS_CPU)
            dev_fence_wait(g->dev, g->fence_value);
        return 1;
    }
    r->same = !g->rt_tex;
    if (how && now) {
        clear_flush();                  /* a clear held back is part of what was drawn */
        pass_end();
    }
    if (how == RS_CPU)
        pnd_read_wait();
    if (g->rt_tex) {
        r->base = g->win.fb_base, r->stride = g->win.fb_stride, r->w = g->win.width, r->h = g->win.height;
        memcpy(r->sa, g->win.sa, sizeof r->sa);
    } else {
        r->base = g->fb_base, r->stride = g->fb_stride, r->w = g->width, r->h = g->height;
        memcpy(r->sa, g->sa, sizeof r->sa);
    }
    r->win_w = g->win_w, r->win_h = g->win_h;
    return 1;
}

/* ---- the back buffer kept across the swap (cfg.preserve: PND_PRESERVE, pnd_gl_preserve; SPEC D39)
 *
 * GL leaves the back buffer undefined after a swap, and the driver's frames start black (DISCARD,
 * D18), each in the next of four framebuffers. A program that draws over its last frame and never
 * all of it (X11 programs drawn through GL, fading trails, a 2D program that
 * draws only what changed) asks for the back buffer to be kept: every frame then starts with the
 * frame before it, that framebuffer drawn into this one as a texture (format 8 rows, D25), one
 * rectangle over the window, nearest texels, nothing tested or blended, the state put back as a
 * copy puts it back (blit_draw). Its rows are a power of two wide for that (gl_state.c,
 * fb_stride_pick). The frame's tiles still start black under DISCARD, and the rectangle covers the
 * window, so a tile beside it (an area's border) stays black, as the borders are. The core pays the
 * window's pixels once more a frame (a textured pass: about 3 ms at 640 x 480), the CPU a draw.
 * Not after a change of the framebuffer's size, stride or the window's place in it (the frame
 * starts black then), and not at all with one framebuffer, whose tiles load what is there. */
#define PV_TEX 0x7FFE0004u              /* a name no program asks for (hud.c's 0x7FFE0001 and 2, splash.c's 3) */

int pv_active(void)
{
    return g && g->cfg.preserve && (g->pv_rows || g->cfg.framebuffers < 2);
}

static void pv_copy(uint32_t base)
{
    if (!attrib_room())
        return;
    gltex *t = tex_get(PV_TEX, 1);
    tex_view_fb(t, base, g->width, g->height, g->fb_stride);
    /* the window's rectangle in that framebuffer (y from the top) onto the window, in the program's
     * own coordinates (a smaller window in an area's middle, a reduced one, 240p's halved lines) */
    int sx = g->sa[2] ? g->sa[0] : 0, sy = g->sa[2] ? g->sa[1] : 0;
    int sw = g->sa[2] ? g->sa[2] : g->width, sh = g->sa[2] ? g->sa[3] : g->height;
    float fw = (float)g->width, fh = (float)g->height, W = (float)g->win_w, H = (float)g->win_h;
    float s0 = (float)sx / fw, s1 = (float)(sx + sw) / fw, t_top = (float)sy / fh, t_bot = (float)(sy + sh) / fh;
    OWN_CALLS_BEGIN;
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glMatrixMode(GL_PROJECTION), glPushMatrix(), glLoadIdentity(), glOrtho(0, W, 0, H, -1, 1);
    glMatrixMode(GL_MODELVIEW), glPushMatrix(), glLoadIdentity();
    glActiveTexture(GL_TEXTURE1), glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    glMatrixMode(GL_TEXTURE), glPushMatrix(), glLoadIdentity();
    glViewport(0, 0, g->win_w, g->win_h);
    static const GLenum off[] = { GL_DEPTH_TEST, GL_ALPHA_TEST, GL_BLEND, GL_LIGHTING, GL_FOG, GL_CULL_FACE, GL_STENCIL_TEST,
                                  GL_SCISSOR_TEST, GL_COLOR_LOGIC_OP, GL_POLYGON_OFFSET_FILL,
                                  GL_TEXTURE_GEN_S, GL_TEXTURE_GEN_S + 1, GL_TEXTURE_GEN_S + 2, GL_TEXTURE_GEN_S + 3,
                                  GL_CLIP_PLANE0, GL_CLIP_PLANE0 + 1, GL_CLIP_PLANE0 + 2, GL_CLIP_PLANE0 + 3,
                                  GL_CLIP_PLANE0 + 4, GL_CLIP_PLANE0 + 5 };
    for (unsigned i = 0; i < sizeof off / sizeof off[0]; i++)
        glDisable(off[i]);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glColorMask(1, 1, 1, 1);
    glDepthMask(0);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, PV_TEX);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glBegin(GL_QUADS);
    glTexCoord2f(s0, t_bot), glVertex2f(0, 0);
    glTexCoord2f(s1, t_bot), glVertex2f(W, 0);
    glTexCoord2f(s1, t_top), glVertex2f(W, H);
    glTexCoord2f(s0, t_top), glVertex2f(0, H);
    glEnd();
    glMatrixMode(GL_TEXTURE), glPopMatrix();
    glMatrixMode(GL_MODELVIEW), glPopMatrix();
    glMatrixMode(GL_PROJECTION), glPopMatrix();
    glPopAttrib();
    OWN_CALLS_END;
}

/* with the driver thread the swap is recorded with the calls and executed there (thread.c) */
void pnd_gl_swap(void)
{
    prof_swap();
    if (pnd_threaded) {
        thread_swap();
        return;
    }
    pnd_gl_swap_now();
}

void pnd_gl_swap_now(void)
{
    ord_flush();                        /* the ordered set collected so far (SPEC 4.6) */
    /* a render target still bound: its part ends, the window's frame is the one shown, and the
     * target is the color buffer again afterwards */
    alias_swap();
    GLuint rt_keep = g->rt_tex;
    if (rt_keep)
        rt_set(0);
    hud_frame();                        /* the driver's overlay over the window's frame (hud.c) */
    flush_draw();
    if (g->clear_def.on && g->clear_def.tail)
        g->clear_def.on = 0;            /* depth and stencil cleared and nothing since: they end with the frame */
    else
        clear_flush();
    /* frames with the vertical sync are each shown, in order (doc/CORE.md §5) */
    if (g->in_order != (g->swap_interval > 0)) {
        g->in_order = g->swap_interval > 0;
        dev_in_order(g->dev, g->in_order);
    }
    /* a frame that went on after a render target's part keeps what its first part drew */
    uint32_t fe = (OP_FRAME_END << 24) | ((win_discard() ? 1u : 0u) << 16);
    g->rt_part = 0;
    cmd_simple(&fe, 1);
    if (tex_check_on())
        tex_check_frame();
    if (g->snaps > PND_SNAPSHOTS && g->snaps > g->snaps_reported) {
        fprintf(stderr, "pinedra: frame %u has %u state snapshots, the core holds %u\n", g->frame, g->snaps,
                PND_SNAPSHOTS);
        g->snaps_reported = g->snaps;
    }
    g->st.snapshots = g->snaps;
    g->snaps = 0, g->snap_dirty = 1;
    g->z_live = g->s_live = 0;
    zl_frame();
    g->fence_value++;
    uint32_t fw[3] = { OP_FENCE << 24, PND_FENCE, g->fence_value };
    cmd_simple(fw, 3);
    if (g->cfg.capture_dir && (capture_armed || (g->frame == g->cfg.capture_frame && dev_emulated(g->dev))))
        capture_write();
    capture_armed = 0;
    submit();
    if (dev_emulated(g->dev))
        dev_fence_emulate(g->dev, g->fence_value);
    g->frame++;
    g->st.frame = g->frame;
    /* a frame's load (PND_STATS, pndreplay): its triangles to the core and its vertex data */
    if (g->st.triangles_out - g->tri_at_frame > g->st.tri_frame_max) {
        g->st.tri_frame_max = (uint32_t)(g->st.triangles_out - g->tri_at_frame);
        g->st.tri_frame_max_at = g->frame;
    }
    if (g->st.vertex_bytes - g->vtx_at_frame > g->st.vtx_frame_max)
        g->st.vtx_frame_max = g->st.vertex_bytes - g->vtx_at_frame;
    g->tri_at_frame = g->st.triangles_out, g->vtx_at_frame = g->st.vertex_bytes;
    /* the core's bin heap: a frame with more than it holds (a half's records, doc/CORE.md §2-3,
     * §6) loses what did not fit; said once. From identity level 14 the core clears the flag when
     * it takes a new session, and the status word it writes before acknowledging the epoch has it
     * clear: a set flag is this program's (0.5.26). Before, it stays until the core is reset (an
     * earlier program's, or this one's first frame), so it counts only once read clear here. */
    if (!g->st.bin_overflow) {
        if (!dev_bin_overflow(g->dev))
            g->bin_clear_seen = 1;
        else if (g->bin_clear_seen || dev_core_version(g->dev) >= 14) {
            g->st.bin_overflow = g->frame;
            fprintf(stderr, "pinedra: the core's bin heap overflowed by frame %u: what did not fit was not drawn "
                    "(PND_BIN_MB, now %u, gives it more room)\n", g->frame, pnd_bin_size() >> 20);
        }
    }
    g->st.fence = g->fence_value;
    /* the next frame's vertex buffer, once the frame that used it last is done; and no more than
     * `ahead` frames left for the core while this one is built (2, the buffers' limit; 1 with the
     * queues short) */
    queue_depth();
    uint32_t ahead = g->cfg.core_ahead ? (uint32_t)g->cfg.core_ahead : g->q_short ? 1 : 2;
    uint32_t buf = g->frame % PND_VTX_BUFS;
    /* a frame that took the other buffers (vring_borrow): done before anything of this one goes into
     * them (its fence is g->frame now) */
    if (g->vring_borrowed) {
        dev_fence_wait(g->dev, g->frame);
        g->vring_borrowed = 0;
    }
    g->vring_base = g->vring_ptr = PND_VTX + buf * PND_VTX_SIZE;
    g->vring_limit = g->vring_base + PND_VTX_SIZE;
    if (g->frame >= ahead + 1)
        dev_fence_wait(g->dev, g->frame - ahead);
    tex_frame_end();
    capture_mark();
    capture_arm();
    if (g->canon) {
        tc_emit();
        fprintf(g->canon, "frame %u\n", g->frame);
    }
    /* the framebuffer's multisampling for the frame that starts (SPEC D49): the context's while
     * GL_MULTISAMPLE is on. The core takes FB_CONFIG for a whole frame at its first record, so it
     * is written here, before anything of the frame (the model's end_frame) */
    set_reg(R_FB_CONFIG, g->cfg.msaa && g->gl_multisample ? 1 : 0);
    g->read_w = g->width, g->read_h = g->height, g->read_stride = g->fb_stride;
    g->read_win_w = g->win_w, g->read_win_h = g->win_h;
    memcpy(g->read_sa, g->sa, sizeof g->sa);
    uint32_t pv_base = g->fb_base;      /* the frame just ended: the next one starts as it, if kept */
    int resized = fb_take_size();
    if (g->cfg.framebuffers > 1 || resized) {
        if (g->cfg.framebuffers > 1)
            g->fb_n = (g->fb_n + 1) % (unsigned)g->cfg.framebuffers;
        g->fb_base = pnd_fb(g->fb_n);
        uint32_t fb[4] = { OP_SET_FB << 24, g->fb_base, (g->width & 0xFFFF) | ((uint32_t)g->height << 16), g->fb_stride };
        cmd_simple(fb, 4);
    }
    if (g->cfg.preserve && g->pv_rows && g->cfg.framebuffers > 1 && !resized && g->width == g->read_w
        && g->height == g->read_h && g->fb_stride == g->read_stride && g->win_w == g->read_win_w
        && g->win_h == g->read_win_h && !memcmp(g->sa, g->read_sa, sizeof g->sa))
        pv_copy(pv_base);
    if (rt_keep)
        rt_set(rt_keep);                /* the object is still bound: its surface is drawn into again */
    /* the vertical sync: back once the screen has started swap_interval refreshes since the last
     * swap came back, so frames come at most at the refresh rate, each for its refreshes; slower
     * frames find them passed and never wait */
    if (g->swap_interval > 0)
        g->vs_refresh = dev_screen_wait(g->dev, g->vs_refresh, (unsigned)g->swap_interval);
    if (g->on_swap)
        g->on_swap();
}

void pnd_gl_destroy(void)
{
    fast_scissor_report();
    ord_reset();
    submit();
    tex_destroy_all();
    free(g->cw);
    free(g->pending);
    free(g->begin);
    free(g->rbegin);
    free(g->fbegin);
    free(g->pidx);
    free(g->fblk);
    free(g);
    g = NULL;
}

/* ------------------------------------------------------ vertex packing */

static float f32(double x)
{
    if (x != x)
        return 0.0f;
    float r = (float)x;
    if (r > -FLT_MIN && r < FLT_MIN)
        return 0.0f;
    return r;
}

static void put32(uint8_t *p, uint32_t v)
{
    memcpy(p, &v, 4);
}

static void putf(uint8_t *p, float f)
{
    memcpy(p, &f, 4);
}

/* room in the pending batch for its first `end` bytes */
void pending_reserve(size_t end)
{
    if (end <= g->pending_cap)
        return;
    while (end > g->pending_cap)
        g->pending_cap = g->pending_cap ? 2 * g->pending_cap : 1 << 16;
    g->pending = realloc(g->pending, g->pending_cap);
}

/* host.pack_vertex: 32 bytes, or 40 with the second texture stage (SPEC §6.1) */
static void pack_vertex(double x_s, double y_s, double z_w, double rhw, const uint8_t rgba[4],
                        double s0, double t0, const double *st1, long fog)
{
    size_t n = st1 ? 40 : 32;
    pending_reserve(g->pending_n + n);
    uint8_t *p = g->pending + g->pending_n;
    long z = rne(z_w * 16777215);
    z = z < 0 ? 0 : z > 0xFFFFFF ? 0xFFFFFF : z;
    put32(p, (uint32_t)(int32_t)rne(x_s * 256));
    put32(p + 4, (uint32_t)(int32_t)rne(y_s * 256));
    put32(p + 8, (uint32_t)z | ((uint32_t)fog << 24));
    putf(p + 12, f32(rhw));
    put32(p + 16, rgba[0] | (rgba[1] << 8) | (rgba[2] << 16) | ((uint32_t)rgba[3] << 24));
    putf(p + 20, f32(s0));
    putf(p + 24, f32(t0));
    if (st1) {
        putf(p + 28, f32(st1[0]));
        putf(p + 32, f32(st1[1]));
        put32(p + 36, 0);
    } else
        put32(p + 28, 0);
    g->pending_n += n;
}

/* the six corners of a quad (0, 1, 2), (0, 2, 3) from four packed vertices */
static void pack_quad(const size_t at[4], size_t vsize)
{
    static const int order[6] = { 0, 1, 2, 0, 2, 3 };
    uint8_t tmp[4][40];
    for (int i = 0; i < 4; i++)
        memcpy(tmp[i], g->pending + at[i], vsize);
    g->pending_n = at[0];
    pending_reserve(g->pending_n + 6 * vsize);      /* the six corners take two vertices more */
    for (int i = 0; i < 6; i++) {
        memcpy(g->pending + g->pending_n, tmp[order[i]], vsize);
        g->pending_n += vsize;
    }
}

/* -------------------------------------------------- vertex processing */

static void normal_matrix(const mat4 *mm, double nm[3][3])
{
    const double *m = mm->m;
    double a[3][3] = { { m[0], m[4], m[8] }, { m[1], m[5], m[9] }, { m[2], m[6], m[10] } };
    double det = (a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1])
                  - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0])
                  + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]));
    if (fabs(det) < 1e-30) {
        memset(nm, 0, 9 * sizeof(double));
        nm[0][0] = nm[1][1] = nm[2][2] = 1.0;
        return;
    }
    double inv[3][3];
    inv[0][0] = (a[1][1] * a[2][2] - a[1][2] * a[2][1]) / det;
    inv[0][1] = (a[0][2] * a[2][1] - a[0][1] * a[2][2]) / det;
    inv[0][2] = (a[0][1] * a[1][2] - a[0][2] * a[1][1]) / det;
    inv[1][0] = (a[1][2] * a[2][0] - a[1][0] * a[2][2]) / det;
    inv[1][1] = (a[0][0] * a[2][2] - a[0][2] * a[2][0]) / det;
    inv[1][2] = (a[0][2] * a[1][0] - a[0][0] * a[1][2]) / det;
    inv[2][0] = (a[1][0] * a[2][1] - a[1][1] * a[2][0]) / det;
    inv[2][1] = (a[0][1] * a[2][0] - a[0][0] * a[2][1]) / det;
    inv[2][2] = (a[0][0] * a[1][1] - a[0][1] * a[1][0]) / det;
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            nm[r][c] = inv[c][r];
}

/* GL_SPHERE_MAP's s and t (desktop GL 1.x 2.11.4), as driver.py sphere_map(): u the unit vector
 * from the eye to the vertex, r = u - 2 n (n . u) its reflection at the eye-space normal n,
 * m = 2 |r + (0, 0, 1)|, s = r.x / m + 1/2, t = r.y / m + 1/2; the middle of the map where m is 0 */
static void sphere_map(const double eye[4], const double n[3], double st[2])
{
    double l = sqrt(eye[0] * eye[0] + eye[1] * eye[1] + eye[2] * eye[2]);
    double u[3] = { 0.0, 0.0, 0.0 };
    if (l != 0.0)
        u[0] = eye[0] / l, u[1] = eye[1] / l, u[2] = eye[2] / l;
    double d = n[0] * u[0] + n[1] * u[1] + n[2] * u[2];
    double r[3] = { u[0] - 2.0 * d * n[0], u[1] - 2.0 * d * n[1], u[2] - 2.0 * d * n[2] };
    double m = 2.0 * sqrt(r[0] * r[0] + r[1] * r[1] + (r[2] + 1.0) * (r[2] + 1.0));
    if (m == 0.0) {
        st[0] = st[1] = 0.5;
        return;
    }
    st[0] = r[0] / m + 0.5;
    st[1] = r[1] / m + 0.5;
}

/* unit u's texture coordinates with the generated ones (the bits of on: s, t, r, q) in place of
 * the current ones, before the texture matrix (SPEC F16; driver.py _texgen) */
static void texgen_coords(int u, unsigned on, const double pos[4], const double eye[4], const double n[3],
                          const double tex[4], double out[4])
{
    const texgen *t = &g->tg[u];
    double sm[2];
    int have_sm = 0;
    memcpy(out, tex, 4 * sizeof(double));
    for (int c = 0; c < 4; c++) {
        if (!((on >> c) & 1))
            continue;
        if (t->mode[c] == GL_OBJECT_LINEAR) {
            const double *p = t->obj[c];
            out[c] = p[0] * pos[0] + p[1] * pos[1] + p[2] * pos[2] + p[3] * pos[3];
        } else if (t->mode[c] == GL_EYE_LINEAR) {
            const double *p = t->eye[c];
            out[c] = p[0] * eye[0] + p[1] * eye[1] + p[2] * eye[2] + p[3] * eye[3];
        } else {
            if (!have_sm)
                sphere_map(eye, n, sm), have_sm = 1;
            out[c] = sm[c];
        }
    }
}

/* the fast path's immediate mode with texture coordinate generation (gl_fast.c fast_draw_raw):
 * the exact path's arithmetic for the generated coordinates, the normal matrix once a draw */
static double tg_nm[3][3];

void texgen_begin(void)
{
    normal_matrix(mtop(&g->mv), tg_nm);
}

void texgen_vertex(const double pos[4], const double normal[3], double tex[2][4])
{
    unsigned gen[2] = { TEXGEN_ON(0), TEXGEN_ON(1) };
    double eye[4], n[3] = { 0.0, 0.0, 0.0 };
    m_vec(mtop(&g->mv), pos, eye);
    int sphere = 0;
    for (int u = 0; u < 2; u++)
        for (int c = 0; c < 2; c++)
            if (((gen[u] >> c) & 1) && g->tg[u].mode[c] == GL_SPHERE_MAP)
                sphere = 1;
    if (sphere) {
        for (int r = 0; r < 3; r++)
            n[r] = tg_nm[r][0] * normal[0] + tg_nm[r][1] * normal[1] + tg_nm[r][2] * normal[2];
        if (ON(CAP_NORMALIZE) || ON(CAP_RESCALE_NORMAL)) {
            double l = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (l == 0.0)
                n[0] = n[1] = n[2] = 0.0;
            else
                n[0] = n[0] / l, n[1] = n[1] / l, n[2] = n[2] / l;
        }
    }
    for (int u = 0; u < 2; u++)
        if (gen[u]) {
            double t[4];
            texgen_coords(u, gen[u], pos, eye, n, tex[u], t);
            memcpy(tex[u], t, sizeof t);
        }
}

/* the texture coordinates of both units after their matrices, not divided yet (make_clip_vertex) */
static void vertex_tex(const double tex[2][4], const double gen[2][4], vtx *v)
{
    for (int u = 0; u < 2; u++) {
        double tc[4];
        const double *src = gen ? gen[u] : tex[u];
        /* an identity texture matrix changes finite coordinates at most in the sign of a zero,
         * which no packed word keeps (f32() makes every zero +0) */
        if (g->tex[u].ident[g->tex[u].n - 1] && isfinite(src[0]) && isfinite(src[1])
            && isfinite(src[2]) && isfinite(src[3]))
            memcpy(tc, src, sizeof tc);
        else
            m_vec(mtop(&g->tex[u]), src, tc);
        /* s, t and q, not divided yet: a clipped edge interpolates them as GL does (homogeneous),
         * and the division by q comes with the packing (scaled_tc, SPEC D38); a q of 0 counts as 1 */
        v->tex[u][0] = tc[0];
        v->tex[u][1] = tc[1];
        v->tex[u][2] = tc[3] == 0.0 ? 1.0 : tc[3];
    }
}

/* A window-space vertex (GL_WINDOW_VERTICES_PND, SPEC 4.7; the model's _make_win_vertex): x and y in
 * the program's window pixels from its origin, z the window depth, w the rhw. proj holds what is
 * drawn: x and y on the framebuffer (y counted down from the top row; on a render target up, as
 * its rows are), mapped as the viewport is (a replay's scale, a visible area's rectangle), z in the
 * depth layer, the rhw as given; proj_ok whether it may be drawn as it is (finite, 0 < rhw < 10^30,
 * inside the guard band), far whether it lies outside the band and its triangles are cut at it (D47).
 * None of the transform, lighting, texture coordinate generation or clipping (clip_state 1); the
 * texture matrix applies; fog and point sizes take the distance 1/rhw (the eye position (0, 0,
 * -1/rhw)); clip carries the window's orientation (y up) for the face of polygon modes. */
#define FAR_XY 0x1p127                  /* a corner outside the guard band is cut at it within 2^127 of */
#define FAR_RHW 0x1p-126                /* the origin, its rhw at least 2^-126 (D47; the model's FAR_*) */
/* a window-space position as drawn (p: x, y on the framebuffer, z, rhw): 1 when it may be drawn as
 * it is, 2 when it lies outside the guard band and its triangles may be cut at it, else 0 */
static inline int win_map(double x, double y, double z, double w, double p[4])
{
    double sx = g->cfg.vp_scale[0], sy = g->cfg.vp_scale[1], xs, ys;
    int upper = g->win_origin == GL_UPPER_LEFT;
    if (g->rt_tex)
        xs = x * sx, ys = upper ? g->height - y * sy : y * sy;
    else if (g->sa[2])
        xs = g->sa[0] + x * sx, ys = upper ? g->sa[1] + y * sy : (double)(g->sa[1] + g->sa[3]) - y * sy;
    else
        xs = x * sx, ys = upper ? y * sy : g->height - y * sy;
    int valid = isfinite(x) && isfinite(y) && isfinite(z) && w > 0.0 && w < 1e30;
    int ok = valid && fabs(xs) < 8192.0 && fabs(ys) < 8192.0;
    if (ok && !(fabs(xs) < 8191.0 && fabs(ys) < 8191.0))     /* (only near the band's edge can it round out) */
        ok = labs(rne(xs * 256)) < (1L << 21) && labs(rne(ys * 256)) < (1L << 21);
    if (!ok && valid && fabs(xs) < FAR_XY && fabs(ys) < FAR_XY && w >= FAR_RHW)
        ok = 2;
    double zw = zl_map(z);
    p[0] = xs, p[1] = ys, p[2] = zw < g->zl_lo ? g->zl_lo : zw > g->zl_hi ? g->zl_hi : zw, p[3] = w;
    return ok;
}

static void make_win_vertex(const double pos[4], const double color[4], const double tex[2][4], double fogc, vtx *v)
{
    double x = pos[0], y = pos[1], w = pos[3];
    int upper = g->win_origin == GL_UPPER_LEFT, r = win_map(x, y, pos[2], w, v->proj);
    v->proj_ok = r == 1 ? 1 : -1, v->far = r == 2;
    v->clip[0] = x, v->clip[1] = upper ? -y : y, v->clip[2] = 0.0, v->clip[3] = 1.0;
    v->eye[0] = 0.0, v->eye[1] = 0.0, v->eye[2] = -(1.0 / w), v->eye[3] = 1.0;
    for (int i = 0; i < 4; i++)
        v->col[i] = clamp01(color[i]);
    memcpy(v->colb, v->col, sizeof v->col);
    v->fog = fog_vertex(v->eye, fogc);
    v->fogc = fogc;
    vertex_tex(tex, NULL, v);
    v->win = 1, v->has_key = 0, v->packed_ok = 0, v->clip_state = 1;
}

void make_vertex(const double pos[4], const double normal[3], const double color[4],
                 const double tex[2][4], double fogc, vtx *v)
{
    if (g->win_on)
        make_win_vertex(pos, color, tex, fogc, v);
    else
        make_clip_vertex(pos, normal, color, tex, fogc, v);
    v->has_psize = 0;                   /* glPointSize's (a draw from the arrays: array_vertex) */
}

void make_clip_vertex(const double pos[4], const double normal[3], const double color[4],
                      const double tex[2][4], double fogc, vtx *v)
{
    mat4 *mv = mtop(&g->mv);
    m_vec(mv, pos, v->eye);
    m_vec(mtop(&g->proj), v->eye, v->clip);
    unsigned gen[2] = { TEXGEN_ON(0), TEXGEN_ON(1) };
    int sphere = 0;
    for (int u = 0; u < 2; u++)
        for (int c = 0; c < 2; c++)
            if (((gen[u] >> c) & 1) && g->tg[u].mode[c] == GL_SPHERE_MAP)
                sphere = 1;
    double n[3] = { 0.0, 0.0, 0.0 };
    if (ON(CAP_LIGHTING) || sphere) {
        /* the normal in eye coordinates, for lighting and sphere maps */
        double nm[3][3];
        normal_matrix(mv, nm);
        for (int r = 0; r < 3; r++)
            n[r] = nm[r][0] * normal[0] + nm[r][1] * normal[1] + nm[r][2] * normal[2];
        if (ON(CAP_NORMALIZE) || ON(CAP_RESCALE_NORMAL)) {
            double l = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (l == 0.0)
                n[0] = n[1] = n[2] = 0.0;
            else
                n[0] = n[0] / l, n[1] = n[1] / l, n[2] = n[2] / l;
        }
    }
    if (ON(CAP_LIGHTING)) {
        light_vertex(v->eye, n, color, 0, v->col);
        if (g->two_side)
            light_vertex(v->eye, n, color, 1, v->colb);
        else
            memcpy(v->colb, v->col, sizeof v->col);
    } else {
        for (int i = 0; i < 4; i++)
            v->col[i] = clamp01(color[i]);
        memcpy(v->colb, v->col, sizeof v->col);
    }
    v->fog = fog_vertex(v->eye, fogc);
    v->fogc = fogc;
    if (gen[0] || gen[1]) {
        double gt[2][4];
        for (int u = 0; u < 2; u++) {
            if (gen[u])
                texgen_coords(u, gen[u], pos, v->eye, n, tex[u], gt[u]);
            else
                memcpy(gt[u], tex[u], sizeof gt[u]);
        }
        vertex_tex(tex, (const double (*)[4])gt, v);
    } else
        vertex_tex(tex, NULL, v);
    v->proj_ok = v->packed_ok = v->clip_state = 0;
    v->has_key = 0, v->win = v->far = 0;
}

/* ------------------------------------------------------------ clipping */

typedef struct { double a, b, c, d; } plane;

static void clip_planes(plane p[6])
{
    double vx = g->viewport[0], vy = g->viewport[1], vw = g->viewport[2], vh = g->viewport[3];
    double xlo = (-GUARD_PX - vx) * 2.0 / vw - 1.0;
    double xhi = (GUARD_PX - vx) * 2.0 / vw - 1.0;
    double ylo = (-GUARD_PX - vy) * 2.0 / vh - 1.0;
    double yhi = (GUARD_PX - vy) * 2.0 / vh - 1.0;
    p[0] = (plane){ 0, 0, 1, 1 };
    p[1] = (plane){ 0, 0, -1, 1 };
    p[2] = (plane){ 1, 0, 0, -xlo };
    p[3] = (plane){ -1, 0, 0, xhi };
    p[4] = (plane){ 0, 1, 0, -ylo };
    p[5] = (plane){ 0, -1, 0, yhi };
}

static double pdist(const plane *p, const double c[4])
{
    return p->a * c[0] + p->b * c[1] + p->c * c[2] + p->d * c[3];
}

static void lerp_vertex(const vtx *a, const vtx *b, double t, vtx *o)
{
    o->has_psize = 0;                   /* a vertex made by clipping: glPointSize's (the model's _lerp_vertex) */
    for (int i = 0; i < 4; i++) {
        o->clip[i] = a->clip[i] + (b->clip[i] - a->clip[i]) * t;
        o->col[i] = a->col[i] + (b->col[i] - a->col[i]) * t;
        o->colb[i] = a->colb[i] + (b->colb[i] - a->colb[i]) * t;
    }
    for (int u = 0; u < 2; u++) {
        o->tex[u][0] = a->tex[u][0] + (b->tex[u][0] - a->tex[u][0]) * t;
        o->tex[u][1] = a->tex[u][1] + (b->tex[u][1] - a->tex[u][1]) * t;
        o->tex[u][2] = a->tex[u][2] + (b->tex[u][2] - a->tex[u][2]) * t;
    }
    for (int i = 0; i < 4; i++)
        o->eye[i] = a->eye[i] + (b->eye[i] - a->eye[i]) * t;
    /* the fog from the new vertex's own distance (its eye z or fog coordinate), not the ends'
     * factors interpolated: an end behind the eye is far by its distance, and a floor running past
     * the viewer darkened in front of it (D50; the model's _clip_polygon) */
    o->fogc = a->fogc + (b->fogc - a->fogc) * t;
    o->fog = fog_vertex(o->eye, o->fogc);
    o->proj_ok = o->packed_ok = o->clip_state = 0;
    o->win = o->far = 0;
    /* the key of a vertex made by clipping (SPEC 4.6): its 1/w when both ends have theirs; else the
     * ends' keys (a 1/w as binary32) interpolated as a value linear on the screen is, s = t wb / w
     * of the new vertex (NaN where that w is 0). The model's _lerp_vertex. */
    o->has_key = a->has_key | b->has_key;
    if (o->has_key) {
        double wa = a->clip[3], wb = b->clip[3], wn = o->clip[3];
        double ka = a->has_key ? a->key : (double)(float)(1.0 / wa);
        double kb = b->has_key ? b->key : (double)(float)(1.0 / wb);
        o->key = wn == 0.0 ? NAN : (double)(float)(ka + (kb - ka) * (t * wb / wn));
    }
}

#define POLY_MAX 16

/* Sutherland-Hodgman against the user planes (in eye coordinates), then the near/far planes and
 * the guard band; returns the count. POLY_MAX: a triangle grows by one vertex per plane. */
static int clip_polygon(const plane pl[6], vtx *poly, int m)
{
    vtx out[POLY_MAX];
    unsigned user = USER_PLANES_ON();
    for (int k = -MAX_CLIP_PLANES; k < 6; k++) {
        if (k < 0 && !((user >> (k + MAX_CLIP_PLANES)) & 1))
            continue;
        if (!m)
            return 0;
        const double *up = k < 0 ? g->user_plane[k + MAX_CLIP_PLANES] : NULL;
        const plane uplane = up ? (plane){ up[0], up[1], up[2], up[3] } : (plane){ 0, 0, 0, 0 };
        const plane *pk = k < 0 ? &uplane : &pl[k];
        int o = 0;
        for (int i = 0; i < m; i++) {
            const vtx *p = &poly[i], *q = &poly[(i + 1) % m];
            double dp = pdist(pk, k < 0 ? p->eye : p->clip), dq = pdist(pk, k < 0 ? q->eye : q->clip);
            if (dp >= 0)
                out[o++] = *p;
            if ((dp >= 0) != (dq >= 0))
                lerp_vertex(p, q, dp / (dp - dq), &out[o++]);
        }
        memcpy(poly, out, o * sizeof(vtx));
        m = o;
    }
    return m;
}

/* the model tests every vertex of every triangle; a vertex's answer is the same each time */
static int vertex_outside(const plane pl[6], vtx *v)
{
    if (!v->clip_state) {
        double z = v->clip[2], w = v->clip[3];
        int out = !(-w <= z && z <= w) || w <= 0;
        for (int k = 2; k < 6 && !out; k++)
            out = pdist(&pl[k], v->clip) < 0;
        unsigned user = USER_PLANES_ON();
        for (int k = 0; k < MAX_CLIP_PLANES && !out; k++)
            if ((user >> k) & 1) {
                const double *up = g->user_plane[k];
                const plane uplane = { up[0], up[1], up[2], up[3] };
                out = pdist(&uplane, v->eye) < 0;
            }
        v->clip_state = out ? 2 : 1;
    }
    return v->clip_state == 2;
}

static int needs_clip(const plane pl[6], vtx *const tri[3])
{
    return vertex_outside(pl, tri[0]) || vertex_outside(pl, tri[1]) || vertex_outside(pl, tri[2]);
}

/* screen x, y, depth and 1/w; 0 when w is not positive */
static int project_now(const vtx *v, double p[4])
{
    double x = v->clip[0], y = v->clip[1], z = v->clip[2], w = v->clip[3];
    if (w <= 1e-30)
        return 0;
    double vx = g->viewport[0], vy = g->viewport[1], vw = g->viewport[2], vh = g->viewport[3];
    double n = zl_map(g->depth_range[0]), f = zl_map(g->depth_range[1]);
    p[0] = vx + (x / w + 1.0) * vw / 2.0;
    p[1] = g->rt_tex ? vy + (y / w + 1.0) * vh / 2.0 : g->height - (vy + (y / w + 1.0) * vh / 2.0);
    p[2] = n + (z / w + 1.0) * (f - n) / 2.0;
    p[2] = p[2] < g->zl_lo ? g->zl_lo : p[2] > g->zl_hi ? g->zl_hi : p[2];
    p[3] = 1.0 / w;
    return 1;
}

/* the vertex's projection, computed once per draw */
static int project(vtx *v, double p[4])
{
    if (!v->proj_ok)
        v->proj_ok = project_now(v, v->proj) ? 1 : -1;
    if (v->proj_ok < 0)
        return 0;
    memcpy(p, v->proj, sizeof v->proj);
    return 1;
}

/* the model's _scaled_tc: divided by q (0 only at a clipped vertex between two of another sign),
 * scaled for a padded texture */
static void scaled_tc(const vtx *v, int unit, double out[2])
{
    double s = v->tex[unit][0], t = v->tex[unit][1], q = v->tex[unit][2];
    if (q != 0.0)
        s = s / q, t = t / q;
    out[0] = s * g->unit_scale[unit][0];
    out[1] = t * g->unit_scale[unit][1];
}

/* the model's _rhw_q (SPEC §6.3, D38): rhw times |q| where the units the draw textures with share
 * a q other than 1 at this vertex, so that the GPU's division by the interpolated rhw is GL's
 * division by the interpolated q at every pixel (projective coordinates: PrBoom+'s sky with
 * q = eye z); rhw where they do not, or where the product is no positive normal binary32 */
static double rhw_q(const vtx *v, double rhw)
{
    double q = 0.0;
    int have = 0;
    for (int u = 0; u < 2; u++)
        if (g->pending_flags & (u ? DRAW_TEX1 : DRAW_TEX0)) {
            double qu = v->tex[u][2];
            if (have && qu != q)
                return rhw;
            q = qu, have = 1;
        }
    if (!have || q == 1.0 || q == 0.0)
        return rhw;
    double r = rhw * fabs(q);
    float r32 = f32(r);
    return r32 > 0.0f && isfinite(r32) ? r : rhw;
}

static long fog_byte(double f)
{
    long v = rne(f);
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

/* A batch of the exact path ends at 4 MB, before the next primitive (0.5.27; the model's
 * _batch_cap the same): a draw has to fit what room the vertex buffers have (vring_borrow finds the
 * other buffers, never more), and the exact path's batch grew for as long as the state stayed the
 * same: a frame of 54 MB in one draw (tools/vbtest.c) was dropped whole. No game's frame comes near
 * 4 MB (Jedi Academy's heaviest has 1.4 in all), so their packets are as before. */
#define PEND_CAP (4u << 20)
void batch_cap(void)
{
    if (g->pending_n >= PEND_CAP && !g->pending_indexed)
        flush_draw();
}

/* a corner's texture coordinates as packed (the second stage's with FMT 1, else 0) and its rhw: the
 * polygon stipple's stage (gl_pixel.c) takes the window position over 32, the program's own
 * coordinates (y up), and on stage 0 an rhw of 1 interpolates it on the screen */
static double corner_tc(const vtx *v, int fmt, double st0[2], double st1[2])
{
    scaled_tc(v, 0, st0);
    if (fmt == 1)
        scaled_tc(v, 1, st1);
    else
        st1[0] = st1[1] = 0.0;
    if (g->ps_stage < 0)
        return rhw_q(v, v->proj[3]);
    double *st = g->ps_stage == 0 ? st0 : st1;
    if (v->win) {
        /* a window-space vertex: its window position (y up) as drawn */
        st[0] = v->proj[0] / 32.0;
        st[1] = (g->rt_tex ? v->proj[1] : g->height - v->proj[1]) / 32.0;
    } else {
        const double *c = v->clip, *vp = g->vp_user;
        st[0] = (vp[0] + (c[0] / c[3] + 1.0) * vp[2] * 0.5) / 32.0;
        st[1] = (vp[1] + (c[1] / c[3] + 1.0) * vp[3] * 0.5) / 32.0;
    }
    return g->ps_stage == 0 ? 1.0 : rhw_q(v, v->proj[3]);
}

/* A triangle into the ordered set instead of the batch (SPEC 4.6; the model's _ord_add): its corners
 * as they would be packed (window values, rhw and texture coordinates as binary32, a flat-shaded
 * one with the provoking vertex's colors on every corner, D50), each one's key its own or its
 * 1/w; the state it is drawn with comes from ord_reserve. FAR: a window-space triangle with a corner
 * outside the guard band, its corners as given: it and its parts are cut at the band as they are
 * drawn (D47, gl_order.c). */
static void ord_add(vtx *const tri[3], const vtx *prov, int fmt, int back, int far)
{
    oset *t = ord_reserve(1);
    ocorner cc[3], *c = cc;
    for (int i = 0; i < 3; i++, c++) {
        const vtx *v = tri[i], *src = g->shade_flat ? prov : v;
        const double *col = back ? src->colb : src->col;
        double st0[2], st1[2], rhw = corner_tc(v, fmt, st0, st1);
        c->x = (float)v->proj[0], c->y = (float)v->proj[1], c->z = (float)v->proj[2], c->w = (float)rhw;
        c->k = v->has_key ? (float)v->key : (float)v->proj[3];
        c->s0 = (float)st0[0], c->t0 = (float)st0[1], c->s1 = (float)st1[0], c->t1 = (float)st1[1];
        c->c[0] = to_u8(col[0]), c->c[1] = to_u8(col[1]), c->c[2] = to_u8(col[2]), c->c[3] = to_u8(col[3]);
        c->fog = (uint8_t)fog_byte(v->fog);     /* the corner's own (D50) */
        oset_put(t, i, c);
    }
    ord_commit(1);
    if (far)
        ord_far(t);
}

/* glCullMinAreaPND (SPEC 4.7): the window cross product in binary64, before the grid */
static inline int below_min_area(vtx *const tri[3])
{
    const double *a = tri[0]->proj, *b = tri[1]->proj, *c = tri[2]->proj;
    return fabs((b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1])) < g->min_area;
}

/* a triangle whose corners are projected (proj) and drawn: into the ordered set, or packed */
static inline __attribute__((always_inline)) void emit_projected(vtx *const tri[3], const vtx *prov, int fmt)
{
    int sided = g->two_side && ON(CAP_LIGHTING), back = 0;
    if (sided) {
        /* the face from the positions as packed (1/256 px), the GPU's A2 (SPEC 9.3.1): exact, and
         * the model's to the bit (0.5.25: from the projected doubles, a triangle seen nearly edge
         * on could take the other face's color in one of them). GL's counter-clockwise (y up) is
         * A2 < 0 on the window (its y runs down) and A2 > 0 on a render target (drawn y up). */
        int64_t xi[3], yi[3];
        for (int i = 0; i < 3; i++)
            xi[i] = rne(tri[i]->proj[0] * 256), yi[i] = rne(tri[i]->proj[1] * 256);
        int64_t a2 = (xi[1] - xi[0]) * (yi[2] - yi[0]) - (xi[2] - xi[0]) * (yi[1] - yi[0]);
        int ccw = g->rt_tex ? a2 > 0 : a2 < 0;
        int front = g->front_face == GL_CCW ? ccw : !ccw;
        back = !front;
    }
    if (g->ord_on) {
        ord_add(tri, prov, fmt, back, 0);
        return;
    }
    /* the bytes of a vertex depend on the triangle only with flat shading or two-sided lighting */
    int cache = !g->shade_flat && !sided;
    size_t vsize = fmt == 1 ? 40 : 32;
    batch_cap();
    for (int i = 0; i < 3; i++) {
        vtx *v = tri[i];
        if (cache && v->packed_ok) {
            pending_reserve(g->pending_n + vsize);
            memcpy(g->pending + g->pending_n, v->packed, vsize);
            g->pending_n += vsize;
            continue;
        }
        const vtx *src = g->shade_flat ? prov : v;
        const double *col = back ? src->colb : src->col;
        uint8_t rgba[4] = { to_u8(col[0]), to_u8(col[1]), to_u8(col[2]), to_u8(col[3]) };
        double st0[2], st1[2], rhw = corner_tc(v, fmt, st0, st1);
        /* the fog the corner's own: flat shading takes the provoking vertex's colors, not its fog,
         * which GL computes at every pixel (D50; PrBoom+ draws everything flat-shaded) */
        pack_vertex(v->proj[0], v->proj[1], v->proj[2], rhw, rgba, st0[0], st0[1],
                    fmt == 1 ? st1 : NULL, fog_byte(v->fog));
        if (cache) {
            memcpy(v->packed, g->pending + g->pending_n - vsize, vsize);
            v->packed_ok = 1;
        }
    }
    g->st.triangles_out++;
}

static void emit_screen_triangle(vtx *const tri[3], const vtx *prov, int fmt)
{
    for (int i = 0; i < 3; i++)
        if (!project(tri[i], tri[i]->proj))
            return;
    if (g->min_area > 0.0 && below_min_area(tri))
        return;
    emit_projected(tri, prov, fmt);
}

/* ---- window-space triangles cut at the guard band (SPEC 4.7, D47) */

/* how far inside plane k of the guard band a homogeneous point (x W, y W, z W, W) lies: x >= -8000,
 * x <= 8000, y >= -8000, y <= 8000 on the framebuffer (the model's _band_dist) */
static inline double band_dist(int k, const double h[4])
{
    switch (k) {
    case 0: return h[0] + GUARD_PX * h[3];
    case 1: return GUARD_PX * h[3] - h[0];
    case 2: return h[1] + GUARD_PX * h[3];
    default: return GUARD_PX * h[3] - h[1];
    }
}

/* the corner where the edge from a to b crosses a plane of the guard band, at t: the homogeneous
 * point (in clip), colors, texture coordinates (s, t, q), fog factor and eye position interpolated
 * with the cut's parameter as a vertex made by clipping is (lerp_vertex), but each as a (1 - t) + b t:
 * the W of a window-space triangle's corners can differ by far more than 2^53 (an rhw from 2^-126 to
 * 10^30), where a + (b - a) t could give a W of 0; its window values the point divided by its W (z
 * clamped to the depth layer, as project_now's), its rhw 1/W; its key by SPEC 4.6's rule for such a
 * vertex (a 1/w key is the rhw, as binary32). The model's _band_lerp. */
static void band_lerp(const vtx *a, const vtx *b, double t, vtx *o)
{
    double u = 1.0 - t;
    for (int i = 0; i < 4; i++) {
        o->clip[i] = a->clip[i] * u + b->clip[i] * t;
        o->eye[i] = a->eye[i] * u + b->eye[i] * t;
        o->col[i] = a->col[i] * u + b->col[i] * t;
        o->colb[i] = a->colb[i] * u + b->colb[i] * t;
    }
    o->fog = a->fog * u + b->fog * t;
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < 3; i++)
            o->tex[k][i] = a->tex[k][i] * u + b->tex[k][i] * t;
    double w = o->clip[3], z = o->clip[2] / w;
    o->proj[0] = o->clip[0] / w, o->proj[1] = o->clip[1] / w;
    o->proj[2] = z < g->zl_lo ? g->zl_lo : z > g->zl_hi ? g->zl_hi : z;
    o->proj[3] = 1.0 / w;
    o->proj_ok = 1, o->packed_ok = 0, o->clip_state = 1, o->win = 1, o->far = 0;
    o->has_key = a->has_key | b->has_key;
    if (o->has_key) {
        double ka = a->has_key ? a->key : (double)(float)a->proj[3];
        double kb = b->has_key ? b->key : (double)(float)b->proj[3];
        o->key = (double)(float)(ka + (kb - ka) * (t * b->clip[3] / w));
    }
}

/* A window-space triangle with a corner outside the guard band (the model's _win_far_triangle): the
 * minimum area on the triangle as given; under ordered translucency into the set as given (cut at
 * the band as it is drawn, gl_order.c); else its corners' homogeneous points (x W, y W, z W, W),
 * W = 1/rhw, x, y and z as drawn (binary64), cut by the band's four planes in turn as clip_polygon
 * cuts clip coordinates (a corner inside a plane kept as it is), the polygon drawn as a fan. */
static void win_far_triangle(vtx *const tri[3], const vtx *prov, int fmt)
{
    if (g->min_area > 0.0 && below_min_area(tri))
        return;
    if (g->ord_on) {
        /* (no lighting applies to window-space vertices: the back colors are the front ones) */
        ord_add(tri, prov, fmt, 0, 1);
        return;
    }
    g->st.clipped++;
    vtx poly[POLY_MAX], out[POLY_MAX];
    for (int i = 0; i < 3; i++) {
        poly[i] = *tri[i];
        double w = 1.0 / tri[i]->proj[3];
        poly[i].clip[0] = tri[i]->proj[0] * w, poly[i].clip[1] = tri[i]->proj[1] * w;
        poly[i].clip[2] = tri[i]->proj[2] * w, poly[i].clip[3] = w;
    }
    int m = 3;
    for (int k = 0; k < 4 && m; k++) {
        int o = 0;
        for (int i = 0; i < m; i++) {
            const vtx *p = &poly[i], *q = &poly[(i + 1) % m];
            double dp = band_dist(k, p->clip), dq = band_dist(k, q->clip);
            if (dp >= 0)
                out[o++] = *p;
            if ((dp >= 0) != (dq >= 0))
                band_lerp(p, q, dp / (dp - dq), &out[o++]);
        }
        memcpy(poly, out, o * sizeof(vtx));
        m = o;
    }
    for (int i = 1; i < m - 1; i++) {
        vtx *t[3] = { &poly[0], &poly[i], &poly[i + 1] };
        emit_projected(t, prov, fmt);
    }
}

/* prov: the provoking vertex (flat shading), the third but in a quad's first triangle (D24) */
static void emit_triangle(const plane pl[6], vtx *const tri[3], const vtx *prov, int fmt)
{
    if (tri[0]->win | tri[1]->win | tri[2]->win) {
        /* window-space vertices (SPEC 4.7): no clipping against the view volume; a corner that may
         * not be drawn drops the triangle (project), one outside the guard band has it cut at the
         * band (D47) */
        if (!(tri[0]->win & tri[1]->win & tri[2]->win))
            return;
        if (tri[0]->far | tri[1]->far | tri[2]->far) {
            if ((tri[0]->far || tri[0]->proj_ok > 0) && (tri[1]->far || tri[1]->proj_ok > 0)
                && (tri[2]->far || tri[2]->proj_ok > 0))
                win_far_triangle(tri, prov, fmt);
            return;
        }
        emit_screen_triangle(tri, prov, fmt);
        return;
    }
    if (needs_clip(pl, tri)) {
        g->st.clipped++;
        vtx poly[POLY_MAX];
        for (int i = 0; i < 3; i++)
            poly[i] = *tri[i];
        int m = clip_polygon(pl, poly, 3);
        if (m < 3)
            return;
        for (int i = 1; i < m - 1; i++) {
            vtx *t[3] = { &poly[0], &poly[i], &poly[i + 1] };
            emit_screen_triangle(t, prov, fmt);
        }
    } else
        emit_screen_triangle(tri, prov, fmt);
}

/* ------------------------------------------------------ points, lines */

static void begin_batch_with(int *fmt_out, int extra)
{
    int flags = bind_for_draw() | extra;
    int fmt = flags & DRAW_TEX1 ? 1 : 0;
    if (g->pending_indexed || (g->pending_n && (g->pending_flags != flags || g->pending_fmt != fmt)))
        flush_draw();
    g->pending_flags = flags, g->pending_fmt = fmt;
    *fmt_out = fmt;
}

static void begin_batch(int *fmt_out)
{
    begin_batch_with(fmt_out, 0);
}

static void point_size_and_fade(const vtx *v, double *size, double *fade)
{
    double a = g->pt_att[0], b = g->pt_att[1], c = g->pt_att[2];
    double ex = v->eye[0], ey = v->eye[1], ez = v->eye[2];
    double d = sqrt(ex * ex + ey * ey + ez * ez);
    double att = a + b * d + c * d * d;
    double base = v->has_psize ? v->psize : g->point_size;     /* a point size array's value (SPEC 4.9) */
    double derived = att > 0 ? base / sqrt(att) : base;
    double lo = derived < g->pt_max ? derived : g->pt_max;
    derived = lo > g->pt_min ? lo : g->pt_min;
    *fade = 1.0;
    if (g->cfg.msaa && g->gl_multisample && derived < g->pt_fade) {
        *fade = pow(derived / g->pt_fade, 2.0);
        derived = g->pt_fade;
    }
    *size = derived;
}

/* SPRITE: each corner's texture coordinates for the units with GL_COORD_REPLACE_OES (a point sprite,
 * SPEC 4.9), before the scale for padded textures; NULL: the vertex's (the model's _emit_screen_quad) */
static void emit_screen_quad(const vtx *v, const double corners[4][2], const double p[4], int fmt, double alpha_scale,
                             const double (*sprite)[2])
{
    const double *col = g->poly_back ? v->colb : v->col;
    uint8_t rgba[4] = { to_u8(col[0]), to_u8(col[1]), to_u8(col[2]), to_u8(col[3] * alpha_scale) };
    double st0[2], st1[2];
    scaled_tc(v, 0, st0);
    scaled_tc(v, 1, st1);
    long fog = fog_byte(v->fog);
    size_t at[4];
    batch_cap();
    for (int i = 0; i < 4; i++) {
        double c0[2] = { st0[0], st0[1] }, c1[2] = { st1[0], st1[1] };
        if (sprite) {
            if (g->coord_replace[0])
                c0[0] = sprite[i][0] * g->unit_scale[0][0], c0[1] = sprite[i][1] * g->unit_scale[0][1];
            if (fmt == 1 && g->coord_replace[1])
                c1[0] = sprite[i][0] * g->unit_scale[1][0], c1[1] = sprite[i][1] * g->unit_scale[1][1];
        }
        at[i] = g->pending_n;
        pack_vertex(corners[i][0], corners[i][1], p[2], p[3], rgba, c0[0], c0[1], fmt == 1 ? c1 : NULL, fog);
    }
    pack_quad(at, fmt == 1 ? 40 : 32);
    g->st.triangles_out += 2;
}

static void draw_points(vtx **verts, size_t n)
{
    int fmt;
    begin_batch(&fmt);
    /* point sprites (SPEC 4.9): on, with a unit the draw textures with replacing its coordinates */
    int sprites = g->sprite_on && ((g->coord_replace[0] && (g->pending_flags & DRAW_TEX0))
                                   || (g->coord_replace[1] && (g->pending_flags & DRAW_TEX1)));
    for (size_t i = 0; i < n; i++) {
        vtx *v = verts[i];
        double z = v->clip[2], w = v->clip[3], p[4];
        if (!v->win) {
            if (w <= 0 || !(-w <= z && z <= w))
                continue;
            int outside = 0;
            for (int k = 0; k < MAX_CLIP_PLANES && !outside; k++)
                if ((USER_PLANES_ON() >> k) & 1) {
                    const double *up = g->user_plane[k];
                    const plane uplane = { up[0], up[1], up[2], up[3] };
                    outside = pdist(&uplane, v->eye) < 0;
                }
            if (outside)
                continue;
        }
        if (!project(v, p))
            continue;
        double size, fade;
        point_size_and_fade(v, &size, &fade);
        double r = size / 2.0 > 0.5 ? size / 2.0 : 0.5;
        if (!v->win) {
            /* a square wholly outside the viewport: not drawn, the viewport would cut it away (D26),
             * nothing packed (SPEC 4.9, D53; the model's _draw_points). One that reaches in is drawn */
            double vx = g->viewport[0], vy = g->viewport[1], vw = g->viewport[2], vh = g->viewport[3];
            double ya = g->rt_tex ? vy : g->height - vy - vh, yb = g->rt_tex ? vy + vh : g->height - vy;
            double x0 = fmin(vx, vx + vw), x1 = fmax(vx, vx + vw), y0 = fmin(ya, yb), y1 = fmax(ya, yb);
            if (p[0] + r < x0 || p[0] - r > x1 || p[1] + r < y0 || p[1] - r > y1)
                continue;
        }
        double corners[4][2] = { { p[0] - r, p[1] - r }, { p[0] + r, p[1] - r }, { p[0] + r, p[1] + r }, { p[0] - r, p[1] + r } };
        /* a sprite's corners: 1/2 -+ r/size, s to the right, t downward (its origin at its upper left) */
        double q = size > 0 ? r / size : 0.0, lo = 0.5 - q, hi = 0.5 + q;
        double sprite[4][2] = { { lo, lo }, { hi, lo }, { hi, hi }, { lo, hi } };
        if (quad_cull_flip(0)) {                 /* clockwise as GL sees it: the other way round */
            double t0 = corners[1][0], t1 = corners[1][1];
            corners[1][0] = corners[3][0], corners[1][1] = corners[3][1];
            corners[3][0] = t0, corners[3][1] = t1;
            t0 = sprite[1][0], t1 = sprite[1][1];
            sprite[1][0] = sprite[3][0], sprite[1][1] = sprite[3][1];
            sprite[3][0] = t0, sprite[3][1] = t1;
        }
        emit_screen_quad(v, corners, p, fmt, fade, sprites ? (const double (*)[2])sprite : NULL);
    }
}

/* A single-sampled line whose ends have the same w (SPEC D40; the model's _line_pieces, to the
 * bit). Built from its ends in the order of the major axis, whichever way it runs, and cut at the
 * pixel boundaries after its first column (row) and before its last: the middle has the same
 * corners both ways, so a line and its reverse draw the same pixels but at their ends (XOR drawing
 * undoes itself), and no pixel centre lies on a cut. A line draws its first column and the middle,
 * never its last: GL's first pixel in, last out. The minor axis a 256th of a pixel the same way
 * always, toward GL's lower window coordinates (LINE_TIE, SPEC D43). Attributes in screen space,
 * which the same w makes GL's. */
/* RUNS: dashed (SPEC D42), the column (row) ranges [c0, c1) of the major axis drawn, one piece each;
 * NULL: the whole line, first column and middle */
static void line_pieces(const vtx *a, const vtx *b, const double *pa, const double *pb, double hw, int fmt,
                        const long (*runs)[2], int nruns)
{
    double dx = pb[0] - pa[0], dy = pb[1] - pa[1];
    int m = fabs(dx) >= fabs(dy) ? 0 : 1, o = 1 - m, fwd = pa[m] <= pb[m];
    const double *lo = fwd ? pa : pb, *hi = fwd ? pb : pa;
    double cl = floor(lo[m]), cu = floor(hi[m]);
    if (cu == cl)
        return;
    double slope = (hi[o] - lo[o]) / (hi[m] - lo[m]), cuts[3];
    int n = 0;
    if (fwd) {
        cuts[n++] = cl, cuts[n++] = cl + 1;
        if (cu > cl + 1)
            cuts[n++] = cu;
    } else {
        if (cu > cl + 1)
            cuts[n++] = cl + 1;
        cuts[n++] = cu, cuts[n++] = cu + 1;
    }
    double side = m == 0 ? hw : -hw;            /* GL's n for the line drawn lo to hi */
    if (quad_cull_flip(1))                      /* counter-clockwise as GL sees it: mirrored */
        side = -side;
    double span = pb[m] - pa[m];
    for (int i = 0; runs ? i < nruns : i + 1 < n; i++) {
        double c0 = runs ? (double)runs[i][0] : cuts[i], c1 = runs ? (double)runs[i][1] : cuts[i + 1];
        const double cs[4] = { c0, c1, c1, c0 }, ss[4] = { side, side, -side, -side };
        size_t at[4];
        batch_cap();
        for (int k = 0; k < 4; k++) {
            double c = cs[k], mi = lo[o] + (c - lo[m]) * slope + (m == 0 ? LINE_TIE : -LINE_TIE) / 256.0, t = (c - pa[m]) / span;
            vtx v;
            for (int j = 0; j < 4; j++) {
                v.col[j] = g->shade_flat ? b->col[j] : a->col[j] + (b->col[j] - a->col[j]) * t;
                v.colb[j] = g->shade_flat ? b->colb[j] : a->colb[j] + (b->colb[j] - a->colb[j]) * t;
            }
            for (int u = 0; u < 2; u++)
                for (int j = 0; j < 3; j++)
                    v.tex[u][j] = a->tex[u][j] + (b->tex[u][j] - a->tex[u][j]) * t;
            v.fog = a->fog + (b->fog - a->fog) * t;
            double z = pa[2] + (pb[2] - pa[2]) * t;
            double x = m == 0 ? c : mi + ss[k], y = m == 0 ? mi + ss[k] : c;
            const double *col = g->poly_back ? v.colb : v.col;
            uint8_t rgba[4] = { to_u8(col[0]), to_u8(col[1]), to_u8(col[2]), to_u8(col[3]) };
            double st0[2], st1[2];
            scaled_tc(&v, 0, st0);
            scaled_tc(&v, 1, st1);
            at[k] = g->pending_n;
            pack_vertex(x, y, z, rhw_q(&v, pa[3]), rgba, st0[0], st0[1], fmt == 1 ? st1 : NULL, fog_byte(v.fog));
        }
        pack_quad(at, fmt == 1 ? 40 : 32);
        g->st.triangles_out += 2;
    }
}

/* a segment as a parallelogram (without multisampling, its ends at different w: SPEC D40) or a
 * rectangle around it (multisampled, D31) */
static void seg_quad(const vtx *a2, const vtx *b2, const double *pa, const double *pb, double hw, int fmt)
{
    double dx = pb[0] - pa[0], dy = pb[1] - pa[1];
    double ln = hypot(dx, dy);
    if (ln == 0.0)
        return;
    double ax = pa[0], ay = pa[1], bx = pb[0], by = pb[1], nx, ny;
    if (LINE_ALIASED()) {
        /* GL's rule without multisampling (SPEC D40): a parallelogram whose short sides run
         * along the minor axis, so every column (row) of the major axis gets the width's pixels;
         * both ends a 256th of a pixel back along the major axis, so the first pixel is drawn
         * and the last is not; and the whole a 256th along the minor axis, always the same way
         * (toward GL's lower window coordinates, D43), so that a line running exactly between two
         * pixels takes the same one in both directions (the core's rule for a pixel centre on an
         * edge goes by the edge's direction) */
        if (fabs(dx) >= fabs(dy)) {
            double e = dx > 0 ? -1.0 / 256 : 1.0 / 256;
            ax += e, bx += e, ay += LINE_TIE / 256.0, by += LINE_TIE / 256.0;
            nx = 0.0, ny = dx > 0 ? hw : -hw;
        } else {
            double e = dy > 0 ? -1.0 / 256 : 1.0 / 256;
            ay += e, by += e, ax -= LINE_TIE / 256.0, bx -= LINE_TIE / 256.0;
            nx = dy > 0 ? -hw : hw, ny = 0.0;
        }
    } else
        nx = -dy / ln * hw, ny = dx / ln * hw;
    if (quad_cull_flip(1))                   /* the quad counter-clockwise as GL sees it: mirrored */
        nx = -nx, ny = -ny;
    const vtx *qv[4] = { a2, b2, b2, a2 };
    const double *qp[4] = { pa, pb, pb, pa };
    double qs[4][2] = { { ax + nx, ay + ny }, { bx + nx, by + ny },
                        { bx - nx, by - ny }, { ax - nx, ay - ny } };
    size_t at[4];
    batch_cap();
    for (int i = 0; i < 4; i++) {
        const vtx *v = qv[i];
        const double *col = g->poly_back ? v->colb : v->col;
        uint8_t rgba[4] = { to_u8(col[0]), to_u8(col[1]), to_u8(col[2]), to_u8(col[3]) };
        double st0[2], st1[2];
        scaled_tc(v, 0, st0);
        scaled_tc(v, 1, st1);
        at[i] = g->pending_n;
        pack_vertex(qs[i][0], qs[i][1], qp[i][2], rhw_q(v, qp[i][3]), rgba, st0[0], st0[1],
                    fmt == 1 ? st1 : NULL, fog_byte(v->fog));
    }
    pack_quad(at, fmt == 1 ? 40 : 32);
    g->st.triangles_out += 2;
}

/* Dashed lines (glLineStipple, GL_LINE_STIPPLE; SPEC D42). A segment's fragments are its columns
 * (rows) of the major axis as a line without multisampling has them (line_pieces: from the column of
 * its first end to the one before its last), counted from its first end on from the counter SC
 * (draw_lines: 0 at each primitive, at each segment of GL_LINES); fragment k is drawn where bit
 * ((sc + k) / factor) mod 16 of the pattern is set. The runs of drawn ones are pieces of the line
 * without multisampling (their ends on the columns' edges, so that the pixels are the line's), else
 * parts of the segment from where their first column begins to where their last ends along the
 * major axis (the first from the segment's start, the last to its end), each drawn as a segment of
 * its own between vertices interpolated perspective-correctly. The model the same. */
static void line_stippled(const vtx *a, const vtx *b, const double *pa, const double *pb, double hw, int fmt, long *sc)
{
    double dx = pb[0] - pa[0], dy = pb[1] - pa[1];
    int m = fabs(dx) >= fabs(dy) ? 0 : 1, fwd = pa[m] <= pb[m];
    long cl = (long)floor(fwd ? pa[m] : pb[m]), cu = (long)floor(fwd ? pb[m] : pa[m]), n = cu - cl;
    if (n <= 0)
        return;
    long (*runs)[2] = malloc((size_t)(n / 2 + 2) * sizeof *runs), (*cols)[2] = malloc((size_t)(n / 2 + 2) * sizeof *cols);
    int nr = 0;
    if (!runs || !cols) {
        free(runs), free(cols);
        return;
    }
    for (long k = 0; k < n;) {
        if (!(g->stipple_pattern >> (((*sc + k) / g->stipple_factor) & 15) & 1)) {
            k++;
            continue;
        }
        long k0 = k;
        while (k < n && (g->stipple_pattern >> (((*sc + k) / g->stipple_factor) & 15) & 1))
            k++;
        runs[nr][0] = k0, runs[nr][1] = k;
        /* the columns: from the first end up (or down) */
        cols[nr][0] = fwd ? cl + k0 : cu - k + 1, cols[nr][1] = fwd ? cl + k : cu - k0 + 1;
        nr++;
    }
    *sc += n;
    if (LINE_ALIASED() && pa[3] == pb[3])
        line_pieces(a, b, pa, pb, hw, fmt, (const long (*)[2])cols, nr);
    else {
        double span = pb[m] - pa[m];
        for (int i = 0; i < nr; i++) {
            /* the run's edges along the major axis in screen space, as fractions of the segment */
            double e0 = fwd ? (double)cols[i][0] : (double)cols[i][1], e1 = fwd ? (double)cols[i][1] : (double)cols[i][0];
            double t[2] = { runs[i][0] == 0 ? 0.0 : (e0 - pa[m]) / span, runs[i][1] == n ? 1.0 : (e1 - pa[m]) / span };
            vtx v[2];
            double pv[2][4];
            int ok = 1;
            for (int j = 0; j < 2; j++) {
                double ts = t[j] < 0.0 ? 0.0 : t[j] > 1.0 ? 1.0 : t[j];
                /* screen space to clip space: rhw interpolates linearly on the screen */
                double den = (1.0 - ts) * pa[3] + ts * pb[3], tc = den != 0.0 ? ts * pb[3] / den : ts;
                v[j] = *a;
                for (int k = 0; k < 4; k++) {
                    v[j].clip[k] = a->clip[k] + (b->clip[k] - a->clip[k]) * tc;
                    v[j].eye[k] = a->eye[k] + (b->eye[k] - a->eye[k]) * tc;
                    v[j].col[k] = a->col[k] + (b->col[k] - a->col[k]) * tc;
                    v[j].colb[k] = a->colb[k] + (b->colb[k] - a->colb[k]) * tc;
                }
                for (int u = 0; u < 2; u++)
                    for (int k = 0; k < 3; k++)
                        v[j].tex[u][k] = a->tex[u][k] + (b->tex[u][k] - a->tex[u][k]) * tc;
                v[j].fog = a->fog + (b->fog - a->fog) * tc;
                if (g->shade_flat)
                    memcpy(v[j].col, b->col, sizeof v[j].col), memcpy(v[j].colb, b->colb, sizeof v[j].colb);
                v[j].proj_ok = v[j].packed_ok = 0, v[j].clip_state = 1;
                if (a->win) {
                    /* window-space vertices: the window values linear on the screen */
                    for (int k = 0; k < 4; k++)
                        v[j].proj[k] = pa[k] + (pb[k] - pa[k]) * ts;
                    v[j].proj_ok = 1;
                }
                if (!project(&v[j], pv[j]))
                    ok = 0;
            }
            if (ok)
                seg_quad(&v[0], &v[1], pv[0], pv[1], hw, fmt);
        }
    }
    free(runs), free(cols);
}

/* STRIP: the dash counter goes on from segment to segment (a strip, a loop, a polygon's edges) */
static void draw_lines(vtx *const (*segs)[2], size_t nseg, int strip)
{
    int fmt;
    begin_batch(&fmt);
    plane pl[6];
    clip_planes(pl);
    double hw = g->line_width / 2.0 > 0.5 ? g->line_width / 2.0 : 0.5;
    long sc = 0;
    for (size_t s = 0; s < nseg; s++) {
        if (!strip)
            sc = 0;
        vtx poly[POLY_MAX];
        vtx *a2 = segs[s][0], *b2 = segs[s][1];
        /* a segment inside every plane is its own clipped polygon (a, b, b), and b its other end:
         * no copies, no clipper (GLExcess draws 32,000 a frame) */
        vtx *const seg3[3] = { segs[s][0], segs[s][1], segs[s][1] };
        if (a2->win | b2->win) {
            if (!(a2->win & b2->win))   /* window-space vertices (SPEC 4.7): not clipped */
                continue;
        } else if (needs_clip(pl, seg3)) {
            poly[0] = *segs[s][0], poly[1] = *segs[s][1], poly[2] = *segs[s][1];
            int m = clip_polygon(pl, poly, 3);
            if (m < 2)
                continue;
            /* the clipped segment's ends: of the polygon's vertices, all on the segment, the two
             * farthest apart along it (0.5.25, SPEC D31). Its first two distinct vertices, taken
             * before, could be the two points where the segment crosses a plane, a rounding
             * apart: a line from in front of the camera to behind it vanished (two programs lost
             * the lines of their floors). The model takes the same two. */
            const double *ca = segs[s][0]->clip, *cb = segs[s][1]->clip;
            double d[4] = { cb[0] - ca[0], cb[1] - ca[1], cb[2] - ca[2], cb[3] - ca[3] };
            double tmin = INFINITY, tmax = -INFINITY;
            for (int i = 0; i < m; i++) {
                double t = 0.0;
                for (int k = 0; k < 4; k++)
                    t += (poly[i].clip[k] - ca[k]) * d[k];
                if (t < tmin)
                    tmin = t, a2 = &poly[i];
                if (t > tmax)
                    tmax = t, b2 = &poly[i];
            }
        }
        double pa[4], pb[4];
        if (!project(a2, pa) || !project(b2, pb))
            continue;
        double dx = pb[0] - pa[0], dy = pb[1] - pa[1];
        double ln = hypot(dx, dy);
        if (ln == 0.0)
            continue;
        if (g->stipple_on) {
            line_stippled(a2, b2, pa, pb, hw, fmt, &sc);
            continue;
        }
        if (LINE_ALIASED() && pa[3] == pb[3]) {
            line_pieces(a2, b2, pa, pb, hw, fmt, NULL, 0);
            continue;
        }
        seg_quad(a2, b2, pa, pb, hw, fmt);
    }
}

/* ---------------------------------------------------------- polygon modes */

/* glPolygonMode (0.5.25, SPEC D32): each polygon of a primitive drawn filled, as its edges
 * (GL_LINE) or as its vertices (GL_POINT), by the mode of its face. GL culls before it applies the
 * mode (OpenGL 1.5, sections 3.5.1 and 3.5.4) and the GPU culls no line's or point's quad (D31): a
 * polygon drawn as lines or points is culled here. Its face comes from the clip coordinates, the
 * sum of the determinants of (x, y, w) over the polygon's fan, positive counter-clockwise as GL
 * sees it. Every edge of a polygon is drawn (edge flags are not kept); a quad's diagonal is none.
 * The polygons are drawn one after the other, in their order; a filled one as the primitive draws
 * it (the GPU culls it as ever). The model does the same (driver.py, _poly_mode_draw). */
static double poly_orient(vtx *const *p, int m)
{
    double s = 0.0;
    for (int i = 1; i + 1 < m; i++) {
        const double *a = p[0]->clip, *b = p[i]->clip, *c = p[i + 1]->clip;
        s += a[0] * (b[1] * c[3] - b[3] * c[1]) - a[1] * (b[0] * c[3] - b[3] * c[0]) + a[3] * (b[0] * c[1] - b[1] * c[0]);
    }
    return s;
}

/* one polygon: its boundary (m vertices, in order) and how a fill draws it */
static void poly_one(vtx **bound, int m, GLenum fill_mode, vtx **fill, int nf)
{
    int front = (poly_orient(bound, m) > 0.0) != (g->front_face == GL_CW);
    GLenum md = g->poly_mode[front ? 0 : 1];
    if (md == GL_FILL) {
        g->poly_fill_pass = 1;
        draw_primitives(fill_mode, fill, (size_t)nf);
        g->poly_fill_pass = 0;
        return;
    }
    if (ON(CAP_CULL_FACE) && (g->cull_face == GL_FRONT_AND_BACK || (g->cull_face == GL_BACK && !front)
                              || (g->cull_face == GL_FRONT && front)))
        return;
    /* a back face's lines and points take the back color, as its fill does (two-sided lighting) */
    g->poly_back = !front && g->two_side && ON(CAP_LIGHTING);
    if (md == GL_POINT)
        draw_points(bound, (size_t)m);
    else {
        vtx *(*segs)[2] = malloc((size_t)m * sizeof *segs);
        for (int i = 0; i < m; i++)
            segs[i][0] = bound[i], segs[i][1] = bound[(i + 1) % m];
        draw_lines((vtx *const (*)[2])segs, (size_t)m, 1);
        free(segs);
    }
    g->poly_back = 0;
}

static void poly_mode_draw(GLenum mode, vtx **v, long n)
{
    vtx *b[4], *f[6];
    switch (mode) {
    case GL_TRIANGLES:
        for (long i = 0; i + 2 < n; i += 3) {
            b[0] = v[i], b[1] = v[i + 1], b[2] = v[i + 2];
            poly_one(b, 3, GL_TRIANGLES, b, 3);
        }
        break;
    case GL_TRIANGLE_STRIP:
        for (long i = 0; i + 2 < n; i++) {
            b[0] = v[i % 2 ? i + 1 : i], b[1] = v[i % 2 ? i : i + 1], b[2] = v[i + 2];
            poly_one(b, 3, GL_TRIANGLES, b, 3);
        }
        break;
    case GL_TRIANGLE_FAN:
        for (long i = 1; i + 1 < n; i++) {
            b[0] = v[0], b[1] = v[i], b[2] = v[i + 1];
            poly_one(b, 3, GL_TRIANGLES, b, 3);
        }
        break;
    case GL_QUADS:
        for (long i = 0; i + 3 < n; i += 4) {
            b[0] = v[i], b[1] = v[i + 1], b[2] = v[i + 2], b[3] = v[i + 3];
            poly_one(b, 4, GL_QUADS, b, 4);
        }
        break;
    case GL_QUAD_STRIP:
        /* a quad's boundary a, b, d, c; filled as the strip's two triangles (a, b, d), (a, d, c) */
        for (long i = 0; i + 3 < n; i += 2) {
            b[0] = v[i], b[1] = v[i + 1], b[2] = v[i + 3], b[3] = v[i + 2];
            f[0] = v[i], f[1] = v[i + 1], f[2] = v[i + 3], f[3] = v[i], f[4] = v[i + 3], f[5] = v[i + 2];
            poly_one(b, 4, GL_TRIANGLES, f, 6);
        }
        break;
    case GL_POLYGON:
        if (n >= 3)
            poly_one(v, (int)n, GL_POLYGON, v, (int)n);
        break;
    }
}

/* ---------------------------------------------------------- primitives */

void draw_primitives(GLenum mode, vtx **v, size_t nn)
{
    if (!nn)
        return;
    long n = (long)nn;
    if (mode == GL_POINTS) {
        draw_points(v, nn);
        return;
    }
    if (mode == GL_LINES || mode == GL_LINE_STRIP || mode == GL_LINE_LOOP) {
        size_t cap = (size_t)n + 1, k = 0;
        vtx *(*segs)[2] = malloc(cap * sizeof *segs);
        if (mode == GL_LINES)
            for (long i = 0; i < n - n % 2; i += 2)
                segs[k][0] = v[i], segs[k][1] = v[i + 1], k++;
        else {
            for (long i = 0; i < n - 1; i++)
                segs[k][0] = v[i], segs[k][1] = v[i + 1], k++;
            if (mode == GL_LINE_LOOP && n > 2)
                segs[k][0] = v[n - 1], segs[k][1] = v[0], k++;
        }
        draw_lines((vtx *const (*)[2])segs, k, mode != GL_LINES);
        free(segs);
        return;
    }
    if (mode > GL_POLYGON) {
        pnd_gl_unsupported("primitive");
        return;
    }
    if (!g->poly_fill_pass && (g->poly_mode[0] != GL_FILL || g->poly_mode[1] != GL_FILL)) {
        poly_mode_draw(mode, v, n);
        return;
    }
    /* the triangles, as the model lists them (provoking vertex last) */
    size_t cap = 2 * (size_t)n + 4, k = 0;
    vtx *(*tris)[4] = malloc(cap * sizeof *tris);
#define TRIP(a, b, c, p) (tris[k][0] = (a), tris[k][1] = (b), tris[k][2] = (c), tris[k][3] = (p), k++)
#define TRI(a, b, c) TRIP(a, b, c, c)
    switch (mode) {
    case GL_TRIANGLES:
        for (long i = 0; i < n - n % 3; i += 3)
            TRI(v[i], v[i + 1], v[i + 2]);
        break;
    case GL_TRIANGLE_STRIP:
        for (long i = 0; i < n - 2; i++) {
            if (i % 2 == 0)
                TRI(v[i], v[i + 1], v[i + 2]);
            else
                TRI(v[i + 1], v[i], v[i + 2]);
        }
        break;
    case GL_TRIANGLE_FAN:
        for (long i = 1; i < n - 1; i++)
            TRI(v[0], v[i], v[i + 1]);
        break;
    case GL_POLYGON:
        for (long i = 1; i < n - 1; i++)
            TRI(v[i], v[i + 1], v[0]);
        break;
    case GL_QUADS:
        /* along the 1st-3rd diagonal, as a polygon fan (NVIDIA's split, D24); the 4th vertex
         * provokes both */
        for (long i = 0; i < n - n % 4; i += 4) {
            TRIP(v[i], v[i + 1], v[i + 2], v[i + 3]);
            TRI(v[i], v[i + 2], v[i + 3]);
        }
        break;
    case GL_QUAD_STRIP:
        for (long i = 0; i < n - 3; i += 2) {
            TRI(v[i], v[i + 1], v[i + 3]);
            TRI(v[i], v[i + 3], v[i + 2]);
        }
        break;
    }
#undef TRI
#undef TRIP
    g->st.triangles_in += k;
    int fmt, ps = pstipple_begin();     /* the polygon stipple on a stage of its own (gl_pixel.c) */
    begin_batch_with(&fmt, ps);
    plane pl[6];
    clip_planes(pl);
    for (size_t i = 0; i < k; i++)
        emit_triangle(pl, tris[i], tris[i][3], fmt);
    if (ps)
        pstipple_end();
    free(tris);
}

/* ------------------------------------------------------- vertex arrays */

static void set_pointer(array_ptr *a, GLint size, GLenum type, GLsizei stride, const GLvoid *ptr)
{
    size_t ext = take_extent();
    a->size = size, a->type = type, a->stride = stride;
    a->data = ptr;
    a->len = ptr ? ext : 0;
}

void glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr)
{
    set_pointer(&g->arr_vertex, size, type, stride, ptr);
}

void glNormalPointer(GLenum type, GLsizei stride, const GLvoid *ptr)
{
    set_pointer(&g->arr_normal, 3, type, stride, ptr);
}

void glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr)
{
    set_pointer(&g->arr_color, size, type, stride, ptr);
}

void glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr)
{
    set_pointer(&g->arr_tex[g->client_unit], size, type, stride, ptr);
}

void glFogCoordPointer(GLenum type, GLsizei stride, const GLvoid *ptr)
{
    set_pointer(&g->arr_fog, 1, type, stride, ptr);
}

/* the vertices' keys of array draws (SPEC 4.6): binary32 values, one a vertex */
void glOrderKeyPointerPND(GLenum type, GLsizei stride, const GLvoid *ptr)
{
    if (type != GL_FLOAT) {
        take_extent();
        pnd_gl_unsupported("glOrderKeyPointerPND: type");
        return;
    }
    set_pointer(&g->arr_key, 1, type, stride, ptr);
}

/* the points' sizes in draws from the arrays (SPEC 4.9, D52): binary32 values, one a vertex */
void glPointSizePointerOES(GLenum type, GLsizei stride, const GLvoid *ptr)
{
    if (type != GL_FLOAT) {
        take_extent();
        pnd_gl_unsupported("glPointSizePointerOES: type");
        return;
    }
    set_pointer(&g->arr_psize, 1, type, stride, ptr);
}

static int type_size(GLenum t)
{
    switch (t) {
    case GL_UNSIGNED_BYTE: case GL_BYTE: return 1;
    case GL_UNSIGNED_SHORT: case GL_SHORT: return 2;
    case GL_UNSIGNED_INT: case GL_INT: case GL_FLOAT: return 4;
    case GL_DOUBLE: return 8;
    }
    return 0;
}

static double type_norm(GLenum t)
{
    switch (t) {
    case GL_UNSIGNED_BYTE: return 255.0;
    case GL_BYTE: return 127.0;
    case GL_UNSIGNED_SHORT: return 65535.0;
    case GL_SHORT: return 32767.0;
    case GL_UNSIGNED_INT: return 4294967295.0;
    case GL_INT: return 2147483647.0;
    }
    return 1.0;
}

static double read_value(GLenum t, const uint8_t *p)
{
    switch (t) {
    case GL_UNSIGNED_BYTE: return *p;
    case GL_BYTE: return (int8_t)*p;
    case GL_UNSIGNED_SHORT: { uint16_t v; memcpy(&v, p, 2); return v; }
    case GL_SHORT: { int16_t v; memcpy(&v, p, 2); return v; }
    case GL_UNSIGNED_INT: { uint32_t v; memcpy(&v, p, 4); return v; }
    case GL_INT: { int32_t v; memcpy(&v, p, 4); return v; }
    case GL_FLOAT: { float v; memcpy(&v, p, 4); return v; }
    case GL_DOUBLE: { double v; memcpy(&v, p, 8); return v; }
    }
    return 0.0;
}

/* element i of an array: the count of values read, 0 where the model reads None */
static int read_array(const array_ptr *a, long i, int normalize, double out[4])
{
    if (a->size == GL_BGRA) {
        /* GL_ARB_vertex_array_bgra (SPEC 4.7): bytes B, G, R, A */
        size_t off = (size_t)i * (a->stride ? (size_t)a->stride : 4u);
        if (a->type != GL_UNSIGNED_BYTE || i < 0 || !a->data || (a->len != SIZE_MAX && off + 4 > a->len))
            return 0;
        const uint8_t *p = a->data + off;
        double k = normalize ? 255.0 : 1.0;
        out[0] = p[2] / k, out[1] = p[1] / k, out[2] = p[0] / k, out[3] = p[3] / k;
        return 4;
    }
    if (a->type == GL_FLOAT) {
        int n = a->size;
        if (n < 1 || n > 4 || i < 0 || !a->data)
            return 0;
        size_t off = (size_t)i * (a->stride ? (size_t)a->stride : (size_t)(4 * n));
        if (a->len != SIZE_MAX && off + (size_t)(4 * n) > a->len)
            return 0;
        float f[4];
        memcpy(f, a->data + off, (size_t)(4 * n));
        for (int j = 0; j < n; j++)
            out[j] = f[j];
        return n;
    }
    int n = a->size, ts = type_size(a->type);
    if (!ts || n < 1 || n > 4 || i < 0)
        return 0;
    size_t stride = a->stride ? (size_t)a->stride : (size_t)(n * ts);
    size_t off = (size_t)i * stride;
    if (!a->data || (a->len != SIZE_MAX && off + (size_t)(n * ts) > a->len))
        return 0;
    double k = type_norm(a->type);
    int norm = normalize && a->type != GL_FLOAT && a->type != GL_DOUBLE;
    for (int j = 0; j < n; j++) {
        double v = read_value(a->type, a->data + off + (size_t)j * ts);
        out[j] = norm ? v / k : v;
    }
    return n;
}

/* element i's attributes: the arrays where enabled, the current values elsewhere */
int array_raw(long i, rawv *r)
{
    double v[4], nn[4], cc[4];
    int k = read_array(&g->arr_vertex, i, 0, v);
    if (!k)
        return 0;
    r->pos[0] = v[0], r->pos[1] = k > 1 ? v[1] : 0.0, r->pos[2] = k > 2 ? v[2] : 0.0, r->pos[3] = k > 3 ? v[3] : 1.0;
    memcpy(r->normal, g->cur_normal, sizeof r->normal);
    memcpy(r->color, g->cur_color, sizeof r->color);
    if (g->arr_normal.enabled && read_array(&g->arr_normal, i, 1, nn))
        memcpy(r->normal, nn, sizeof r->normal);
    if (g->arr_color.enabled) {
        int kc = read_array(&g->arr_color, i, 1, cc);
        if (kc) {
            if (kc == 3)
                cc[3] = 1.0;
            memcpy(r->color, cc, sizeof r->color);
        }
    }
    r->fogc = g->cur_fogc;
    if (g->arr_fog.enabled) {
        double fc[4];
        if (read_array(&g->arr_fog, i, 0, fc))
            r->fogc = fc[0];
    }
    memcpy(r->tex, g->cur_tex, sizeof r->tex);
    for (int u = 0; u < 2; u++) {
        double t[4];
        int kt;
        if (g->arr_tex[u].enabled && (kt = read_array(&g->arr_tex[u], i, 0, t))) {
            r->tex[u][0] = t[0], r->tex[u][1] = kt > 1 ? t[1] : 0.0;
            r->tex[u][2] = kt > 2 ? t[2] : 0.0, r->tex[u][3] = kt > 3 ? t[3] : 1.0;
        }
    }
    r->key = g->cur_key, r->has_key = g->cur_key_set;
    if (g->arr_key.enabled) {
        double k[4];
        if (read_array(&g->arr_key, i, 0, k))
            r->key = k[0], r->has_key = 1;
    }
    return 1;
}

static int array_vertex(long i, vtx *out)
{
    rawv r;
    if (!array_raw(i, &r))
        return 0;
    make_vertex(r.pos, r.normal, r.color, (const double (*)[4])r.tex, r.fogc, out);
    out->key = r.key, out->has_key = (int8_t)r.has_key;
    if (g->psize_draw && g->arr_psize.enabled) {
        double k[4];
        if (read_array(&g->arr_psize, i, 0, k))
            out->psize = k[0], out->has_psize = 1;      /* (SPEC 4.9: draws from the arrays alone) */
    }
    return 1;
}

/* ------------------------------- window-filling rectangles drawn as clears (SPEC 4.8, D46) */

#define RECT_PAIRS 16

/* a triangle writes every sample it covers with its color as packed: no texture, lighting or fog
 * to change the color, no test, mask or coverage to leave a sample out, no logic op, a blend only
 * where it gives the source back (a source alpha of 255, rect_clear); and the viewport covers the
 * window (the draws' scissor registers are cut to it, a clear's are not). The model's
 * _rect_state_ok; the window alias while it is shown (C only) drops clears of the color. */
static int rect_state_ok(void)
{
    static int on = -1;                 /* PND_RECT_CLEAR=0: drawn as they are (a comparison) */
    if (on < 0)
        on = !(getenv("PND_RECT_CLEAR") && getenv("PND_RECT_CLEAR")[0] == '0');
    if (!on)
        return 0;
    const uint32_t off = CAPB(CAP_CULL_FACE) | CAPB(CAP_DEPTH_TEST) | CAPB(CAP_STENCIL_TEST) | CAPB(CAP_ALPHA_TEST)
                         | CAPB(CAP_FOG) | CAPB(CAP_LIGHTING) | CAPB(CAP_COLOR_LOGIC_OP)
                         | CAPB(CAP_SAMPLE_ALPHA_TO_COVERAGE) | CAPB(CAP_SAMPLE_COVERAGE)
                         | CAPB(CAP_TEX2D0) | CAPB(CAP_TEX2D1);
    if ((g->enabled & off) || USER_PLANES_ON() || g->ext_on || g->pstipple_on
        || g->poly_mode[0] != GL_FILL || g->poly_mode[1] != GL_FILL
        || !g->color_mask[0] || !g->color_mask[1] || !g->color_mask[2] || !g->color_mask[3])
        return 0;
    if (ON(CAP_BLEND) && (g->blend_eq != GL_FUNC_ADD || (g->blend_src != GL_ONE && g->blend_src != GL_SRC_ALPHA)
                          || (g->blend_dst != GL_ZERO && g->blend_dst != GL_ONE_MINUS_SRC_ALPHA)))
        return 0;
    if (g->fbo_alias && fbo_presenting())
        return 0;
    return g->viewport[0] <= 0 && g->viewport[1] <= 0 && g->viewport[0] + g->viewport[2] >= g->width
           && g->viewport[1] + g->viewport[3] >= g->height;
}

/* the window's corner within 1/16 px of a projected vertex (bit 0 right, bit 1 bottom), or -1 */
static int rect_corner(const double p[4])
{
    const double t = 1.0 / 16, w = g->width, h = g->height;
    int c = 0;
    if (p[0] >= -t && p[0] <= t)
        ;
    else if (p[0] >= w - t && p[0] <= w + t)
        c |= 1;
    else
        return -1;
    if (p[1] >= -t && p[1] <= t)
        ;
    else if (p[1] >= h - t && p[1] <= h + t)
        c |= 2;
    else
        return -1;
    return c;
}

/* a color channel's byte as the fast path packs it (gl_fast.c, color_word: binary32, rounded to
 * even), where the exact path's is to_u8: 0.3 is 76 there and 77 here */
static uint8_t rect_u8f(double c)
{
    float f = (float)c;
    if (f != f)
        return 0;
    f = f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
    return (uint8_t)nearbyintf(f * 255.0f);
}

/* n vertices of a draw (as draw_primitives takes them) as a clear of the color buffer when they
 * are pairs of triangles that each fill the window in one color (SPEC 4.8); 1 when they were.
 * fastc: the draw would take the fast path, whose color bytes the clear takes. The model's
 * _rect_clear. */
static int rect_clear(GLenum mode, vtx *const *v, size_t n, int fastc)
{
    vtx *t[2 * RECT_PAIRS][3];
    size_t nt = 0;
    if (mode == GL_TRIANGLES && n && n % 6 == 0 && n <= 6 * RECT_PAIRS) {
        for (size_t i = 0; i < n; i += 3, nt++)
            t[nt][0] = v[i], t[nt][1] = v[i + 1], t[nt][2] = v[i + 2];
    } else if (mode == GL_QUADS && n && n % 4 == 0 && n <= 4 * RECT_PAIRS) {
        for (size_t i = 0; i < n; i += 4, nt += 2) {
            t[nt][0] = v[i], t[nt][1] = v[i + 1], t[nt][2] = v[i + 2];
            t[nt + 1][0] = v[i], t[nt + 1][1] = v[i + 2], t[nt + 1][2] = v[i + 3];
        }
    } else if (n == 4 && (mode == GL_TRIANGLE_STRIP || mode == GL_TRIANGLE_FAN || mode == GL_POLYGON
                          || mode == GL_QUAD_STRIP)) {
        /* strip: a b c, b c d; quad strip: a b d, a d c; fan and polygon: a b c, a c d */
        static const uint8_t ix[3][2][3] = { { { 0, 1, 2 }, { 1, 2, 3 } }, { { 0, 1, 3 }, { 0, 3, 2 } },
                                             { { 0, 1, 2 }, { 0, 2, 3 } } };
        int k = mode == GL_TRIANGLE_STRIP ? 0 : mode == GL_QUAD_STRIP ? 1 : 2;
        for (int j = 0; j < 2; j++, nt++)
            for (int i = 0; i < 3; i++)
                t[nt][i] = v[ix[k][j][i]];
    } else
        return 0;
    if (!rect_state_ok())
        return 0;
    plane pl[6];
    clip_planes(pl);
    uint8_t color[4] = { 0, 0, 0, 0 };
    for (size_t k = 0; k < nt; k += 2) {
        double at[2][4][2];
        unsigned has[2] = { 0, 0 };
        uint8_t rgba[4];
        int first = 1;
        for (int j = 0; j < 2; j++) {
            vtx *const *tri = t[k + j];
            if (needs_clip(pl, tri))
                return 0;
            for (int i = 0; i < 3; i++) {
                double p[4];
                if (!project(tri[i], p))
                    return 0;
                int c = rect_corner(p);
                if (c < 0 || ((has[j] >> c) & 1))
                    return 0;
                has[j] |= 1u << c;
                at[j][c][0] = p[0], at[j][c][1] = p[1];
                uint8_t b[4];
                for (int q = 0; q < 4; q++)
                    b[q] = fastc ? rect_u8f(tri[i]->col[q]) : to_u8(tri[i]->col[q]);
                if (first)
                    memcpy(rgba, b, 4), first = 0;
                else if (memcmp(rgba, b, 4))
                    return 0;
            }
        }
        /* the corner each leaves out (a bit of 15 & ~has): opposite ones, 0 and 3 or 1 and 2 */
        unsigned m0 = 15u & ~has[0], m1 = 15u & ~has[1];
        if (!((m0 == 1 && m1 == 8) || (m0 == 8 && m1 == 1) || (m0 == 2 && m1 == 4) || (m0 == 4 && m1 == 2)))
            return 0;
        for (int c = 0; c < 4; c++)
            if (!(((m0 | m1) >> c) & 1) && (at[0][c][0] != at[1][c][0] || at[0][c][1] != at[1][c][1]))
                return 0;
        if (ON(CAP_BLEND) && rgba[3] != 255)
            return 0;
        memcpy(color, rgba, 4);
    }
    clear_now(GL_COLOR_BUFFER_BIT, color[0] | (color[1] << 8) | (color[2] << 16) | ((uint32_t)color[3] << 24));
    g->st.rect_clears++;
    return 1;
}

/* glDrawArrays (ip NULL) or glDrawElements: their vertices made the exact way, for rect_clear */
static int rect_clear_arrays(GLenum mode, long first, long count, const uint8_t *ip, size_t n, int ts)
{
    static vtx rv[6 * RECT_PAIRS];
    vtx *rp[6 * RECT_PAIRS];
    size_t m = ip ? n : (size_t)count;
    if (m < 4 || m > 6 * RECT_PAIRS || mode < GL_TRIANGLES || mode > GL_POLYGON || !rect_state_ok())
        return 0;
    for (size_t k = 0; k < m; k++) {
        long i = ip ? (long)(ts == 1 ? ip[k] : ts == 2 ? le16(ip + 2 * k) : le32(ip + 4 * k)) : first + (long)k;
        if (!array_vertex(i, &rv[k]))
            return 0;
        rp[k] = &rv[k];
    }
    return rect_clear(mode, rp, m, g->cfg.fast && fast_mode(mode, 0));
}

/* glEnd's vertices, wherever glBegin and the vertices put them (gl_state.c, glEnd), for rect_clear;
 * the vertices are gone when it says 1 */
int rect_clear_begin(void)
{
    static vtx rv[6 * RECT_PAIRS];
    vtx *rp[6 * RECT_PAIRS];
    GLenum mode = g->in_begin;
    int fast = g->cfg.fast && !g->begin_exact;
    size_t m = !fast ? g->begin_n : g->begin_f ? g->fbegin_n : g->rbegin_n;
    if (m < 4 || m > 6 * RECT_PAIRS || mode < GL_TRIANGLES || mode > GL_POLYGON || !rect_state_ok())
        return 0;
    for (size_t k = 0; k < m; k++) {
        if (!fast)
            rp[k] = &g->begin[k];
        else {
            double pos[4], normal[3], color[4], tex[2][4], fogc = g->cur_fogc;
            if (g->begin_f) {
                const fattr *f = &g->fbegin[k];
                for (int i = 0; i < 4; i++)
                    pos[i] = f->pos[i], color[i] = f->color[i], tex[0][i] = f->tex[0][i], tex[1][i] = f->tex[1][i];
                for (int i = 0; i < 3; i++)
                    normal[i] = f->normal[i];
            } else {
                const rawv *r = &g->rbegin[k];
                memcpy(pos, r->pos, sizeof pos), memcpy(normal, r->normal, sizeof normal);
                memcpy(color, r->color, sizeof color), memcpy(tex, r->tex, sizeof tex);
                fogc = r->fogc;
            }
            make_vertex(pos, normal, color, (const double (*)[4])tex, fogc, &rv[k]);
            rp[k] = &rv[k];
        }
    }
    if (!rect_clear(mode, rp, m, fast && fast_mode(mode, 1)))
        return 0;
    g->begin_n = g->fbegin_n = g->rbegin_n = 0;
    return 1;
}

static vtx *verts_buf;
static vtx **vptr_buf;
static size_t verts_cap;

static void verts_room(size_t n)
{
    if (n > verts_cap) {
        verts_cap = n + 1024;
        verts_buf = realloc(verts_buf, verts_cap * sizeof(vtx));
        vptr_buf = realloc(vptr_buf, verts_cap * sizeof(vtx *));
    }
}

/* ---- array draws compiled into a display list (0.5.25)
 * GL dereferences the arrays when such a draw is compiled (OpenGL 1.5, section 5.4): the list
 * holds glBegin, each element's values from the enabled arrays and its vertex, then glEnd, and
 * an attribute whose array is off takes the current value of the time the list runs. The driver
 * left these draws out of the list before, and drew nothing of them: shapes compiled so (spheres,
 * tubes) left a dozen programs black. The model records the same
 * calls (driver.py, _list_element). GL_COMPILE_AND_EXECUTE draws them as well. */
static int list_element(long i)
{
    double v[4], a[5];
    int k = read_array(&g->arr_vertex, i, 0, v);
    if (!k)
        return 0;
    for (int u = 0; u < 2; u++) {
        double t[4];
        int kt;
        if (!g->arr_tex[u].enabled || !(kt = read_array(&g->arr_tex[u], i, 0, t)))
            continue;
        a[0] = (double)(GL_TEXTURE0 + u), a[1] = t[0], a[2] = kt > 1 ? t[1] : 0.0;
        a[3] = kt > 2 ? t[2] : 0.0, a[4] = kt > 3 ? t[3] : 1.0;
        if (u == 1)
            list_record(L_MULTITEXCOORD, a, 5);
        else
            list_record(kt <= 2 ? L_TEXCOORD2 : kt == 3 ? L_TEXCOORD3 : L_TEXCOORD4, a + 1, kt <= 2 ? 2 : kt);
    }
    if (g->arr_color.enabled) {
        double c[4];
        int kc = read_array(&g->arr_color, i, 1, c);
        if (kc) {
            if (kc == 3)
                c[3] = 1.0;
            list_record(L_COLOR, c, 4);
        }
    }
    if (g->arr_fog.enabled) {
        double f[4];
        if (read_array(&g->arr_fog, i, 0, f))
            list_record(L_FOGCOORD, f, 1);
    }
    if (g->arr_normal.enabled) {
        double n[4];
        if (read_array(&g->arr_normal, i, 1, n))
            list_record(L_NORMAL, n, 3);
    }
    if (g->arr_key.enabled) {
        double kk[4];
        if (read_array(&g->arr_key, i, 0, kk))
            list_record(L_ORDER_KEY, kk, 1);
    }
    a[0] = v[0], a[1] = k > 1 ? v[1] : 0.0, a[2] = k > 2 ? v[2] : 0.0, a[3] = k > 3 ? v[3] : 1.0;
    list_record(L_VERTEX, a, 4);
    return 1;
}

static void list_begin(GLenum mode)
{
    double m = (double)mode;
    list_record(L_BEGIN, &m, 1);
}

static void list_end(void)
{
    list_record(L_END, NULL, 0);
}

/* An array draw compiled as itself: an L_ARRAYS record holds a copy of the elements it reads from
 * each enabled array (in their own types, packed) and, for glDrawElements, its indices less the
 * smallest; the list draws it through the arrays' path, the fast one where that takes it. Played
 * back as immediate calls, a list's spheres took several times as long, in a program that draws
 * 630 of them a frame. The model records the same (driver.py, _list_arrays). Taken apart into
 * immediate calls instead when an enabled array cannot give every element the draw reads (an
 * array's known length), or the indices are spread far wider than they are many. */
#define LIST_ARRS 7
typedef struct {
    uint32_t mode, count, nidx, pad;
    struct { uint32_t on, size, type, off, len; } a[LIST_ARRS];
} larr;

static array_ptr *list_arr(int k)
{
    return k == 0 ? &g->arr_vertex : k == 1 ? &g->arr_normal : k == 2 ? &g->arr_color
         : k == 3 ? &g->arr_tex[0] : k == 4 ? &g->arr_tex[1] : k == 5 ? &g->arr_fog : &g->arr_key;
}

/* elements lo .. lo + nv - 1 of the enabled arrays, drawn as glDrawArrays(mode, 0, nv) or, with
 * indices (each less lo), glDrawElements; 0 when the record cannot be made */
static int list_arrays(GLenum mode, long lo, long nv, const uint32_t *idx, size_t nidx)
{
    larr h;
    memset(&h, 0, sizeof h);
    h.mode = mode, h.count = (uint32_t)nv, h.nidx = (uint32_t)nidx;
    size_t es[LIST_ARRS], st[LIST_ARRS], bytes = sizeof h + 4 * nidx;
    if (lo < 0 || nv <= 0 || nv > (1L << 24))
        return 0;
    for (int k = 0; k < LIST_ARRS; k++) {
        const array_ptr *a = list_arr(k);
        int ts = type_size(a->type);
        es[k] = 0;
        if (!a->enabled)
            continue;
        if (!a->data || !ts || a->size < 1 || a->size > 4)
            return 0;
        es[k] = (size_t)(a->size * ts), st[k] = a->stride ? (size_t)a->stride : es[k];
        if (a->len != SIZE_MAX && (size_t)(lo + nv - 1) * st[k] + es[k] > a->len)
            return 0;
        bytes += (es[k] * (size_t)nv + 3) & ~(size_t)3;
    }
    uint8_t *b = malloc(bytes);
    if (!b)
        return 0;
    size_t off = sizeof h;
    if (nidx)
        memcpy(b + off, idx, 4 * nidx), off += 4 * nidx;
    for (int k = 0; k < LIST_ARRS; k++) {
        if (!es[k])
            continue;
        const array_ptr *a = list_arr(k);
        h.a[k].on = 1, h.a[k].size = (uint32_t)a->size, h.a[k].type = a->type;
        h.a[k].off = (uint32_t)off, h.a[k].len = (uint32_t)(es[k] * (size_t)nv);
        for (long j = 0; j < nv; j++)
            memcpy(b + off + (size_t)j * es[k], a->data + (size_t)(lo + j) * st[k], es[k]);
        off += (es[k] * (size_t)nv + 3) & ~(size_t)3;
    }
    memcpy(b, &h, sizeof h);
    list_record_blob(L_ARRAYS, b, bytes);
    free(b);
    return 1;
}

/* An L_ARRAYS record of arrays given as values (gl_list.c, list_compact): array k (the order of
 * list_arr: vertex, normal, color, texture coordinates of both units, fog, keys) with comps[k]
 * values a vertex, NULL when off; each kept as binary32 when all its values are binary32 exactly,
 * else as binary64, so the arrays' path reads back the very values. */
void list_arrays_values(GLenum mode, long nv, const double *const vals[7], const int comps[7])
{
    larr h;
    memset(&h, 0, sizeof h);
    h.mode = mode, h.count = (uint32_t)nv;
    size_t bytes = sizeof h, es[LIST_ARRS];
    int f32[LIST_ARRS];
    for (int k = 0; k < LIST_ARRS; k++) {
        es[k] = 0, f32[k] = 1;
        if (!vals[k])
            continue;
        size_t n = (size_t)nv * (size_t)comps[k];
        for (size_t i = 0; i < n && f32[k]; i++)
            f32[k] = (double)(float)vals[k][i] == vals[k][i];
        es[k] = (size_t)comps[k] * (f32[k] ? 4 : 8);
        bytes += (es[k] * (size_t)nv + 7) & ~(size_t)7;
    }
    uint8_t *b = malloc(bytes);
    if (!b)
        return;
    size_t off = sizeof h;
    for (int k = 0; k < LIST_ARRS; k++) {
        if (!vals[k])
            continue;
        h.a[k].on = 1, h.a[k].size = (uint32_t)comps[k], h.a[k].type = f32[k] ? GL_FLOAT : GL_DOUBLE;
        h.a[k].off = (uint32_t)off, h.a[k].len = (uint32_t)(es[k] * (size_t)nv);
        size_t n = (size_t)nv * (size_t)comps[k];
        for (size_t i = 0; i < n; i++) {
            if (f32[k]) {
                float v = (float)vals[k][i];
                memcpy(b + off + 4 * i, &v, 4);
            } else
                memcpy(b + off + 8 * i, &vals[k][i], 8);
        }
        off += (es[k] * (size_t)nv + 7) & ~(size_t)7;
    }
    memcpy(b, &h, sizeof h);
    list_record_blob(L_ARRAYS, b, bytes);
    free(b);
}

void list_arrays_run(const uint8_t *p, size_t bytes)
{
    larr h;
    if (bytes < sizeof h)
        return;
    memcpy(&h, p, sizeof h);
    array_ptr save[LIST_ARRS];
    for (int k = 0; k < LIST_ARRS; k++) {
        array_ptr *a = list_arr(k);
        save[k] = *a;
        a->enabled = h.a[k].on != 0;
        if (a->enabled)
            a->size = (int)h.a[k].size, a->type = h.a[k].type, a->stride = 0, a->data = p + h.a[k].off, a->len = h.a[k].len;
    }
    /* a list's draws take glPointSize's (SPEC 4.9: the record keeps no sizes) */
    int psize_on = g->arr_psize.enabled;
    g->arr_psize.enabled = 0;
    g->extent = SIZE_MAX;
    if (h.nidx)
        glDrawElements(h.mode, (GLsizei)h.nidx, GL_UNSIGNED_INT, p + sizeof h);
    else
        glDrawArrays(h.mode, 0, (GLsizei)h.count);
    g->arr_psize.enabled = psize_on;
    for (int k = 0; k < LIST_ARRS; k++)
        *list_arr(k) = save[k];
}

/* ---- window-space vertices from arrays, the short way (SPEC 4.7, 4.6) ---------------------------
 *
 * The exact path makes a whole vertex of each element (make_vertex: about 240 bytes, its doubles
 * filled one by one) and takes each triangle through emit_triangle and emit_screen_triangle. For
 * window-space vertices in the forms a program of that kind draws them (positions as floats, colors
 * as bytes in either order or as floats, texture coordinates as two floats or none, the texture
 * matrices the identity, no fog coordinate; filled polygons without the stipple, outside a list
 * being compiled) each element becomes what is packed of it, and each triangle its three corners,
 * into the ordered set or packed: the exact path's bytes to the bit, in a fraction of its time
 * (tools/ordtest.sh compares both with the model: PND_ORD_FAST=0 leaves every draw to the exact
 * path). Anything else, a texture coordinate that is not finite (the matrix's arithmetic then
 * matters), or a position outside the guard band whose triangles are cut at it (D47: a draw that has
 * one takes the exact path whole), takes the exact path. */
typedef struct {
    double p[4];                        /* window x, y (as packed), z, rhw: win_map */
    double s[2], t[2];                  /* texture coordinates of both units, before a padding's scale */
    float k;                            /* the key */
    uint8_t c[4], fog, ok;
} wvert;

static wvert *wv;
static wvert **wvp;
static size_t wv_cap;

static int win_arrays_ok(GLenum mode)
{
    static int on = -1;
    if (on < 0)
        on = !(getenv("PND_ORD_FAST") && getenv("PND_ORD_FAST")[0] == '0');
    const array_ptr *v = &g->arr_vertex, *c = &g->arr_color;
    if (!on || g->list_compiling || mode < GL_TRIANGLES || mode > GL_POLYGON || g->pstipple_on
        || g->poly_mode[0] != GL_FILL || g->poly_mode[1] != GL_FILL || (ON(CAP_FOG) && g->fog_src == GL_FOG_COORDINATE)
        || v->type != GL_FLOAT || v->size < 2 || v->size > 4 || !v->data)
        return 0;
    if (c->enabled && !(c->type == GL_UNSIGNED_BYTE && (c->size == 4 || c->size == GL_BGRA))
        && !(c->type == GL_FLOAT && (c->size == 3 || c->size == 4)))
        return 0;
    for (int u = 0; u < 2; u++) {
        if (u == 1 && !ON(CAP_TEX2D1))
            continue;                   /* (its coordinates are packed only with its texture) */
        const array_ptr *t = &g->arr_tex[u];
        const double *ct = g->cur_tex[u];
        if (!g->tex[u].ident[g->tex[u].n - 1] || !isfinite(ct[0]) || !isfinite(ct[1]) || !isfinite(ct[2])
            || !(ct[3] == 1.0 || ct[3] == 0.0) || (t->enabled && !(t->type == GL_FLOAT && t->size == 2)))
            return 0;
    }
    return 1;
}

/* element i, as array_raw and make_win_vertex make it; 0 where its position cannot be read, -1 for a
 * texture coordinate that is not finite or a position outside the guard band whose triangles are cut
 * at it (D47: the exact path cuts them) */
static int win_element(long i, wvert *o)
{
    const array_ptr *a = &g->arr_vertex;
    int n = a->size;
    size_t off = (size_t)i * (a->stride ? (size_t)a->stride : (size_t)(4 * n));
    if (i < 0 || (a->len != SIZE_MAX && off + (size_t)(4 * n) > a->len))
        return 0;
    float f[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    memcpy(f, a->data + off, (size_t)(4 * n));
    double w = f[3];
    int r = win_map(f[0], f[1], f[2], w, o->p);
    if (r == 2)
        return -1;
    o->ok = (uint8_t)r;
    /* the color */
    const array_ptr *c = &g->arr_color;
    int got = 0;
    if (c->enabled) {
        if (c->type == GL_UNSIGNED_BYTE) {
            /* a byte b is b / 255, which to_u8 gives back as b */
            size_t co = (size_t)i * (c->stride ? (size_t)c->stride : 4u);
            if (c->data && (c->len == SIZE_MAX || co + 4 <= c->len)) {
                const uint8_t *q = c->data + co;
                if (c->size == GL_BGRA)
                    o->c[0] = q[2], o->c[1] = q[1], o->c[2] = q[0], o->c[3] = q[3];
                else
                    memcpy(o->c, q, 4);
                got = 1;
            }
        } else {
            double cc[4];
            int kc = read_array(c, i, 1, cc);
            if (kc) {
                o->c[0] = to_u8(clamp01(cc[0])), o->c[1] = to_u8(clamp01(cc[1])), o->c[2] = to_u8(clamp01(cc[2]));
                o->c[3] = kc == 3 ? 255 : to_u8(clamp01(cc[3]));
                got = 1;
            }
        }
    }
    if (!got)
        for (int k = 0; k < 4; k++)
            o->c[k] = to_u8(clamp01(g->cur_color[k]));
    /* the texture coordinates */
    for (int u = 0; u < 2; u++) {
        const array_ptr *t = &g->arr_tex[u];
        o->s[u] = g->cur_tex[u][0], o->t[u] = g->cur_tex[u][1];
        if (t->enabled) {
            size_t to = (size_t)i * (t->stride ? (size_t)t->stride : 8u);
            if (t->data && (t->len == SIZE_MAX || to + 8 <= t->len)) {
                float st[2];
                memcpy(st, t->data + to, 8);
                if (!isfinite(st[0]) || !isfinite(st[1]))
                    return -1;
                o->s[u] = st[0], o->t[u] = st[1];
            }
        }
    }
    /* fog by the distance 1/rhw; the key */
    o->fog = ON(CAP_FOG) ? (uint8_t)fog_byte(fog_vertex((const double[4]){ 0.0, 0.0, -(1.0 / w), 1.0 }, 0.0)) : 255;
    double key = g->cur_key;
    int has = g->cur_key_set;
    if (g->arr_key.enabled) {
        double kk[4];
        if (read_array(&g->arr_key, i, 0, kk))
            key = kk[0], has = 1;
    }
    o->k = has ? (float)key : (float)w;
    return 1;
}

/* a triangle of window-space elements: into the ordered set, or packed (emit_screen_triangle's
 * bytes) */
static void win_triangle(const wvert *const t[3], const wvert *prov, int fmt)
{
    if (!(t[0]->ok && t[1]->ok && t[2]->ok))
        return;
    if (g->min_area > 0.0) {
        const double *a = t[0]->p, *b = t[1]->p, *c = t[2]->p;
        if (fabs((b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1])) < g->min_area)
            return;
    }
    const double *sc0 = g->unit_scale[0], *sc1 = g->unit_scale[1];
    if (g->ord_on) {
        oset *r = ord_reserve(1);
        for (int i = 0; i < 3; i++) {
            const wvert *v = t[i], *src = g->shade_flat ? prov : v;
            ocorner c, *o = &c;
            o->x = (float)v->p[0], o->y = (float)v->p[1], o->z = (float)v->p[2], o->w = (float)v->p[3], o->k = v->k;
            o->s0 = (float)(v->s[0] * sc0[0]), o->t0 = (float)(v->t[0] * sc0[1]);
            o->s1 = fmt == 1 ? (float)(v->s[1] * sc1[0]) : 0.0f, o->t1 = fmt == 1 ? (float)(v->t[1] * sc1[1]) : 0.0f;
            memcpy(o->c, src->c, 4);
            o->fog = v->fog;
            oset_put(r, i, o);
        }
        ord_commit(1);
        return;
    }
    batch_cap();
    for (int i = 0; i < 3; i++) {
        const wvert *v = t[i], *src = g->shade_flat ? prov : v;
        double st1[2] = { v->s[1] * sc1[0], v->t[1] * sc1[1] };
        pack_vertex(v->p[0], v->p[1], v->p[2], v->p[3], src->c, v->s[0] * sc0[0], v->t[0] * sc0[1],
                    fmt == 1 ? st1 : NULL, v->fog);
    }
    g->st.triangles_out++;
}

/* ---- the same in binary32 and integers, where the window needs no mapping (scale 1, no visible
 * area's offset, the window drawn into), the depth has one layer and the fog is off: each element
 * what the set keeps of it (x and y as packed, z clamped, rhw, key, texture coordinates, color, fog),
 * y as given (for a packing from the lower left), and whether it may be drawn; tested on the values'
 * bits (the A9's float compares wait for the flags, and binary64 costs it its conversions). The
 * same values as win_element, win_map and win_triangle, to the bit. */
typedef struct {
    ocorner o;
    float yo;
    uint16_t ok;
    uint8_t cur;                        /* bit u: unit u's coordinates the current ones */
    uint8_t pad_;
} fvert;

static fvert *fv;
static fvert **fvp;
static size_t fv_cap;
static int fv_direct;                   /* y as given (from the upper left) */
static uint8_t fv_cur_c[4];             /* the current color as bytes */
static float fv_ct[2][2];               /* the current texture coordinates */

static inline uint32_t u32_of(const void *p)
{
    uint32_t u;
    memcpy(&u, p, 4);
    return u;
}

static int win_fast_ok(void)
{
    return g->cfg.vp_scale[0] == 1.0 && g->cfg.vp_scale[1] == 1.0 && !g->sa[2] && !g->rt_tex && g->zl_lo == 0.0
           && g->zl_hi == 1.0 && !ON(CAP_FOG);
}

/* a draw's arrays as win_element_f reads them: each one's start, stride and last element that can be
 * read (-1 none, LONG_MAX: no length known), as read_array and win_element test them */
typedef struct {
    const uint8_t *v, *c, *t[2], *k;
    size_t vs, cs, ts[2], ks;
    long vmax, cmax, tmax[2], kmax;
    int vn, cmode;                      /* cmode: 0 the current color, 1 RGBA bytes, 2 BGRA bytes, 3 others (read_array) */
    int kset;                           /* the current key set (kcur), else the rhw */
    float kcur;
    double hgt;                         /* the surface's height (y from the lower left) */
} fvsrc;

static long arr_last(const uint8_t *data, size_t len, size_t stride, size_t size)
{
    if (!data)
        return -1;
    if (len == SIZE_MAX)
        return LONG_MAX;
    return len < size ? -1 : (long)((len - size) / stride);
}

static void fv_source(fvsrc *x)
{
    const array_ptr *a = &g->arr_vertex, *c = &g->arr_color, *k = &g->arr_key;
    x->vn = a->size, x->v = a->data, x->vs = a->stride ? (size_t)a->stride : (size_t)(4 * a->size);
    x->vmax = arr_last(a->data, a->len, x->vs, (size_t)(4 * a->size));
    x->cmode = !c->enabled ? 0 : c->type != GL_UNSIGNED_BYTE ? 3 : c->size == GL_BGRA ? 2 : 1;
    x->c = c->data, x->cs = c->stride ? (size_t)c->stride : 4u, x->cmax = arr_last(c->data, c->len, x->cs, 4);
    for (int u = 0; u < 2; u++) {
        const array_ptr *t = &g->arr_tex[u];
        x->t[u] = t->enabled ? t->data : NULL, x->ts[u] = t->stride ? (size_t)t->stride : 8u;
        x->tmax[u] = arr_last(x->t[u], t->len, x->ts[u], 8);
    }
    x->k = k->enabled ? k->data : NULL, x->ks = k->stride ? (size_t)k->stride : 4u;
    x->kmax = arr_last(x->k, k->len, x->ks, 4);
    x->kset = g->cur_key_set, x->kcur = (float)g->cur_key;
    x->hgt = g->height;
}

/* element i; 0 where its position cannot be read, -1 for a texture coordinate that is not finite.
 * Values copied as bits: x, w, z clamped to 0..1 (a negative zero 0), s, t, key. */
static inline __attribute__((always_inline)) int win_element_f(const fvsrc *x, long i, fvert *v)
{
    if (i < 0 || i > x->vmax)
        return 0;
    const uint8_t *q = x->v + (size_t)i * x->vs;
    uint32_t xb = u32_of(q), yb = u32_of(q + 4), zb = x->vn > 2 ? u32_of(q + 8) : 0, wb = x->vn > 3 ? u32_of(q + 12) : 0x3F800000u;
    uint32_t ax = xb & 0x7FFFFFFFu, ay = yb & 0x7FFFFFFFu;
    ocorner *o = &v->o;
    /* |x| < 8192 (so finite), y and z finite, 0 < rhw < 10^30 (f32(1e30) is the first binary32 not
     * below it), |y| on the surface < 8192 */
    int ok = ax < 0x46000000u && (yb & 0x7F800000u) != 0x7F800000u && (zb & 0x7F800000u) != 0x7F800000u
             && (int32_t)wb > 0 && wb < 0x7149F2CAu;
    float fy;
    memcpy(&fy, &yb, 4);
    if (fv_direct) {
        memcpy(&o->y, &yb, 4);
        ok = ok && ay < 0x46000000u;
        if (ok && !(ax < 0x45FFF800u && ay < 0x45FFF800u)) {   /* within a pixel of the band's edge */
            float fx;
            memcpy(&fx, &xb, 4);
            ok = labs(rne((double)fx * 256)) < (1L << 21) && labs(rne((double)fy * 256)) < (1L << 21);
        }
        /* outside the guard band, its triangles cut at it (win_map's 2: x, y, z finite, 0 < rhw <
         * 10^30, |x| and |y| < 2^127, rhw at least 2^-126): the exact path */
        if (!ok && ax < 0x7F000000u && ay < 0x7F000000u && (zb & 0x7F800000u) != 0x7F800000u
            && wb >= 0x00800000u && wb < 0x7149F2CAu)
            return -1;
    } else {
        double ysd = x->hgt - fy;
        o->y = (float)ysd;
        ok = ok && fabs(ysd) < 8192.0;
        if (ok && !(ax < 0x45FFF800u && fabs(ysd) < 8191.0)) {
            float fx;
            memcpy(&fx, &xb, 4);
            ok = labs(rne((double)fx * 256)) < (1L << 21) && labs(rne(ysd * 256)) < (1L << 21);
        }
        if (!ok && ax < 0x7F000000u && (yb & 0x7F800000u) != 0x7F800000u && fabs(ysd) < 0x1p127
            && (zb & 0x7F800000u) != 0x7F800000u && wb >= 0x00800000u && wb < 0x7149F2CAu)
            return -1;
    }
    v->ok = (uint16_t)ok;
    memcpy(&v->yo, &yb, 4);
    uint32_t zc = (zb & 0x80000000u) ? 0 : zb > 0x3F800000u ? 0x3F800000u : zb;
    memcpy(&o->x, &xb, 4), memcpy(&o->w, &wb, 4), memcpy(&o->z, &zc, 4);
    /* the color */
    uint32_t cw;
    if (x->cmode == 2 && i <= x->cmax) {
        cw = u32_of(x->c + (size_t)i * x->cs);
        cw = (cw & 0xFF00FF00u) | (cw >> 16 & 0xFFu) | (cw & 0xFFu) << 16;
    } else if (x->cmode == 1 && i <= x->cmax)
        cw = u32_of(x->c + (size_t)i * x->cs);
    else {
        double cc[4];
        int kc = x->cmode == 3 ? read_array(&g->arr_color, i, 1, cc) : 0;
        if (kc) {
            uint8_t b[4] = { to_u8(clamp01(cc[0])), to_u8(clamp01(cc[1])), to_u8(clamp01(cc[2])),
                             kc == 3 ? 255 : to_u8(clamp01(cc[3])) };
            memcpy(&cw, b, 4);
        } else
            memcpy(&cw, fv_cur_c, 4);
    }
    memcpy(o->c, &cw, 4);
    o->fog = 255;
    o->pad_[0] = o->pad_[1] = o->pad_[2] = 0;
    /* the texture coordinates (finite, else the exact path: the matrix's arithmetic would show) */
    uint8_t cur = 3;
    float *st[2] = { &o->s0, &o->s1 }, *tt[2] = { &o->t0, &o->t1 };
    for (int u = 0; u < 2; u++) {
        if (x->t[u] && i <= x->tmax[u]) {
            const uint8_t *tp = x->t[u] + (size_t)i * x->ts[u];
            uint32_t sb = u32_of(tp), tb = u32_of(tp + 4);
            if ((sb & 0x7F800000u) == 0x7F800000u || (tb & 0x7F800000u) == 0x7F800000u)
                return -1;
            memcpy(st[u], &sb, 4), memcpy(tt[u], &tb, 4);
            cur &= (uint8_t)~(1u << u);
        } else
            *st[u] = fv_ct[u][0], *tt[u] = fv_ct[u][1];
    }
    v->cur = cur;
    /* the key */
    if (x->k && i <= x->kmax)
        memcpy(&o->k, x->k + (size_t)i * x->ks, 4);
    else if (x->kset)
        o->k = x->kcur;
    else
        memcpy(&o->k, &wb, 4);
    return 1;
}

/* elements first .. first + count - 1 of the common draw, as win_element_f reads them: from the
 * upper left, positions of four floats, colors of four bytes (BGRA where bgra), the key not from an
 * array, and every element's position, color and (from arrays) coordinates inside their arrays, so
 * that nothing is tested but the values. The pointers step by the strides; -1 for a coordinate
 * that is not finite. */
static inline __attribute__((always_inline)) int win_read_body(const fvsrc *x, long first, long count, fvert *v,
                                                                const int bgra, const int has_t0, const int has_t1,
                                                                const int inter)
{
    /* (INTER: every array with the position's stride, as an interleaved array has them: one pointer,
     * the others at fixed offsets from it; the A9 has few registers) */
    const size_t vs = x->vs, cs = x->cs, ts = x->ts[0], qs = x->ts[1];
    const uint8_t *vp = x->v + (size_t)first * vs, *cp = x->c + (size_t)first * cs;
    const uint8_t *tp = has_t0 ? x->t[0] + (size_t)first * ts : NULL, *qp = has_t1 ? x->t[1] + (size_t)first * qs : NULL;
    const ptrdiff_t oc = inter ? cp - vp : 0, ot = inter && has_t0 ? tp - vp : 0, oq = inter && has_t1 ? qp - vp : 0;
    const uint32_t kset = (uint32_t)x->kset;
    uint32_t kcur, s1c, t1c, s0c, t0c;
    memcpy(&kcur, &x->kcur, 4), memcpy(&s1c, &fv_ct[1][0], 4), memcpy(&t1c, &fv_ct[1][1], 4);
    memcpy(&s0c, &fv_ct[0][0], 4), memcpy(&t0c, &fv_ct[0][1], 4);
    for (long n = 0; n < count; n++, v++, vp += vs) {
        if (inter)
            cp = vp + oc, tp = vp + ot, qp = vp + oq;
        uint32_t xb = u32_of(vp), yb = u32_of(vp + 4), zb = u32_of(vp + 8), wb = u32_of(vp + 12);
        uint32_t ax = xb & 0x7FFFFFFFu, ay = yb & 0x7FFFFFFFu;
        int ok = ax < 0x46000000u && ay < 0x46000000u && (zb & 0x7F800000u) != 0x7F800000u && (int32_t)wb > 0
                 && wb < 0x7149F2CAu;
        if (ok && !(ax < 0x45FFF800u && ay < 0x45FFF800u)) {     /* within a pixel of the band's edge */
            float fx, fy;
            memcpy(&fx, &xb, 4), memcpy(&fy, &yb, 4);
            ok = labs(rne((double)fx * 256)) < (1L << 21) && labs(rne((double)fy * 256)) < (1L << 21);
        }
        /* outside the guard band, its triangles cut at it (D47): the exact path, the draw whole */
        if (__builtin_expect(!ok, 0) && ax < 0x7F000000u && ay < 0x7F000000u && (zb & 0x7F800000u) != 0x7F800000u
            && wb >= 0x00800000u && wb < 0x7149F2CAu)
            return -1;
        uint32_t zc = (zb & 0x80000000u) ? 0 : zb > 0x3F800000u ? 0x3F800000u : zb, kb = kset ? kcur : wb;
        ocorner *o = &v->o;
        memcpy(&o->x, &xb, 4), memcpy(&o->y, &yb, 4), memcpy(&o->z, &zc, 4), memcpy(&o->w, &wb, 4), memcpy(&o->k, &kb, 4);
        memcpy(&v->yo, &yb, 4);
        uint32_t cw = u32_of(cp), cur = 3;
        if (!inter)
            cp += cs;
        if (bgra)
            cw = (cw & 0xFF00FF00u) | (cw >> 16 & 0xFFu) | (cw & 0xFFu) << 16;
        memcpy(o->c, &cw, 4);
        o->fog = 255, o->pad_[0] = o->pad_[1] = o->pad_[2] = 0;
        if (has_t0) {
            uint32_t st = u32_of(tp), tt = u32_of(tp + 4);
            if ((st & 0x7F800000u) == 0x7F800000u || (tt & 0x7F800000u) == 0x7F800000u)
                return -1;
            if (!inter)
                tp += ts;
            memcpy(&o->s0, &st, 4), memcpy(&o->t0, &tt, 4);
            cur = 2;
        } else
            memcpy(&o->s0, &s0c, 4), memcpy(&o->t0, &t0c, 4);
        if (has_t1) {
            uint32_t s1 = u32_of(qp), t1 = u32_of(qp + 4);
            if ((s1 & 0x7F800000u) == 0x7F800000u || (t1 & 0x7F800000u) == 0x7F800000u)
                return -1;
            if (!inter)
                qp += qs;
            memcpy(&o->s1, &s1, 4), memcpy(&o->t1, &t1, 4);
            cur &= 1;
        } else
            memcpy(&o->s1, &s1c, 4), memcpy(&o->t1, &t1c, 4);
        v->cur = (uint8_t)cur;
        v->ok = (uint16_t)ok;
    }
    return 1;
}

static int win_read_fast(const fvsrc *x, long first, long count, fvert *v, int bgra)
{
    int inter = x->cs == x->vs && (!x->t[0] || x->ts[0] == x->vs) && (!x->t[1] || x->ts[1] == x->vs);
    if (inter)
        switch ((bgra ? 4 : 0) | (x->t[0] ? 2 : 0) | (x->t[1] ? 1 : 0)) {
        case 0: return win_read_body(x, first, count, v, 0, 0, 0, 1);
        case 1: return win_read_body(x, first, count, v, 0, 0, 1, 1);
        case 2: return win_read_body(x, first, count, v, 0, 1, 0, 1);
        case 3: return win_read_body(x, first, count, v, 0, 1, 1, 1);
        case 4: return win_read_body(x, first, count, v, 1, 0, 0, 1);
        case 5: return win_read_body(x, first, count, v, 1, 0, 1, 1);
        case 6: return win_read_body(x, first, count, v, 1, 1, 0, 1);
        default: return win_read_body(x, first, count, v, 1, 1, 1, 1);
        }
    return win_read_body(x, first, count, v, bgra, x->t[0] != NULL, x->t[1] != NULL, 0);
}

/* the windows' cross product in binary64 (glCullMinAreaPND), as emit_screen_triangle has it */
static inline double fv_cross(const fvert *const t[3])
{
    double x[3], y[3];
    for (int i = 0; i < 3; i++)
        x[i] = t[i]->o.x, y[i] = fv_direct ? (double)t[i]->yo : (double)g->height - t[i]->yo;
    return fabs((x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]));
}

/* a packed vertex of an element (pack_vertex's bytes), the color of SRC, its own fog (D50) */
static inline __attribute__((always_inline)) void fv_pack(uint8_t *p, const fvert *v, const fvert *src, int fmt)
{
    const ocorner *o = &v->o;
    if (fv_direct)
        pack_vtx(p, &o->x, &o->y, &o->z, &o->w, src->o.c, o->fog, &o->s0, &o->t0, &o->s1, &o->t1, fmt);
    else {
        pack_vtx(p, &o->x, &o->x, &o->z, &o->w, src->o.c, o->fog, &o->s0, &o->t0, &o->s1, &o->t1, fmt);
        uint32_t y = (uint32_t)((int32_t)(256 * g->height) - (int32_t)px256(v->yo));
        memcpy(p + 4, &y, 4);
    }
}

static int win_arrays_f(GLenum mode, long first, long count, const uint8_t *ip, size_t n, int ts)
{
    fv_direct = g->win_origin == GL_UPPER_LEFT;
    fvsrc src;
    fv_source(&src);
    for (int k = 0; k < 4; k++)
        fv_cur_c[k] = to_u8(clamp01(g->cur_color[k]));
    for (int u = 0; u < 2; u++)
        fv_ct[u][0] = (float)g->cur_tex[u][0], fv_ct[u][1] = (float)g->cur_tex[u][1];
    size_t want = ip ? n : (size_t)count;
    if (want > fv_cap) {
        fv_cap = want + 1024;
        fv = realloc(fv, fv_cap * sizeof *fv);
        fvp = realloc(fvp, fv_cap * sizeof *fvp);
    }
    size_t nv = 0, nu = 0;
    /* the common draw's elements by win_read_fast, from first to last, all inside the arrays. Not an
     * indexed draw's (over the indices' range): in the port's select on the device that cost its
     * game thread on the other core more (0.3 ms of its renderer and 0.6 of its wait at the swap a
     * frame, over several runs) than it saved this thread (2 % of the core); its corners go through
     * win_element_f, a shared one once. */
    long last = first + count - 1;
    if (!ip && count > 0 && first >= 0 && fv_direct && src.vn == 4 && (src.cmode == 1 || src.cmode == 2) && !src.k
        && last <= src.vmax && last <= src.cmax && (!src.t[0] || last <= src.tmax[0]) && (!src.t[1] || last <= src.tmax[1])) {
        if (win_read_fast(&src, first, count, fv, src.cmode == 2) < 0)
            return 0;
        for (nv = 0; nv < (size_t)count; nv++)
            fvp[nv] = &fv[nv];
        nu = nv;
    } else if (!ip) {
        for (long i = first; i < first + count; i++) {
            int r = win_element_f(&src, i, &fv[nv]);
            if (r < 0)
                return 0;
            if (!r)
                break;
            fvp[nv] = &fv[nv];
            nv++;
        }
        nu = nv;
    } else {
        static int32_t *slot;
        static uint32_t *stamp, cur;
        if (!slot) {
            slot = malloc(65536 * sizeof *slot);
            stamp = calloc(65536, sizeof *stamp);
        }
        if (++cur == 0) {
            memset(stamp, 0, 65536 * sizeof *stamp);
            cur = 1;
        }
        for (size_t k = 0; k < n; k++) {
            uint32_t i = ts == 1 ? ip[k] : ts == 2 ? le16(ip + 2 * k) : le32(ip + 4 * k);
            int r;
            if (i < 65536) {
                if (stamp[i] != cur) {
                    stamp[i] = cur;
                    r = win_element_f(&src, i, &fv[nu]);
                    if (r < 0)
                        return 0;
                    slot[i] = r ? (int32_t)nu++ : -1;
                }
                if (slot[i] < 0)
                    continue;
                fvp[nv++] = &fv[slot[i]];
            } else if ((r = win_element_f(&src, i, &fv[nu])) != 0) {
                if (r < 0)
                    return 0;
                fvp[nv++] = &fv[nu++];
            }
        }
    }
    if (!nv)
        return 1;
    long m = (long)nv, k = 0;
    switch (mode) {
    case GL_TRIANGLES: k = (m - m % 3) / 3; break;
    case GL_TRIANGLE_STRIP: case GL_TRIANGLE_FAN: case GL_POLYGON: k = m > 2 ? m - 2 : 0; break;
    case GL_QUADS: k = 2 * (m / 4); break;
    case GL_QUAD_STRIP: k = m > 3 ? 2 * ((m - 2) / 2) : 0; break;
    }
    g->st.triangles_in += (uint64_t)k;
    int fmt;
    begin_batch_with(&fmt, 0);
    /* a render target's texture scales its coordinates to its padded size (bind_for_draw has the
     * scales): s x scale in binary64, rounded, as win_triangle has it */
    for (int u = 0; u < 2; u++) {
        const double *sc = g->unit_scale[u];
        if (sc[0] == 1.0 && sc[1] == 1.0)
            continue;
        float cs = (float)(g->cur_tex[u][0] * sc[0]), ct = (float)(g->cur_tex[u][1] * sc[1]);
        for (size_t e = 0; e < nu; e++) {
            ocorner *o = &fv[e].o;
            float *ps = u ? &o->s1 : &o->s0, *pt = u ? &o->t1 : &o->t0;
            if (fv[e].cur & (1u << u))
                *ps = cs, *pt = ct;
            else
                *ps = (float)(*ps * sc[0]), *pt = (float)(*pt * sc[1]);
        }
    }
    int flat = g->shade_flat, ord = g->ord_on;
    double area = g->min_area;
    size_t vs = fmt == 1 ? 40 : 32;
    oset *out = ord && k ? ord_reserve((size_t)k) : NULL;
    size_t kept = 0;
    fvert *const *v = fvp;
    /* a triangle (a, b, c) with the provoking vertex p: into the set, or packed */
#define FT(A, B, C, P) do { \
        const fvert *t_[3] = { (A), (B), (C) }, *p_ = (P); \
        if (!(t_[0]->ok & t_[1]->ok & t_[2]->ok) || (area > 0.0 && fv_cross(t_) < area)) \
            break; \
        if (ord) { \
            oset *o_ = &out[kept++]; \
            for (int i_ = 0; i_ < 3; i_++) { \
                const ocorner *c_ = &t_[i_]->o, *f_ = flat ? &p_->o : c_; \
                o_->x[i_] = c_->x, o_->y[i_] = c_->y, o_->z[i_] = c_->z, o_->w[i_] = c_->w; \
                o_->s0[i_] = c_->s0, o_->t0[i_] = c_->t0, o_->k[i_] = c_->k; \
                o_->s1[i_] = fmt == 1 ? c_->s1 : 0.0f, o_->t1[i_] = fmt == 1 ? c_->t1 : 0.0f; \
                memcpy(o_->c[i_], f_->c, 4); \
                o_->fog[i_] = c_->fog; \
            } \
            break; \
        } \
        if (g->pending_n >= (4u << 20)) \
            batch_cap(); \
        if (g->pending_n + 3 * vs > g->pending_cap) \
            pending_reserve(g->pending_n + 3 * vs); \
        uint8_t *q_ = g->pending + g->pending_n; \
        for (int i_ = 0; i_ < 3; i_++) \
            fv_pack(q_ + (size_t)i_ * vs, t_[i_], flat ? p_ : t_[i_], fmt); \
        g->pending_n += 3 * vs; \
        g->st.triangles_out++; \
    } while (0)
    switch (mode) {
    case GL_TRIANGLES:
        for (long i = 0; i < m - m % 3; i += 3)
            FT(v[i], v[i + 1], v[i + 2], v[i + 2]);
        break;
    case GL_TRIANGLE_STRIP:
        for (long i = 0; i < m - 2; i++) {
            if (i % 2 == 0)
                FT(v[i], v[i + 1], v[i + 2], v[i + 2]);
            else
                FT(v[i + 1], v[i], v[i + 2], v[i + 2]);
        }
        break;
    case GL_TRIANGLE_FAN:
        for (long i = 1; i < m - 1; i++)
            FT(v[0], v[i], v[i + 1], v[i + 1]);
        break;
    case GL_POLYGON:
        for (long i = 1; i < m - 1; i++)
            FT(v[i], v[i + 1], v[0], v[0]);
        break;
    case GL_QUADS:
        for (long i = 0; i < m - m % 4; i += 4) {
            FT(v[i], v[i + 1], v[i + 2], v[i + 3]);
            FT(v[i], v[i + 2], v[i + 3], v[i + 3]);
        }
        break;
    case GL_QUAD_STRIP:
        for (long i = 0; i < m - 3; i += 2) {
            FT(v[i], v[i + 1], v[i + 3], v[i + 3]);
            FT(v[i], v[i + 3], v[i + 2], v[i + 2]);
        }
        break;
    }
#undef FT
    if (out)
        ord_commit(kept);
    return 1;
}

/* glDrawArrays (ip NULL: elements first .. first + count - 1, up to the first that cannot be read)
 * or glDrawElements (n indices of ts bytes, those that cannot be read left out) of window-space
 * vertices the short way; 0 when the draw takes the exact path */
static int win_arrays(GLenum mode, long first, long count, const uint8_t *ip, size_t n, int ts)
{
    if (!win_arrays_ok(mode))
        return 0;
    if (win_fast_ok())
        return win_arrays_f(mode, first, count, ip, n, ts);
    size_t want = ip ? n : (size_t)count;
    if (want > wv_cap) {
        wv_cap = want + 1024;
        wv = realloc(wv, wv_cap * sizeof *wv);
        wvp = realloc(wvp, wv_cap * sizeof *wvp);
    }
    size_t nv = 0;
    if (!ip) {
        for (long i = first; i < first + count; i++) {
            int r = win_element(i, &wv[nv]);
            if (r < 0)
                return 0;
            if (!r)
                break;
            wvp[nv] = &wv[nv];
            nv++;
        }
    } else {
        static int32_t *slot;
        static uint32_t *stamp, cur;
        if (!slot) {
            slot = malloc(65536 * sizeof *slot);
            stamp = calloc(65536, sizeof *stamp);
        }
        if (++cur == 0) {
            memset(stamp, 0, 65536 * sizeof *stamp);
            cur = 1;
        }
        size_t nu = 0;
        for (size_t k = 0; k < n; k++) {
            uint32_t i = ts == 1 ? ip[k] : ts == 2 ? le16(ip + 2 * k) : le32(ip + 4 * k);
            int r;
            if (i < 65536) {
                if (stamp[i] != cur) {
                    stamp[i] = cur;
                    r = win_element(i, &wv[nu]);
                    if (r < 0)
                        return 0;
                    slot[i] = r ? (int32_t)nu++ : -1;
                }
                if (slot[i] < 0)
                    continue;
                wvp[nv++] = &wv[slot[i]];
            } else if ((r = win_element(i, &wv[nu])) != 0) {
                if (r < 0)
                    return 0;
                wvp[nv++] = &wv[nu++];
            }
        }
    }
    if (!nv)
        return 1;
    /* the triangles, as draw_primitives lists them (provoking vertex last) */
    long m = (long)nv, k = 0;
    switch (mode) {
    case GL_TRIANGLES: k = (m - m % 3) / 3; break;
    case GL_TRIANGLE_STRIP: case GL_TRIANGLE_FAN: case GL_POLYGON: k = m > 2 ? m - 2 : 0; break;
    case GL_QUADS: k = 2 * (m / 4); break;
    case GL_QUAD_STRIP: k = m > 3 ? 2 * ((m - 2) / 2) : 0; break;
    }
    g->st.triangles_in += (uint64_t)k;
    int fmt;
    begin_batch_with(&fmt, 0);
    wvert *const *v = wvp;
#define WT(a, b, c, p) do { const wvert *t_[3] = { (a), (b), (c) }; win_triangle(t_, (p), fmt); } while (0)
    switch (mode) {
    case GL_TRIANGLES:
        for (long i = 0; i < m - m % 3; i += 3)
            WT(v[i], v[i + 1], v[i + 2], v[i + 2]);
        break;
    case GL_TRIANGLE_STRIP:
        for (long i = 0; i < m - 2; i++) {
            if (i % 2 == 0)
                WT(v[i], v[i + 1], v[i + 2], v[i + 2]);
            else
                WT(v[i + 1], v[i], v[i + 2], v[i + 2]);
        }
        break;
    case GL_TRIANGLE_FAN:
        for (long i = 1; i < m - 1; i++)
            WT(v[0], v[i], v[i + 1], v[i + 1]);
        break;
    case GL_POLYGON:
        for (long i = 1; i < m - 1; i++)
            WT(v[i], v[i + 1], v[0], v[0]);
        break;
    case GL_QUADS:
        for (long i = 0; i < m - m % 4; i += 4) {
            WT(v[i], v[i + 1], v[i + 2], v[i + 3]);
            WT(v[i], v[i + 2], v[i + 3], v[i + 3]);
        }
        break;
    case GL_QUAD_STRIP:
        for (long i = 0; i < m - 3; i += 2) {
            WT(v[i], v[i + 1], v[i + 3], v[i + 3]);
            WT(v[i], v[i + 3], v[i + 2], v[i + 2]);
        }
        break;
    }
#undef WT
    return 1;
}

void glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    if (!g->arr_vertex.enabled || count <= 0)
        return;
    if (g->list_compiling) {
        if (!list_arrays(mode, first, count, NULL, 0)) {
            list_begin(mode);
            for (long i = first; i < (long)first + count; i++)
                if (!list_element(i))
                    break;
            list_end();
        }
        if (!g->list_execute)
            return;
    }
    if (rect_clear_arrays(mode, first, count, NULL, 0, 0))
        return;
    if (g->win_on && win_arrays(mode, first, count, NULL, 0, 0))
        return;
    if (fast_mode(mode, 0)) {
        fast_draw_arrays(mode, first, count);
        return;
    }
    verts_room((size_t)count);
    size_t n = 0;
    g->psize_draw = 1;
    for (long i = first; i < (long)first + count; i++) {
        if (!array_vertex(i, &verts_buf[n]))
            break;
        vptr_buf[n] = &verts_buf[n];
        n++;
    }
    g->psize_draw = 0;
    draw_primitives(mode, vptr_buf, n);
}

void glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
    size_t ext = take_extent();
    int ts = type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : type == GL_UNSIGNED_INT ? 4 : 0;
    if (!g->arr_vertex.enabled || !indices || !ts || count <= 0)
        return;
    size_t n = (size_t)count;
    if (ext != SIZE_MAX && ext / ts < n)
        n = ext / ts;
    if (g->list_compiling) {
        const uint8_t *lp = indices;
        uint32_t lo = UINT32_MAX, hi = 0, *ri = malloc(4 * n + 4);
        for (size_t k = 0; k < n; k++) {
            uint32_t i = ts == 1 ? lp[k] : ts == 2 ? le16(lp + 2 * k) : le32(lp + 4 * k);
            lo = i < lo ? i : lo, hi = i > hi ? i : hi;
        }
        int done = 0;
        if (ri && n && (uint64_t)hi - lo < 4 * (uint64_t)n + 4096) {
            for (size_t k = 0; k < n; k++)
                ri[k] = (ts == 1 ? lp[k] : ts == 2 ? le16(lp + 2 * k) : le32(lp + 4 * k)) - lo;
            done = list_arrays(mode, (long)lo, (long)hi - (long)lo + 1, ri, n);
        }
        free(ri);
        if (!done) {
            list_begin(mode);
            for (size_t k = 0; k < n; k++)
                list_element(ts == 1 ? lp[k] : ts == 2 ? le16(lp + 2 * k) : le32(lp + 4 * k));
            list_end();
        }
        if (!g->list_execute)
            return;
    }
    if (rect_clear_arrays(mode, 0, 0, indices, n, ts))
        return;
    if (g->win_on && win_arrays(mode, 0, 0, indices, n, ts))
        return;
    if (fast_mode(mode, 0)) {
        fast_draw_elements(mode, indices, n, ts);
        return;
    }
    /* each index once (the model's cache): a slot per index below 65536 */
    static int32_t *slot;
    static uint32_t *stamp, cur;
    if (!slot) {
        slot = malloc(65536 * sizeof *slot);
        stamp = calloc(65536, sizeof *stamp);
    }
    if (++cur == 0) {
        memset(stamp, 0, 65536 * sizeof *stamp);
        cur = 1;
    }
    verts_room(n);
    size_t nv = 0, nu = 0;
    const uint8_t *ip = indices;
    g->psize_draw = 1;
    for (size_t k = 0; k < n; k++) {
        uint32_t i = ts == 1 ? ip[k] : ts == 2 ? le16(ip + 2 * k) : le32(ip + 4 * k);
        if (i < 65536) {
            if (stamp[i] != cur) {
                stamp[i] = cur;
                slot[i] = array_vertex(i, &verts_buf[nu]) ? (int32_t)nu++ : -1;
            }
            if (slot[i] < 0)
                continue;
            vptr_buf[nv++] = &verts_buf[slot[i]];
        } else if (array_vertex(i, &verts_buf[nu])) {
            vptr_buf[nv++] = &verts_buf[nu++];
        }
    }
    g->psize_draw = 0;
    draw_primitives(mode, vptr_buf, nv);
}

void glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const GLvoid *indices)
{
    (void)start, (void)end;
    glDrawElements(mode, count, type, indices);
}

void glArrayElement(GLint i)
{
    if (g->list_compiling) {
        list_element(i);
        if (!g->list_execute)
            return;
    }
    if (!g->in_begin_active)
        return;
    if (g->begin_f) {
        rawv r;
        if (array_raw(i, &r)) {
            if (g->fbegin_n == g->fbegin_cap) {
                g->fbegin_cap = g->fbegin_cap ? 2 * g->fbegin_cap : 256;
                g->fbegin = realloc(g->fbegin, g->fbegin_cap * sizeof(fattr));
            }
            raw_to_f(&r, &g->fbegin[g->fbegin_n++]);
        }
        return;
    }
    if (g->cfg.fast && !g->begin_exact) {
        if (g->rbegin_n == g->rbegin_cap) {
            g->rbegin_cap = g->rbegin_cap ? 2 * g->rbegin_cap : 256;
            g->rbegin = realloc(g->rbegin, g->rbegin_cap * sizeof(rawv));
        }
        if (array_raw(i, &g->rbegin[g->rbegin_n]))
            g->rbegin_n++;
        return;
    }
    vtx v;
    if (!array_vertex(i, &v))
        return;
    if (g->begin_n == g->begin_cap) {
        g->begin_cap = g->begin_cap ? 2 * g->begin_cap : 256;
        g->begin = realloc(g->begin, g->begin_cap * sizeof(vtx));
    }
    g->begin[g->begin_n++] = v;
}

void glLockArraysEXT(GLint first, GLsizei count) { (void)first, (void)count; }
void glUnlockArraysEXT(void) {}
