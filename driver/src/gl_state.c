/* gl_state.c - Context, registers, enables, matrices, lighting, fog and the
 * other GL state (model/pinedra/gl/driver.py, the parts before "immediate mode"). */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gl_int.h"

glctx *g;

static const double DEG2RAD = M_PI / 180.0;   /* CPython's math.radians */

/* ------------------------------------------------------------ helpers */

static uint32_t rgba_pack(const double c[4])
{
    return to_u8(c[0]) | (to_u8(c[1]) << 8) | (to_u8(c[2]) << 16) | ((uint32_t)to_u8(c[3]) << 24);
}

static uint32_t f32_bits(double x)
{
    float f = (float)x;
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static void m_identity(mat4 *m)
{
    memset(m, 0, sizeof *m);
    m->m[0] = m->m[5] = m->m[10] = m->m[15] = 1.0;
}

/* a * b, column-major (element (r, c) at [c * 4 + r]); sums in the model's order */
static void m_mul(const mat4 *a, const double b[16], mat4 *out)
{
    mat4 o;
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++) {
            double s = 0.0;
            for (int k = 0; k < 4; k++)
                s += a->m[k * 4 + r] * b[c * 4 + k];
            o.m[c * 4 + r] = s;
        }
    *out = o;
}

static void v3_normalize(const double v[3], double out[3])
{
    double n = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (n == 0.0) {
        out[0] = out[1] = out[2] = 0.0;
        return;
    }
    out[0] = v[0] / n, out[1] = v[1] / n, out[2] = v[2] / n;
}

/* ----------------------------------------------------------- registers */

void set_reg(int idx, uint32_t value)
{
    if ((g->shadow_valid >> idx & 1) && g->shadow[idx] == value)
        return;
    flush_draw();
    g->shadow[idx] = value;
    g->shadow_valid |= 1u << idx;
    g->ord_dirty = 1;                   /* (an ordered set's next triangle takes the state anew) */
    uint32_t w[2] = { (OP_SET_REG << 24) | (uint32_t)idx, value };
    cmd_simple(w, 2);
    g->st.state_packets++;
    g->snap_dirty = 1;
}

/* the model's lookup tables; -1 where it would raise KeyError */
static int blend_factor(GLenum f)
{
    switch (f) {
    case GL_ZERO: return 0;
    case GL_ONE: return 1;
    case GL_SRC_COLOR: return 2;
    case GL_ONE_MINUS_SRC_COLOR: return 3;
    case GL_DST_COLOR: return 4;
    case GL_ONE_MINUS_DST_COLOR: return 5;
    case GL_SRC_ALPHA: return 6;
    case GL_ONE_MINUS_SRC_ALPHA: return 7;
    case GL_DST_ALPHA: return 8;
    case GL_ONE_MINUS_DST_ALPHA: return 9;
    case GL_SRC_ALPHA_SATURATE: return 10;
    case GL_CONSTANT_COLOR: return 11;
    case GL_ONE_MINUS_CONSTANT_COLOR: return 12;
    case GL_CONSTANT_ALPHA: return 13;
    case GL_ONE_MINUS_CONSTANT_ALPHA: return 14;
    }
    return -1;
}

static int blend_eq(GLenum e)
{
    return e == GL_FUNC_ADD ? 0 : e == GL_FUNC_SUBTRACT ? 1 : e == GL_FUNC_REVERSE_SUBTRACT ? 2 : -1;
}

static int stencil_op(GLenum o)
{
    switch (o) {
    case GL_KEEP: return 0;
    case GL_ZERO: return 1;
    case GL_REPLACE: return 2;
    case GL_INCR: return 3;
    case GL_DECR: return 4;
    case GL_INVERT: return 5;
    case GL_INCR_WRAP: return 6;
    case GL_DECR_WRAP: return 7;
    }
    return -1;
}

static void sync_cull(void)
{
    int mode = 0;
    if (ON(CAP_CULL_FACE)) {
        mode = g->cull_face == GL_BACK ? 1 : g->cull_face == GL_FRONT ? 2 : g->cull_face == GL_FRONT_AND_BACK ? 3 : -1;
        if (mode < 0)
            return;
    }
    /* a render target is drawn with y up (rt_set): a triangle's winding on it is the other one */
    set_reg(R_CULL, mode | ((g->front_face == GL_CW) != (g->rt_tex != 0) ? 4 : 0));
}

/* GL culls polygons only (OpenGL 1.5, section 3.5.1): the quad a line or a point is drawn as must
 * get through the CULL register (SPEC §9.3.2). 1 when a quad of GL winding GL_CCW (1:
 * counter-clockwise, as y goes up) would be discarded and the other winding would not, so that the
 * caller mirrors it; with both faces culled no winding helps (0.5.25, D31: a line's quad is always
 * counter-clockwise, and two programs culling back faces with glFrontFace(GL_CW)
 * lost every line). */
int quad_cull_flip(int gl_ccw)
{
    if (!ON(CAP_CULL_FACE))
        return 0;
    int mode = g->cull_face == GL_BACK ? 1 : g->cull_face == GL_FRONT ? 2 : 0;
    if (!mode)
        return 0;
    int cw = (g->front_face == GL_CW) != (g->rt_tex != 0);
    int front = gl_ccw != cw;
    return mode == 1 ? !front : front;
}

static void sync_depth(void)
{
    int64_t v = ON(CAP_DEPTH_TEST) | (((int64_t)g->depth_func - GL_NEVER) * 2) | ((g->depth_mask ? 1 : 0) << 4);
    set_reg(R_DEPTH, (uint32_t)v);
}

/* GL's stencil test is ref OP stencil, the GPU's stencil OP ref (SPEC 9.10.3, D22): the operands
 * swap, so do the order functions (GL_NEVER .. GL_ALWAYS -> the GPU's codes) */
static const int stencil_func_code[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };

static void sync_stencil(void)
{
    int f = (int)(g->st_func - GL_NEVER);
    int64_t v = ON(CAP_STENCIL_TEST) | ((int64_t)stencil_func_code[f & 7] * 2) | ((g->st_ref & 0xFF) << 8)
              | ((int64_t)(g->st_cmask & 0xFF) << 16) | ((int64_t)(g->st_wmask & 0xFF) << 24);
    set_reg(R_STENCIL_FUNC, (uint32_t)v);
    int a = stencil_op(g->st_sfail), b = stencil_op(g->st_dpfail), c = stencil_op(g->st_dppass);
    if (a < 0 || b < 0 || c < 0)
        return;
    set_reg(R_STENCIL_OP, a | (b << 3) | (c << 6));
}

static void sync_alpha(void)
{
    int64_t v = ON(CAP_ALPHA_TEST) | (((int64_t)g->alpha_func - GL_NEVER) * 2) | (to_u8(g->alpha_ref) << 8);
    set_reg(R_ALPHA_TEST, (uint32_t)v);
}

void sync_alpha_test(void)
{
    sync_alpha();
}

/* A factor as the window without alpha takes it (PND_ALPHA_BITS=0, SPEC D51): its destination alpha
 * is 1, so GL_DST_ALPHA blends as GL_ONE, GL_ONE_MINUS_DST_ALPHA as GL_ZERO, and GL_SRC_ALPHA_SATURATE
 * (min(As, 1 - Ad) for the color) as GL_ZERO; the alpha it writes is no one's. A render target the
 * program bound has its alpha. A program for a 16-bit screen (Super Geometry Dust from the
 * OpenPandora, whose particles blend by destination alpha over a background that has none) would
 * otherwise read the alpha the core keeps. */
static GLenum win_factor(GLenum f)
{
    if (!g->cfg.no_alpha || g->fbo_bound)
        return f;
    return f == GL_DST_ALPHA ? GL_ONE : f == GL_ONE_MINUS_DST_ALPHA || f == GL_SRC_ALPHA_SATURATE ? GL_ZERO : f;
}

static void sync_blend(void)
{
    int s = blend_factor(win_factor(g->blend_src)), d = blend_factor(win_factor(g->blend_dst)), e = blend_eq(g->blend_eq);
    if (s < 0 || d < 0 || e < 0)
        return;
    set_reg(R_BLEND, ON(CAP_BLEND) | (s << 1) | (d << 5) | (e << 9));
    set_reg(R_BLEND_COLOR, rgba_pack(g->blend_color));
}

static void sync_logic(void)
{
    set_reg(R_LOGIC_OP, (uint32_t)(ON(CAP_COLOR_LOGIC_OP) | (((int64_t)g->logic_op - GL_CLEAR) * 2)));
}

static void sync_color_mask(void)
{
    uint32_t m = 0;
    for (int i = 0; i < 4; i++)
        if (g->color_mask[i])
            m |= 1u << i;
    set_reg(R_COLOR_MASK, m);
}

static int imax(int a, int b) { return a > b ? a : b; }
static int imin(int a, int b) { return a < b ? a : b; }

static void set4(double *d, double a, double b, double c, double e)
{
    d[0] = a, d[1] = b, d[2] = c, d[3] = e;
}

/* A CRT's visible area (cfg.safe, PND_SAFE: Pinedra Collection's "CRT visible area", percent), so that
 * a 15 kHz TV's overscan hides none of the picture (a HUD at the edge), for 640 x 480, the analog
 * output's size (include/pinedra_area.h). A program whose window is 640 x 480 reduced (its start
 * script passes it) gets a 640 x 480 framebuffer, its window unscaled in the middle: its text and
 * 2D art stay pixel for pixel. A 640 x 480 window is drawn reduced in its framebuffer's middle
 * (vp_scale), the fallback; any other size is the whole screen. Either
 * way the viewport and the scissor are mapped as a replay's vp_scale maps them, plus the offset;
 * the scissor never leaves the window's rectangle, so draws and clears stay inside; the program's
 * queries see its own values (vp_user, sc_user) and its pixel reads its window's pixels
 * (read_frame). The borders are made black once for each layout (safe_borders): a frame's tiles
 * start black or load the framebuffer.
 *
 * Half the lines (cfg.half_lines, PND_240P), for the same CRT: whatever would get a 640 x 480
 * framebuffer by the above gets one of 640 x 240, its window's rectangle half as tall in it. The
 * core's 15 kHz output shows a framebuffer no taller than a field without interlace (doc/CORE.md
 * section 7: 240p, every line in every refresh, nothing flickers), and the core draws half the
 * pixels. The program knows nothing of it: its viewport and scissor are mapped with half the
 * scale in y by the same code, its queries and pixel reads answer in its own lines. What is
 * lost is every second line of detail: a texture drawn one to one keeps every second row
 * (nearest) or the mean of two (linear).
 *
 * A window on end (0.5.76): taller than it is wide and at most 480 lines, such as a vertical arcade
 * game turned for a screen that stands as a television does (hust's Ikaruga with Rotate: 360 x 480).
 * It gets a 4:3 framebuffer of its own height, itself unscaled in the middle and black at the
 * sides. An analog screen has no scaler and spreads every line over its whole width: a 360 x 480
 * framebuffer came out 16/9 too wide there, where HDMI's scaler kept its shape; the 4:3 one has its
 * shape on both, and at 480 lines it takes the analog output's 640 x 480 (with PND_240P 640 x 240,
 * by the rule above, which a 15 kHz screen shows). PND_PORTRAIT=0: the window is the framebuffer,
 * as before. A taller window (480 x 640) stays as it is: no analog mode has its lines. */

/* whether a window on end gets a 4:3 framebuffer (PND_PORTRAIT, on unless 0) */
static int portrait_frame(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("PND_PORTRAIT");
        on = !(e && e[0] == '0');
    }
    return on;
}

/* the framebuffer for a program window of w x h (fw, fh) and the window's rectangle in it (x, y
 * from the top, w, h; r[2] 0: the window is the framebuffer) */
static void area_layout(int w, int h, int *fw, int *fh, int r[4])
{
    int p = g->cfg.safe;
    *fw = w, *fh = h;
    r[2] = 0;
    if (pnd_area_reduced(w, h, p))
        *fw = PND_AREA_W, *fh = PND_AREA_H, r[2] = w, r[3] = h;
    else if (pnd_area_on(p) && w == PND_AREA_W && h == PND_AREA_H)
        r[2] = pnd_area_len(w, p), r[3] = pnd_area_len(h, p);
    else if (h > w && h <= PND_AREA_H && portrait_frame())
        *fw = (h * 4 / 3 + 1) & ~1, *fh = h, r[2] = w, r[3] = h;
    if (g->cfg.half_lines && *fw == PND_AREA_W && *fh == PND_AREA_H) {
        if (!r[2])
            r[2] = w, r[3] = h;         /* the whole window, as a rectangle to be mapped */
        *fh /= 2, r[3] /= 2;
    }
    r[0] = r[2] ? (*fw - r[2]) / 2 : 0, r[1] = r[2] ? (*fh - r[3]) / 2 : 0;
}

/* the viewport and the scissor from the program's values (glViewport, glScissor) */
static void map_viewport(void)
{
    double sx = g->cfg.vp_scale[0], sy = g->cfg.vp_scale[1], ox = 0.0, oy = 0.0;
    if (g->sa[2])
        ox = g->sa[0], oy = g->height - g->sa[1] - g->sa[3];
    set4(g->viewport, ox + g->vp_user[0] * sx, oy + g->vp_user[1] * sy, g->vp_user[2] * sx, g->vp_user[3] * sy);
}

static void map_scissor(void)
{
    double sx = g->cfg.vp_scale[0], sy = g->cfg.vp_scale[1], ox = 0.0, oy = 0.0;
    if (g->sa[2])
        ox = g->sa[0], oy = g->height - g->sa[1] - g->sa[3];
    g->scissor[0] = (int)rne(ox + g->sc_user[0] * sx), g->scissor[1] = (int)rne(oy + g->sc_user[1] * sy);
    g->scissor[2] = (int)rne(g->sc_user[2] * sx), g->scissor[3] = (int)rne(g->sc_user[3] * sy);
}

/* a new window rectangle: the scale (1 for a screen's reduced size; without an area 1 too, as a
 * context of the platform layer has no other), the viewport and the scissor with it */
static void area_scale(void)
{
    if (g->sa[2])
        g->cfg.vp_scale[0] = (double)g->sa[2] / g->win_w, g->cfg.vp_scale[1] = (double)g->sa[3] / g->win_h;
    else
        g->cfg.vp_scale[0] = g->cfg.vp_scale[1] = 1.0;
    map_viewport();
    map_scissor();
}

/* the framebuffers black outside the window's rectangle, once the frames before are written */
static void safe_borders(void)
{
    if (!g->sa[2] || dev_emulated(g->dev))
        return;
    dev_fence_wait(g->dev, g->fence_value);
    int x0 = g->sa[0], x1 = g->sa[0] + g->sa[2], y0 = g->sa[1], y1 = g->sa[1] + g->sa[3];
    for (unsigned n = 0; n < (unsigned)g->cfg.framebuffers; n++)
        for (int y = 0; y < g->height; y++) {
            volatile uint32_t *row = dev_ptr(g->dev, pnd_fb(n) + (uint32_t)y * g->fb_stride);
            int inside = y >= y0 && y < y1;
            for (int x = 0; x < g->width; x++)
                if (!inside || x < x0 || x >= x1)
                    row[x] = 0;
                else
                    x = x1 - 1;
        }
}

static void sync_scissor(void)
{
    int x0, y0, x1, y1;
    if (ON(CAP_SCISSOR_TEST)) {
        int x = g->scissor[0], y = g->scissor[1], w = g->scissor[2], h = g->scissor[3];
        x0 = imax(0, x), x1 = imin(g->width, x + w);
        if (g->rt_tex)                  /* a render target: y up, as its rows are */
            y0 = imax(0, y), y1 = imin(g->height, y + h);
        else
            y0 = imax(0, g->height - (y + h)), y1 = imin(g->height, g->height - y);
    } else
        x0 = 0, y0 = 0, x1 = g->width, y1 = g->height;
    if (g->sa[2]) {
        x0 = imax(x0, g->sa[0]), x1 = imin(x1, g->sa[0] + g->sa[2]);
        y0 = imax(y0, g->sa[1]), y1 = imin(y1, g->sa[1] + g->sa[3]);
    }
    if (x1 < x0)
        x1 = x0;
    if (y1 < y0)
        y1 = y0;
    g->sc_plain[0] = ((uint32_t)y0 << 16) | (uint32_t)x0, g->sc_plain[1] = ((uint32_t)y1 << 16) | (uint32_t)x1;
    if (g->win_on) {
        /* window-space vertices (SPEC 4.7): no viewport, so no cut to it either */
        set_reg(R_SCISSOR_MIN, g->sc_plain[0]);
        set_reg(R_SCISSOR_MAX, g->sc_plain[1]);
        return;
    }
    /* Draws are cut to the viewport as well (SPEC D26). GL clips a primitive to the view volume,
     * whose sides are the viewport's edges; the driver clips to near and far only and leaves x and
     * y to the guard band (F3), so without this a triangle that reaches past a viewport smaller
     * than the window was drawn there: Descent 3's letterbox in its cinematics and its 3D view
     * smaller than the screen showed the scene beyond their edges, where the engine no longer
     * draws what it takes for hidden. The pixels whose centers the viewport holds. A clear goes
     * by the scissor alone (sc_plain; glClear, clear_defer). */
    {
        double vx = g->viewport[0], vy = g->viewport[1], vw = g->viewport[2], vh = g->viewport[3];
        double top = g->rt_tex ? vy : g->height - (vy + vh);
        double lim = 65536.0;
        int a0 = (int)ceil(fmax(-lim, fmin(lim, vx - 0.5))), a1 = (int)ceil(fmax(-lim, fmin(lim, vx + vw - 0.5)));
        int b0 = (int)ceil(fmax(-lim, fmin(lim, top - 0.5))), b1 = (int)ceil(fmax(-lim, fmin(lim, top + vh - 0.5)));
        x0 = imax(x0, a0), x1 = imin(x1, a1), y0 = imax(y0, b0), y1 = imin(y1, b1);
        if (x1 < x0)
            x1 = x0;
        if (y1 < y0)
            y1 = y0;
    }
    set_reg(R_SCISSOR_MIN, ((uint32_t)y0 << 16) | (uint32_t)x0);
    set_reg(R_SCISSOR_MAX, ((uint32_t)y1 << 16) | (uint32_t)x1);
}

/* the color buffer changed (rt_set: a render target, or the window again): what goes by its size
 * and direction */
void fb_surface_changed(void)
{
    map_viewport();
    map_scissor();
    sync_scissor();
    sync_cull();
}

/* a new visible area (pnd_gl_safe): the window's layout again, at once or at the swap as a new size */
void fb_safe(int percent)
{
    g->cfg.safe = percent;
    g->relayout = 1;
    fb_resize(0, 0);
}

/* The window's framebuffers' row stride for a framebuffer FW x FH: the model's (the width's bytes
 * to a multiple of 64), or with the back buffer kept (cfg.preserve) the width's next power of two
 * (16 at least), since the frame before is then read as a texture, rows a power of two wide (format
 * 8, SPEC D25 and D39), where that still fits a framebuffer's 8 MB: up to 1280 x 720 and 1024 x
 * 768, not 1920 x 1080. Sets pv_rows. */
static uint32_t fb_stride_pick(int fw, int fh)
{
    static int said;
    g->pv_rows = 0;
    int keep = g->cfg.preserve && g->cfg.framebuffers > 1;
    if (keep || g->rows_reads) {
        uint32_t p = 16;
        while (p < (uint32_t)fw)
            p <<= 1;
        if ((uint64_t)p * 4u * (uint64_t)fh <= PND_FB1 - PND_FB0) {
            g->pv_rows = 1, said = 0;
            return p * 4u;
        }
        if (keep && !said)
            fprintf(stderr, "pinedra: the back buffer is not kept at %d x %d: rows of %u pixels would not fit a "
                    "framebuffer\n", fw, fh, p);
        said = 1;
    }
    return (uint32_t)((fw * 4 + 63) / 64) * 64;
}

/* A program copies from its window (glCopyTexImage2D, glCopyTexSubImage2D, glCopyPixels): the
 * window's rows a power of two wide from the next frame on (now if nothing is drawn yet), as with
 * the back buffer kept, so that the core can read them as a texture (format 8, D25) and copy
 * without the CPU (gl_pixel.c). Where they would not fit a framebuffer (1920 x 1080) the CPU goes
 * on copying. A program that never copies keeps its rows, and its packets. */
void fb_rows_for_reads(void)
{
    if (g->rows_reads)
        return;
    g->rows_reads = 1;
    g->relayout = 1;
    fb_resize(0, 0);
}

int fb_preserve(int on)
{
    on = on != 0;
    if (on != g->cfg.preserve) {
        g->cfg.preserve = on;
        g->relayout = 1;
        fb_resize(0, 0);                /* now if nothing is drawn yet, else from the next frame */
    }
    if (!on || g->cfg.framebuffers < 2)
        return 1;
    uint32_t p = 16;
    while (p < (uint32_t)g->width)
        p <<= 1;
    return (uint64_t)p * 4u * (uint64_t)g->height <= PND_FB1 - PND_FB0;
}

/* A new window size (pnd_gl_resize). The frame being drawn takes it while it has no draw or clear
 * yet (a second SET_FB, before its first one), else the next frame does at the swap. 0 x 0: the
 * layout again (fb_safe). */
void fb_resize(int width, int height)
{
    g->resize_w = width, g->resize_h = height;
    /* nothing of the frame drawn: no draw or clear in its part, no part of it ended before (a
     * render target's, a read's: rt_part), no render target bound (0.5.40: a read's end left the
     * frame "empty", and its rows changed under what it had drawn) */
    if (!g->snaps && !g->pending_n && !g->rt_part && !g->rt_tex && fb_take_size()) {
        uint32_t fb[4] = { OP_SET_FB << 24, g->fb_base, (g->width & 0xFFFF) | ((uint32_t)g->height << 16), g->fb_stride };
        cmd_simple(fb, 4);
    }
}

/* the window size pnd_gl_resize asked for, if any and new, or the layout again: 1 when the
 * framebuffer's size changed (the caller sends SET_FB) */
int fb_take_size(void)
{
    int w = g->resize_w, h = g->resize_h;
    g->resize_w = g->resize_h = 0;
    if (!w)
        w = g->win_w, h = g->win_h;
    if (w == g->win_w && h == g->win_h && !g->relayout)
        return 0;
    g->relayout = 0;
    int fw, fh, r[4];
    area_layout(w, h, &fw, &fh, r);
    int resized = fw != g->width || fh != g->height, moved = memcmp(r, g->sa, sizeof r) != 0;
    uint32_t stride = fb_stride_pick(fw, fh);   /* the back buffer kept or not: rows of another width */
    if (stride != g->fb_stride)
        resized = 1;
    g->win_w = w, g->win_h = h;
    if (resized) {
        g->width = fw, g->height = fh;
        g->fb_stride = stride;
    }
    if (r[2] || moved) {
        /* with an area every new window maps anew (from reduced to unscaled the rectangle can stay) */
        memcpy(g->sa, r, sizeof r);
        area_scale();
    }
    if (moved || resized)
        safe_borders();
    sync_scissor();
    return resized;
}

static void sync_fog(void)
{
    set_reg(R_FOG, ON(CAP_FOG));
    set_reg(R_FOG_COLOR, rgba_pack(g->fog_color));
}

static void sync_poly_offset(void)
{
    double f = 0.0, u = 0.0;
    if (ON(CAP_POLYGON_OFFSET_FILL))
        f = g->poly_offset[0], u = g->poly_offset[1];
    set_reg(R_POLY_OFFSET_FACTOR, f32_bits(f));
    set_reg(R_POLY_OFFSET_UNITS, f32_bits(u));
}

static void sync_multisample(void)
{
    uint32_t v = 0;
    if (ON(CAP_SAMPLE_ALPHA_TO_COVERAGE))
        v |= 1;
    if (ON(CAP_SAMPLE_COVERAGE))
        v |= 2 | (g->sample_invert ? 4 : 0) | ((uint32_t)to_u8(g->sample_coverage) << 8);
    set_reg(R_MULTISAMPLE, v);
}

static int texenv_mode(GLenum m);
uint32_t texenv_mode_code(GLenum m)
{
    return (uint32_t)texenv_mode(m);
}

static int texenv_mode(GLenum m)
{
    switch (m) {
    case GL_REPLACE: return 0;
    case GL_MODULATE: return 1;
    case GL_DECAL: return 2;
    case GL_BLEND: return 3;
    case GL_ADD: return 4;
    case GL_COMBINE: return 5;
    }
    return 1;
}

static int combine_func(GLenum f)
{
    switch (f) {
    case GL_REPLACE: return 0;
    case GL_MODULATE: return 1;
    case GL_ADD: return 2;
    case GL_ADD_SIGNED: return 3;
    case GL_INTERPOLATE: return 4;
    case GL_SUBTRACT: return 5;
    case GL_DOT3_RGB: return 6;
    case GL_DOT3_RGBA: return 7;
    }
    return 1;
}

static int combine_src(GLenum s, int dflt)
{
    switch (s) {
    case GL_TEXTURE: return 0;
    case GL_CONSTANT: return 1;
    case GL_PRIMARY_COLOR: return 2;
    case GL_PREVIOUS: return 3;
    case GL_TEXTURE0: return 0;
    }
    return dflt;
}

static int combine_op(GLenum o)
{
    switch (o) {
    case GL_SRC_COLOR: return 0;
    case GL_ONE_MINUS_SRC_COLOR: return 1;
    case GL_SRC_ALPHA: return 2;
    case GL_ONE_MINUS_SRC_ALPHA: return 3;
    }
    return -1;
}

static int env_scale(int s)
{
    return s == 1 ? 0 : s == 2 ? 1 : s == 4 ? 2 : 0;
}

static int64_t combine_word(GLenum func, int scale, const GLenum src[3], const GLenum op[3])
{
    int o0 = combine_op(op[0]), o1 = combine_op(op[1]), o2 = combine_op(op[2]);
    if (o0 < 0 || o1 < 0 || o2 < 0)
        return -1;
    return combine_func(func) | (env_scale(scale) << 4) | (combine_src(src[0], 0) << 8)
         | (combine_src(src[1], 3) << 10) | (combine_src(src[2], 1) << 12) | (o0 << 16) | (o1 << 18) | (o2 << 20);
}

void sync_texenv(int unit)
{
    texenv *e = &g->env[unit];
    int base = R_TEXENV0 + 4 * unit;
    set_reg(base, texenv_mode(e->mode));
    int64_t rgb = combine_word(e->combine_rgb, e->scale_rgb, e->src_rgb, e->op_rgb);
    if (rgb < 0)
        return;
    int64_t a = combine_word(e->combine_a, e->scale_a, e->src_a, e->op_a);
    if (a < 0)
        return;
    set_reg(base + 1, (uint32_t)rgb);
    set_reg(base + 2, (uint32_t)a);
    set_reg(base + 3, rgba_pack(e->color));
}

/* gl_draw.c: the window bound or left with PND_ALPHA_BITS=0, whose factors differ (win_factor) */
void sync_blend_target(void)
{
    if (g->cfg.no_alpha)
        sync_blend();
}

void sync_all_state(void)
{
    sync_cull();
    sync_depth();
    sync_stencil();
    sync_alpha();
    sync_blend();
    sync_logic();
    sync_color_mask();
    sync_scissor();
    sync_fog();
    sync_poly_offset();
    sync_multisample();
    sync_texenv(0);
    sync_texenv(1);
}

/* ------------------------------------------------------------ context */

static void default_texenv(texenv *e)
{
    memset(e, 0, sizeof *e);
    e->mode = GL_MODULATE;
    e->combine_rgb = e->combine_a = GL_MODULATE;
    e->src_rgb[0] = e->src_a[0] = GL_TEXTURE;
    e->src_rgb[1] = e->src_a[1] = GL_PREVIOUS;
    e->src_rgb[2] = e->src_a[2] = GL_CONSTANT;
    e->op_rgb[0] = e->op_rgb[1] = GL_SRC_COLOR;
    e->op_rgb[2] = GL_SRC_ALPHA;
    e->op_a[0] = e->op_a[1] = e->op_a[2] = GL_SRC_ALPHA;
    e->scale_rgb = e->scale_a = 1;
}

/* glTexGen's defaults: eye-linear, s and t planes (1, 0, 0, 0) and (0, 1, 0, 0), r and q zero */
static void default_texgen(texgen *t)
{
    memset(t, 0, sizeof *t);
    for (int c = 0; c < 4; c++)
        t->mode[c] = GL_EYE_LINEAR;
    t->obj[0][0] = t->eye[0][0] = 1.0;
    t->obj[1][1] = t->eye[1][1] = 1.0;
}

void pnd_gl_create(pnd_dev *dev, const pnd_gl_config *cfg)
{
    g = calloc(1, sizeof *g);
    g->dev = dev;
    g->cfg = *cfg;
    if (g->cfg.vp_scale[0] == 0.0)
        g->cfg.vp_scale[0] = g->cfg.vp_scale[1] = 1.0;
    if (g->cfg.framebuffers < 1)
        g->cfg.framebuffers = 1;
    if (g->cfg.framebuffers > 4)
        g->cfg.framebuffers = 4;
    if (g->cfg.core_ahead < 0 || g->cfg.core_ahead > PND_VTX_BUFS - 1)
        g->cfg.core_ahead = 0;
    g->win_w = cfg->width, g->win_h = cfg->height;
    area_layout(g->win_w, g->win_h, &g->width, &g->height, g->sa);
    g->canon = cfg->canon;
    g->fb_base = PND_FB0;
    g->pending_flags = -1;
    g->in_order = -1;
    g->batch = 1;
    g->vring_base = g->vring_ptr = PND_VTX;
    g->vring_limit = PND_VTX + PND_VTX_SIZE;
    g->extent = SIZE_MAX;

    g->matrix_mode = GL_MODELVIEW;
    g->mv.n = g->proj.n = g->tex[0].n = g->tex[1].n = 1;
    m_identity(&g->mv.s[0]);
    m_identity(&g->proj.s[0]);
    m_identity(&g->tex[0].s[0]);
    m_identity(&g->tex[1].s[0]);
    g->mv.ident[0] = g->proj.ident[0] = g->tex[0].ident[0] = g->tex[1].ident[0] = 1;
    fast_reset();
    set4(g->viewport, 0, 0, cfg->width, cfg->height);
    set4(g->vp_user, 0, 0, cfg->width, cfg->height);
    g->depth_range[0] = 0.0, g->depth_range[1] = 1.0;
    g->zl_n = 1, g->zl_hi = 1.0;
    {
        /* PND_ZLAYERS: the most depth layers a frame may have (gl_draw.c, zl_clear); 0 or 1: none */
        const char *e = getenv("PND_ZLAYERS");
        int n = e ? atoi(e) : 4;
        g->zl_max = n >= 4 ? 4 : n >= 2 ? 2 : 1;
    }
    g->gl_multisample = 1;
    set4(g->cur_color, 1, 1, 1, 1);
    g->cur_normal[2] = 1.0;
    set4(g->cur_tex[0], 0, 0, 0, 1);
    set4(g->cur_tex[1], 0, 0, 0, 1);
    set4(g->rp_pos, 0, 0, 0, 1);
    set4(g->rp_color, 1, 1, 1, 1);
    set4(g->rp_tex, 0, 0, 0, 1);
    g->rp_valid = 1;
    g->pixel_zoom[0] = g->pixel_zoom[1] = 1.0;
    g->stipple_factor = 1, g->stipple_pattern = 0xFFFF;
    memset(g->pstipple, 0xFF, sizeof g->pstipple);
    g->pstipple_dirty = 1, g->ps_stage = -1;
    default_texenv(&g->env[0]);
    default_texenv(&g->env[1]);
    default_texgen(&g->tg[0]);
    default_texgen(&g->tg[1]);
    g->cull_face = GL_BACK, g->front_face = GL_CCW, g->depth_func = GL_LESS, g->depth_mask = 1;
    g->poly_mode[0] = g->poly_mode[1] = GL_FILL;
    g->blend_src = GL_ONE, g->blend_dst = GL_ZERO, g->blend_eq = GL_FUNC_ADD;
    g->alpha_func = GL_ALWAYS;
    g->st_func = GL_ALWAYS, g->st_cmask = 0xFF, g->st_wmask = 0xFF;
    g->st_sfail = g->st_dpfail = g->st_dppass = GL_KEEP;
    g->logic_op = GL_COPY;
    g->color_mask[0] = g->color_mask[1] = g->color_mask[2] = g->color_mask[3] = 1;
    g->scissor[2] = cfg->width, g->scissor[3] = cfg->height;
    g->sc_user[2] = cfg->width, g->sc_user[3] = cfg->height;
    g->clear_depth = 1.0;
    g->fog_mode = GL_EXP, g->fog_density = 1.0, g->fog_end = 1.0;
    g->fog_src = GL_FRAGMENT_DEPTH;
    for (int i = 0; i < 8; i++) {
        light *L = &g->lights[i];
        double d = i == 0 ? 1.0 : 0.0;
        set4(L->ambient, 0, 0, 0, 1);
        set4(L->diffuse, d, d, d, 1);
        set4(L->specular, d, d, d, 1);
        set4(L->position, 0, 0, 1, 0);
        L->spot_dir[2] = -1.0;
        L->spot_cutoff = 180.0;
        L->att[0] = 1.0;
    }
    for (int f = 0; f < 2; f++) {
        material *M = &g->mat[f];
        set4(M->ambient, 0.2, 0.2, 0.2, 1);
        set4(M->diffuse, 0.8, 0.8, 0.8, 1);
        set4(M->specular, 0, 0, 0, 1);
        set4(M->emission, 0, 0, 0, 1);
    }
    set4(g->lm_ambient, 0.2, 0.2, 0.2, 1);
    g->cm_mode = GL_AMBIENT_AND_DIFFUSE, g->cm_face = GL_FRONT_AND_BACK;
    g->point_size = 1.0, g->pt_max = 256.0, g->pt_fade = 1.0, g->pt_att[0] = 1.0;
    g->line_width = 1.0;
    g->unpack_alignment = 4;
    g->pack_alignment = 4;
    g->sample_coverage = 1.0;
    g->arr_vertex.size = g->arr_normal.size = g->arr_color.size = g->arr_tex[0].size = g->arr_tex[1].size = 4;
    g->arr_vertex.type = g->arr_normal.type = g->arr_color.type = g->arr_tex[0].type = g->arr_tex[1].type = GL_FLOAT;
    g->arr_key.size = 1, g->arr_key.type = GL_FLOAT;
    g->arr_psize.size = 1, g->arr_psize.type = GL_FLOAT;
    g->ord_shallow = 1.25f, g->ord_deep = 1.05f, g->ord_cuts = 32.0f, g->ord_parts = 1024.0f;
    g->win_origin = GL_LOWER_LEFT;
    ord_reset();
    g->unit_scale[0][0] = g->unit_scale[0][1] = g->unit_scale[1][0] = g->unit_scale[1][1] = 1.0;
    tex_init();

    capture_mark();
    if (g->canon)
        fprintf(g->canon, "frame 0\n");
    /* the model's _init_gpu (its stride; with the back buffer kept, rows a power of two wide) */
    g->fb_stride = fb_stride_pick(g->width, g->height);
    g->read_w = g->width, g->read_h = g->height, g->read_stride = g->fb_stride;
    uint32_t fb[4] = { OP_SET_FB << 24, g->fb_base, (g->width & 0xFFFF) | ((uint32_t)g->height << 16), g->fb_stride };
    cmd_simple(fb, 4);
    set_reg(R_SCISSOR_MIN, 0);
    set_reg(R_SCISSOR_MAX, ((uint32_t)g->height << 16) | (uint32_t)g->width);
    set_reg(R_FB_CONFIG, cfg->msaa ? 1 : 0);
    if (g->sa[2])
        area_scale();
    g->read_win_w = g->win_w, g->read_win_h = g->win_h;
    memcpy(g->read_sa, g->sa, sizeof g->sa);
    safe_borders();
    sync_all_state();
}

void pnd_gl_extent(size_t bytes)
{
    if (pnd_threaded) {
        thread_extent(bytes);           /* for the call after it, in the driver thread */
        return;
    }
    g->extent = bytes;
}

const pnd_gl_stats *pnd_gl_get_stats(void)
{
    return &g->st;
}

void pnd_gl_unsupported(const char *what)
{
    (void)what;
    g->st.unsupported++;
}

size_t take_extent(void)
{
    size_t e = g->extent;
    g->extent = SIZE_MAX;
    return e;
}

/* ------------------------------------------------------------ enables */

static int cap_index(GLenum cap)
{
    switch (cap) {
    case GL_CULL_FACE: return CAP_CULL_FACE;
    case GL_DEPTH_TEST: return CAP_DEPTH_TEST;
    case GL_STENCIL_TEST: return CAP_STENCIL_TEST;
    case GL_ALPHA_TEST: return CAP_ALPHA_TEST;
    case GL_BLEND: return CAP_BLEND;
    case GL_SCISSOR_TEST: return CAP_SCISSOR_TEST;
    case GL_FOG: return CAP_FOG;
    case GL_LIGHTING: return CAP_LIGHTING;
    case GL_NORMALIZE: return CAP_NORMALIZE;
    case GL_RESCALE_NORMAL: return CAP_RESCALE_NORMAL;
    case GL_COLOR_MATERIAL: return CAP_COLOR_MATERIAL;
    case GL_COLOR_LOGIC_OP: return CAP_COLOR_LOGIC_OP;
    case GL_POLYGON_OFFSET_FILL: return CAP_POLYGON_OFFSET_FILL;
    case GL_SAMPLE_ALPHA_TO_COVERAGE: return CAP_SAMPLE_ALPHA_TO_COVERAGE;
    case GL_SAMPLE_COVERAGE: return CAP_SAMPLE_COVERAGE;
    case GL_SHARED_TEXTURE_PALETTE_EXT: return CAP_SHARED_PALETTE;
    }
    if (cap >= GL_LIGHT0 && cap < GL_LIGHT0 + 8)
        return CAP_LIGHT0 + (int)(cap - GL_LIGHT0);
    if (cap >= GL_CLIP_PLANE0 && cap < GL_CLIP_PLANE0 + MAX_CLIP_PLANES)
        return CAP_CLIP0 + (int)(cap - GL_CLIP_PLANE0);
    return -1;
}

/* the bit of g->enabled a cap has, -1 none (the game's side's shadow keeps the same: shadow.c) */
int cap_bit_index(GLenum cap)
{
    return cap_index(cap);
}

static void enable(GLenum cap, int on)
{
    LISTED(L_ENABLE, cap, on);
    /* a 1D texture is a 2D texture one texel high (0.5.25): the same switch and binding */
    if (cap == GL_TEXTURE_2D || cap == GL_TEXTURE_1D) {
        int c = CAP_TEX2D0 + g->active_unit;
        g->enabled = on ? g->enabled | CAPB(c) : g->enabled & ~CAPB(c);
        flush_draw();
        return;
    }
    if (cap == GL_LINE_STIPPLE) {
        g->stipple_on = on;             /* (the lines drawn from now on: gl_draw.c, draw_lines) */
        return;
    }
    if (cap == GL_POLYGON_STIPPLE) {
        g->pstipple_on = on;            /* (the polygons drawn from now on: gl_pixel.c, pstipple_begin) */
        return;
    }
    if (cap == GL_POINT_SPRITE_OES) {
        g->sprite_on = on;              /* (the points drawn from now on: gl_draw.c, draw_points; gl_fast.c) */
        return;
    }
    if (cap == GL_ORDERED_TRANSLUCENCY_PND) {
        int was = g->ord_on;
        g->ord_on = on;
        ext_update();
        if (was && !on)
            ord_flush();                /* the set collected is drawn when the capability goes off */
        return;
    }
    if (cap == GL_WINDOW_VERTICES_PND) {
        g->win_on = on;
        ext_update();
        sync_scissor();                 /* (no cut to the viewport under it) */
        return;
    }
    if (cap >= GL_TEXTURE_GEN_S && cap <= GL_TEXTURE_GEN_Q) {
        /* per unit, as GL_TEXTURE_2D; the vertices made from now on carry it */
        unsigned bit = 1u << (4 * g->active_unit + (int)(cap - GL_TEXTURE_GEN_S));
        g->texgen_on = (uint8_t)(on ? g->texgen_on | bit : g->texgen_on & ~bit);
        return;
    }
    int c = cap_index(cap);
    if (c >= 0)
        g->enabled = on ? g->enabled | CAPB(c) : g->enabled & ~CAPB(c);
    switch (cap) {
    case GL_MULTISAMPLE: g->gl_multisample = on; break;
    case GL_CULL_FACE: sync_cull(); break;
    case GL_DEPTH_TEST: sync_depth(); break;
    case GL_STENCIL_TEST: sync_stencil(); break;
    case GL_ALPHA_TEST: sync_alpha(); break;
    case GL_BLEND: sync_blend(); break;
    case GL_COLOR_LOGIC_OP: sync_logic(); break;
    case GL_SCISSOR_TEST: sync_scissor(); break;
    case GL_FOG: sync_fog(); break;
    case GL_POLYGON_OFFSET_FILL: sync_poly_offset(); break;
    case GL_SAMPLE_ALPHA_TO_COVERAGE:
    case GL_SAMPLE_COVERAGE: sync_multisample(); break;
    }
}

/* glPolygonMode (0.5.25, SPEC D32): how the front and the back faces of polygons are drawn
 * (gl_draw.c, poly_mode_draw) */
void glPolygonMode(GLenum face, GLenum mode)
{
    LISTED(L_POLYGON_MODE, face, mode);
    if (mode != GL_POINT && mode != GL_LINE && mode != GL_FILL)
        return;
    if (face == GL_FRONT || face == GL_FRONT_AND_BACK)
        g->poly_mode[0] = mode;
    if (face == GL_BACK || face == GL_FRONT_AND_BACK)
        g->poly_mode[1] = mode;
}

void glEnable(GLenum cap) { enable(cap, 1); }
void glDisable(GLenum cap) { enable(cap, 0); }

static void client_state(GLenum cap, int on)
{
    array_ptr *a = cap == GL_VERTEX_ARRAY ? &g->arr_vertex : cap == GL_NORMAL_ARRAY ? &g->arr_normal
                 : cap == GL_COLOR_ARRAY ? &g->arr_color : cap == GL_TEXTURE_COORD_ARRAY ? &g->arr_tex[g->client_unit]
                 : cap == GL_FOG_COORDINATE_ARRAY ? &g->arr_fog : cap == GL_ORDER_KEY_ARRAY_PND ? &g->arr_key
                 : cap == GL_POINT_SIZE_ARRAY_OES ? &g->arr_psize : NULL;
    if (a)
        a->enabled = on;
}

void glEnableClientState(GLenum cap) { client_state(cap, 1); }
void glDisableClientState(GLenum cap) { client_state(cap, 0); }

/* ------------------------------------------------------------ matrices */

/* The stacks' arithmetic as functions of a stack alone: the driver's GL calls below and the
 * driver thread's shadow on the game's side (doc/DRIVER_THREAD.md) compute with the same code, so
 * the same bits. */
mstack *mat_select(GLenum mode, int unit, mstack *mv, mstack *proj, mstack *tex)
{
    if (mode == GL_TEXTURE)
        return &tex[unit];
    return mode == GL_PROJECTION ? proj : mv;
}

/* A double's halves as integers, loaded into the core's registers: tests of its bits without a
 * double comparison, which on the A9 waits for the flags each time (GCC makes a comparison of a
 * whole 64-bit copy into one) */
static inline uint32_t dhi(const double *d)
{
    uint32_t h;
    memcpy(&h, (const char *)d + 4, 4);
    return h;
}

static inline uint32_t dlo(const double *d)
{
    uint32_t l;
    memcpy(&l, d, 4);
    return l;
}

/* the matrix is the identity: each element == 1.0 or 0.0, by its bits (one pattern is 1.0, two
 * are zeros; a NaN is neither) */
static int is_identity(const mat4 *m)
{
    for (int i = 0; i < 16; i++) {
        uint32_t h = dhi(&m->m[i]), l = dlo(&m->m[i]);
        if (i % 5 == 0 ? (h != 0x3FF00000u || l) : ((h << 1) | l))
            return 0;
    }
    return 1;
}

/* the top changed: a version no entry had */
static void mat_changed(mstack *s)
{
    s->ver = s->vers[s->n - 1] = ++s->count;
}

void mat_identity(mstack *s)
{
    m_identity(mtop(s));
    s->ident[s->n - 1] = 1;
    mat_changed(s);
}

void mat_load(mstack *s, const double m[16])
{
    /* the matrix that is there already (Descent 3: before every polygon): nothing changes, and what
     * was computed from the stack (its version) stays good */
    if (!memcmp(mtop(s)->m, m, sizeof(double) * 16))
        return;
    memcpy(mtop(s)->m, m, sizeof(double) * 16);
    s->ident[s->n - 1] = (uint8_t)is_identity(mtop(s));
    mat_changed(s);
}

void mat_mult(mstack *s, const double m[16])
{
    mat4 *t = mtop(s);
    m_mul(t, m, t);
    s->ident[s->n - 1] = (uint8_t)is_identity(t);
    mat_changed(s);
}

/* 0: the stack is full. The new top is the same matrix: the same version */
int mat_push(mstack *s)
{
    if (s->n == STACK_MAX)
        return 0;
    s->s[s->n] = s->s[s->n - 1];
    s->ident[s->n] = s->ident[s->n - 1];
    s->vers[s->n] = s->vers[s->n - 1];
    s->n++;
    return 1;
}

/* the entry below again, its version with it: a matrix pushed and popped unchanged keeps what was
 * computed from it (a draw after glPopMatrix multiplied the matrices again before) */
void mat_pop(mstack *s)
{
    if (s->n > 1)
        s->n--;
    s->ver = s->vers[s->n - 1];
}

/* A product with a matrix of a translation or a scale, the bits m_mul gives, without its 64
 * products (glTranslatef took 1.5 us of the A9, in the driver's thread and again in the game's
 * thread's shadow). Each of m_mul's sums starts at +0.0, and adding a zero leaves a sum as it is
 * but for -0.0, which becomes +0.0; a sum never is -0.0 (x + -x is +0.0). So where the other
 * factor is 0, a term whose matrix element is finite is a zero that changes nothing, and a sum of
 * one other term p is p, or +0.0 where p is a zero. With an element infinite or NaN (0 times it
 * is NaN) m_mul does it all. */
static int all_finite(const double *a)
{
    for (int i = 0; i < 16; i++)
        if ((dhi(&a[i]) & 0x7FF00000u) == 0x7FF00000u)
            return 0;
    return 1;
}

/* the element at d, a zero +0.0 (by its bits, as is_identity) */
static inline void plus_zero_at(double *d)
{
    if (!((dhi(d) << 1) | dlo(d)))
        memset(d, 0, 8);
}

static inline double plus_zero(double p)
{
    plus_zero_at(&p);
    return p;
}

void mat_translate(mstack *s, double x, double y, double z)
{
    mat4 *t = mtop(s);
    if (!all_finite(t->m)) {
        double m[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, y, z, 1 };
        mat_mult(s, m);
        return;
    }
    double *a = t->m;
    for (int r = 0; r < 4; r++) {       /* column 3: m_mul's sum, its terms in its order */
        double sum = 0.0;
        sum += a[r] * x;
        sum += a[4 + r] * y;
        sum += a[8 + r] * z;
        sum += a[12 + r];               /* times 1 */
        a[12 + r] = sum;
    }
    for (int i = 0; i < 12; i++)        /* columns 0 to 2: the element times 1 */
        plus_zero_at(&a[i]);
    s->ident[s->n - 1] = (uint8_t)is_identity(t);
    mat_changed(s);
}

void mat_scale(mstack *s, double x, double y, double z)
{
    mat4 *t = mtop(s);
    if (!all_finite(t->m)) {
        double m[16] = { x, 0, 0, 0, 0, y, 0, 0, 0, 0, z, 0, 0, 0, 0, 1 };
        mat_mult(s, m);
        return;
    }
    double *a = t->m;
    for (int r = 0; r < 4; r++) {
        a[r] = plus_zero(a[r] * x);
        a[4 + r] = plus_zero(a[4 + r] * y);
        a[8 + r] = plus_zero(a[8 + r] * z);
        plus_zero_at(&a[12 + r]);
    }
    s->ident[s->n - 1] = (uint8_t)is_identity(t);
    mat_changed(s);
}

void mat_rotate(mstack *s, double angle, double x, double y, double z)
{
    double n = sqrt(x * x + y * y + z * z);
    if (n == 0.0)
        return;
    x = x / n, y = y / n, z = z / n;
    double c = cos(angle * DEG2RAD), sn = sin(angle * DEG2RAD);
    double t = 1.0 - c;
    double m[16] = { t * x * x + c, t * x * y + sn * z, t * x * z - sn * y, 0,
                     t * x * y - sn * z, t * y * y + c, t * y * z + sn * x, 0,
                     t * x * z + sn * y, t * y * z - sn * x, t * z * z + c, 0,
                     0, 0, 0, 1 };
    mat_mult(s, m);
}

void mat_ortho(mstack *s, double l, double r, double b, double t, double n, double f)
{
    double m[16] = { 2 / (r - l), 0, 0, 0, 0, 2 / (t - b), 0, 0, 0, 0, -2 / (f - n), 0,
                     -(r + l) / (r - l), -(t + b) / (t - b), -(f + n) / (f - n), 1 };
    mat_mult(s, m);
}

void mat_frustum(mstack *s, double l, double r, double b, double t, double n, double f)
{
    double m[16] = { 2 * n / (r - l), 0, 0, 0, 0, 2 * n / (t - b), 0, 0,
                     (r + l) / (r - l), (t + b) / (t - b), -(f + n) / (f - n), -1,
                     0, 0, -2 * f * n / (f - n), 0 };
    mat_mult(s, m);
}

static mstack *stack(void)
{
    return mat_select(g->matrix_mode, g->active_unit, &g->mv, &g->proj, g->tex);
}

void glMatrixMode(GLenum mode)
{
    LISTED(L_MATRIX_MODE, mode);
    g->matrix_mode = mode;
}

/* the inverse of a column-major 4x4 by cofactors, in the model's order of operations
 * (model/pinedra/gl/driver.py m_inverse); 0 when it is singular */
static int m_inverse(const double *m, double *out)
{
    double inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15]
             + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15]
             - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15]
             + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14]
              - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15]
             - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15]
             + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15]
             - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14]
              + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15]
             + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15]
             - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15]
              + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14]
              - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11]
             - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11]
             + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11]
              - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10]
              + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    double det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (det == 0.0)
        return 0;
    for (int i = 0; i < 16; i++)
        out[i] = inv[i] / det;
    return 1;
}

/* GL ES 1.1 2.11: the plane is given in object coordinates and kept in eye coordinates,
 * transformed by the inverse of the modelview matrix as it is now */
static void clip_plane(GLenum plane, const double e[4])
{
    int i = (int)plane - GL_CLIP_PLANE0;
    if (i < 0 || i >= MAX_CLIP_PLANES) {
        pnd_gl_unsupported("glClipPlane: plane");
        return;
    }
    static const double ident[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    double inv[16];
    if (!m_inverse(mtop(&g->mv)->m, inv))
        memcpy(inv, ident, sizeof inv);
    /* the row vector e times the inverse: component j is e . column j */
    for (int j = 0; j < 4; j++)
        g->user_plane[i][j] = e[0] * inv[j * 4] + e[1] * inv[j * 4 + 1] + e[2] * inv[j * 4 + 2] + e[3] * inv[j * 4 + 3];
}

void glClipPlane(GLenum plane, const GLdouble *equation)
{
    LISTEDV(L_CLIP_PLANE, 4, equation, plane);
    double e[4] = { equation[0], equation[1], equation[2], equation[3] };
    clip_plane(plane, e);
}

void glClipPlanef(GLenum plane, const GLfloat *equation)
{
    LISTEDV(L_CLIP_PLANE, 4, equation, plane);
    double e[4] = { equation[0], equation[1], equation[2], equation[3] };
    clip_plane(plane, e);
}

/* texture coordinate generation (desktop GL 1.x 2.11.4; SPEC F16, D23) for the active unit: the
 * mode, or a plane. An object plane is kept as given; an eye plane, like a clip plane, transformed
 * by the inverse of the modelview matrix as it is now. */
static void texgen_set(GLenum coord, GLenum pname, const double *p)
{
    int c = (int)coord - GL_S;
    texgen *t = &g->tg[g->active_unit];
    if (c < 0 || c >= 4) {
        pnd_gl_unsupported("glTexGen: coord");
        return;
    }
    if (pname == GL_TEXTURE_GEN_MODE) {
        GLenum mode = (GLenum)p[0];
        if (mode == GL_OBJECT_LINEAR || mode == GL_EYE_LINEAR || (mode == GL_SPHERE_MAP && c < 2))
            t->mode[c] = mode;
        else
            pnd_gl_unsupported("glTexGen: mode");
    } else if (pname == GL_OBJECT_PLANE) {
        memcpy(t->obj[c], p, 4 * sizeof(double));
    } else if (pname == GL_EYE_PLANE) {
        static const double ident[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
        double inv[16];
        if (!m_inverse(mtop(&g->mv)->m, inv))
            memcpy(inv, ident, sizeof inv);
        for (int j = 0; j < 4; j++)
            t->eye[c][j] = p[0] * inv[j * 4] + p[1] * inv[j * 4 + 1] + p[2] * inv[j * 4 + 2] + p[3] * inv[j * 4 + 3];
    } else {
        pnd_gl_unsupported("glTexGen: pname");
    }
}

/* the values a pname takes: the mode one, a plane four */
static int texgen_count(GLenum pname)
{
    return pname == GL_TEXTURE_GEN_MODE ? 1 : 4;
}

static void texgen_mode(GLenum coord, GLenum pname, double param)
{
    if (pname != GL_TEXTURE_GEN_MODE) {
        pnd_gl_unsupported("glTexGen: pname");
        return;
    }
    texgen_set(coord, pname, &param);
}

void glTexGeni(GLenum coord, GLenum pname, GLint param)
{
    LISTED(L_TEXGEN, coord, pname, param);
    texgen_mode(coord, pname, param);
}

void glTexGenf(GLenum coord, GLenum pname, GLfloat param)
{
    LISTED(L_TEXGEN, coord, pname, param);
    texgen_mode(coord, pname, param);
}

void glTexGend(GLenum coord, GLenum pname, GLdouble param)
{
    LISTED(L_TEXGEN, coord, pname, param);
    texgen_mode(coord, pname, param);
}

void glTexGeniv(GLenum coord, GLenum pname, const GLint *params)
{
    int n = texgen_count(pname);
    LISTEDV(L_TEXGEN, n, params, coord, pname);
    double p[4];
    for (int i = 0; i < n; i++)
        p[i] = params[i];
    texgen_set(coord, pname, p);
}

void glTexGenfv(GLenum coord, GLenum pname, const GLfloat *params)
{
    int n = texgen_count(pname);
    LISTEDV(L_TEXGEN, n, params, coord, pname);
    double p[4];
    for (int i = 0; i < n; i++)
        p[i] = params[i];
    texgen_set(coord, pname, p);
}

void glTexGendv(GLenum coord, GLenum pname, const GLdouble *params)
{
    int n = texgen_count(pname);
    LISTEDV(L_TEXGEN, n, params, coord, pname);
    double p[4];
    for (int i = 0; i < n; i++)
        p[i] = params[i];
    texgen_set(coord, pname, p);
}

void glLoadIdentity(void)
{
    LISTED0(L_LOAD_IDENTITY);
    mat_identity(stack());
}

void glLoadMatrixf(const GLfloat *m)
{
    LISTEDM(L_LOAD_MATRIX, m);
    double d[16];
    for (int i = 0; i < 16; i++)
        d[i] = m[i];
    mat_load(stack(), d);
}

void glLoadMatrixd(const GLdouble *m)
{
    LISTEDM(L_LOAD_MATRIX, m);
    mat_load(stack(), m);
}

void glMultMatrixf(const GLfloat *m)
{
    LISTEDM(L_MULT_MATRIX, m);
    double d[16];
    for (int i = 0; i < 16; i++)
        d[i] = m[i];
    mat_mult(stack(), d);
}

void glMultMatrixd(const GLdouble *m)
{
    LISTEDM(L_MULT_MATRIX, m);
    mat_mult(stack(), m);
}

void glLoadTransposeMatrixf(const GLfloat *m)
{
    double d[16];
    for (int i = 0; i < 16; i++)
        d[i] = m[(i % 4) * 4 + i / 4];
    mat_load(stack(), d);
}

void glPushMatrix(void)
{
    LISTED0(L_PUSH_MATRIX);
    if (!mat_push(stack()))
        pnd_gl_unsupported("matrix stack overflow");
}

void glPopMatrix(void)
{
    LISTED0(L_POP_MATRIX);
    mat_pop(stack());
}

void glTranslated(GLdouble x, GLdouble y, GLdouble z)
{
    LISTED(L_TRANSLATE, x, y, z);
    mat_translate(stack(), x, y, z);
}

void glTranslatef(GLfloat x, GLfloat y, GLfloat z) { glTranslated(x, y, z); }

void glScaled(GLdouble x, GLdouble y, GLdouble z)
{
    LISTED(L_SCALE, x, y, z);
    mat_scale(stack(), x, y, z);
}

void glScalef(GLfloat x, GLfloat y, GLfloat z) { glScaled(x, y, z); }

void glRotated(GLdouble angle, GLdouble x, GLdouble y, GLdouble z)
{
    LISTED(L_ROTATE, angle, x, y, z);
    mat_rotate(stack(), angle, x, y, z);
}

void glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z) { glRotated(angle, x, y, z); }

void glOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
    LISTED(L_ORTHO, l, r, b, t, n, f);
    mat_ortho(stack(), l, r, b, t, n, f);
}

void glOrthof(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f) { glOrtho(l, r, b, t, n, f); }

void glFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
    LISTED(L_FRUSTUM, l, r, b, t, n, f);
    mat_frustum(stack(), l, r, b, t, n, f);
}

void glFrustumf(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f) { glFrustum(l, r, b, t, n, f); }

void gluPerspective(GLdouble fovy, GLdouble aspect, GLdouble n, GLdouble f)
{
    double t = n * tan(fovy * DEG2RAD / 2);
    glFrustum(-t * aspect, t * aspect, -t, t, n, f);
}

/* gluLookAt's rotation, multiplied onto the stack (the translation follows as glTranslated) */
void mat_lookat(mstack *st, double ex, double ey, double ez, double cx, double cy, double cz,
                double ux, double uy, double uz)
{
    double f[3], up[3], s[3], u[3], a[3] = { cx - ex, cy - ey, cz - ez }, b[3] = { ux, uy, uz };
    v3_normalize(a, f);
    v3_normalize(b, up);
    double c[3] = { f[1] * up[2] - f[2] * up[1], f[2] * up[0] - f[0] * up[2], f[0] * up[1] - f[1] * up[0] };
    v3_normalize(c, s);
    u[0] = s[1] * f[2] - s[2] * f[1], u[1] = s[2] * f[0] - s[0] * f[2], u[2] = s[0] * f[1] - s[1] * f[0];
    double m[16] = { s[0], u[0], -f[0], 0, s[1], u[1], -f[1], 0, s[2], u[2], -f[2], 0, 0, 0, 0, 1 };
    mat_mult(st, m);
}

void gluLookAt(GLdouble ex, GLdouble ey, GLdouble ez, GLdouble cx, GLdouble cy, GLdouble cz,
               GLdouble ux, GLdouble uy, GLdouble uz)
{
    mat_lookat(stack(), ex, ey, ez, cx, cy, cz, ux, uy, uz);
    glTranslated(-ex, -ey, -ez);
}

void glViewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
    LISTED(L_VIEWPORT, x, y, w, h);
    set4(g->vp_user, x, y, w, h);
    map_viewport();
    sync_scissor();
}

void glDepthRange(GLclampd n, GLclampd f)
{
    LISTED(L_DEPTH_RANGE, n, f);
    g->depth_range[0] = n, g->depth_range[1] = f;
}

void glDepthRangef(GLclampf n, GLclampf f) { glDepthRange(n, f); }

/* --------------------------------------------------------------- state */

void glShadeModel(GLenum mode)
{
    LISTED(L_SHADE_MODEL, mode);
    g->shade_flat = mode == GL_FLAT;
}
void glCullFace(GLenum mode)
{
    LISTED(L_CULL_FACE, mode);
    g->cull_face = mode; sync_cull();
}
void glFrontFace(GLenum mode)
{
    LISTED(L_FRONT_FACE, mode);
    g->front_face = mode; sync_cull();
}
void glDepthFunc(GLenum func)
{
    LISTED(L_DEPTH_FUNC, func);
    g->depth_func = func; sync_depth();
}
void glDepthMask(GLboolean flag)
{
    LISTED(L_DEPTH_MASK, flag);
    g->depth_mask = flag != 0; sync_depth();
}

void glBlendFunc(GLenum src, GLenum dst)
{
    LISTED(L_BLEND_FUNC, src, dst);
    g->blend_src = src, g->blend_dst = dst;
    sync_blend();
}

/* OpenGL 1.4's: the core has one pair of factors for color and alpha (SPEC 0x09 BLEND), so the color pair
 * holds for alpha too, and GL_EXT_blend_func_separate is not announced (0.5.73). A note the first time the
 * alpha pair differs, for a port that counts on it (a second pass with the color mask off does it) */
void glBlendFuncSeparate(GLenum src, GLenum dst, GLenum srca, GLenum dsta)
{
    static int said;
    if (!said && (srca != src || dsta != dst)) {
        said = 1;
        fprintf(stderr, "pinedra: glBlendFuncSeparate: the alpha factors (0x%x, 0x%x) are not the color ones and are "
                "not applied: the GPU blends alpha with the color factors\n", srca, dsta);
    }
    glBlendFunc(src, dst);
}

void glBlendEquation(GLenum eq) { g->blend_eq = eq; sync_blend(); }

void glBlendColor(GLclampf r, GLclampf gg, GLclampf b, GLclampf a)
{
    LISTED(L_BLEND_COLOR, r, gg, b, a);
    set4(g->blend_color, r, gg, b, a);
    sync_blend();
}

void glAlphaFunc(GLenum func, GLclampf ref)
{
    LISTED(L_ALPHA_FUNC, func, ref);
    g->alpha_func = func, g->alpha_ref = ref;
    sync_alpha();
}

void glStencilFunc(GLenum func, GLint ref, GLuint mask)
{
    LISTED(L_STENCIL_FUNC, func, ref, mask);
    g->st_func = func, g->st_ref = ref, g->st_cmask = mask;
    sync_stencil();
}

void glStencilOp(GLenum sfail, GLenum dpfail, GLenum dppass)
{
    LISTED(L_STENCIL_OP, sfail, dpfail, dppass);
    g->st_sfail = sfail, g->st_dpfail = dpfail, g->st_dppass = dppass;
    sync_stencil();
}

void glStencilMask(GLuint mask)
{
    LISTED(L_STENCIL_MASK, mask);
    g->st_wmask = mask; sync_stencil();
}
void glLogicOp(GLenum op) { g->logic_op = op; sync_logic(); }

void glColorMask(GLboolean r, GLboolean gg, GLboolean b, GLboolean a)
{
    LISTED(L_COLOR_MASK, r, gg, b, a);
    g->color_mask[0] = r != 0, g->color_mask[1] = gg != 0, g->color_mask[2] = b != 0, g->color_mask[3] = a != 0;
    sync_color_mask();
}

void glScissor(GLint x, GLint y, GLsizei w, GLsizei h)
{
    LISTED(L_SCISSOR, x, y, w, h);
    g->sc_user[0] = x, g->sc_user[1] = y, g->sc_user[2] = w, g->sc_user[3] = h;
    map_scissor();
    sync_scissor();
}

void glClearColor(GLclampf r, GLclampf gg, GLclampf b, GLclampf a)
{
    LISTED(L_CLEAR_COLOR, r, gg, b, a);
    set4(g->clear_color, r, gg, b, a);
}
void glClearDepth(GLclampd d)
{
    LISTED(L_CLEAR_DEPTH, d);
    g->clear_depth = d;
}
void glClearDepthf(GLclampf d) { g->clear_depth = d; }
void glClearStencil(GLint s) { g->clear_stencil = s; }

void glPolygonOffset(GLfloat factor, GLfloat units)
{
    LISTED(L_POLYGON_OFFSET, factor, units);
    g->poly_offset[0] = factor, g->poly_offset[1] = units;
    sync_poly_offset();
}

void glSampleCoverage(GLclampf value, GLboolean invert)
{
    g->sample_coverage = value, g->sample_invert = invert != 0;
    sync_multisample();
}

void glPointSize(GLfloat s)
{
    LISTED(L_POINT_SIZE, s);
    g->point_size = s;
}

void glPointParameterf(GLenum pname, GLfloat param)
{
    if (pname == GL_POINT_SIZE_MIN)
        g->pt_min = param;
    else if (pname == GL_POINT_SIZE_MAX)
        g->pt_max = param;
    else if (pname == GL_POINT_FADE_THRESHOLD_SIZE)
        g->pt_fade = param;
    else if (pname == GL_POINT_DISTANCE_ATTENUATION)
        g->pt_att[0] = param, g->pt_att[1] = 0.0, g->pt_att[2] = 0.0;
}

void glPointParameterfv(GLenum pname, const GLfloat *params)
{
    if (pname == GL_POINT_DISTANCE_ATTENUATION) {
        /* a trace may carry fewer than three values: the extent says how many */
        size_t n = take_extent();
        n = n == SIZE_MAX ? 3 : n / sizeof(GLfloat);
        for (size_t i = 0; i < 3; i++)
            g->pt_att[i] = i < n ? params[i] : 0.0;
    } else
        glPointParameterf(pname, params[0]);
}

void glLineWidth(GLfloat w)
{
    LISTED(L_LINE_WIDTH, w);
    g->line_width = w;
}

/* dashed lines (gl_draw.c, draw_lines; SPEC D42): each bit of the pattern, from the low one, for
 * FACTOR pixels of a line in turn */
void glLineStipple(GLint factor, GLushort pattern)
{
    LISTED(L_LINE_STIPPLE, factor, pattern);
    g->stipple_factor = factor < 1 ? 1 : factor > 256 ? 256 : factor;
    g->stipple_pattern = pattern;
}

void glPixelStorei(GLenum pname, GLint value)
{
    if (pname == GL_UNPACK_ALIGNMENT)
        g->unpack_alignment = value;
    else if (pname == GL_UNPACK_ROW_LENGTH)
        g->unpack_row_length = value;
    else if (pname == GL_PACK_ALIGNMENT)
        g->pack_alignment = value;
    else if (pname == GL_PACK_ROW_LENGTH)
        g->pack_row_length = value;
    else if (pname == 0x0CF1)          /* GL_UNPACK_LSB_FIRST */
        g->unpack_lsb_first = value != 0;
}

/* the pixel transfer (what an image's values go through on their way in or out): the identity is
 * all there is, a scale of 1 (GL_RED_SCALE 0x0D14 and its like, GL_DEPTH_SCALE 0x0D1E) and
 * everything else 0. Descent 3 asks for the function at its start and never calls it. */
void glPixelTransferf(GLenum pname, GLfloat value)
{
    int scale = pname == 0x0D14 || pname == 0x0D18 || pname == 0x0D1A || pname == 0x0D1C || pname == 0x0D1E;
    if (value != (scale ? 1.0f : 0.0f))
        pnd_gl_unsupported("glPixelTransfer");
}

void glPixelTransferi(GLenum pname, GLint value) { glPixelTransferf(pname, (GLfloat)value); }

void glHint(GLenum target, GLenum mode) { (void)target, (void)mode; }
void glFlush(void) {}
void glFinish(void) { ord_flush(); }    /* the ordered set collected so far is drawn (SPEC 4.6) */

/* ---- ordered translucency and window-space vertices (SPEC 4.6, 4.7; gl_order.c) */

void glOrderKeyfPND(GLfloat key)
{
    LISTED(L_ORDER_KEY, key);
    g->cur_key = key, g->cur_key_set = 1;
}

void glOrderParameterfPND(GLenum pname, GLfloat value)
{
    LISTED(L_ORDER_PARAM, pname, value);
    if (pname == GL_ORDER_SHALLOW_PND)
        g->ord_shallow = value;
    else if (pname == GL_ORDER_DEEP_PND)
        g->ord_deep = value;
    else if (pname == GL_ORDER_CUTS_PND)
        g->ord_cuts = value;
    else if (pname == GL_ORDER_PARTS_PND)
        g->ord_parts = value;
}

void glWindowOriginPND(GLenum origin)
{
    LISTED(L_WINDOW_ORIGIN, origin);
    if (origin == GL_LOWER_LEFT || origin == GL_UPPER_LEFT)
        g->win_origin = origin;
}

void glCullMinAreaPND(GLfloat area)
{
    LISTED(L_CULL_MIN_AREA, area);
    g->min_area = area;
    ext_update();
}
GLenum glGetError(void) { return 0; }

void glClear(GLbitfield mask)
{
    LISTED(L_CLEAR, mask);
    if (mask & GL_ACCUM_BUFFER_BIT)
        accum_clear_buffer();           /* the accumulation buffer, on the CPU (gl_pixel.c) */
    if ((mask & GL_COLOR_BUFFER_BIT) && g->fbo_alias && fbo_presenting() && !(mask &= ~(GLbitfield)GL_COLOR_BUFFER_BIT))
        return;
    clear_now(mask, rgba_pack(g->clear_color));
}

/* glClear's work after its list and the accumulation buffer, with the color word given (a
 * window-filling rectangle's: gl_draw.c, rect_clear, SPEC 4.8) */
void clear_now(GLbitfield mask, uint32_t color)
{
    flush_draw();
    uint32_t m = (mask & GL_COLOR_BUFFER_BIT ? 1 : 0) | (mask & GL_DEPTH_BUFFER_BIT ? 2 : 0) | (mask & GL_STENCIL_BUFFER_BIT ? 4 : 0);
    {
        /* depth or stencil values a later draw could test against (a read ends the part drawn and
         * would lose them, gl_draw.c read_surface): none after a whole clear to the start values */
        int all = !ON(CAP_SCISSOR_TEST) || (g->scissor[0] <= 0 && g->scissor[1] <= 0 && g->scissor[0] + g->scissor[2] >= g->width
                                             && g->scissor[1] + g->scissor[3] >= g->height);
        if ((m & 2) && g->depth_mask)
            g->z_live = !(all && g->clear_depth >= 1.0);
        if ((m & 4) && (g->st_wmask & 0xFFu))
            g->s_live = !(all && (g->st_wmask & 0xFFu) == 0xFFu && !(g->clear_stencil & 0xFF)) || (g->s_live && (g->st_wmask & 0xFFu) != 0xFFu);
    }
    if (m & 2) {
        /* the whole depth buffer to 1, what a depth layer can stand for (gl_draw.c, zl_clear);
         * any other clear of the depth leaves values a later one has to clear for real */
        int whole = !ON(CAP_SCISSOR_TEST) || (g->scissor[0] <= 0 && g->scissor[1] <= 0 && g->scissor[0] + g->scissor[2] >= g->width
                                               && g->scissor[1] + g->scissor[3] >= g->height);
        if (!g->rt_tex && whole && g->depth_mask && g->clear_depth >= 1.0) {
            if (m != 2)
                zl_whole();             /* with another buffer: a clear, and the layers start over behind it */
            else if (zl_clear()) {
                g->st.clears++;
                return;
            }
        } else
            g->zl_drawn = 1;
    }
    long d = rne(zl_map(clamp01(g->clear_depth)) * 16777215);
    uint32_t dv = (uint32_t)(d < 0 ? 0 : d > 0xFFFFFF ? 0xFFFFFF : d);
    if (clear_defer(m, color, dv, (uint32_t)g->clear_stencil & 0xFF)) {
        g->st.clears++;
        return;
    }
    /* by the scissor alone, not the viewport that the draws' registers are cut to (sync_scissor) */
    set_reg(R_SCISSOR_MIN, g->sc_plain[0]);
    set_reg(R_SCISSOR_MAX, g->sc_plain[1]);
    clear_emit(m, color, dv, (uint32_t)g->clear_stencil & 0xFF);
    sync_scissor();
    g->st.clears++;
}

/* a clear's packets: its values, the clear (glClear, and the clear that was held back: gl_draw.c) */
void clear_emit(uint32_t m, uint32_t color, uint32_t dv, uint32_t stencil)
{
    set_reg(R_CLEAR_COLOR, color);
    set_reg(R_CLEAR_DEPTH, dv);
    set_reg(R_CLEAR_STENCIL, stencil);
    uint32_t w = (OP_CLEAR << 24) | (m << 16);
    cmd_simple(&w, 1);
    if (g->snap_dirty)
        g->snaps++, g->snap_dirty = 0;
}

/* ----------------------------------------------------------------- fog */

void glFogf(GLenum pname, GLfloat v)
{
    LISTED(L_FOGF, pname, v);
    if (pname == GL_FOG_MODE)
        g->fog_mode = (GLenum)(long)v;
    else if (pname == GL_FOG_COORDINATE_SOURCE)
        g->fog_src = (GLenum)(long)v;
    else if (pname == GL_FOG_DENSITY)
        g->fog_density = v;
    else if (pname == GL_FOG_START)
        g->fog_start = v;
    else if (pname == GL_FOG_END)
        g->fog_end = v;
}

void glFogi(GLenum pname, GLint v)
{
    LISTED(L_FOGI, pname, v);
    if (pname == GL_FOG_MODE)
        g->fog_mode = (GLenum)v;
    else if (pname == GL_FOG_COORDINATE_SOURCE)
        g->fog_src = (GLenum)v;
    else if (pname == GL_FOG_DENSITY)
        g->fog_density = v;
    else if (pname == GL_FOG_START)
        g->fog_start = v;
    else if (pname == GL_FOG_END)
        g->fog_end = v;
}

void glFogfv(GLenum pname, const GLfloat *v)
{
    if (pname == GL_FOG_COLOR)
        LISTEDV(L_FOGFV, 4, v, pname);
    if (pname == GL_FOG_COLOR) {
        set4(g->fog_color, v[0], v[1], v[2], v[3]);
        sync_fog();
    } else
        glFogf(pname, v[0]);
}

void glFogiv(GLenum pname, const GLint *v)
{
    if (pname == GL_FOG_COLOR)
        LISTEDV(L_FOGFV, 4, v, pname);
    if (pname == GL_FOG_COLOR) {
        set4(g->fog_color, v[0], v[1], v[2], v[3]);
        sync_fog();
    } else
        glFogi(pname, v[0]);
}

/* The fog coordinate (OpenGL 1.4): with GL_FOG_COORDINATE_SOURCE at GL_FOG_COORDINATE a vertex's
 * fog is computed from the value glFogCoord or the fog coordinate array gave it, in place of its
 * distance. The factor is the driver's (SPEC F11: per vertex), so this is all of it. */
void glFogCoordd(GLdouble coord)
{
    LISTED(L_FOGCOORD, coord);
    g->cur_fogc = coord;
}

static double fog_at(double z);

double fog_factor(const double eye[4])
{
    return fog_at(fabs(eye[2]));
}

double fog_vertex(const double eye[4], double fogc)
{
    return fog_at(fabs(g->fog_src == GL_FOG_COORDINATE ? fogc : eye[2]));
}

static double fog_at(double z)
{
    if (!ON(CAP_FOG))
        return 255;
    double f;
    if (g->fog_mode == GL_LINEAR) {
        double d = g->fog_end - g->fog_start;
        f = d != 0 ? (g->fog_end - z) / d : 1.0;
    } else if (g->fog_mode == GL_EXP)
        f = exp(-g->fog_density * z);
    else
        f = exp(-pow(g->fog_density * z, 2.0));
    return to_u8(f);
}

/* ------------------------------------------------------------ lighting */

static int nvals(GLenum pname)
{
    switch (pname) {
    case GL_AMBIENT: case GL_DIFFUSE: case GL_SPECULAR: case GL_POSITION: case GL_EMISSION:
    case GL_AMBIENT_AND_DIFFUSE: case GL_LIGHT_MODEL_AMBIENT:
        return 4;
    case GL_SPOT_DIRECTION:
        return 3;
    }
    return 1;
}

static void lightv(GLenum lt, GLenum pname, const double *v)
{
    if (lt < GL_LIGHT0 || lt >= GL_LIGHT0 + 8)
        return;
    light *L = &g->lights[lt - GL_LIGHT0];
    switch (pname) {
    case GL_AMBIENT: memcpy(L->ambient, v, 32); break;
    case GL_DIFFUSE: memcpy(L->diffuse, v, 32); break;
    case GL_SPECULAR: memcpy(L->specular, v, 32); break;
    case GL_POSITION: m_vec(mtop(&g->mv), v, L->position); break;
    case GL_SPOT_DIRECTION: {
        double d[4] = { v[0], v[1], v[2], 0.0 }, o[4];
        m_vec(mtop(&g->mv), d, o);
        memcpy(L->spot_dir, o, 24);
        break;
    }
    case GL_SPOT_EXPONENT: L->spot_exp = v[0]; break;
    case GL_SPOT_CUTOFF: L->spot_cutoff = v[0]; break;
    case GL_CONSTANT_ATTENUATION: L->att[0] = v[0]; break;
    case GL_LINEAR_ATTENUATION: L->att[1] = v[0]; break;
    case GL_QUADRATIC_ATTENUATION: L->att[2] = v[0]; break;
    }
}

void glLightfv(GLenum lt, GLenum pname, const GLfloat *v)
{
    LISTEDV(L_LIGHTFV, nvals(pname), v, lt, pname);
    double d[4] = { 0 };
    for (int i = 0; i < nvals(pname); i++)
        d[i] = v[i];
    lightv(lt, pname, d);
}

void glLightf(GLenum lt, GLenum pname, GLfloat v)
{
    LISTED(L_LIGHTF, lt, pname, v);
    if (nvals(pname) == 1) {
        double d[4] = { v };
        lightv(lt, pname, d);
    }
}

void glLighti(GLenum lt, GLenum pname, GLint v) { glLightf(lt, pname, (GLfloat)v); }

void glLightModelfv(GLenum pname, const GLfloat *v)
{
    LISTEDV(L_LIGHT_MODELFV, pname == GL_LIGHT_MODEL_AMBIENT ? 4 : 1, v, pname);
    if (pname == GL_LIGHT_MODEL_AMBIENT)
        set4(g->lm_ambient, v[0], v[1], v[2], v[3]);
    else if (pname == GL_LIGHT_MODEL_LOCAL_VIEWER)
        g->local_viewer = v[0] != 0;
    else if (pname == GL_LIGHT_MODEL_TWO_SIDE)
        g->two_side = v[0] != 0;
}

void glLightModelf(GLenum pname, GLfloat v)
{
    if (pname != GL_LIGHT_MODEL_AMBIENT)
        glLightModelfv(pname, &v);
}

void glLightModeli(GLenum pname, GLint v) { glLightModelf(pname, (GLfloat)v); }

static void materialv(GLenum face, GLenum pname, const double *v)
{
    for (int fi = 0; fi < 2; fi++) {
        if (!(face == GL_FRONT_AND_BACK || (face == GL_FRONT && fi == 0) || (face != GL_FRONT && face != GL_FRONT_AND_BACK && fi == 1)))
            continue;
        material *M = &g->mat[fi];
        switch (pname) {
        case GL_AMBIENT: memcpy(M->ambient, v, 32); break;
        case GL_DIFFUSE: memcpy(M->diffuse, v, 32); break;
        case GL_AMBIENT_AND_DIFFUSE: memcpy(M->ambient, v, 32); memcpy(M->diffuse, v, 32); break;
        case GL_SPECULAR: memcpy(M->specular, v, 32); break;
        case GL_EMISSION: memcpy(M->emission, v, 32); break;
        case GL_SHININESS: M->shininess = v[0]; break;
        }
    }
}

/* A material set between glBegin and glEnd lights the vertices after it, those before keep the one
 * of their time (GL lights a vertex when it is given). The fast path lights a primitive's vertices
 * at glEnd: so the vertices given so far are lit now, with the material they were given under,
 * and the exact path takes the rest of the primitive (0.5.25: one program colours each building so
 * inside one glBegin, another each vertex, and both came out one colour). */
static void begin_to_exact(void)
{
    if (!g->in_begin_active || !g->cfg.fast || g->begin_exact)
        return;
    if (g->begin_f) {
        if (g->fbegin_n > g->rbegin_cap) {
            g->rbegin_cap = g->fbegin_n + 256;
            g->rbegin = realloc(g->rbegin, g->rbegin_cap * sizeof(rawv));
        }
        for (size_t i = 0; i < g->fbegin_n; i++) {
            const fattr *f = &g->fbegin[i];
            rawv *r = &g->rbegin[i];
            for (int k = 0; k < 4; k++)
                r->pos[k] = f->pos[k], r->color[k] = f->color[k], r->tex[0][k] = f->tex[0][k], r->tex[1][k] = f->tex[1][k];
            for (int k = 0; k < 3; k++)
                r->normal[k] = f->normal[k];
            r->fogc = g->cur_fogc;
            r->has_key = 0;
        }
        g->rbegin_n = g->fbegin_n;
        g->fbegin_n = 0;
        g->begin_f = 0;
    }
    if (g->rbegin_n > g->begin_cap) {
        g->begin_cap = g->rbegin_n + 256;
        g->begin = realloc(g->begin, g->begin_cap * sizeof(vtx));
    }
    for (size_t i = 0; i < g->rbegin_n; i++) {
        rawv *r = &g->rbegin[i];
        make_vertex(r->pos, r->normal, r->color, (const double (*)[4])r->tex, r->fogc, &g->begin[i]);
        g->begin[i].key = r->key, g->begin[i].has_key = (int8_t)r->has_key;
    }
    g->begin_n = g->rbegin_n;
    g->rbegin_n = 0;
    g->begin_exact = 1;
}

void glMaterialfv(GLenum face, GLenum pname, const GLfloat *v)
{
    LISTEDV(L_MATERIALFV, nvals(pname), v, face, pname);
    begin_to_exact();
    double d[4] = { 0 };
    for (int i = 0; i < nvals(pname); i++)
        d[i] = v[i];
    materialv(face, pname, d);
}

void glMaterialf(GLenum face, GLenum pname, GLfloat v)
{
    LISTED(L_MATERIALF, face, pname, v);
    begin_to_exact();
    if (nvals(pname) == 1) {
        double d[4] = { v };
        materialv(face, pname, d);
    }
}

void glColorMaterial(GLenum face, GLenum mode)
{
    LISTED(L_COLOR_MATERIAL, face, mode);
    g->cm_face = face, g->cm_mode = mode;
}

static void material_for(int fi, const double color[4], const double **amb, const double **dif,
                         const double **spec, const double **emi, double *shin)
{
    material *M = &g->mat[fi];
    *amb = M->ambient, *dif = M->diffuse, *spec = M->specular, *emi = M->emission, *shin = M->shininess;
    if (ON(CAP_COLOR_MATERIAL) && (g->cm_face == GL_FRONT_AND_BACK || (g->cm_face == GL_FRONT) == (fi == 0))) {
        switch (g->cm_mode) {
        case GL_AMBIENT_AND_DIFFUSE: *amb = color, *dif = color; break;
        case GL_AMBIENT: *amb = color; break;
        case GL_DIFFUSE: *dif = color; break;
        case GL_SPECULAR: *spec = color; break;
        case GL_EMISSION: *emi = color; break;
        }
    }
}

void light_vertex(const double eye[3], const double nn[3], const double color[4], int back, double out[4])
{
    const double *amb_m, *dif_m, *spec_m, *emi_m;
    double shin, n[3] = { nn[0], nn[1], nn[2] };
    material_for(back ? 1 : 0, color, &amb_m, &dif_m, &spec_m, &emi_m, &shin);
    if (back)
        n[0] = -n[0], n[1] = -n[1], n[2] = -n[2];
    double r[3];
    for (int i = 0; i < 3; i++)
        r[i] = emi_m[i] + g->lm_ambient[i] * amb_m[i];
    for (int li = 0; li < 8; li++) {
        if (!ON(CAP_LIGHT0 + li))
            continue;
        light *L = &g->lights[li];
        double vp[3], att;
        if (L->position[3] == 0.0) {
            v3_normalize(L->position, vp);
            att = 1.0;
        } else {
            double d[3] = { L->position[0] / L->position[3] - eye[0], L->position[1] / L->position[3] - eye[1],
                            L->position[2] / L->position[3] - eye[2] };
            double dist = sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            v3_normalize(d, vp);
            double den = L->att[0] + L->att[1] * dist + L->att[2] * dist * dist;
            att = den > 0 ? 1.0 / den : 1.0;
        }
        double spot = 1.0;
        if (L->spot_cutoff != 180.0) {
            double sd[3];
            v3_normalize(L->spot_dir, sd);
            double cosang = -(vp[0] * sd[0] + vp[1] * sd[1] + vp[2] * sd[2]);
            if (cosang < cos(L->spot_cutoff * DEG2RAD))
                spot = 0.0;
            else
                spot = L->spot_exp > 0 ? pow(0.0 > cosang ? 0.0 : cosang, L->spot_exp) : 1.0;
        }
        if (att * spot == 0.0)
            continue;
        double ndl = n[0] * vp[0] + n[1] * vp[1] + n[2] * vp[2];
        ndl = ndl > 0.0 ? ndl : 0.0;
        double specf = 0.0;
        if (ndl > 0.0 && shin >= 0.0
            && (spec_m[0] * L->specular[0] > 0 || spec_m[1] * L->specular[1] > 0 || spec_m[2] * L->specular[2] > 0)) {
            double ve[3], h[3];
            if (g->local_viewer) {
                double e[3] = { -eye[0], -eye[1], -eye[2] };
                v3_normalize(e, ve);
            } else
                ve[0] = 0.0, ve[1] = 0.0, ve[2] = 1.0;
            double hv[3] = { vp[0] + ve[0], vp[1] + ve[1], vp[2] + ve[2] };
            v3_normalize(hv, h);
            double ndh = n[0] * h[0] + n[1] * h[1] + n[2] * h[2];
            ndh = ndh > 0.0 ? ndh : 0.0;
            specf = shin > 0 ? pow(ndh, shin) : (ndh > 0 ? 1.0 : 0.0);
        }
        for (int i = 0; i < 3; i++)
            r[i] += att * spot * (L->ambient[i] * amb_m[i] + ndl * L->diffuse[i] * dif_m[i]
                                  + specf * L->specular[i] * spec_m[i]);
    }
    out[0] = clamp01(r[0]), out[1] = clamp01(r[1]), out[2] = clamp01(r[2]), out[3] = clamp01(dif_m[3]);
}

/* ------------------------------------------------------ immediate mode */

void glColor4d(GLdouble r, GLdouble gg, GLdouble b, GLdouble a)
{
    LISTED(L_COLOR, r, gg, b, a);
    set4(g->cur_color, r, gg, b, a);
}
/* every color call through glColor4d, which a list being compiled records (0.5.25: glColor3f,
 * glColor3d, the vector and the byte forms set the color without it, so a list lost them and
 * compiling one changed the current color: a program drew its room, a list of glColor3f quads,
 * in the color of the last fish) */
void glColor3d(GLdouble r, GLdouble gg, GLdouble b) { glColor4d(r, gg, b, 1.0); }
void glColor4dv(const GLdouble *v) { glColor4d(v[0], v[1], v[2], v[3]); }
void glColor3dv(const GLdouble *v) { glColor4d(v[0], v[1], v[2], 1.0); }
void glColor4f(GLfloat r, GLfloat gg, GLfloat b, GLfloat a) { glColor4d(r, gg, b, a); }
void glColor3f(GLfloat r, GLfloat gg, GLfloat b) { glColor3d(r, gg, b); }
void glColor4fv(const GLfloat *v) { glColor4d(v[0], v[1], v[2], v[3]); }
void glColor3fv(const GLfloat *v) { glColor3d(v[0], v[1], v[2]); }
void glColor4ub(GLubyte r, GLubyte gg, GLubyte b, GLubyte a) { glColor4d(r / 255.0, gg / 255.0, b / 255.0, a / 255.0); }
void glColor3ub(GLubyte r, GLubyte gg, GLubyte b) { glColor4ub(r, gg, b, 255); }
void glColor4ubv(const GLubyte *v) { glColor4ub(v[0], v[1], v[2], v[3]); }
void glColor3ubv(const GLubyte *v) { glColor4ub(v[0], v[1], v[2], 255); }

void glNormal3d(GLdouble x, GLdouble y, GLdouble z)
{
    LISTED(L_NORMAL, x, y, z);
    g->cur_normal[0] = x, g->cur_normal[1] = y, g->cur_normal[2] = z;
}

void glNormal3dv(const GLdouble *v) { glNormal3d(v[0], v[1], v[2]); }
void glNormal3f(GLfloat x, GLfloat y, GLfloat z) { glNormal3d(x, y, z); }
void glNormal3fv(const GLfloat *v) { glNormal3d(v[0], v[1], v[2]); }
void glTexCoord2d(GLdouble s, GLdouble t)
{
    LISTED(L_TEXCOORD2, s, t);
    set4(g->cur_tex[0], s, t, 0.0, 1.0);
}
void glTexCoord2dv(const GLdouble *v) { glTexCoord2d(v[0], v[1]); }
void glTexCoord2f(GLfloat s, GLfloat t) { glTexCoord2d(s, t); }
void glTexCoord2fv(const GLfloat *v) { glTexCoord2d(v[0], v[1]); }
void glTexCoord2i(GLint s, GLint t) { glTexCoord2d(s, t); }
void glTexCoord4f(GLfloat s, GLfloat t, GLfloat r, GLfloat q)
{
    LISTED(L_TEXCOORD4, s, t, r, q);
    set4(g->cur_tex[0], s, t, r, q);
    if (q != 1.0f)
        g->q_seen = 1;
}
void glTexCoord4fv(const GLfloat *v) { glTexCoord4f(v[0], v[1], v[2], v[3]); }

void glTexCoord3f(GLfloat s, GLfloat t, GLfloat r)
{
    LISTED(L_TEXCOORD3, s, t, r);
    set4(g->cur_tex[0], s, t, r, 1.0);
}

void glMultiTexCoord2f(GLenum unit, GLfloat s, GLfloat t)
{
    LISTED(L_MULTITEXCOORD, unit, s, t);
    unsigned u = unit - GL_TEXTURE0;
    if (u < 2)
        set4(g->cur_tex[u], s, t, 0.0, 1.0);
}

void glMultiTexCoord2fv(GLenum unit, const GLfloat *v) { glMultiTexCoord2f(unit, v[0], v[1]); }
void glMultiTexCoord2fARB(GLenum unit, GLfloat s, GLfloat t) { glMultiTexCoord2f(unit, s, t); }
void glMultiTexCoord2fvARB(GLenum unit, const GLfloat *v) { glMultiTexCoord2f(unit, v[0], v[1]); }

/* all four coordinates of a unit (in a list the same call as the two, with five values) */
void glMultiTexCoord4f(GLenum unit, GLfloat s, GLfloat t, GLfloat r, GLfloat q)
{
    LISTED(L_MULTITEXCOORD, unit, s, t, r, q);
    unsigned u = unit - GL_TEXTURE0;
    if (u < 2)
        set4(g->cur_tex[u], s, t, r, q);
    if (u < 2 && q != 1.0f)
        g->q_seen = 1;
}

void glMultiTexCoord4fv(GLenum unit, const GLfloat *v) { glMultiTexCoord4f(unit, v[0], v[1], v[2], v[3]); }
void glMultiTexCoord4fARB(GLenum unit, GLfloat s, GLfloat t, GLfloat r, GLfloat q) { glMultiTexCoord4f(unit, s, t, r, q); }
void glMultiTexCoord4fvARB(GLenum unit, const GLfloat *v) { glMultiTexCoord4f(unit, v[0], v[1], v[2], v[3]); }

void glBegin(GLenum mode)
{
    LISTED(L_BEGIN, mode);
    g->in_begin = mode;
    g->in_begin_active = 1;
    g->begin_exact = 0;
    g->begin_n = 0;
    g->rbegin_n = 0;
    g->fbegin_n = 0;
    /* what decides the path cannot change before glEnd: the fast path's vertices then go into
     * fbegin in binary32 at once (stored as binary64 and converted at glEnd, they took Half-Life's
     * 3,700 vertices a frame two copies), but those with generated coordinates (texgen in binary64) */
    g->q_seen = g->cur_tex[0][3] != 1.0 || g->cur_tex[1][3] != 1.0;
    g->begin_f = g->cfg.fast && fast_mode(mode, 1) && !TEXGEN_ON(0) && !TEXGEN_ON(1);
}

/* the current attributes and pos as the fast path's binary32 vertex (raw_to_f's conversions) */
static void push_f(double x, double y, double z, double w)
{
    if (g->fbegin_n == g->fbegin_cap) {
        g->fbegin_cap = g->fbegin_cap ? 2 * g->fbegin_cap : 256;
        g->fbegin = realloc(g->fbegin, g->fbegin_cap * sizeof(fattr));
    }
    fattr *f = &g->fbegin[g->fbegin_n++];
    f->pos[0] = (float)x, f->pos[1] = (float)y, f->pos[2] = (float)z, f->pos[3] = (float)w;
    for (int i = 0; i < 3; i++)
        f->normal[i] = (float)g->cur_normal[i];
    for (int i = 0; i < 4; i++)
        f->color[i] = (float)g->cur_color[i];
    for (int u = 0; u < 2; u++)
        for (int i = 0; i < 4; i++)
            f->tex[u][i] = (float)g->cur_tex[u][i];
}

void glVertex4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w)
{
    LISTED(L_VERTEX, x, y, z, w);
    if (!g->in_begin_active)
        return;
    if (g->begin_f) {
        push_f(x, y, z, w);
        return;
    }
    if (g->cfg.fast && !g->begin_exact) {
        /* attributes now, the transformation at glEnd (with the exact path for lines) */
        if (g->rbegin_n == g->rbegin_cap) {
            g->rbegin_cap = g->rbegin_cap ? 2 * g->rbegin_cap : 256;
            g->rbegin = realloc(g->rbegin, g->rbegin_cap * sizeof(rawv));
        }
        rawv *r = &g->rbegin[g->rbegin_n++];
        r->pos[0] = x, r->pos[1] = y, r->pos[2] = z, r->pos[3] = w;
        memcpy(r->normal, g->cur_normal, sizeof r->normal);
        memcpy(r->color, g->cur_color, sizeof r->color);
        memcpy(r->tex, g->cur_tex, sizeof r->tex);
        r->fogc = g->cur_fogc;
        r->key = g->cur_key, r->has_key = g->cur_key_set;
        return;
    }
    if (g->begin_n == g->begin_cap) {
        g->begin_cap = g->begin_cap ? 2 * g->begin_cap : 256;
        g->begin = realloc(g->begin, g->begin_cap * sizeof(vtx));
    }
    double pos[4] = { x, y, z, w };
    vtx *v = &g->begin[g->begin_n++];
    make_vertex(pos, g->cur_normal, g->cur_color, (const double (*)[4])g->cur_tex, g->cur_fogc, v);
    v->key = g->cur_key, v->has_key = (int8_t)g->cur_key_set;
}

void glVertex4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w) { glVertex4d(x, y, z, w); }
void glVertex3f(GLfloat x, GLfloat y, GLfloat z) { glVertex4d(x, y, z, 1.0); }
void glVertex2f(GLfloat x, GLfloat y) { glVertex4d(x, y, 0.0, 1.0); }
void glVertex3fv(const GLfloat *v) { glVertex4d(v[0], v[1], v[2], 1.0); }
void glVertex2fv(const GLfloat *v) { glVertex4d(v[0], v[1], 0.0, 1.0); }
void glVertex4fv(const GLfloat *v) { glVertex4d(v[0], v[1], v[2], v[3]); }
void glVertex3d(GLdouble x, GLdouble y, GLdouble z) { glVertex4d(x, y, z, 1.0); }
void glVertex2d(GLdouble x, GLdouble y) { glVertex4d(x, y, 0.0, 1.0); }
void glVertex3dv(const GLdouble *v) { glVertex4d(v[0], v[1], v[2], 1.0); }
void glVertex2dv(const GLdouble *v) { glVertex4d(v[0], v[1], 0.0, 1.0); }
void glVertex3i(GLint x, GLint y, GLint z) { glVertex4d(x, y, z, 1.0); }
void glVertex2i(GLint x, GLint y) { glVertex4d(x, y, 0.0, 1.0); }
void glVertex2s(GLshort x, GLshort y) { glVertex4d(x, y, 0.0, 1.0); }
void glVertex3s(GLshort x, GLshort y, GLshort z) { glVertex4d(x, y, z, 1.0); }
void glVertex2iv(const GLint *v) { glVertex4d(v[0], v[1], 0.0, 1.0); }
void glVertex3iv(const GLint *v) { glVertex4d(v[0], v[1], v[2], 1.0); }
void glVertex2sv(const GLshort *v) { glVertex4d(v[0], v[1], 0.0, 1.0); }
void glVertex3sv(const GLshort *v) { glVertex4d(v[0], v[1], v[2], 1.0); }

void glEnd(void)
{
    LISTED0(L_END);
    if (!g->in_begin_active)
        return;
    g->in_begin_active = 0;
    if (rect_clear_begin())             /* window-filling rectangles: a clear (SPEC 4.8) */
        return;
    if (g->cfg.fast && !g->begin_exact) {
        if (g->begin_f && fast_mode(g->in_begin, 1)) {
            fast_draw_f(g->in_begin, g->fbegin, g->fbegin_n);
            g->fbegin_n = 0;
            return;
        }
        if (g->begin_f) {
            /* a state changed inside glBegin and glEnd after all: the vertices as binary64 */
            if (g->fbegin_n > g->rbegin_cap) {
                g->rbegin_cap = g->fbegin_n + 256;
                g->rbegin = realloc(g->rbegin, g->rbegin_cap * sizeof(rawv));
            }
            for (size_t i = 0; i < g->fbegin_n; i++) {
                const fattr *f = &g->fbegin[i];
                rawv *r = &g->rbegin[i];
                for (int k = 0; k < 4; k++)
                    r->pos[k] = f->pos[k], r->color[k] = f->color[k], r->tex[0][k] = f->tex[0][k], r->tex[1][k] = f->tex[1][k];
                for (int k = 0; k < 3; k++)
                    r->normal[k] = f->normal[k];
                r->fogc = g->cur_fogc;
                r->has_key = 0;
            }
            g->rbegin_n = g->fbegin_n;
            g->fbegin_n = 0;
        }
        if (fast_mode(g->in_begin, 1)) {
            fast_draw_raw(g->in_begin, g->rbegin, g->rbegin_n);
            g->rbegin_n = 0;
            return;
        }
        if (g->rbegin_n > g->begin_cap) {
            g->begin_cap = g->rbegin_n + 256;
            g->begin = realloc(g->begin, g->begin_cap * sizeof(vtx));
        }
        for (size_t i = 0; i < g->rbegin_n; i++) {
            rawv *r = &g->rbegin[i];
            make_vertex(r->pos, r->normal, r->color, (const double (*)[4])r->tex, r->fogc, &g->begin[i]);
            g->begin[i].key = r->key, g->begin[i].has_key = (int8_t)r->has_key;
        }
        g->begin_n = g->rbegin_n;
        g->rbegin_n = 0;
    }
    vtx **vp = malloc((g->begin_n + 1) * sizeof *vp);
    for (size_t i = 0; i < g->begin_n; i++)
        vp[i] = &g->begin[i];
    draw_primitives(g->in_begin, vp, g->begin_n);
    free(vp);
    g->begin_n = 0;
}

void glRectf(GLfloat x1, GLfloat y1, GLfloat x2, GLfloat y2)
{
    glBegin(GL_QUADS);
    glVertex2f(x1, y1);
    glVertex2f(x2, y1);
    glVertex2f(x2, y2);
    glVertex2f(x1, y2);
    glEnd();
}

void glRecti(GLint x1, GLint y1, GLint x2, GLint y2) { glRectf(x1, y1, x2, y2); }

void glActiveTexture(GLenum unit)
{
    LISTED(L_ACTIVE_TEXTURE, unit);
    g->active_unit = (int)(unit - GL_TEXTURE0) & 1;
}
void glClientActiveTexture(GLenum unit) { g->client_unit = (int)(unit - GL_TEXTURE0) & 1; }
void glActiveTextureARB(GLenum unit) { glActiveTexture(unit); }
void glClientActiveTextureARB(GLenum unit) { glClientActiveTexture(unit); }

/* --------------------------------------- attribute stacks (desktop GL 1.x; not in ES 1.1) */

/* glPushAttrib saves the state of the groups in its mask; glPopAttrib restores the groups it
 * saved in the driver model's order (driver.py ATTRIB_GROUPS), each with its enable flags,
 * GL_ENABLE_BIT all of them, and then brings the core's registers up to date. */
#define ATTRIB_MAX 16

typedef struct {
    GLbitfield mask;
    uint32_t enabled;
    uint8_t texgen_on;
    int ord_on, win_on;
    double cur_color[4], cur_normal[3], cur_tex[2][4], cur_fogc, cur_key;
    int cur_key_set;
    double min_area;
    double rp_pos[4], rp_color[4], rp_tex[4], rp_dist;
    int rp_valid;
    double pixel_zoom[2];
    int read_front;
    int stipple_on, stipple_factor;
    uint16_t stipple_pattern;
    int pstipple_on;
    uint8_t pstipple[128];
    double accum_clear[4];
    double point_size, pt_min, pt_max, pt_fade, pt_att[3];
    int sprite_on, coord_replace[2];
    double line_width;
    GLenum cull_face, front_face, poly_mode[2];
    double poly_offset[2];
    light lights[8];
    material mat[2];
    double lm_ambient[4];
    int local_viewer, two_side;
    GLenum cm_mode, cm_face;
    int shade_flat;
    GLenum fog_mode, fog_src;
    double fog_density, fog_start, fog_end, fog_color[4];
    GLenum depth_func;
    int depth_mask;
    double clear_depth;
    GLenum st_func, st_sfail, st_dpfail, st_dppass;
    GLint st_ref, clear_stencil;
    GLuint st_cmask, st_wmask;
    double viewport[4], vp_user[4], depth_range[2];
    GLenum matrix_mode;
    double user_plane[MAX_CLIP_PLANES][4];
    GLenum alpha_func;
    double alpha_ref;
    GLenum blend_src, blend_dst, blend_eq;
    double blend_color[4];
    GLenum logic_op;
    int color_mask[4];
    double clear_color[4];
    GLuint unit_tex[2];
    texenv env[2];
    texgen tg[2];
    int active_unit;
    int scissor[4], sc_user[4];
    double sample_coverage;
    int sample_invert, gl_multisample;
    GLuint list_base;
} attrib;

static attrib attrib_stack[ATTRIB_MAX];
static int n_attrib;

/* the groups' fields between the context and a saved record, and each group's enable flags */
static void attrib_groups(attrib *a, int save)
{
#define F(f) (save ? memcpy(&a->f, &g->f, sizeof a->f) : memcpy(&g->f, &a->f, sizeof g->f))
#define CAPS(c) (save ? 0 : (g->enabled = (g->enabled & ~(uint32_t)(c)) | (a->enabled & (uint32_t)(c))))
    GLbitfield m = a->mask;
    if (m & GL_CURRENT_BIT)
        F(cur_color), F(cur_normal), F(cur_tex), F(cur_fogc), F(cur_key), F(cur_key_set), F(rp_pos), F(rp_color),
            F(rp_tex), F(rp_dist), F(rp_valid);
    if (m & GL_PIXEL_MODE_BIT)
        F(pixel_zoom), F(read_front);
    if (m & GL_POINT_BIT)
        F(point_size), F(pt_min), F(pt_max), F(pt_fade), F(pt_att), F(sprite_on), F(coord_replace);
    if (m & GL_LINE_BIT)
        F(line_width), F(stipple_on), F(stipple_factor), F(stipple_pattern);
    if (m & GL_POLYGON_BIT)
        F(cull_face), F(front_face), F(poly_offset), F(poly_mode), F(pstipple_on), F(min_area),
            CAPS(CAPB(CAP_CULL_FACE) | CAPB(CAP_POLYGON_OFFSET_FILL));
    if (m & GL_POLYGON_STIPPLE_BIT) {
        F(pstipple);
        if (!save)
            g->pstipple_dirty = 1;
    }
    if (m & GL_ACCUM_BUFFER_BIT)
        F(accum_clear);
    if (m & GL_LIGHTING_BIT)
        F(lights), F(mat), F(lm_ambient), F(local_viewer), F(two_side), F(cm_mode), F(cm_face), F(shade_flat),
            CAPS(CAPB(CAP_LIGHTING) | CAPB(CAP_COLOR_MATERIAL) | (0xFFu << CAP_LIGHT0));
    if (m & GL_FOG_BIT)
        F(fog_mode), F(fog_src), F(fog_density), F(fog_start), F(fog_end), F(fog_color), CAPS(CAPB(CAP_FOG));
    if (m & GL_DEPTH_BUFFER_BIT)
        F(depth_func), F(depth_mask), F(clear_depth), CAPS(CAPB(CAP_DEPTH_TEST));
    if (m & GL_STENCIL_BUFFER_BIT)
        F(st_func), F(st_ref), F(st_cmask), F(st_wmask), F(st_sfail), F(st_dpfail), F(st_dppass), F(clear_stencil),
            CAPS(CAPB(CAP_STENCIL_TEST));
    if (m & GL_VIEWPORT_BIT)
        F(viewport), F(vp_user), F(depth_range);
    if (m & GL_TRANSFORM_BIT)
        F(matrix_mode), F(user_plane),
            CAPS(CAPB(CAP_NORMALIZE) | CAPB(CAP_RESCALE_NORMAL) | (((1u << MAX_CLIP_PLANES) - 1) << CAP_CLIP0));
    if (m & GL_COLOR_BUFFER_BIT)
        F(alpha_func), F(alpha_ref), F(blend_src), F(blend_dst), F(blend_eq), F(blend_color), F(logic_op),
            F(color_mask), F(clear_color), CAPS(CAPB(CAP_ALPHA_TEST) | CAPB(CAP_BLEND) | CAPB(CAP_COLOR_LOGIC_OP));
    if (m & GL_TEXTURE_BIT)
        F(unit_tex), F(env), F(tg), F(texgen_on), F(active_unit), CAPS(CAPB(CAP_TEX2D0) | CAPB(CAP_TEX2D1));
    if (m & GL_SCISSOR_BIT)
        F(scissor), F(sc_user), CAPS(CAPB(CAP_SCISSOR_TEST));
    if (m & GL_LIST_BIT)
        F(list_base);
    if (m & GL_MULTISAMPLE_BIT)
        F(sample_coverage), F(sample_invert), F(gl_multisample),
            CAPS(CAPB(CAP_SAMPLE_ALPHA_TO_COVERAGE) | CAPB(CAP_SAMPLE_COVERAGE));
#undef F
#undef CAPS
}

void glPushAttrib(GLbitfield mask)
{
    LISTED(L_PUSH_ATTRIB, mask);
    if (n_attrib == ATTRIB_MAX) {
        pnd_gl_unsupported("glPushAttrib: stack overflow");
        return;
    }
    attrib *a = &attrib_stack[n_attrib++];
    a->mask = mask;
    a->enabled = g->enabled;
    a->texgen_on = g->texgen_on;
    a->stipple_on = g->stipple_on;
    a->pstipple_on = g->pstipple_on;
    a->sprite_on = g->sprite_on;
    a->ord_on = g->ord_on, a->win_on = g->win_on;
    attrib_groups(a, 1);
}

void glPopAttrib(void)
{
    LISTED0(L_POP_ATTRIB);
    if (!n_attrib) {
        pnd_gl_unsupported("glPopAttrib: stack underflow");
        return;
    }
    attrib *a = &attrib_stack[--n_attrib];
    if ((a->mask & GL_ENABLE_BIT) && g->ord_on && !a->ord_on)
        ord_flush();                    /* the capability goes off: the set first (SPEC 4.6) */
    flush_draw();
    attrib_groups(a, 0);
    if (a->mask & GL_ENABLE_BIT)
        g->enabled = a->enabled, g->texgen_on = a->texgen_on, g->stipple_on = a->stipple_on,
        g->pstipple_on = a->pstipple_on, g->ord_on = a->ord_on, g->win_on = a->win_on, g->sprite_on = a->sprite_on;
    ext_update();
    sync_all_state();
}

typedef struct {
    GLbitfield mask;
    int unpack_alignment, unpack_row_length, pack_alignment;
    array_ptr arr_vertex, arr_normal, arr_color, arr_tex[2], arr_fog, arr_key, arr_psize;
    int client_unit;
} client_attrib;

static client_attrib client_stack[ATTRIB_MAX];
static int n_client;

int attrib_room(void)
{
    return n_attrib < ATTRIB_MAX && n_client < ATTRIB_MAX;
}

void glPushClientAttrib(GLbitfield mask)
{
    if (n_client == ATTRIB_MAX) {
        pnd_gl_unsupported("glPushClientAttrib: stack overflow");
        return;
    }
    client_attrib *c = &client_stack[n_client++];
    c->mask = mask;
    c->unpack_alignment = g->unpack_alignment, c->unpack_row_length = g->unpack_row_length;
    c->pack_alignment = g->pack_alignment;
    c->arr_vertex = g->arr_vertex, c->arr_normal = g->arr_normal, c->arr_color = g->arr_color;
    c->arr_tex[0] = g->arr_tex[0], c->arr_tex[1] = g->arr_tex[1], c->arr_fog = g->arr_fog, c->arr_key = g->arr_key;
    c->arr_psize = g->arr_psize;
    c->client_unit = g->client_unit;
}

void glPopClientAttrib(void)
{
    if (!n_client) {
        pnd_gl_unsupported("glPopClientAttrib: stack underflow");
        return;
    }
    client_attrib *c = &client_stack[--n_client];
    if (c->mask & GL_CLIENT_PIXEL_STORE_BIT)
        g->unpack_alignment = c->unpack_alignment, g->unpack_row_length = c->unpack_row_length,
        g->pack_alignment = c->pack_alignment;
    if (c->mask & GL_CLIENT_VERTEX_ARRAY_BIT) {
        g->arr_vertex = c->arr_vertex, g->arr_normal = c->arr_normal, g->arr_color = c->arr_color;
        g->arr_tex[0] = c->arr_tex[0], g->arr_tex[1] = c->arr_tex[1], g->arr_fog = c->arr_fog, g->arr_key = c->arr_key;
        g->arr_psize = c->arr_psize;
        g->client_unit = c->client_unit;
    }
}
