/* gl_pixel.c - Pixel rectangles (SPEC D41, D42, D44): the raster position (glRasterPos, glWindowPos),
 * the pixel zoom, glCopyPixels, copies from the framebuffer into textures by the core, glDrawPixels
 * and glBitmap, the polygon stipple and the accumulation buffer (the last three at the end).
 *
 * The raster position is a vertex transformed as any other (make_vertex: eye and clip coordinates,
 * its lit color, its texture coordinates after texgen and the texture matrix). It is valid when it
 * lies inside the view volume and inside every user clip plane enabled, and its window coordinates
 * come from the program's viewport and depth range. glWindowPos (OpenGL 1.4) sets the window
 * coordinates themselves, the current color and texture coordinates, and is always valid.
 *
 * glCopyPixels copies a rectangle of the surface read (the window, or the color buffer of the
 * framebuffer object bound to read) to the raster position of the color buffer drawn into, zoomed,
 * through the program's tests, blending, logic op and masks: X11 programs drawn through GL scroll and
 * turn parts of their window so (XCopyArea of the window onto itself). The core does
 * it in two passes, and the CPU does not wait: the part drawn so far ends (read_surface), a pass into
 * a texture of the driver's (CP_TEX, a render target) draws the rectangle into it from the
 * surface's memory (CPV_TEX: the surface's rows as a texture of format 8, as the back buffer kept
 * is drawn, D39), and the frame goes on with that texture drawn at the raster position, one
 * rectangle of nearest texels. The detour keeps a copy right where the rectangle and its place
 * overlap: the core renders a pass tile after tile and stores each before the next, so a pass that
 * drew from the surface it draws into would find the tiles before changed. The surface's rows must
 * be a power of two wide for the core to read them: a render target's are, the window's are with
 * the back buffer kept (gl_state.c, fb_stride_pick). Otherwise the CPU reads the rectangle
 * (read_frame) and it goes into a texture as an upload. Copies of depth and stencil are not taken.
 * GL's texturing and fog of a pixel rectangle's fragments are not applied: their texture is the
 * copy's. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gl_int.h"

/* names no program asks for (hud.c's 0x7FFE0001 and 2, splash.c's 3, gl_draw.c's 4) */
#define CP_TEX 0x7FFE0005u      /* the rectangle on its way (a render target) */
#define CPV_TEX 0x7FFE0006u     /* the surface read, as a texture */
#define CPU_TEX 0x7FFE0007u     /* the rectangle as the CPU read it */

/* ---- the raster position ---------------------------------------------------------------- */

void glRasterPos4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w)
{
    LISTED(L_RASTER_POS, x, y, z, w);
    const double pos[4] = { x, y, z, w };
    vtx v;
    make_clip_vertex(pos, g->cur_normal, g->cur_color, (const double (*)[4])g->cur_tex, g->cur_fogc, &v);
    const double *c = v.clip;
    int valid = c[3] > 0.0 && fabs(c[0]) <= c[3] && fabs(c[1]) <= c[3] && fabs(c[2]) <= c[3];
    for (int i = 0; valid && i < MAX_CLIP_PLANES; i++)
        if (ON(CAP_CLIP0 + i)) {
            const double *p = g->user_plane[i];
            valid = p[0] * v.eye[0] + p[1] * v.eye[1] + p[2] * v.eye[2] + p[3] * v.eye[3] >= 0.0;
        }
    g->rp_valid = valid;
    if (!valid)
        return;                         /* the rest of the raster state is undefined: kept */
    const double *vp = g->vp_user;
    double n = g->depth_range[0], f = g->depth_range[1];
    g->rp_pos[0] = vp[0] + (c[0] / c[3] + 1.0) * vp[2] * 0.5;
    g->rp_pos[1] = vp[1] + (c[1] / c[3] + 1.0) * vp[3] * 0.5;
    g->rp_pos[2] = n + (c[2] / c[3] + 1.0) * 0.5 * (f - n);
    g->rp_pos[3] = c[3];
    memcpy(g->rp_color, v.col, sizeof g->rp_color);
    g->rp_tex[0] = v.tex[0][0], g->rp_tex[1] = v.tex[0][1], g->rp_tex[2] = 0.0, g->rp_tex[3] = v.tex[0][2];
    g->rp_dist = g->fog_src == GL_FOG_COORDINATE ? g->cur_fogc
               : sqrt(v.eye[0] * v.eye[0] + v.eye[1] * v.eye[1] + v.eye[2] * v.eye[2]);
}

void glWindowPos3d(GLdouble x, GLdouble y, GLdouble z)
{
    LISTED(L_WINDOW_POS, x, y, z);
    double n = g->depth_range[0], f = g->depth_range[1], zc = z < 0.0 ? 0.0 : z > 1.0 ? 1.0 : z;
    g->rp_pos[0] = x, g->rp_pos[1] = y, g->rp_pos[2] = n + zc * (f - n), g->rp_pos[3] = 1.0;
    g->rp_valid = 1;
    for (int i = 0; i < 4; i++)
        g->rp_color[i] = g->cur_color[i] < 0.0 ? 0.0 : g->cur_color[i] > 1.0 ? 1.0 : g->cur_color[i];
    memcpy(g->rp_tex, g->cur_tex[0], sizeof g->rp_tex);
    g->rp_dist = g->fog_src == GL_FOG_COORDINATE ? g->cur_fogc : 0.0;
}

void glPixelZoom(GLfloat xfactor, GLfloat yfactor)
{
    LISTED(L_PIXEL_ZOOM, xfactor, yfactor);
    g->pixel_zoom[0] = xfactor, g->pixel_zoom[1] = yfactor;
}

/* ---- a pixel rectangle drawn ----------------------------------------------------------------- */

/* the color buffer drawn into, in the program's pixels: a render target's, or the program's window */
static void draw_size(int *w, int *h)
{
    if (g->rt_tex)
        *w = g->width, *h = g->height;
    else
        *w = g->win_w, *h = g->win_h;
}

/* where an image's texels are in a texture of TW x TH texels: the image's point (u, v), in its
 * pixels from its lower left corner, is the texel (s0 + u su, t0 + v tv) */
typedef struct {
    GLuint tex;
    int tw, th;
    double s0, t0, su, tv;
} texmap;

/* the image of W x H pixels at the raster position, zoomed, its texels by M. GL's fragments are
 * those whose centres lie inside the zoomed rectangle: the quad's corners are on the edges of the
 * pixels it covers, so that multisampling covers each of them whole, and its texture coordinates
 * give each centre the image's pixel it lies in (nearest texels). The program's state stays but
 * for what makes the fragments the image's: its own texturing, lighting, fog, culling, polygon
 * modes and offsets, clip planes, and the viewport (a pixel rectangle is cut by the window only).
 * The pixels covered go to OUT (x0, y0, x1, y1); 0 when none. */
static int pixels_draw(const texmap *m, int w, int h, int *out)
{
    double xr = g->rp_pos[0], yr = g->rp_pos[1], zx = g->pixel_zoom[0], zy = g->pixel_zoom[1];
    if (zx == 0.0 || zy == 0.0 || w <= 0 || h <= 0 || !attrib_room())
        return 0;
    double xa = xr, xb = xr + zx * w, ya = yr, yb = yr + zy * h;
    double x0 = ceil(fmin(xa, xb) - 0.5), x1 = ceil(fmax(xa, xb) - 0.5);
    double y0 = ceil(fmin(ya, yb) - 0.5), y1 = ceil(fmax(ya, yb) - 0.5);
    if (x1 <= x0 || y1 <= y0)
        return 0;
    /* the image's column at a quad's edge X is (X - xr) / zx, its row (Y - yr) / zy */
    double ua = (x0 - xr) / zx, ub = (x1 - xr) / zx, va = (y0 - yr) / zy, vb = (y1 - yr) / zy;
    float u0 = (float)((m->s0 + ua * m->su) / m->tw), u1 = (float)((m->s0 + ub * m->su) / m->tw);
    float v0 = (float)((m->t0 + va * m->tv) / m->th), v1 = (float)((m->t0 + vb * m->tv) / m->th);
    float z = (float)(1.0 - 2.0 * g->rp_pos[2]);    /* glOrtho's near -1 and far 1, depth range 0 to 1 */
    int W, H;
    draw_size(&W, &H);
    OWN_CALLS_BEGIN;
    glPushAttrib(GL_ENABLE_BIT | GL_TEXTURE_BIT | GL_VIEWPORT_BIT | GL_POLYGON_BIT | GL_TRANSFORM_BIT);
    glMatrixMode(GL_PROJECTION), glPushMatrix(), glLoadIdentity(), glOrtho(0, W, 0, H, -1, 1);
    glMatrixMode(GL_MODELVIEW), glPushMatrix(), glLoadIdentity();
    glActiveTexture(GL_TEXTURE1), glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    glMatrixMode(GL_TEXTURE), glPushMatrix(), glLoadIdentity();
    glViewport(0, 0, W, H);
    glDepthRange(0, 1);
    static const GLenum off[] = { GL_LIGHTING, GL_FOG, GL_CULL_FACE, GL_POLYGON_OFFSET_FILL,
                                  GL_TEXTURE_GEN_S, GL_TEXTURE_GEN_S + 1, GL_TEXTURE_GEN_S + 2, GL_TEXTURE_GEN_S + 3,
                                  GL_CLIP_PLANE0, GL_CLIP_PLANE0 + 1, GL_CLIP_PLANE0 + 2, GL_CLIP_PLANE0 + 3,
                                  GL_CLIP_PLANE0 + 4, GL_CLIP_PLANE0 + 5 };
    for (unsigned i = 0; i < sizeof off / sizeof off[0]; i++)
        glDisable(off[i]);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, m->tex);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glBegin(GL_QUADS);
    glTexCoord2f(u0, v0), glVertex3f((float)x0, (float)y0, z);
    glTexCoord2f(u1, v0), glVertex3f((float)x1, (float)y0, z);
    glTexCoord2f(u1, v1), glVertex3f((float)x1, (float)y1, z);
    glTexCoord2f(u0, v1), glVertex3f((float)x0, (float)y1, z);
    glEnd();
    glMatrixMode(GL_TEXTURE), glPopMatrix();
    glMatrixMode(GL_MODELVIEW), glPopMatrix();
    glMatrixMode(GL_PROJECTION), glPopMatrix();
    glPopAttrib();
    OWN_CALLS_END;
    out[0] = (int)x0, out[1] = (int)y0, out[2] = (int)x1, out[3] = (int)y1;
    return 1;
}

/* a texture of the driver's: nearest texels, clamped; PIXELS RGBA bytes in rows of ROW_PX pixels
 * (0: w), whatever the program's unpack state */
static void own_texture_rows(GLuint name, int w, int h, const void *pixels, int row_px)
{
    GLuint old = g->unit_tex[g->active_unit];
    int rl = g->unpack_row_length, al = g->unpack_alignment;
    g->unpack_row_length = row_px, g->unpack_alignment = 4, g->extent = SIZE_MAX;
    glBindTexture(GL_TEXTURE_2D, name);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    g->unpack_row_length = rl, g->unpack_alignment = al;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, old);
}

static void own_texture(GLuint name, int w, int h, const void *pixels)
{
    own_texture_rows(name, w, h, pixels, 0);
}

/* the surface's memory as a texture (CPV_TEX), and where the program's pixel (X, Y) of it is: its
 * rows bottom up (a render target), or the window's from the top, the window at sa in them when it
 * has an area there; (x, y) the image's lower left corner */
static texmap surface_map(const rsurf *r, int x, int y)
{
    tex_view_fb(tex_get(CPV_TEX, 1), r->base, r->w, r->h, r->stride);
    texmap m = { CPV_TEX, r->w, r->h, x, y, 1, 1 };
    if (!r->yup) {
        double kx = r->sa[2] ? (double)r->sa[2] / r->win_w : 1.0, ky = r->sa[2] ? (double)r->sa[3] / r->win_h : 1.0;
        int sx = r->sa[2] ? r->sa[0] : 0, sy = r->sa[2] ? r->sa[1] : 0, wh = r->sa[2] ? r->win_h : r->h;
        m.s0 = sx + x * kx, m.su = kx;
        m.t0 = sy + (wh - y) * ky, m.tv = -ky;
    }
    return m;
}

/* CP_TEX, at least W x H (made once at the surface's size), as a render target */
static gltex *cp_target(int w, int h)
{
    gltex *t = tex_get(CP_TEX, 0);
    int have_w = t && (t->has & 1) ? t->lv[0].w : 0, have_h = t && (t->has & 1) ? t->lv[0].h : 0;
    if (have_w < w || have_h < h) {
        int nw = w > have_w ? w : have_w, nh = h > have_h ? h : have_h;
        GLuint name = CP_TEX;
        if (t)
            glDeleteTextures(1, &name);     /* a render target is not defined anew in place */
        own_texture(CP_TEX, nw, nh, NULL);
        t = tex_get(CP_TEX, 0);
    }
    return t && (t->has & 1) && tex_target_make(t) ? t : NULL;
}

/* ---- copies of the surface drawn into: its snapshot ---------------------------------------------
 *
 * A copy of the color buffer onto itself cannot draw from the buffer's memory in the pass that
 * draws into it (gl_pixel.c's head), so it draws from a picture of it, CP_TEX, the surface's
 * pixels at the same places. The picture is made in a pass of its own after the part drawn so far
 * has ended (the surface's rows drawn into CP_TEX), and kept: the rectangles that copies have drawn
 * into the surface since are noted, each with where its pixels are in the picture when the copy
 * that drew it was a plain one (every pixel the source's: no logic op, blending, tests, scissor,
 * masks, zoom; on whole pixels, in a window not scaled), else as unknown. A copy's source is cut
 * by those rectangles, the latest first: each piece inside one is drawn from where that one's
 * pixels are in the picture, the rest from the picture as it is, all in the frame's part, without
 * a pass. Only a copy whose source overlaps an unknown rectangle (or one zoomed or off whole pixels
 * whose source overlaps any) ends the part and has the picture taken again where the rectangles
 * are (into the picture as it is: its tiles load, so the rest stays). Anything else drawn or
 * cleared since the last copy (the program's draws, whose places the driver does not follow),
 * another surface, a swap: the whole picture is taken again. One X11 program turns its window
 * with about 690 plain copies a frame of some 22 x 22 pixels, each from what the copies before it
 * left (1.4 pieces a copy): the picture is taken once for each of its drawing steps (3.8 a frame,
 * each drawing a few rectangles first), where a pass for each copy and its picture took 1,380
 * passes a frame (7.3 frames a second on the device, 34 now). A pass costs the core a load and a
 * store of every tile it touches. */
#define CP_DIRTY 4096                   /* rectangles noted at most: then the picture again */
#define CP_PIECES 64                    /* pieces of one copy's source at most: then the picture again */
typedef struct {
    int r[4];                           /* drawn into: x0, y0, x1, y1 (the program's pixels, y up) */
    int ox, oy;                         /* its pixel (x, y) is the picture's (x - ox, y - oy) */
    int unknown;                        /* drawn by other than a plain copy */
    int gone;                           /* drawn over whole by a later copy: of no use any more */
} cp_rect;

/* the rectangles by place: for each cell of 32 x 32 pixels of the surface, the rectangles that
 * touch it, in the order noted (a copy looks at those near its source, not at all of them) */
#define CP_CELL 32
typedef struct {
    int *ix, n, cap;
} cp_cell;
static cp_cell *cells;
static int cells_w, cells_h;
static struct {
    int all;                            /* no picture: all of it is to be taken */
    uint32_t base, stride, frame;
    int w, h;                           /* the surface it is a picture of, in the program's pixels */
    uint64_t mark;                      /* pnd_drawn() after the last copy's own draws */
    int n;
    cp_rect e[CP_DIRTY];                /* drawn into since it was taken, the latest last */
} snap = { .all = 1 };

static int overlaps(const int *a, const int *b)
{
    return a[0] < b[2] && b[0] < a[2] && a[1] < b[3] && b[1] < a[3];
}

/* the picture taken again: all of it, or the rectangles drawn into since, from the surface's rows
 * (the part drawn into it has ended) */
static int snap_take(const rsurf *r)
{
    gltex *t = cp_target(r->win_w, r->win_h);
    if (!t)
        return 0;
    texmap m = surface_map(r, 0, 0);
    GLuint keep = g->rt_tex;
    int all = snap.all || snap.n > 256;  /* many small ones: the whole of it, one rectangle */
    OWN_CALLS_BEGIN;
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    rt_set(CP_TEX);
    t = tex_get(CP_TEX, 0);
    t->target_fresh = all;              /* all of it drawn: no loads; else the rest stays */
    glMatrixMode(GL_PROJECTION), glPushMatrix(), glLoadIdentity(), glOrtho(0, t->tw, 0, t->th, -1, 1);
    glMatrixMode(GL_MODELVIEW), glPushMatrix(), glLoadIdentity();
    glActiveTexture(GL_TEXTURE1), glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    glMatrixMode(GL_TEXTURE), glPushMatrix(), glLoadIdentity();
    glViewport(0, 0, t->tw, t->th);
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
    glBindTexture(GL_TEXTURE_2D, CPV_TEX);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    int whole[4] = { 0, 0, r->win_w, r->win_h };
    glBegin(GL_QUADS);
    for (int i = 0; i < (all ? 1 : snap.n); i++) {
        const int *q = all ? whole : snap.e[i].r;
        float sa = (float)((m.s0 + q[0] * m.su) / m.tw), sb = (float)((m.s0 + q[2] * m.su) / m.tw);
        float ta = (float)((m.t0 + q[1] * m.tv) / m.th), tb = (float)((m.t0 + q[3] * m.tv) / m.th);
        glTexCoord2f(sa, ta), glVertex2f((float)q[0], (float)q[1]);
        glTexCoord2f(sb, ta), glVertex2f((float)q[2], (float)q[1]);
        glTexCoord2f(sb, tb), glVertex2f((float)q[2], (float)q[3]);
        glTexCoord2f(sa, tb), glVertex2f((float)q[0], (float)q[3]);
    }
    glEnd();
    glMatrixMode(GL_TEXTURE), glPopMatrix();
    glMatrixMode(GL_MODELVIEW), glPopMatrix();
    glMatrixMode(GL_PROJECTION), glPopMatrix();
    rt_set(keep);                       /* the picture's pass ends: the frame goes on where it was */
    glPopAttrib();
    OWN_CALLS_END;
    snap.all = 0, snap.n = 0;
    snap.base = r->base, snap.stride = r->stride, snap.w = r->win_w, snap.h = r->win_h, snap.frame = g->frame;
    int cw = (r->win_w + CP_CELL - 1) / CP_CELL, ch = (r->win_h + CP_CELL - 1) / CP_CELL;
    if (cw != cells_w || ch != cells_h) {
        for (int i = 0; i < cells_w * cells_h; i++)
            free(cells[i].ix);
        free(cells);
        cells = calloc((size_t)cw * ch, sizeof *cells);
        cells_w = cells ? cw : 0, cells_h = cells ? ch : 0;
    }
    for (int i = 0; i < cells_w * cells_h; i++)
        cells[i].n = 0;
    return cells != NULL;
}

/* the cells a rectangle touches, inside the surface: 0 none */
static int cell_span(const int *q, int *c)
{
    c[0] = q[0] < 0 ? 0 : q[0] / CP_CELL, c[1] = q[1] < 0 ? 0 : q[1] / CP_CELL;
    c[2] = q[2] > snap.w ? cells_w - 1 : (q[2] - 1) / CP_CELL, c[3] = q[3] > snap.h ? cells_h - 1 : (q[3] - 1) / CP_CELL;
    return q[0] < q[2] && q[1] < q[3] && c[0] <= c[2] && c[1] <= c[3] && c[2] < cells_w && c[3] < cells_h;
}

/* a piece of a copy's source: the rectangle r of the surface, whose pixels are the picture's at r
 * less (ox, oy) */
typedef struct {
    int r[4], ox, oy;
} cp_piece;

/* SRC cut by the rectangles drawn into since the picture, the latest first, into OUT; -1 where it
 * overlaps an unknown one (or any, with ANY_ONLY: a copy that cannot be cut) or has too many
 * pieces */
static int cmp_desc(const void *a, const void *b)
{
    return *(const int *)b - *(const int *)a;
}

static int cut_source(const int *src, cp_piece *out, int any_only)
{
    static int rem[2][CP_PIECES * 4][4];
    static int *cand;
    static size_t cand_cap;
    int nr = 1, cur = 0, np = 0;
    memcpy(rem[0][0], src, sizeof rem[0][0]);
    /* the rectangles in the cells the source touches, the latest first */
    size_t nc = 0;
    int c[4];
    if (cell_span(src, c))
        for (int cy = c[1]; cy <= c[3]; cy++)
            for (int cx = c[0]; cx <= c[2]; cx++) {
                const cp_cell *cl = &cells[cy * cells_w + cx];
                if (nc + (size_t)cl->n > cand_cap) {
                    cand_cap = (nc + (size_t)cl->n) * 2;
                    cand = realloc(cand, cand_cap * sizeof *cand);
                }
                memcpy(cand + nc, cl->ix, (size_t)cl->n * sizeof *cand);
                nc += (size_t)cl->n;
            }
    if (nc > 1)
        qsort(cand, nc, sizeof *cand, cmp_desc);
    for (size_t j = 0; j < nc && nr; j++) {
        if (j && cand[j] == cand[j - 1])
            continue;
        const cp_rect *e = &snap.e[cand[j]];
        if (e->gone)
            continue;
        int n2 = 0;
        for (int k = 0; k < nr; k++) {
            const int *R = rem[cur][k];
            if (!overlaps(R, e->r)) {
                memcpy(rem[cur ^ 1][n2++], R, sizeof rem[0][0]);
                continue;
            }
            if (e->unknown || any_only || np == CP_PIECES)
                return -1;
            int I[4] = { R[0] > e->r[0] ? R[0] : e->r[0], R[1] > e->r[1] ? R[1] : e->r[1],
                         R[2] < e->r[2] ? R[2] : e->r[2], R[3] < e->r[3] ? R[3] : e->r[3] };
            cp_piece *p = &out[np++];
            memcpy(p->r, I, sizeof I);
            p->ox = e->ox, p->oy = e->oy;
            if (n2 + 4 > CP_PIECES * 4)
                return -1;
            if (I[1] > R[1])
                rem[cur ^ 1][n2][0] = R[0], rem[cur ^ 1][n2][1] = R[1], rem[cur ^ 1][n2][2] = R[2], rem[cur ^ 1][n2++][3] = I[1];
            if (I[3] < R[3])
                rem[cur ^ 1][n2][0] = R[0], rem[cur ^ 1][n2][1] = I[3], rem[cur ^ 1][n2][2] = R[2], rem[cur ^ 1][n2++][3] = R[3];
            if (I[0] > R[0])
                rem[cur ^ 1][n2][0] = R[0], rem[cur ^ 1][n2][1] = I[1], rem[cur ^ 1][n2][2] = I[0], rem[cur ^ 1][n2++][3] = I[3];
            if (I[2] < R[2])
                rem[cur ^ 1][n2][0] = I[2], rem[cur ^ 1][n2][1] = I[1], rem[cur ^ 1][n2][2] = R[2], rem[cur ^ 1][n2++][3] = I[3];
        }
        cur ^= 1, nr = n2;
    }
    for (int k = 0; k < nr; k++) {
        if (np == CP_PIECES)
            return -1;
        memcpy(out[np].r, rem[cur][k], sizeof out[np].r);
        out[np].ox = out[np].oy = 0;
        np++;
    }
    return np;
}

/* the copy's pixels are the source's, each on a whole pixel: what it draws can be noted as where it
 * is in the picture */
static int copy_plain(const rsurf *r)
{
    return (!ON(CAP_COLOR_LOGIC_OP) || g->logic_op == GL_COPY) && !ON(CAP_BLEND)
        && g->color_mask[0] && g->color_mask[1] && g->color_mask[2] && g->color_mask[3]
        && (!ON(CAP_ALPHA_TEST) || g->alpha_func == GL_ALWAYS) && !ON(CAP_STENCIL_TEST)
        && (!ON(CAP_DEPTH_TEST) || g->depth_func == GL_ALWAYS) && !ON(CAP_SCISSOR_TEST)
        && !ON(CAP_SAMPLE_ALPHA_TO_COVERAGE) && !ON(CAP_SAMPLE_COVERAGE) && !r->sa[2] && !g->cfg.half_lines;
}

/* the pieces drawn from the picture (CP_TEX of TW x TH) moved by (dx, dy), one rectangle each, in
 * the program's state as pixels_draw keeps it */
static void pieces_draw(const cp_piece *p, int n, int dx, int dy, int tw, int th)
{
    int W, H;
    draw_size(&W, &H);
    float z = (float)(1.0 - 2.0 * g->rp_pos[2]);
    OWN_CALLS_BEGIN;
    glPushAttrib(GL_ENABLE_BIT | GL_TEXTURE_BIT | GL_VIEWPORT_BIT | GL_POLYGON_BIT | GL_TRANSFORM_BIT);
    glMatrixMode(GL_PROJECTION), glPushMatrix(), glLoadIdentity(), glOrtho(0, W, 0, H, -1, 1);
    glMatrixMode(GL_MODELVIEW), glPushMatrix(), glLoadIdentity();
    glActiveTexture(GL_TEXTURE1), glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    glMatrixMode(GL_TEXTURE), glPushMatrix(), glLoadIdentity();
    glViewport(0, 0, W, H);
    glDepthRange(0, 1);
    static const GLenum off[] = { GL_LIGHTING, GL_FOG, GL_CULL_FACE, GL_POLYGON_OFFSET_FILL,
                                  GL_TEXTURE_GEN_S, GL_TEXTURE_GEN_S + 1, GL_TEXTURE_GEN_S + 2, GL_TEXTURE_GEN_S + 3,
                                  GL_CLIP_PLANE0, GL_CLIP_PLANE0 + 1, GL_CLIP_PLANE0 + 2, GL_CLIP_PLANE0 + 3,
                                  GL_CLIP_PLANE0 + 4, GL_CLIP_PLANE0 + 5 };
    for (unsigned i = 0; i < sizeof off / sizeof off[0]; i++)
        glDisable(off[i]);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, CP_TEX);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glBegin(GL_QUADS);
    for (int i = 0; i < n; i++) {
        const int *q = p[i].r;
        float u0 = (float)(q[0] - p[i].ox) / tw, u1 = (float)(q[2] - p[i].ox) / tw;
        float v0 = (float)(q[1] - p[i].oy) / th, v1 = (float)(q[3] - p[i].oy) / th;
        float x0 = (float)(q[0] + dx), x1 = (float)(q[2] + dx), y0 = (float)(q[1] + dy), y1 = (float)(q[3] + dy);
        glTexCoord2f(u0, v0), glVertex3f(x0, y0, z);
        glTexCoord2f(u1, v0), glVertex3f(x1, y0, z);
        glTexCoord2f(u1, v1), glVertex3f(x1, y1, z);
        glTexCoord2f(u0, v1), glVertex3f(x0, y1, z);
    }
    glEnd();
    glMatrixMode(GL_TEXTURE), glPopMatrix();
    glMatrixMode(GL_MODELVIEW), glPopMatrix();
    glMatrixMode(GL_PROJECTION), glPopMatrix();
    glPopAttrib();
    OWN_CALLS_END;
}

/* a rectangle drawn into, noted (the latest last); the ones it covers whole are of no use any more */
static void snap_note(const int *d, int ox, int oy, int unknown, const int *cover)
{
    int c[4];
    if (cover && cell_span(cover, c))
        for (int cy = c[1]; cy <= c[3]; cy++)
            for (int cx = c[0]; cx <= c[2]; cx++) {
                cp_cell *cl = &cells[cy * cells_w + cx];
                int k = 0;
                for (int i = 0; i < cl->n; i++) {
                    cp_rect *e = &snap.e[cl->ix[i]];
                    const int *q = e->r;
                    if (q[0] >= cover[0] && q[1] >= cover[1] && q[2] <= cover[2] && q[3] <= cover[3])
                        e->gone = 1;
                    if (!e->gone)
                        cl->ix[k++] = cl->ix[i];
                }
                cl->n = k;
            }
    if (snap.n == CP_DIRTY || !cell_span(d, c)) {
        if (snap.n == CP_DIRTY)
            snap.all = 1;               /* (the picture again at the next copy) */
        return;                         /* (outside the surface: nothing to note) */
    }
    int i = snap.n++;
    cp_rect *e = &snap.e[i];
    memcpy(e->r, d, sizeof e->r);
    e->ox = ox, e->oy = oy, e->unknown = unknown, e->gone = 0;
    for (int cy = c[1]; cy <= c[3]; cy++)
        for (int cx = c[0]; cx <= c[2]; cx++) {
            cp_cell *cl = &cells[cy * cells_w + cx];
            if (cl->n == cl->cap) {
                int cap = cl->cap ? cl->cap * 2 : 16;
                int *ix = realloc(cl->ix, (size_t)cap * sizeof *ix);
                if (!ix) {
                    snap.all = 1;
                    return;
                }
                cl->ix = ix, cl->cap = cap;
            }
            cl->ix[cl->n++] = i;
        }
}

/* a copy of the surface drawn into, from its picture */
static void copy_same(const rsurf *r, int x, int y, int w, int h)
{
    if (snap.base != r->base || snap.stride != r->stride || snap.w != r->win_w || snap.h != r->win_h
        || snap.frame != g->frame || snap.mark != pnd_drawn())
        snap.all = 1;                   /* another surface, a new frame, or drawn into since */
    int src[4] = { x, y, x + w, y + h };
    /* on whole pixels, not zoomed: cut into pieces; else drawn from the picture as it is */
    double xr = g->rp_pos[0], yr = g->rp_pos[1];
    int whole = g->pixel_zoom[0] == 1.0 && g->pixel_zoom[1] == 1.0 && xr == floor(xr) && yr == floor(yr)
                && fabs(xr) < 1e6 && fabs(yr) < 1e6;
    cp_piece p[CP_PIECES];
    int np = snap.all ? -1 : cut_source(src, p, !whole);
    if (np < 0) {
        rsurf now;
        if (!read_surface(&now, RS_CORE) || !snap_take(&now))
            return;
        np = 1;
        memcpy(p[0].r, src, sizeof src);
        p[0].ox = p[0].oy = 0;
    }
    gltex *t = tex_get(CP_TEX, 0);
    if (whole) {
        int dx = (int)xr - x, dy = (int)yr - y, plain = copy_plain(r);
        pieces_draw(p, np, dx, dy, t->tw, t->th);
        int D[4] = { (int)xr, (int)yr, (int)xr + w, (int)yr + h };
        for (int i = 0; i < np; i++) {
            int d[4] = { p[i].r[0] + dx, p[i].r[1] + dy, p[i].r[2] + dx, p[i].r[3] + dy };
            snap_note(d, p[i].ox + dx, p[i].oy + dy, !plain, i ? NULL : D);
        }
    } else {
        texmap m = { CP_TEX, t->tw, t->th, x, y, 1, 1 };
        int d[4];
        if (pixels_draw(&m, w, h, d))
            snap_note(d, 0, 0, 1, NULL);
    }
    flush_draw();                       /* (the count without a batch of its own still to be sent) */
    snap.mark = pnd_drawn();
}

static int pow2(uint32_t v)
{
    return v && !(v & (v - 1));
}

/* PND_COPY_CORE=0: every copy from a framebuffer by the CPU, and the window's rows as they were
 * (the model's packets: tools/textest.sh) */
int copy_core_on(void)
{
    static int on = -1;
    if (on < 0)
        on = !(getenv("PND_COPY_CORE") && getenv("PND_COPY_CORE")[0] == '0');
    return on;
}

/* the surface read can be read by the core; else, the window, it will be from the next frame */
static int core_reads(const rsurf *r)
{
    if (!copy_core_on())
        return 0;
    if (pow2(r->stride / 4u))
        return 1;
    if (!r->yup && !r->prev)
        fb_rows_for_reads();
    return 0;
}

/* ---- copies into a texture by the core ---------------------------------------------------------
 *
 * glCopyTexSubImage2D and glCopyTexImage2D took the rectangle by the CPU: the part drawn so far
 * ended, the CPU waited for the core and read the window's memory, uncached, and the texture was
 * uploaded again. A program that copies its whole window into a texture every frame lost
 * the overlap of CPU and core with that (12 to 17 % of its rate). The core copies instead where
 * it can read the surface (its rows a power of two wide: a render target's, the window's with the
 * back buffer kept or after its first copy, fb_rows_for_reads) and the texture fits (gl_tex.c,
 * copy_fits): the texture becomes a render target of its own size, its level 0 written into it
 * (a copy of a part keeps the rest), and a pass draws the rectangle into it from the surface's
 * rows, as the window's picture for glCopyPixels is taken. The CPU waits for nothing. That pass
 * ends the part being drawn, so not while the part holds depth or stencil values (pnd_part_depth):
 * the CPU copies then, as before. Should it
 * change the texture or need its texels later (a sub-image), it reads the rows back first and the
 * texture is an ordinary one again (gl_tex.c, target_restore). */
int copy_to_texture(gltex *t, int xoff, int yoff, int x, int y, int w, int h, int whole)
{
    rsurf r;
    /* the pass into the texture ends the part being drawn, which loses its depth and stencil:
     * not while it holds values a later draw tests against (Jedi Academy's multiplayer copies the
     * background of its distortion effects from the frame before, between its world and the
     * effects, which are tested against the world's depth; at 1024 x 768 the window's rows are a
     * power of two wide anyway) */
    if (!copy_core_on() || pnd_part_depth() || !read_surface(&r, RS_LOOK) || !core_reads(&r))
        return 0;
    if (g->rt_tex == t->id || (r.yup && r.base == t->mem_base))
        return 0;                       /* into the surface drawn into or read */
    if (!attrib_room())
        return 0;
    GLuint id = t->id, keep = g->rt_tex;
    OWN_CALLS_BEGIN;
    if (r.same)
        read_surface(&r, RS_CORE);      /* the part drawn so far ends */
    if (!tex_target_from(t, !whole)) {
        OWN_CALLS_END;
        return 0;
    }
    t->copy_target = 1;
    texmap m = surface_map(&r, x, y);
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    rt_set(id);
    t = tex_get(id, 0);
    t->target_fresh = whole;            /* all of it drawn: no loads; else the rest stays */
    glMatrixMode(GL_PROJECTION), glPushMatrix(), glLoadIdentity(), glOrtho(0, t->tw, 0, t->th, -1, 1);
    glMatrixMode(GL_MODELVIEW), glPushMatrix(), glLoadIdentity();
    glActiveTexture(GL_TEXTURE1), glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    glMatrixMode(GL_TEXTURE), glPushMatrix(), glLoadIdentity();
    glViewport(0, 0, t->tw, t->th);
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
    glBindTexture(GL_TEXTURE_2D, CPV_TEX);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    float sa = (float)(m.s0 / m.tw), sb = (float)((m.s0 + w * m.su) / m.tw);
    float ta = (float)(m.t0 / m.th), tb = (float)((m.t0 + h * m.tv) / m.th);
    glBegin(GL_QUADS);
    glTexCoord2f(sa, ta), glVertex2f((float)xoff, (float)yoff);
    glTexCoord2f(sb, ta), glVertex2f((float)(xoff + w), (float)yoff);
    glTexCoord2f(sb, tb), glVertex2f((float)(xoff + w), (float)(yoff + h));
    glTexCoord2f(sa, tb), glVertex2f((float)xoff, (float)(yoff + h));
    glEnd();
    glMatrixMode(GL_TEXTURE), glPopMatrix();
    glMatrixMode(GL_MODELVIEW), glPopMatrix();
    glMatrixMode(GL_PROJECTION), glPopMatrix();
    rt_set(keep);                       /* the copy's pass ends: the frame goes on where it was */
    glPopAttrib();
    OWN_CALLS_END;
    return 1;
}

void glCopyPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum type)
{
    LISTED(L_COPY_PIXELS, x, y, w, h, type);
    if (type != GL_COLOR) {
        pnd_gl_unsupported("glCopyPixels: depth or stencil");
        return;
    }
    if (w <= 0 || h <= 0 || !g->rp_valid || !attrib_room())
        return;
    ord_flush();                        /* a read: the ordered set first (SPEC 4.6) */
    OWN_CALLS_BEGIN;                    /* (GL_COMPILE_AND_EXECUTE: the copy is listed, not its parts) */
    flush_draw();
    rsurf r;
    int d[4];
    if (read_surface(&r, RS_LOOK) && core_reads(&r)) {
        if (r.same)
            copy_same(&r, x, y, w, h);
        else {
            /* another surface than the one drawn into (a render target, the frame before): its
             * memory as it is, which nothing of this part changes */
            texmap m = surface_map(&r, x, y);
            pixels_draw(&m, w, h, d);
        }
    } else {
        /* the CPU reads the rectangle (rows bottom up), and it goes into a texture of its size */
        uint8_t *px = calloc((size_t)w * h, 4);
        if (px) {
            read_frame(x, y, w, h, 4, (size_t)w * 4, px, 0);
            own_texture(CPU_TEX, w, h, px);
            free(px);
            texmap m = { CPU_TEX, w, h, 0, 0, 1, 1 };
            pixels_draw(&m, w, h, d);
        }
    }
    OWN_CALLS_END;
}

/* ---- glDrawPixels and glBitmap -------------------------------------------------------------------
 *
 * glDrawPixels: the pixels by the unpack state (row length, alignment), every format and type the
 * textures take (RGBA, BGRA, RGB, BGR, luminance, luminance and alpha, alpha, intensity; bytes and
 * the packed types), in a texture of the driver's (DP_TEX) and drawn as a pixel rectangle at the
 * raster position, zoomed (pixels_draw), in pieces of at most 2048 x 2048. Depth, stencil and color
 * index pixels are not taken. glBitmap: its set bits as rectangles (a row's runs, the same run of
 * the rows above it with them) at the raster position less the origin, whole pixels, in the raster
 * color, through the program's tests, blending, logic op and masks; then the raster position moves
 * by (xmove, ymove), also for a bitmap of no bits. Neither is textured or fogged. A display list
 * keeps their pixels as they were unpacked when it was compiled. */
#define DP_TEX 0x7FFE0008u
#define DP_MAX 2048

static void draw_rgba(const uint8_t *rgba, int w, int h)
{
    if (!g->rp_valid || w <= 0 || h <= 0)
        return;
    OWN_CALLS_BEGIN;
    double xr = g->rp_pos[0], yr = g->rp_pos[1];
    for (int ty = 0; ty < h; ty += DP_MAX)
        for (int tx = 0; tx < w; tx += DP_MAX) {
            int tw = w - tx < DP_MAX ? w - tx : DP_MAX, th = h - ty < DP_MAX ? h - ty : DP_MAX;
            own_texture_rows(DP_TEX, tw, th, rgba + ((size_t)ty * w + tx) * 4, w);
            g->rp_pos[0] = xr + g->pixel_zoom[0] * tx, g->rp_pos[1] = yr + g->pixel_zoom[1] * ty;
            texmap m = { DP_TEX, tw, th, 0, 0, 1, 1 };
            int d[4];
            pixels_draw(&m, tw, th, d);
        }
    g->rp_pos[0] = xr, g->rp_pos[1] = yr;
    OWN_CALLS_END;
}

void glDrawPixels(GLsizei w, GLsizei h, GLenum format, GLenum type, const GLvoid *pixels)
{
    if (w <= 0 || h <= 0)
        return;
    size_t len = pixels_span(w, h, format, type, g->unpack_alignment, g->unpack_row_length);
    uint8_t *rgba = pixels && len ? tex_decode_pixels(w, h, format, type, pixels, len) : NULL;
    if (!rgba) {
        pnd_gl_unsupported("glDrawPixels: the format or type");
        return;
    }
    if (g->list_compiling) {
        size_t n = 8 + (size_t)w * h * 4;
        uint8_t *b = malloc(n);
        if (b) {
            int32_t wh[2] = { w, h };
            memcpy(b, wh, 8);
            memcpy(b + 8, rgba, (size_t)w * h * 4);
            int compile_only = list_record_blob(L_DRAW_PIXELS, b, n);
            free(b);
            if (compile_only) {
                free(rgba);
                return;
            }
        }
    }
    draw_rgba(rgba, w, h);
    free(rgba);
}

/* the set bits of a bitmap of W x H, rows of (w + 7) / 8 bytes from the high bit, bottom row first */
static void bitmap_draw(int w, int h, float xo, float yo, float xm, float ym, const uint8_t *bits)
{
    if (!g->rp_valid)
        return;
    if (w > 0 && h > 0 && bits && attrib_room()) {
        int x0 = (int)floor(g->rp_pos[0] - xo), y0 = (int)floor(g->rp_pos[1] - yo), cb = (w + 7) / 8;
        int W, H;
        draw_size(&W, &H);
        float z = (float)(1.0 - 2.0 * g->rp_pos[2]);
        OWN_CALLS_BEGIN;
        glPushAttrib(GL_ENABLE_BIT | GL_TEXTURE_BIT | GL_VIEWPORT_BIT | GL_POLYGON_BIT | GL_TRANSFORM_BIT | GL_CURRENT_BIT);
        glMatrixMode(GL_PROJECTION), glPushMatrix(), glLoadIdentity(), glOrtho(0, W, 0, H, -1, 1);
        glMatrixMode(GL_MODELVIEW), glPushMatrix(), glLoadIdentity();
        glActiveTexture(GL_TEXTURE1), glDisable(GL_TEXTURE_2D);
        glActiveTexture(GL_TEXTURE0), glDisable(GL_TEXTURE_2D);
        glViewport(0, 0, W, H);
        glDepthRange(0, 1);
        static const GLenum off[] = { GL_LIGHTING, GL_FOG, GL_CULL_FACE, GL_POLYGON_OFFSET_FILL,
                                      GL_TEXTURE_GEN_S, GL_TEXTURE_GEN_S + 1, GL_TEXTURE_GEN_S + 2, GL_TEXTURE_GEN_S + 3,
                                      GL_CLIP_PLANE0, GL_CLIP_PLANE0 + 1, GL_CLIP_PLANE0 + 2, GL_CLIP_PLANE0 + 3,
                                      GL_CLIP_PLANE0 + 4, GL_CLIP_PLANE0 + 5 };
        for (unsigned i = 0; i < sizeof off / sizeof off[0]; i++)
            glDisable(off[i]);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        glColor4d(g->rp_color[0], g->rp_color[1], g->rp_color[2], g->rp_color[3]);
        glBegin(GL_QUADS);
        /* each row's runs; a run the row above had too (open) grows upward instead */
        int *open = calloc((size_t)w * 3 + 3, sizeof *open), no = 0;   /* x0, x1, the row it started */
        int *next = calloc((size_t)w * 3 + 3, sizeof *next), nn = 0;
        for (int y = 0; y <= h && open && next; y++) {
            nn = 0;
            const uint8_t *row = y < h ? bits + (size_t)y * cb : NULL;
            for (int x = 0; row && x < w;) {
                if (!(row[x >> 3] >> (7 - (x & 7)) & 1)) {
                    x++;
                    continue;
                }
                int a = x;
                while (x < w && (row[x >> 3] >> (7 - (x & 7)) & 1))
                    x++;
                next[3 * nn] = a, next[3 * nn + 1] = x, next[3 * nn + 2] = y;
                for (int k = 0; k < no; k++)
                    if (open[3 * k] == a && open[3 * k + 1] == x) {
                        next[3 * nn + 2] = open[3 * k + 2];
                        open[3 * k] = -1;   /* carried on */
                        break;
                    }
                nn++;
            }
            for (int k = 0; k < no; k++)    /* the runs that end below this row */
                if (open[3 * k] >= 0) {
                    float qx0 = (float)(x0 + open[3 * k]), qx1 = (float)(x0 + open[3 * k + 1]);
                    float qy0 = (float)(y0 + open[3 * k + 2]), qy1 = (float)(y0 + y);
                    glVertex3f(qx0, qy0, z), glVertex3f(qx1, qy0, z), glVertex3f(qx1, qy1, z), glVertex3f(qx0, qy1, z);
                }
            int *t = open;
            open = next, next = t, no = nn;
        }
        free(open), free(next);
        glEnd();
        glMatrixMode(GL_MODELVIEW), glPopMatrix();
        glMatrixMode(GL_PROJECTION), glPopMatrix();
        glPopAttrib();
        OWN_CALLS_END;
    }
    g->rp_pos[0] += xm, g->rp_pos[1] += ym;
}

void glBitmap(GLsizei w, GLsizei h, GLfloat xorig, GLfloat yorig, GLfloat xmove, GLfloat ymove, const GLubyte *bitmap)
{
    /* the bits by the unpack state (row length in bits, alignment, the low bit first) into rows of
     * (w + 7) / 8 bytes from the high bit */
    int cb = w > 0 ? (w + 7) / 8 : 0;
    uint8_t *bits = NULL;
    if (w > 0 && h > 0 && bitmap) {
        size_t row_bits = g->unpack_row_length > 0 ? (size_t)g->unpack_row_length : (size_t)w;
        size_t al = g->unpack_alignment > 0 ? (size_t)g->unpack_alignment : 1;
        size_t row_bytes = (row_bits + 7) / 8;
        row_bytes = (row_bytes + al - 1) / al * al;
        bits = calloc((size_t)cb * h, 1);
        for (int y = 0; bits && y < h; y++)
            for (int x = 0; x < w; x++) {
                uint8_t byte = bitmap[(size_t)y * row_bytes + (size_t)(x >> 3)];
                int on = g->unpack_lsb_first ? byte >> (x & 7) & 1 : byte >> (7 - (x & 7)) & 1;
                if (on)
                    bits[(size_t)y * cb + (x >> 3)] |= (uint8_t)(0x80 >> (x & 7));
            }
    }
    if (g->list_compiling) {
        size_t n = 24 + (size_t)cb * (h > 0 ? h : 0);
        uint8_t *b = malloc(n);
        if (b) {
            int32_t wh[2] = { w, h };
            float f[4] = { xorig, yorig, xmove, ymove };
            memcpy(b, wh, 8), memcpy(b + 8, f, 16);
            if (bits)
                memcpy(b + 24, bits, n - 24);
            else
                memset(b + 24, 0, n - 24);
            int compile_only = list_record_blob(L_BITMAP, b, n);
            free(b);
            if (compile_only) {
                free(bits);
                return;
            }
        }
    }
    bitmap_draw(w, h, xorig, yorig, xmove, ymove, bits);
    free(bits);
}

void list_pixels_run(int op, const uint8_t *p, size_t bytes)
{
    int32_t wh[2];
    if (op == L_POLY_STIPPLE) {
        if (bytes >= 128) {
            memcpy(g->pstipple, p, 128);
            g->pstipple_dirty = 1;
        }
        return;
    }
    if (bytes < 8)
        return;
    memcpy(wh, p, 8);
    if (op == L_DRAW_PIXELS) {
        if (wh[0] > 0 && wh[1] > 0 && bytes >= 8 + (size_t)wh[0] * wh[1] * 4) {
            uint8_t *rgba = malloc((size_t)wh[0] * wh[1] * 4);   /* (the record's bytes need no alignment) */
            if (rgba) {
                memcpy(rgba, p + 8, (size_t)wh[0] * wh[1] * 4);
                draw_rgba(rgba, wh[0], wh[1]);
                free(rgba);
            }
        }
        return;
    }
    float f[4];
    if (bytes < 24)
        return;
    memcpy(f, p + 8, 16);
    size_t nb = wh[0] > 0 && wh[1] > 0 ? (size_t)((wh[0] + 7) / 8) * wh[1] : 0;
    bitmap_draw(wh[0], wh[1], f[0], f[1], f[2], f[3], nb && bytes >= 24 + nb ? p + 24 : NULL);
}

/* ---- the polygon stipple (SPEC D44) ---------------------------------------------------------------
 *
 * glPolygonStipple's 32 x 32 bits, fixed to the window (the bit of pixel (x, y) is row y mod 32's
 * bit x mod 32, from the bottom row and the high bit), decide which pixels of a filled polygon are
 * drawn. The core has no such mask; a texture stage the draw leaves free takes it: an alpha texture
 * of 32 x 32 texels (PS_TEX: 255 where the bit is set, repeated, nearest texels), each corner's
 * texture coordinates its window position over 32 (gl_draw.c, emit_screen_triangle), the stage
 * modulating the alpha (the color as it is, the alpha times 0 or 1), and the alpha test dropping
 * the fragments of alpha 0. An untextured draw takes stage 0 and is drawn with an rhw of 1 (its
 * coordinates interpolated on the screen, as window positions are: exact; the fog, the only other
 * thing rhw weighs, interpolated linearly too). A draw with one texture takes the other stage, its
 * coordinates divided at the corners: exact where the corners' w are the same (2D), bent a little
 * across a polygon in perspective. The alpha test is the program's where that drops alpha 0 too
 * (greater than any value, greater or equal or equal to more than 0, not equal to 0), else
 * greater than 0 where the program has none (or always); with another, or with both stages
 * textured, the polygon is drawn without the pattern and the call counted as unsupported. A
 * fragment whose alpha is 0 is not drawn where the pattern lets it through (GL draws it). Lines and
 * points are not stippled by it, nor polygons drawn as lines or points. */
#define PS_TEX 0x7FFE0009u

int pstipple_begin(void)
{
    if (!g->pstipple_on)
        return 0;
    int t0 = ON(CAP_TEX2D0) && g->unit_tex[0], t1 = ON(CAP_TEX2D1) && g->unit_tex[1];
    int stage = !t0 ? 0 : !t1 ? 1 : -1;
    /* the alpha test that drops alpha 0, the program's where its own does */
    int on = ON(CAP_ALPHA_TEST);
    GLenum f = g->alpha_func;
    int ref = (int)lrint(g->alpha_ref < 0 ? 0 : g->alpha_ref > 1 ? 255 : g->alpha_ref * 255);
    int keep = on && (f == GL_GREATER || f == GL_NEVER || ((f == GL_GEQUAL || f == GL_EQUAL) && ref > 0)
                      || (f == GL_NOTEQUAL && ref == 0));
    int own = !on || f == GL_ALWAYS || (f == GL_GEQUAL && ref == 0);
    if (stage < 0 || (!keep && !own)) {
        pnd_gl_unsupported(stage < 0 ? "glPolygonStipple with two textures" : "glPolygonStipple with this alpha test");
        return 0;
    }
    if (g->pstipple_dirty || !tex_get(PS_TEX, 0)) {
        uint8_t a[32 * 32];
        for (int y = 0; y < 32; y++)
            for (int x = 0; x < 32; x++)
                a[y * 32 + x] = g->pstipple[y * 4 + (x >> 3)] >> (7 - (x & 7)) & 1 ? 255 : 0;
        OWN_CALLS_BEGIN;
        GLuint old = g->unit_tex[g->active_unit];
        int rl = g->unpack_row_length, al = g->unpack_alignment;
        g->unpack_row_length = 0, g->unpack_alignment = 1, g->extent = SIZE_MAX;
        glBindTexture(GL_TEXTURE_2D, PS_TEX);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, 32, 32, 0, GL_ALPHA, GL_UNSIGNED_BYTE, a);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        glBindTexture(GL_TEXTURE_2D, old);
        g->unpack_row_length = rl, g->unpack_alignment = al;
        OWN_CALLS_END;
        g->pstipple_dirty = 0;
    }
    if (!tex_bind_stage(stage, PS_TEX))
        return 0;
    set_reg(R_TEXENV0 + 4 * stage, texenv_mode_code(GL_MODULATE));
    if (!keep)
        set_reg(R_ALPHA_TEST, 1u | (uint32_t)(GL_GREATER - GL_NEVER) * 2u);
    g->ps_stage = stage;
    return stage == 0 ? DRAW_TEX0 : DRAW_TEX1;
}

void pstipple_end(void)
{
    if (g->ps_stage < 0)
        return;
    int stage = g->ps_stage;
    g->ps_stage = -1;
    sync_texenv(stage);                 /* (set_reg sends the stippled batch first) */
    sync_alpha_test();
}

void glPolygonStipple(const GLubyte *mask)
{
    /* the bits by the unpack state, as a bitmap's (glBitmap): 32 rows of 4 bytes from the high bit */
    uint8_t p[128] = { 0 };
    if (mask) {
        size_t row_bits = g->unpack_row_length > 0 ? (size_t)g->unpack_row_length : 32;
        size_t al = g->unpack_alignment > 0 ? (size_t)g->unpack_alignment : 1;
        size_t row_bytes = ((row_bits + 7) / 8 + al - 1) / al * al;
        for (int y = 0; y < 32; y++)
            for (int x = 0; x < 32; x++) {
                /* the 128 bytes the call carries (the driver thread copies that many): rows wider
                 * than 4 bytes (a row length beyond 32, an alignment of 8) are not read past them */
                size_t at = (size_t)y * row_bytes + (size_t)(x >> 3);
                if (at >= 128)
                    continue;
                uint8_t byte = mask[at];
                int on = g->unpack_lsb_first ? byte >> (x & 7) & 1 : byte >> (7 - (x & 7)) & 1;
                if (on)
                    p[y * 4 + (x >> 3)] |= (uint8_t)(0x80 >> (x & 7));
            }
    }
    if (g->list_compiling && list_record_blob(L_POLY_STIPPLE, p, sizeof p))
        return;
    memcpy(g->pstipple, p, sizeof p);
    g->pstipple_dirty = 1;
}

void glGetPolygonStipple(GLubyte *mask)
{
    size_t al = g->pack_alignment > 0 ? (size_t)g->pack_alignment : 1, row = (4 + al - 1) / al * al;
    for (int y = 0; y < 32; y++)
        memcpy(mask + (size_t)y * row, g->pstipple + y * 4, 4);
}

/* ---- the accumulation buffer (SPEC D44) ----------------------------------------------------------
 *
 * The window's, on the CPU: four signed 16-bit values a pixel (-1 to 1 in 32767ths), more than the
 * core's 8-bit render targets hold (a frame accumulated from eight passes of an eighth each keeps
 * its 8 bits). GL_ACCUM and GL_LOAD read the color buffer drawn so far (read_frame: the part drawn
 * ends, the CPU waits and reads; also with depth in the part, which the read loses), GL_ADD and
 * GL_MULT work on the buffer alone, GL_RETURN draws value times it, clamped, as a pixel rectangle
 * over the window through the color mask and the scissor only (no blending, test or logic op), and
 * every operation and glClear's GL_ACCUM_BUFFER_BIT keep to the scissor box. Its size follows the
 * window's; it starts at 0. With a framebuffer object bound (which has no accumulation buffer) the
 * calls do nothing. */
static int16_t *acc_buf;
static int acc_w, acc_h;

static int acc_ready(void)
{
    if (g->rt_tex || g->fbo_bound)
        return 0;
    int w = g->win_w, h = g->win_h;
    if (acc_buf && acc_w == w && acc_h == h)
        return 1;
    free(acc_buf);
    acc_buf = calloc((size_t)w * h * 4, sizeof *acc_buf);
    acc_w = acc_buf ? w : 0, acc_h = acc_buf ? h : 0;
    return acc_buf != NULL;
}

/* the scissor box in the window's pixels, cut to the buffer: x0, y0, x1, y1 */
static void acc_box(int *b)
{
    b[0] = 0, b[1] = 0, b[2] = acc_w, b[3] = acc_h;
    if (ON(CAP_SCISSOR_TEST)) {
        const int *sc = g->sa[2] ? g->sc_user : g->scissor;
        b[0] = sc[0] > 0 ? sc[0] : 0, b[1] = sc[1] > 0 ? sc[1] : 0;
        b[2] = sc[0] + sc[2] < acc_w ? sc[0] + sc[2] : acc_w, b[3] = sc[1] + sc[3] < acc_h ? sc[1] + sc[3] : acc_h;
    }
}

/* the rows' arithmetic in 32 bits where the factor keeps it there (|value| of 1 at most for
 * GL_ACCUM and GL_LOAD, 1 for GL_MULT, 128 for GL_RETURN: what programs give), vectorized (the
 * library is built at -O2, which does not vectorize) */
#if defined(__GNUC__) && !defined(__clang__)
#define ACC_VEC __attribute__((optimize("O3")))
#else
#define ACC_VEC
#endif
static ACC_VEC void acc_row_load(int16_t *restrict a, const uint8_t *restrict c, int n, int32_t m, int add)
{
    for (int i = 0; i < n; i++) {
        int32_t v = ((int32_t)c[i] * m + 32768) >> 16;
        v += add ? a[i] : 0;
        v = v < -32767 ? -32767 : v;
        a[i] = (int16_t)(v > 32767 ? 32767 : v);
    }
}

static ACC_VEC void acc_row_mult(int16_t *restrict a, int n, int32_t m)
{
    for (int i = 0; i < n; i++) {
        int32_t v = ((int32_t)a[i] * m + 32768) >> 16;
        v = v < -32767 ? -32767 : v;
        a[i] = (int16_t)(v > 32767 ? 32767 : v);
    }
}

static ACC_VEC void acc_row_add(int16_t *restrict a, int n, int32_t m)
{
    for (int i = 0; i < n; i++) {
        int32_t v = (int32_t)a[i] + m;
        v = v < -32767 ? -32767 : v;
        a[i] = (int16_t)(v > 32767 ? 32767 : v);
    }
}

static ACC_VEC void acc_row_return(uint8_t *restrict c, const int16_t *restrict a, int n, int32_t m)
{
    for (int i = 0; i < n; i++) {
        int32_t v = ((int32_t)a[i] * m + 32768) >> 16;
        v = v < 0 ? 0 : v;
        c[i] = (uint8_t)(v > 255 ? 255 : v);
    }
}

static int16_t acc_q(double v)
{
    v = v < -1.0 ? -1.0 : v > 1.0 ? 1.0 : v;
    return (int16_t)lrint(v * 32767.0);
}

void accum_clear_buffer(void)
{
    if (!acc_ready())
        return;
    int b[4];
    acc_box(b);
    int16_t c[4] = { acc_q(g->accum_clear[0]), acc_q(g->accum_clear[1]), acc_q(g->accum_clear[2]), acc_q(g->accum_clear[3]) };
    for (int y = b[1]; y < b[3]; y++)
        for (int x = b[0]; x < b[2]; x++)
            memcpy(acc_buf + ((size_t)y * acc_w + x) * 4, c, sizeof c);
}

void glClearAccum(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha)
{
    LISTED(L_CLEAR_ACCUM, red, green, blue, alpha);
    g->accum_clear[0] = red, g->accum_clear[1] = green, g->accum_clear[2] = blue, g->accum_clear[3] = alpha;
}

void glAccum(GLenum op, GLfloat value)
{
    LISTED(L_ACCUM, op, value);
    if (op < GL_ACCUM || op > GL_ADD) {
        pnd_gl_unsupported("glAccum: the operation");
        return;
    }
    if (!acc_ready())
        return;
    int b[4];
    acc_box(b);
    int bw = b[2] - b[0], bh = b[3] - b[1];
    if (bw <= 0 || bh <= 0)
        return;
    ord_flush();                        /* the accumulation buffer reads what was drawn (SPEC 4.6) */
    OWN_CALLS_BEGIN;
    flush_draw();
    /* in 16.16 fixed point, integers per channel (the A9 took 130 ms over 640 x 480 in doubles) */
    if (op == GL_ACCUM || op == GL_LOAD) {
        uint8_t *px = calloc((size_t)bw * bh, 4);    /* (emulated: no frame to read, 0) */
        if (px) {
            g->read_exact = 1;          /* what was drawn, whatever the depth (accumulation passes clear it) */
            read_frame(b[0], b[1], bw, bh, 4, (size_t)bw * 4, px, 0);
            g->read_exact = 0;
            /* value times c / 255, in 32767ths: c times m / 65536 */
            int64_t m = llrint((double)value * 32767.0 / 255.0 * 65536.0);
            for (int y = 0; y < bh; y++) {
                int16_t *a = acc_buf + ((size_t)(b[1] + y) * acc_w + b[0]) * 4;
                const uint8_t *c = px + (size_t)y * bw * 4;
                if (m >= -8421376 && m <= 8421376) {
                    acc_row_load(a, c, bw * 4, (int32_t)m, op == GL_ACCUM);
                    continue;
                }
                for (int i = 0; i < bw * 4; i++) {
                    int64_t v = ((int64_t)c[i] * m + 32768) >> 16;
                    if (op == GL_ACCUM)
                        v += a[i];
                    a[i] = (int16_t)(v < -32767 ? -32767 : v > 32767 ? 32767 : v);
                }
            }
            free(px);
        }
    } else if (op == GL_ADD || op == GL_MULT) {
        double vm = op == GL_MULT ? (double)value * 65536.0 : (double)value * 32767.0;
        int64_t m = llrint(vm < -1e12 ? -1e12 : vm > 1e12 ? 1e12 : vm);
        for (int y = b[1]; y < b[3]; y++) {
            int16_t *a = acc_buf + ((size_t)y * acc_w + b[0]) * 4;
            if (op == GL_ADD && m >= -65536 && m <= 65536) {
                acc_row_add(a, (b[2] - b[0]) * 4, (int32_t)m);
                continue;
            }
            if (op == GL_MULT && m >= -65536 && m <= 65536) {
                acc_row_mult(a, (b[2] - b[0]) * 4, (int32_t)m);
                continue;
            }
            for (int i = 0; i < (b[2] - b[0]) * 4; i++) {
                int64_t v = op == GL_ADD ? a[i] + m : ((int64_t)a[i] * m + 32768) >> 16;
                a[i] = (int16_t)(v < -32767 ? -32767 : v > 32767 ? 32767 : v);
            }
        }
    } else {
        /* GL_RETURN: value times the buffer into the color buffer, through the mask and scissor */
        uint8_t *px = malloc((size_t)bw * bh * 4);
        if (px) {
            /* value times the buffer, in 255ths: a times m / 65536 */
            double vm = (double)value * 255.0 / 32767.0 * 65536.0;
            int64_t m = llrint(vm < -1e12 ? -1e12 : vm > 1e12 ? 1e12 : vm);
            for (int y = 0; y < bh; y++) {
                const int16_t *a = acc_buf + ((size_t)(b[1] + y) * acc_w + b[0]) * 4;
                uint8_t *c = px + (size_t)y * bw * 4;
                if (m >= -65535 && m <= 65535) {
                    acc_row_return(c, a, bw * 4, (int32_t)m);
                    continue;
                }
                for (int i = 0; i < bw * 4; i++) {
                    int64_t v = ((int64_t)a[i] * m + 32768) >> 16;
                    c[i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
                }
            }
            double rp[4], zoom[2];
            int valid = g->rp_valid;
            memcpy(rp, g->rp_pos, sizeof rp), memcpy(zoom, g->pixel_zoom, sizeof zoom);
            g->rp_pos[0] = b[0], g->rp_pos[1] = b[1], g->rp_pos[2] = 0.0, g->rp_pos[3] = 1.0;
            g->rp_valid = 1, g->pixel_zoom[0] = g->pixel_zoom[1] = 1.0;
            glPushAttrib(GL_ENABLE_BIT);
            static const GLenum off[] = { GL_BLEND, GL_ALPHA_TEST, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_COLOR_LOGIC_OP,
                                          GL_POLYGON_STIPPLE };
            for (unsigned i = 0; i < sizeof off / sizeof off[0]; i++)
                glDisable(off[i]);
            draw_rgba(px, bw, bh);
            glPopAttrib();
            memcpy(g->rp_pos, rp, sizeof rp), memcpy(g->pixel_zoom, zoom, sizeof zoom);
            g->rp_valid = valid;
            free(px);
        }
    }
    OWN_CALLS_END;
}
