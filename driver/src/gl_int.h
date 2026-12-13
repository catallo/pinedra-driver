/* gl_int.h - The GL context of the Pinedra driver: a port of the Python driver
 * model, model/pinedra/gl/driver.py, which it must match packet for packet.
 *
 * Arithmetic: binary64 throughout, in the model's order of operations, and no
 * contraction into fused multiply-adds (-ffp-contract=off), so the packets are
 * those of the model to the bit. */
#ifndef PND_GL_INT_H
#define PND_GL_INT_H

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* the driver's own GL functions are pndi_gl* (generated; doc/DRIVER_THREAD.md) */
#include "gl_rename.h"
#include "../include/pinedra_area.h"
#include "../include/pinedra_gl.h"
#include "dev.h"
#include "thread.h"

/* registers (SPEC §7.3) */
enum {
    R_SCISSOR_MIN = 0x00, R_SCISSOR_MAX, R_CULL, R_DEPTH, R_POLY_OFFSET_FACTOR, R_POLY_OFFSET_UNITS,
    R_STENCIL_FUNC, R_STENCIL_OP, R_ALPHA_TEST, R_BLEND, R_BLEND_COLOR, R_LOGIC_OP, R_COLOR_MASK,
    R_FOG, R_FOG_COLOR, R_MULTISAMPLE, R_TEXENV0, R_TEXENV1 = 0x14, R_CLEAR_COLOR = 0x18,
    R_CLEAR_DEPTH, R_CLEAR_STENCIL, R_FB_CONFIG, R_NUM = 0x20
};

/* texture formats and classes (SPEC §8) */
enum { FMT_RGBA8888, FMT_RGB565, FMT_RGBA5551, FMT_RGBA4444, FMT_L8, FMT_A8, FMT_LA88, FMT_P8 };
enum { CLASS_RGBA, CLASS_RGB, CLASS_L, CLASS_LA, CLASS_A };

#define DRAW_TEX0 1
#define DRAW_TEX1 2

#define MAX_CLIP_PLANES 6       /* user clip planes: GL ES 1.1 asks for 1, desktop GL for 6 (SPEC F15) */

/* enables the driver reads */
enum {
    CAP_CULL_FACE, CAP_DEPTH_TEST, CAP_STENCIL_TEST, CAP_ALPHA_TEST, CAP_BLEND, CAP_SCISSOR_TEST,
    CAP_FOG, CAP_LIGHTING, CAP_NORMALIZE, CAP_RESCALE_NORMAL, CAP_COLOR_MATERIAL, CAP_COLOR_LOGIC_OP,
    CAP_POLYGON_OFFSET_FILL, CAP_SAMPLE_ALPHA_TO_COVERAGE, CAP_SAMPLE_COVERAGE,
    CAP_TEX2D0, CAP_TEX2D1, CAP_LIGHT0, CAP_CLIP0 = CAP_LIGHT0 + 8,
    CAP_SHARED_PALETTE = CAP_CLIP0 + MAX_CLIP_PLANES,      /* GL_SHARED_TEXTURE_PALETTE_EXT (0.5.28) */
    CAP_COUNT
};
#define CAPB(c) (1u << (c))
#define ON(c) ((g->enabled >> (c)) & 1)
#define USER_PLANES_ON() ((g->enabled >> CAP_CLIP0) & ((1u << MAX_CLIP_PLANES) - 1))
/* glEnable(GL_TEXTURE_GEN_S ... Q) of unit u, bits s t r q: a field of their own, so that the
 * enables above stay one 32-bit word for the games' paths */
#define TEXGEN_ON(u) ((g->texgen_on >> (4 * (u))) & 0xFu)

/* display lists (gl_list.c): a function starting with LISTED is recorded while a list is
 * compiled, and carried out too only for GL_COMPILE_AND_EXECUTE */
enum {
    L_BEGIN, L_END, L_VERTEX, L_COLOR, L_NORMAL, L_TEXCOORD2, L_TEXCOORD3, L_TEXCOORD4, L_MULTITEXCOORD,
    L_MATRIX_MODE, L_LOAD_IDENTITY, L_LOAD_MATRIX, L_MULT_MATRIX, L_PUSH_MATRIX, L_POP_MATRIX,
    L_TRANSLATE, L_SCALE, L_ROTATE, L_ORTHO, L_FRUSTUM,
    L_ENABLE, L_BIND_TEXTURE, L_ACTIVE_TEXTURE, L_BLEND_FUNC, L_BLEND_COLOR, L_ALPHA_FUNC, L_DEPTH_FUNC,
    L_DEPTH_MASK, L_COLOR_MASK, L_SHADE_MODEL, L_CULL_FACE, L_FRONT_FACE, L_POLYGON_OFFSET, L_LINE_WIDTH,
    L_POINT_SIZE, L_TEXENVI, L_TEXENVF, L_TEXENVFV, L_FOGF, L_FOGI, L_FOGFV, L_LIGHTF, L_LIGHTFV,
    L_LIGHT_MODELF, L_LIGHT_MODELFV, L_MATERIALF, L_MATERIALFV, L_COLOR_MATERIAL, L_CLIP_PLANE,
    L_VIEWPORT, L_DEPTH_RANGE, L_SCISSOR, L_CLEAR, L_CLEAR_COLOR, L_CLEAR_DEPTH,
    L_STENCIL_FUNC, L_STENCIL_OP, L_STENCIL_MASK, L_PUSH_ATTRIB, L_POP_ATTRIB, L_CALL_LIST, L_TEXGEN,
    L_LIST_BASE, L_CALL_OFFSET, L_FOGCOORD, L_ARRAYS, L_POLYGON_MODE,
    L_RASTER_POS, L_WINDOW_POS, L_PIXEL_ZOOM, L_COPY_PIXELS, L_DRAW_PIXELS, L_BITMAP, L_LINE_STIPPLE,
    L_POLY_STIPPLE, L_ACCUM, L_CLEAR_ACCUM, L_ORDER_KEY, L_ORDER_PARAM, L_WINDOW_ORIGIN, L_CULL_MIN_AREA
};
int list_record(int op, const double *a, int n);   /* 1: the caller returns (GL_COMPILE) */
/* the driver's own GL calls must not go into a list a program compiles, nor into an ordered set,
 * nor be read as window-space vertices or cut by a minimum area (gl_order.c, own_begin) */
typedef struct { int ord_on, win_on; double min_area; } own_state;
own_state own_begin(void);
void own_end(own_state s);
#define OWN_CALLS_BEGIN int lc_ = g->list_compiling; own_state os_ = own_begin(); g->list_compiling = 0
#define OWN_CALLS_END g->list_compiling = lc_; own_end(os_)
int quad_cull_flip(int gl_ccw);                        /* gl_state.c: a line's or point's quad mirrored, so not culled */
int list_record_blob(int op, const void *data, size_t bytes);  /* a record of bytes (L_ARRAYS) */
void list_arrays_run(const uint8_t *p, size_t bytes);         /* gl_draw.c: an L_ARRAYS record drawn */
void list_arrays_values(GLenum mode, long nv, const double *const vals[7], const int comps[7]);
void list_pixels_run(int op, const uint8_t *p, size_t bytes);  /* gl_pixel.c: an L_DRAW_PIXELS or L_BITMAP record */
#define LISTED(op, ...) do { if (g->list_compiling) { const double a_[] = { __VA_ARGS__ }; \
        if (list_record(op, a_, (int)(sizeof a_ / sizeof a_[0]))) return; } } while (0)
#define LISTED0(op) do { if (g->list_compiling && list_record(op, NULL, 0)) return; } while (0)
/* a matrix argument: its 16 values */
#define LISTEDM(op, m) do { if (g->list_compiling) { double a_[16]; \
        for (int i_ = 0; i_ < 16; i_++) a_[i_] = (m)[i_]; \
        if (list_record(op, a_, 16)) return; } } while (0)
/* a vector argument: the call's leading values, then n values from v */
#define LISTEDV(op, n, v, ...) do { if (g->list_compiling) { double a_[20] = { __VA_ARGS__ }; \
        int h_ = (int)(sizeof (double[]){ __VA_ARGS__ } / sizeof (double)); \
        for (int i_ = 0; i_ < (n); i_++) a_[h_ + i_] = (v)[i_]; \
        if (list_record(op, a_, h_ + (n))) return; } } while (0)

/* A display list's call, packed (gl_list.c, and the shadow's lists in shadow.c; 0.5.25): its op,
 * the number of its values and their kind, then the values, as binary32 when each of them is one
 * exactly (a program's floats: nearly every vertex, normal and color), else as doubles. A call
 * took 136 bytes before, whatever it held: a program that compiles 200 lists at its start, 376 MB
 * of them, stalled the MiSTer for ten minutes until its kernel ended the program.
 * A vertex with its normal now takes 36 bytes. LIST_VALUES values at most. */
#define LIST_VALUES 20
static inline size_t lpack_size(const double *a, int n, int *f32)
{
    int f = 1;
    for (int i = 0; i < n && f; i++)
        f = (double)(float)a[i] == a[i];
    *f32 = f;
    return 4 + (size_t)n * (f ? 4 : 8);
}
static inline void lpack(uint8_t *p, int op, const double *a, int n, int f32)
{
    uint16_t o = (uint16_t)op;
    memcpy(p, &o, 2);
    p[2] = (uint8_t)n, p[3] = (uint8_t)f32;
    for (int i = 0; i < n; i++) {
        if (f32) {
            float v = (float)a[i];
            memcpy(p + 4 + 4 * i, &v, 4);
        } else
            memcpy(p + 4 + 8 * i, &a[i], 8);
    }
}
/* A record of bytes instead of values (kind 2): its length after the header, then the bytes, padded
 * to four (L_ARRAYS: an array draw with copies of its arrays, gl_draw.c). */
static inline size_t lpack_blob_size(size_t bytes)
{
    return 8 + ((bytes + 3) & ~(size_t)3);
}
static inline void lpack_blob(uint8_t *p, int op, const void *data, size_t bytes)
{
    uint16_t o = (uint16_t)op;
    uint32_t len = (uint32_t)bytes;
    memcpy(p, &o, 2);
    p[2] = 0, p[3] = 2;
    memcpy(p + 4, &len, 4);
    memcpy(p + 8, data, bytes);
}
/* the bytes of the record at p, NULL for a record of values */
static inline const uint8_t *lblob(const uint8_t *p, size_t *bytes)
{
    uint32_t len;
    if (p[3] != 2)
        return NULL;
    memcpy(&len, p + 4, 4);
    *bytes = len;
    return p + 8;
}
/* the call at p: its op, its values into a, their number into *n; the size of its record */
static inline size_t lunpack(const uint8_t *p, int *op, double *a, int *n)
{
    uint16_t o;
    memcpy(&o, p, 2);
    *op = o, *n = p[2];
    if (p[3] == 2) {
        uint32_t len;
        memcpy(&len, p + 4, 4);
        *n = 0;
        return lpack_blob_size(len);
    }
    int f32 = p[3];
    for (int i = 0; i < *n; i++) {
        if (f32) {
            float v;
            memcpy(&v, p + 4 + 4 * i, 4);
            a[i] = v;
        } else
            memcpy(&a[i], p + 4 + 8 * i, 8);
    }
    return 4 + (size_t)*n * (f32 ? 4 : 8);
}

typedef struct { double m[16]; } mat4;
/* texture coordinate generation of a unit (desktop GL 1.x §2.11.4): for s, t, r and q the mode and
 * the object and eye planes, the eye planes in eye coordinates */
typedef struct { GLenum mode[4]; double obj[4][4], eye[4][4]; } texgen;

#define STACK_MAX 64

typedef struct {
    mat4 s[STACK_MAX];
    uint8_t ident[STACK_MAX];   /* the entry is the identity */
    int n;                      /* entries; top = s[n - 1] */
    uint32_t ver;               /* the top's version: a new one with every change of a matrix, the
                                   entry's again after glPopMatrix (the fast path's products are kept
                                   while their stacks' versions stay) */
    uint32_t vers[STACK_MAX];   /* each entry's version */
    uint32_t count;             /* the versions given so far */
} mstack;

/* a vertex after transformation (the model's dict: clip, eye, col, colb, fog, tex), and what
 * one draw computes from it once: the projection (proj_ok 1, or -1 where w is too small) and,
 * where the triangle does not decide it (smooth shading, one-sided lighting), its packed bytes */
typedef struct {
    double clip[4], eye[4], col[4], colb[4];
    double fog;
    double fogc;                /* the fog coordinate given (a clipped vertex's own fog from it, D50) */
    double tex[2][3];           /* s, t, q after the texture matrix, not divided (scaled_tc, D38) */
    double proj[4];
    double key;                 /* the program's key (SPEC 4.6) where has_key, else its 1/w */
    int8_t proj_ok, packed_ok;
    int8_t clip_state;          /* 0 not known, 1 inside every plane, 2 not */
    int8_t has_key;
    int8_t win;                 /* a window-space vertex (SPEC 4.7, make_win_vertex): proj holds what
                                   is drawn, proj_ok whether it may be; clip only its orientation */
    int8_t far;                 /* a window-space vertex outside the guard band whose triangles are cut
                                   at it (D47): proj holds its values, proj_ok is -1 */
    int8_t has_psize;           /* psize is its point size array's value (SPEC 4.9), not glPointSize's */
    double psize;
    uint8_t packed[40];
} vtx;

/* a vertex's attributes before transformation */
typedef struct {
    double pos[4], normal[3], color[4], tex[2][4];
    double fogc;                /* the fog coordinate (glFogCoord; used when GL_FOG_COORDINATE_SOURCE says so) */
    double key;                 /* the key (SPEC 4.6) where has_key */
    int has_key;
} rawv;

/* the same in binary32: the fast path's (gl_fast.c) */
typedef struct {
    float pos[4], normal[3], color[4], tex[2][4];
} fattr;

typedef struct {
    int w, h;
    uint8_t *rgba;              /* w * h texels, 4 bytes each (P8: the index in byte 0); NULL while the
                                   texture's levels are released (gltex.dropped) */
} level;

#define MAX_LEVELS 16

/* a palette (EXT_paletted_texture, SPEC D35): the entries as RGBA (an intensity in all four), its
 * width (a power of two, 1 to 256), the base class and storage format of its internal format;
 * the model's Driver._palette */
typedef struct {
    uint8_t e[256][4];
    int n, cls, fmt;
    GLenum internal;
} pndpal;
struct palvar;

typedef struct gltex {
    GLuint id;
    struct gltex *next;         /* hash chain */
    level lv[MAX_LEVELS];
    uint32_t has;               /* levels present */
    int wrap_s, wrap_t, min_filter, mag_filter, generate_mipmap, lod_bias, fmt, base_class;
    uint8_t (*palette)[4];      /* 256 entries, or NULL */
    int dirty;
    int has_desc;
    uint32_t desc[8];           /* the descriptor of the last upload */
    uint32_t serial;            /* identity of that descriptor */
    uint32_t crc_tex, crc_pal;  /* canonical log */
    int32_t used_in_frame;
    uint32_t mem_base, mem_size; /* its block in the texture heap */
    int keep;                   /* its levels stay on the CPU: sub-images change it after upload */
    int dropped;                /* its levels released after upload: only its image in the core's
                                   memory holds them (gl_tex.c, restore) */
    int sfmt;                   /* the format its image is stored in: fmt, or the 16-bit one PND_TEX16
                                   chose at the upload (gl_tex.c, tex16_format) */
    /* sub-images (gl_tex.c, upload_sub): a kept texture's image as last uploaded, on the CPU, and
       what changed in each level since (a rectangle x0, y0, x1, y1; empty: x0 >= x1) */
    uint8_t *img;
    uint32_t img_bytes, img_off[MAX_LEVELS];
    int img_n;                  /* its levels */
    int img_pad_w;              /* the image is level 0 padded to powers of two (upload): its width; else 0 */
    int sub_only;               /* img is the last upload's, changed since by sub-images only */
    uint32_t lv_stale;          /* levels whose texels only img holds (sub-images stored there) */
    int eager;                  /* uploaded at a swap before any draw took it (gl_tex.c, tex_upload_new) */
    /* a render target (tex_target_make): its image is a surface the GPU renders into, rows of
     * 0xAARRGGBB (texture format 8), tw x th of twp x thp; fresh: nothing rendered into it yet */
    int target, tw, th, twp, thp, target_fresh;
    /* the core copied into it (glCopyTexImage2D, glCopyTexSubImage2D: gl_pixel.c, copy_to_texture),
     * which made it a render target: the CPU reads its image back before it changes the texture
     * (gl_tex.c, restore) */
    int copy_target;
    /* a texture written whole again and again (gl_tex.c, rows_upload): its image in the core's
     * memory in rows of 0xAARRGGBB as a render target's (format 8; tw, th, twp as there), each
     * time the application's rows as they come. rows_stale: only that image holds its texels
     * (level 0's on the CPU are old); rows_never: it left this form once and stays out */
    int rows, rows_stale, rows_never;
    int sub_rect[MAX_LEVELS][4];
    double tc_scale[2];
    int bound;                  /* bound once: a texture to glIsTexture (glGenTextures only reserves the name) */
    /* a paletted texture (gl_tex.c, SPEC D35): its levels' color indices (w x h each, of idx_bits
     * bits), its own palette; pal_cur the palette its levels are made with (pal_set; NULL: through
     * none, 0), the one in effect at the last draw, and its image theirs (pal_upload makes it from
     * the indices); lv[] holds the levels' texels through it only where something needed them
     * (dropped: not made, restore makes them); pvar: images made with other palettes, kept for a
     * return to them, each with its palette */
    uint8_t *pidx[MAX_LEVELS];
    int idx_bits, pal_set;
    pndpal *own_pal, *pal_cur;
    struct palvar *pvar;
    int npvar;
} gltex;

typedef struct {
    int size;
    GLenum type;
    int stride;
    const uint8_t *data;
    size_t len;                 /* bytes behind data (the trace's blob), SIZE_MAX if unknown */
    int enabled;
} array_ptr;

typedef struct {
    double ambient[4], diffuse[4], specular[4], position[4], spot_dir[3];
    double spot_exp, spot_cutoff, att[3];
} light;

typedef struct {
    double ambient[4], diffuse[4], specular[4], emission[4], shininess;
} material;

typedef struct {
    GLenum mode;
    double color[4];
    GLenum combine_rgb, combine_a;
    GLenum src_rgb[3], src_a[3], op_rgb[3], op_a[3];
    int scale_rgb, scale_a;
} texenv;

typedef struct {
    pnd_dev *dev;
    pnd_gl_config cfg;
    int width, height;
    uint32_t fb_base, fb_stride;
    unsigned fb_n;                      /* fb_base is pnd_fb(fb_n) */
    int resize_w, resize_h;             /* pnd_gl_resize's size for the next frame, 0 when none */
    int read_w, read_h;                 /* the last finished frame's size and stride (glReadPixels) */
    uint32_t read_stride;
    int win_w, win_h;                   /* the program's window: the framebuffer's size, or with a
                                         * visible area (cfg.safe) smaller (gl_state.c) */
    int sa[4];                          /* the window's rectangle in the framebuffer with an area: x, y
                                         * from the top, w, h; w 0 none (the window is the framebuffer) */
    int relayout;                       /* a new area: the layout again at the next fb_take_size */
    int pv_rows;                        /* the window's framebuffers have rows a power of two wide, for
                                         * the back buffer kept (cfg.preserve, gl_draw.c pv_copy) */
    int read_win_w, read_win_h, read_sa[4];  /* the last finished frame's (glReadPixels) */
    pnd_gl_stats st;
    FILE *canon;
    void (*on_swap)(void);              /* after each swap (src/glue.c: PND_STATS=N) */
    int swap_interval;                  /* pnd_gl_swap_interval: refreshes a swap waits for, 0 none */
    uint32_t vs_refresh;                /* the screen's refresh count when the last swap returned */
    int in_order;                       /* dev_in_order as last set (-1: not yet) */

    /* command words not yet handed to the core */
    uint32_t *cw;
    unsigned cw_n, cw_cap;

    /* vertex data: the frame's buffer, the pending draw's packed vertices */
    uint32_t vring_base, vring_ptr;
    uint32_t vring_limit;               /* where the frame's vertex data must end (its buffer's end, or more) */
    int vring_borrowed;                 /* 1: the frame took the buffers above its own, 2: those below too */
    uint32_t vtx_drop_said;             /* the frame whose dropped draws were last said (1-based) */
    uint8_t *pending;
    size_t pending_n, pending_cap;
    int pending_flags, pending_fmt;     /* pending_flags < 0: none yet */
    /* the fast path's batches: indexed (16-bit indices into the batch's vertices) */
    int pending_indexed;
    uint32_t pending_vn;                /* vertices in the batch */
    /* where its vertices go: g->pending, or (vout_direct) straight into the frame's vertex buffer,
       at the address flush_indexed gives the batch (gl_fast.c, batch_start) */
    uint8_t *vout;
    int vout_direct;
    uint16_t *pidx;
    size_t pidx_n, pidx_cap;
    uint32_t batch;                     /* counts batches; a vertex packed in another is packed anew */
    /* the state snapshots the core writes in this frame, one for each DRAW or CLEAR that follows a
       register or texture change (doc/CORE.md §4); counted to report a frame past PND_SNAPSHOTS */
    uint32_t snaps, snaps_reported;
    int snap_dirty;

    /* GL state */
    GLenum matrix_mode;
    mstack mv, proj, tex[2];
    double viewport[4];
    double vp_user[4];                  /* the program's glViewport (its queries, with a safe area) */
    double depth_range[2];
    uint32_t enabled;
    uint8_t texgen_on;                  /* TEXGEN_ON: bits 0-3 unit 0's s t r q, 4-7 unit 1's */
    uint8_t q_seen;                     /* a texture coordinate q other than 1 current at glBegin or
                                         * given since (fast_mode's proj_tc) */
    double user_plane[MAX_CLIP_PLANES][4];   /* glClipPlane, in eye coordinates */
    texgen tg[2];                       /* glTexGen of each unit (SPEC F16) */
    GLuint list_compiling;              /* the display list being compiled, 0 none */
    int list_execute;                   /* GL_COMPILE_AND_EXECUTE */
    GLuint list_base;                   /* glListBase: added to each name of glCallLists */
    int gl_multisample;
    double cur_color[4], cur_normal[3], cur_tex[2][4];
    int active_unit, client_unit;
    GLuint unit_tex[2];
    texenv env[2];
    int shade_flat;
    GLenum cull_face, front_face, depth_func;
    GLenum poly_mode[2];                /* glPolygonMode of front and back faces (0.5.25, D32) */
    int poly_fill_pass;                 /* draw_primitives: a polygon of a non-fill mode, filled */
    int poly_back;                      /* its lines or points take the back color (two-sided lighting) */
    int bin_clear_seen;                 /* the core's overflow flag read clear in this context */
    uint64_t tri_at_frame, vtx_at_frame; /* triangles_out and vertex_bytes when the frame began (stats) */
    int depth_mask;
    GLenum blend_src, blend_dst, blend_eq;
    double blend_color[4];
    GLenum alpha_func;
    double alpha_ref;
    GLenum st_func, st_sfail, st_dpfail, st_dppass;
    GLint st_ref;
    GLuint st_cmask, st_wmask;
    GLenum logic_op;
    int color_mask[4];
    int scissor[4];
    int sc_user[4];                     /* the program's glScissor (its queries, with a safe area) */
    double clear_color[4], clear_depth;
    GLint clear_stencil;
    double poly_offset[2];
    GLenum fog_mode;
    GLenum fog_src;             /* GL_FOG_COORDINATE_SOURCE: GL_FRAGMENT_DEPTH, or GL_FOG_COORDINATE */
    double cur_fogc;            /* the current fog coordinate */
    double fog_density, fog_start, fog_end, fog_color[4];
    light lights[8];
    material mat[2];
    double lm_ambient[4];
    int local_viewer, two_side;
    GLenum cm_mode, cm_face;
    double point_size, pt_min, pt_max, pt_fade, pt_att[3];
    int sprite_on;              /* GL_POINT_SPRITE_OES (SPEC 4.9, D52; its own field: the CAP word is full) */
    int coord_replace[2];       /* each unit's GL_COORD_REPLACE_OES */
    double line_width;
    int unpack_alignment, unpack_row_length, pack_alignment, pack_row_length;
    double sample_coverage;
    int sample_invert;
    array_ptr arr_vertex, arr_normal, arr_color, arr_tex[2], arr_fog;
    array_ptr arr_key;          /* glOrderKeyPointerPND (SPEC 4.6) */
    array_ptr arr_psize;        /* glPointSizePointerOES (SPEC 4.9) */
    int psize_draw;             /* a draw from the arrays: its vertices take arr_psize's sizes (array_vertex) */
    size_t extent;              /* pnd_gl_extent */
    /* ordered translucency and window-space vertices (gl_order.c; SPEC 4.6, 4.7, D45): the two
     * capabilities (switches of their own: the 32 of enabled are taken), the current key
     * (glOrderKeyfPND; until it is set a vertex's key is its 1/w), the order's parameters, the
     * windows' origin, the minimum area (glCullMinAreaPND, 0 none); ext_on: any of the switches or
     * a minimum area, the one word the fast path tests (ext_update); ord_dirty: a register or a
     * texture changed since the set's last state was taken */
    int ord_on, win_on, ext_on, ord_dirty;
    double cur_key;
    int cur_key_set;
    float ord_shallow, ord_deep, ord_cuts, ord_parts;
    GLenum win_origin;
    double min_area;

    /* immediate mode */
    GLenum in_begin;
    int in_begin_active;
    int begin_exact;                    /* a glMaterial between glBegin and glEnd: the exact path to glEnd */
    vtx *begin;
    size_t begin_n, begin_cap;
    rawv *rbegin;                       /* the fast path's: attributes, transformed at glEnd */
    size_t rbegin_n, rbegin_cap;
    fattr *fbegin;                      /* the same in binary32 where begin_f: the fast path, no
                                           generated coordinates (decided at glBegin) */
    size_t fbegin_n, fbegin_cap;
    int begin_f;

    /* registers as last written */
    uint32_t shadow[R_NUM];
    uint32_t shadow_valid;
    uint32_t bound_serial[2];
    uint32_t desc_serial;
    double unit_scale[2][2];

    /* texture objects */
    gltex *tex_hash[1024];
    pndpal *shared_pal;                 /* EXT_shared_texture_palette's, or NULL */

    uint32_t fence_value;
    uint32_t frame;
    /* render targets (GL_EXT_framebuffer_object: gl_draw.c, rt_set): the framebuffer objects'
     * textures by name (1 to 63), the one bound, the texture rendered into (0: the window), whether
     * the window's frame was ended for one and goes on (no DISCARD at the swap), and the window's
     * own values while a target has their places */
    GLuint fbo_tex[64], fbo_bound, rt_tex;
    uint64_t fbo_used;
    /* renderbuffers (gl_draw.c): each object's color, depth and stencil renderbuffer (0 none), the
     * renderbuffers' sizes and formats, the one bound, the object bound to read from; the object
     * that stands for the window (0 none; fbo_alias_off: none ever again), whether its picture
     * waits for its copy, and what was drawn when the window was bound after it */
    uint8_t fbo_rb[64], fbo_drb[64], fbo_srb[64];
    uint16_t rb_w[64], rb_h[64], rb_fmt[64];
    uint64_t rb_used;
    GLuint rb_bound, fbo_read;
    GLuint fbo_alias;
    int fbo_alias_off, fbo_alias_drawn;
    uint64_t fbo_alias_mark;
    int fbo_tex_seen;                   /* a texture was a color buffer: the window's first clear is held back (gl_draw.c) */
    int rt_part;
    /* reads of the frame being drawn (gl_draw.c read_surface, SPEC D41): the reads' fence asked for
     * last; the part being drawn holds depth or stencil values that a later draw could test
     * against (a pass end would lose them); glReadBuffer named the front buffer */
    uint32_t rfence;
    int z_live, s_live;
    int read_front;
    int rows_reads;                     /* the window's rows a power of two wide for the core's copies
                                         * from it (gl_state.c, fb_rows_for_reads) */
    /* the raster position (gl_pixel.c): window x, y, z and the clip w, valid, its color, texture
     * coordinates and distance; glPixelZoom */
    double rp_pos[4], rp_color[4], rp_tex[4], rp_dist;
    int rp_valid;
    double pixel_zoom[2];
    int unpack_lsb_first;               /* GL_UNPACK_LSB_FIRST: a bitmap's bits from the low one (glBitmap) */
    /* glLineStipple and GL_LINE_STIPPLE (gl_draw.c, SPEC D42): a switch of its own (the 32 of
     * enabled are taken) */
    int stipple_on, stipple_factor;
    uint16_t stipple_pattern;
    /* glPolygonStipple and GL_POLYGON_STIPPLE (gl_pixel.c, SPEC D44): the switch, the pattern (32
     * rows of 4 bytes from the high bit, the bottom row first), a change not yet in its texture; the
     * stage a stippled draw takes (-1: none), and the accumulation buffer's clear value */
    int pstipple_on, pstipple_dirty;
    uint8_t pstipple[128];
    int ps_stage;
    double accum_clear[4];
    int read_exact;                     /* a read of what was drawn, whatever the depth (glAccum) */
    /* the window's clear that opens a frame, held back while the application uses render targets
     * (clear_flush, gl_draw.c): the buffers, and the registers a clear goes by as they were */
    /* the scissor registers' values without the viewport (sync_scissor): what a clear goes by */
    uint32_t sc_plain[2];
    struct { int on, tail; uint32_t mask, reg[8]; } clear_def;   /* tail: of depth and stencil alone, issued before the next draw */
    /* depth layers (gl_draw.c, zl_clear): the layers this frame has and the one drawn into, its
     * part of the depth range; drawn: something was drawn since the frame's start or the last full
     * clear of the depth; sw: that clear was a step to the next layer; last: a draw after it makes
     * it one the next frame wants a layer for (want); low: frames in a row that wanted fewer */
    int zl_max, zl_n, zl_k, zl_drawn, zl_sw, zl_last, zl_want, zl_low;
    double zl_lo, zl_hi;
    struct { int width, height, sa[4]; uint32_t fb_base, fb_stride; double vp_scale[2]; } win;
    /* the queues' depth (gl_draw.c, queue_depth): the core's time a frame and the time between swaps,
     * averaged over about 32 frames, the core's frame count seen, and the choice */
    double q_core_us, q_period_us, q_swap_us;
    uint32_t q_core_frames, q_swaps;
    int q_short;
    uint32_t q_run;                         /* frames of this short stretch */
    double q_hold_us, q_backoff_us;         /* after a failed try: no next one before this time; the wait's length */
    double q_fail_core_us;                  /* the core's time a frame when that try failed */
    /* ... and the frames' wait for the screen (0.5.66): its time a frame averaged as the others, the
     * screen's total at the last swap, why the queues are short (1 the core, 2 the screen) and, for 2,
     * the time between swaps when that stretch began */
    double q_wait_us, q_screen_seen, q_screen_period_us;
    int q_why;

    /* the capture (pnd_gl_config): the core's state at the frame's start and the texture
     * blocks the frame binds */
    uint32_t fb_words[4];               /* the last SET_FB */
    uint32_t bound_desc[2][8], bound_blk[2][2];
    uint32_t bound_crc[2][2];           /* the bound textures' checksums (the canonical log; gl_order.c) */
    int bound_ok[2];
    uint32_t start_regs[R_NUM], start_fb[4], start_desc[2][8], start_blk[2][2];
    int start_ok[2];
    uint32_t (*fblk)[2];
    size_t fblk_n, fblk_cap;
} glctx;

extern glctx *g;

/* round half to even as lrint does in the default rounding mode, without the library call:
 * below 2^51 adding 1.5 * 2^52 leaves no fraction bits */
static inline long rne(double x)
{
    if (x > -2251799813685248.0 && x < 2251799813685248.0)
        return (long)((x + 6755399441055744.0) - 6755399441055744.0);
    return lrint(x);
}

static inline double clamp01(double x)
{
    return x < 0.0 ? 0.0 : x > 1.0 ? 1.0 : x;
}

/* a depth of the application's (0 to 1) in the depth layer drawn into (gl_draw.c, zl_clear); the
 * value itself with one layer */
static inline double zl_map(double z)
{
    return g->zl_lo + z * (g->zl_hi - g->zl_lo);
}

static inline uint8_t to_u8(double x)
{
    if (x != x)         /* NaN (a vertex made from NaN, GLExcess's particles): 0, as the model */
        return 0;
    return (uint8_t)rne(clamp01(x) * 255.0);
}

/* an index of 2 or 4 bytes, little-endian at any alignment: one load where the machine is
 * little-endian (the bytes put together took four loads and their shifts on the A9) */
static inline uint32_t le16(const uint8_t *p)
{
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    uint16_t v;
    memcpy(&v, p, 2);
    return v;
#else
    return (uint32_t)(p[0] | p[1] << 8);
#endif
}

static inline uint32_t le32(const uint8_t *p)
{
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
#else
    return (uint32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24);
#endif
}

static inline mat4 *mtop(mstack *s)
{
    return &s->s[s->n - 1];
}

size_t pixels_span(int w, int h, GLenum fmt, GLenum type, int alignment, int row_length);

/* the matrix stacks' arithmetic (gl_state.c), pure functions of a stack */
mstack *mat_select(GLenum mode, int unit, mstack *mv, mstack *proj, mstack *tex);
int cap_bit_index(GLenum cap);
void mat_identity(mstack *s);
void mat_load(mstack *s, const double m[16]);
void mat_mult(mstack *s, const double m[16]);
int mat_push(mstack *s);
void mat_pop(mstack *s);
void mat_translate(mstack *s, double x, double y, double z);
void mat_scale(mstack *s, double x, double y, double z);
void mat_rotate(mstack *s, double angle, double x, double y, double z);
void mat_ortho(mstack *s, double l, double r, double b, double t, double n, double f);
void mat_frustum(mstack *s, double l, double r, double b, double t, double n, double f);
void mat_lookat(mstack *st, double ex, double ey, double ez, double cx, double cy, double cz,
                double ux, double uy, double uz);

/* m v, column-major, in the model's order of operations */
static inline void m_vec(const mat4 *mm, const double v[4], double out[4])
{
    const double *m = mm->m;
    double r0 = m[0] * v[0] + m[4] * v[1] + m[8] * v[2] + m[12] * v[3];
    double r1 = m[1] * v[0] + m[5] * v[1] + m[9] * v[2] + m[13] * v[3];
    double r2 = m[2] * v[0] + m[6] * v[1] + m[10] * v[2] + m[14] * v[3];
    double r3 = m[3] * v[0] + m[7] * v[1] + m[11] * v[2] + m[15] * v[3];
    out[0] = r0, out[1] = r1, out[2] = r2, out[3] = r3;
}

/* gl_state.c */
void set_reg(int idx, uint32_t value);
void sync_all_state(void);
void fb_resize(int width, int height);
/* splash.c: the start animation (doc/DISTRIBUTION.md): whether this context plays it (PND_SPLASH,
 * the core load), and its frames, after which the GL state is a new context's */
int splash_wanted(void);
void splash_play(int width, int height);
int splash_holds_screen(void);
int fb_take_size(void);
void sync_texenv(int unit);
void light_vertex(const double eye[3], const double n[3], const double color[4], int back, double out[4]);
double fog_factor(const double eye[4]);
/* the fast path's fog tables (gl_fast.c, 0.5.80): how many were made since the start (PND_STATS's line);
 * fog_table_check, for the host check fogtabtest: HOW 0, 1 when the fog as set gives the same table by both
 * searches; 1 or 2, one search alone */
extern uint32_t fog_tables_made;
int fog_table_check(int how);
/* the driver's overlay (hud.c): at every swap; a notice of the driver's own; held back while the
 * start animation plays or the last, black frame goes out */
extern int hud_hold;
void hud_frame(void);
void hud_notice(const char *fmt, ...);
void hud_warning(const char *fmt, ...);         /* hud.c: a notice whatever PND_HUD says (0.5.26) */
int hud_set(int mode);                          /* hud.c: the mode from now on, < 0 the statistics toggled (0.5.51) */
void batch_to_pending(void);                    /* gl_fast.c: a batch written in place into g->pending (0.5.27) */
int attrib_room(void);          /* a glPushAttrib and a glPushClientAttrib more would fit their stacks */
double fog_vertex(const double eye[4], double fogc);    /* by the distance or by the fog coordinate, as the source says */
size_t take_extent(void);       /* the extent of the call's pointer argument, consumed */

/* buffer objects (buffer.c): kept on the program's side, under the arrays (entry.c) */
GLuint buffer_bound(GLenum target);                     /* the name bound to the target, 0 none */
void buffer_bind(GLenum target, GLuint id);
const uint8_t *buffer_store(GLuint id, size_t *size);   /* the data store, NULL without one */
int buffer_query(GLenum pname, double *v);              /* glGet's bindings: 1 and the value */
/* entry.c */
size_t entry_take_extent(void);                         /* take_extent on the program's side */
void entry_buffer_gone(GLuint id);                      /* a buffer object is deleted: no array reads it */
void list_call_offset(GLuint off);                      /* gl_list.c: one name of glCallLists */

/* gl_draw.c */
void flush_draw(void);
/* gl_tex.c, the staged rows: the application's thread stores a texture's whole new image in a block
 * offered for it (0: no offer), and the driver's thread takes the block as the image */
int tex_stage_take(GLuint name, int w, int h, const void *pixels, size_t stride, int swap, uint32_t out[2]);
void tex_staged(GLsizei w, GLsizei h, uint32_t base, uint32_t size);
void tex_destroy_all(void);              /* gl_tex.c: the context ends */
void clear_flush(void);                 /* gl_draw.c: the window's clear held back, now */
int fbo_presenting(void);
int clear_defer(uint32_t mask, uint32_t color, uint32_t depth, uint32_t stencil);
int zl_clear(void);
void zl_whole(void);
void clear_emit(uint32_t mask, uint32_t color, uint32_t depth, uint32_t stencil);
void clear_now(GLbitfield mask, uint32_t color);   /* gl_state.c: glClear's work with the color given */
int rect_clear_begin(void);             /* gl_draw.c: glEnd's vertices as a clear (SPEC 4.8), 1 when they were */
void rt_set(GLuint texture);            /* gl_draw.c: the color buffer is this texture (0: the window) */
void fb_surface_changed(void);          /* gl_state.c: the viewport, scissor and cull again for a new surface */
int tex_target_make(gltex *t);          /* gl_tex.c: 1 when the texture is (now) a render target */
void tex_view_fb(gltex *t, uint32_t base, int w, int h, uint32_t stride);  /* gl_tex.c: a framebuffer as a texture */
void draw_primitives(GLenum mode, vtx **verts, size_t n);
void make_vertex(const double pos[4], const double normal[3], const double color[4],
                 const double tex[2][4], double fogc, vtx *v);
/* a vertex by GL's transform whatever GL_WINDOW_VERTICES_PND says (the raster position) */
void make_clip_vertex(const double pos[4], const double normal[3], const double color[4],
                      const double tex[2][4], double fogc, vtx *v);
void pending_reserve(size_t end);       /* gl_draw.c: room in the batch for its first END bytes */
void batch_cap(void);                   /* gl_draw.c: a batch ends at 4 MB, before the next primitive */
void cmd_bind_desc(int stage, const uint32_t desc[8], uint32_t crc_tex, uint32_t crc_pal, uint32_t mem_base,
                   uint32_t mem_size);  /* gl_draw.c: BIND_TEXTURE of a descriptor (cmd_bind_texture's) */

/* gl_order.c: the ordered set (SPEC 4.6). A triangle's corner as it is drawn: window x, y (the
 * framebuffer's, as packed), z, rhw (with |q|, as packed), its key, the texture coordinates of both
 * stages as packed, its color and fog bytes; binary32 but the bytes. (A part's first corner's
 * pad_[0]: the part is cut from a triangle with a window-space corner outside the guard band, D47.) */
typedef struct {
    float x, y, z, w, k, s0, t0, s1, t1;
    uint8_t c[4], fog, pad_[3];
} ocorner;
typedef struct {
    ocorner v[3];
    uint32_t st;                        /* its state */
} otri;
/* A triangle of the set, field by field: what a triangle of one texture unit draws with in the first
 * three of its 32-byte cache lines (the drawing reads the set in the order drawn, a triangle
 * anywhere in it: the lines it reads are what that costs the A9), the keys and the second unit's
 * coordinates in the fourth. 128-byte aligned. */
typedef struct {
    float x[3], y[3], z[3], w[3], s0[3], t0[3];
    uint8_t c[3][4], fog[3];
    uint8_t far;                        /* a window-space triangle with a corner outside the guard band,
                                           its corners as given: cut at the band as it is drawn (D47) */
    uint32_t st;                        /* its state (ord_commit) */
    float k[3], s1[3], t1[3];
} oset;
oset *ord_reserve(size_t max);          /* room for MAX triangles in the set from the pointer on, the state now */
void ord_commit(size_t k);              /* K of them filled: they join the set with that state */
void ord_far(oset *t);                  /* one just committed has a window-space corner outside the guard band (D47) */
static inline void oset_put(oset *o, int j, const ocorner *c)   /* corner J of a triangle */
{
    o->x[j] = c->x, o->y[j] = c->y, o->z[j] = c->z, o->w[j] = c->w, o->s0[j] = c->s0, o->t0[j] = c->t0;
    memcpy(o->c[j], c->c, 4);
    o->fog[j] = c->fog, o->k[j] = c->k, o->s1[j] = c->s1, o->t1[j] = c->t1;
}
void ord_flush(void);                   /* the set drawn in its order; nothing when it is empty */
void ord_reset(void);                   /* a new context: the set empty */
/* rne((double)v * 256), a packed position. Where |v| < 2^14 (the bits tell, without a float compare:
 * the A9 waits for its flags) v x 256 is exact in binary32 and rounds half to even into an integer:
 * on the ARM in one VFP conversion in the FPSCR's mode (round to nearest even, as gl_fast.c's cvt_f),
 * elsewhere from the bits (the mantissa m x 2^-sh, sh 2 or more, plus half - 1 and the kept bit's
 * parity). Else in binary64. */
static inline uint32_t px256(float v)
{
    uint32_t u, a;
    memcpy(&u, &v, 4);
    a = u & 0x7FFFFFFFu;
    if (a < 0x46800000u) {
#if defined(__arm__) && defined(__ARM_FP)
        float t;
        __asm__("vcvtr.s32.f32 %0, %1" : "=t"(t) : "t"(v * 256.0f));
        memcpy(&u, &t, 4);
        return u;
#else
        uint32_t sh = 142 - (a >> 23), m = (a & 0x7FFFFFu) | 0x800000u, q;
        q = sh > 24 ? 0 : (m + (1u << (sh - 1)) - 1 + ((m >> sh) & 1)) >> sh;
        return u >> 31 ? 0u - q : q;
#endif
    }
    return (uint32_t)(int32_t)rne((double)v * 256);
}
/* a packed depth: rne((double)z * 16777215) clamped to 0..0xFFFFFF; for 0 <= z <= 1 (the bits tell)
 * the product is exact in binary64 and within the range: on the ARM one VFP conversion of it,
 * elsewhere from the bits (z = m x 2^-sh, sh 23 or more; m x 16777215 has 48 bits) */
static inline uint32_t pz24(float z)
{
    uint32_t u;
    memcpy(&u, &z, 4);
    if (u <= 0x3F800000u) {
#if defined(__arm__) && defined(__ARM_FP)
        float t;
        __asm__("vcvtr.s32.f64 %0, %P1" : "=t"(t) : "w"((double)z * 16777215.0));
        memcpy(&u, &t, 4);
        return u;
#else
        uint32_t sh = 150 - (u >> 23);
        if (sh > 48)
            return 0;                   /* (below 2^-25: less than half a step; and subnormals) */
        uint64_t p = (uint64_t)((u & 0x7FFFFFu) | 0x800000u) * 16777215u;
        return (uint32_t)((p + (1ull << (sh - 1)) - 1 + ((p >> sh) & 1)) >> sh);
#endif
    }
    long r = rne((double)z * 16777215);
    return r < 0 ? 0 : r > 0xFFFFFF ? 0xFFFFFF : (uint32_t)r;
}
/* gl_draw.c's f32() of a binary32 value read from memory, as bits (no VFP register in between): a
 * zero, a subnormal or a NaN 0 */
static inline uint32_t fzb(const float *p)
{
    uint32_t u, e;
    memcpy(&u, p, 4);
    e = u & 0x7F800000u;
    return e == 0 || (e == 0x7F800000u && (u & 0x7FFFFFu)) ? 0 : u;
}

/* A packed vertex (pack_vertex's 32 bytes, 40 with FMT 1) at P, 4-byte aligned, from the fields at
 * the pointers: px256 x and y, pz24 z with the fog over it, fz32 rhw, the color bytes, fz32 s and t
 * (and the second unit's, then a zero word; else a zero word). On the ARM the binary32 values go
 * from memory into VFP registers and out to P without the ARM's registers (each move between the
 * two waits for the VFP: the A9 spent most of a vertex on them); the bits tell which values take
 * the general code. */
static inline __attribute__((always_inline)) void pack_vtx(uint8_t *p, const float *x, const float *y, const float *z,
                                                           const float *w, const uint8_t *c, uint32_t fog, const float *s0,
                                                           const float *t0, const float *s1, const float *t1, int fmt)
{
    uint32_t *o = (uint32_t *)(void *)p;
#if defined(__arm__) && defined(__ARM_FP)
    const float *xy[2] = { x, y };
    for (int i = 0; i < 2; i++) {
        uint32_t u;
        memcpy(&u, xy[i], 4);
        if ((u & 0x7FFFFFFFu) < 0x46800000u) {
            float f, t;
            __asm__("vldr %0, %1" : "=t"(f) : "m"(*xy[i]));
            __asm__("vcvtr.s32.f32 %0, %1" : "=t"(t) : "t"(f * 256.0f));
            ((float *)(void *)o)[i] = t;
        } else
            o[i] = (uint32_t)(int32_t)rne((double)*xy[i] * 256);
    }
    uint32_t zu;
    memcpy(&zu, z, 4);
    if (zu <= 0x3F800000u) {
        float f, t;
        __asm__("vldr %0, %1" : "=t"(f) : "m"(*z));
        __asm__("vcvtr.s32.f64 %0, %P1" : "=t"(t) : "w"((double)f * 16777215.0));
        ((float *)(void *)o)[2] = t;
        p[11] = (uint8_t)fog;           /* (0 .. 0xFFFFFF: its top byte the fog's) */
    } else
        o[2] = pz24(*z) | fog << 24;
#else
    o[0] = px256(*x), o[1] = px256(*y), o[2] = pz24(*z) | fog << 24;
#endif
    o[3] = fzb(w);
    memcpy(&o[4], c, 4);
    o[5] = fzb(s0), o[6] = fzb(t0);
    if (fmt == 1)
        o[7] = fzb(s1), o[8] = fzb(t1), o[9] = 0;
    else
        o[7] = 0;
}
static inline void ext_update(void)
{
    g->ext_on = g->ord_on || g->win_on || g->min_area > 0.0;
}
void emit_words(const uint32_t *w, unsigned n);
void cmd_draw(uint32_t base, uint32_t count, int fmt, int flags, uint32_t crc, uint32_t ibase, uint32_t icrc);
int array_raw(long i, rawv *r);

/* gl_fast.c */
#define DRAW_FLAT 4
int fast_mode(GLenum mode, int immediate);   /* immediate: glBegin/glEnd, which may generate texture coordinates */
void texgen_begin(void);
void texgen_vertex(const double pos[4], const double normal[3], double tex[2][4]);
void fast_draw_arrays(GLenum mode, GLint first, GLsizei count);
void fast_scissor_report(void);
void fast_draw_elements(GLenum mode, const uint8_t *ip, size_t n, int ts);
void fast_reset(void);          /* a new context: what the fast path keeps from draw to draw is stale */
void index_range(const uint8_t *ip, size_t n, int ts, uint32_t *lo, uint32_t *hi);   /* entry.c */
void fast_draw_raw(GLenum mode, const rawv *r, size_t n);
void fast_draw_f(GLenum mode, const fattr *f, size_t n);
void raw_to_f(const rawv *r, fattr *f);
void cmd_bind_texture(int stage, const gltex *t);
void cmd_simple(const uint32_t *w, unsigned n);
uint32_t crc32_buf(uint32_t crc, const void *p, size_t n);
void capture_mark(void);

/* gl_query.c */
void read_frame(GLint x, GLint y, GLsizei w, GLsizei h, int ncomp, size_t row, uint8_t *out, int bgra);  /* bgra: B, G, R(, A) */
/* gl_draw.c: the surface a read takes (SPEC D41) and where its pixels are in the core's memory:
 * rows of STRIDE bytes from BASE, W x H pixels, bottom up (yup: a render target) or from the top
 * (the window's framebuffers, the program's window at SA there when sa[2], else all of it, WIN_W x
 * WIN_H of the program's pixels); prev: the frame before the one being drawn */
typedef struct {
    uint32_t base, stride;
    int w, h, yup, prev;
    int sa[4], win_w, win_h;
    int same;                           /* it is the color buffer drawn into */
} rsurf;
/* RS_LOOK: where it is, nothing done; RS_CORE: the part drawn into it ended, so that a draw that
 * samples it comes after what it shows; RS_CPU: that, and the core has written it when this
 * returns. 0: nothing to read (emulated, no frame yet) */
enum { RS_LOOK, RS_CORE, RS_CPU };
int read_surface(rsurf *r, int how);
void sync_blend_target(void);          /* gl_state.c: the blend factors again for the color buffer bound (D51) */
uint64_t pnd_drawn(void);               /* gl_draw.c: what was drawn and cleared so far */
void pnd_read_wait(void);               /* gl_draw.c: until the core has done everything sent so far */
int pnd_part_depth(void);               /* gl_draw.c: the part being drawn holds depth or stencil values */
/* gl_pixel.c: a filled draw with the polygon stipple sets its stage up (the stage's draw flag, 0 when
 * it is drawn without the pattern) and puts the state back after it */
int pstipple_begin(void);
void pstipple_end(void);
void accum_clear_buffer(void);          /* gl_pixel.c: glClear's GL_ACCUM_BUFFER_BIT */
/* gl_tex.c: a texture of the driver's on a stage for the draws from now on (uploaded where it
 * changed); its descriptor's serial noted as the stage's */
int tex_bind_stage(int stage, GLuint name);
uint32_t texenv_mode_code(GLenum mode);  /* gl_state.c: a fixed texture environment's register value */
void sync_alpha_test(void);             /* gl_state.c: the alpha test's register from the state */
/* gl_tex.c: a pixel rectangle by the unpack state as RGBA texels (w x h, row 0 first, malloc'd); NULL
 * for a format or type the textures do not take */
uint8_t *tex_decode_pixels(int w, int h, GLenum fmt, GLenum type, const void *data, size_t len);
/* gl_pixel.c: glCopyTexImage2D's and glCopyTexSubImage2D's rectangle (x, y, w, h) of the surface
 * read into T's level 0 at (xoff, yoff) by the core; whole: the rectangle is all of the level.
 * 0: not so (the CPU copies) */
int copy_to_texture(gltex *t, int xoff, int yoff, int x, int y, int w, int h, int whole);
int copy_core_on(void);                 /* gl_pixel.c: PND_COPY_CORE, 1 unless 0 */
/* gl_tex.c: the texture a render target as tex_target_make makes it, its level 0 written into the
 * surface when keep (else cleared) */
int tex_target_from(gltex *t, int keep);
void fb_rows_for_reads(void);           /* gl_state.c: the window's rows a power of two wide from the next frame */
/* gl_state.c: a new visible area (cfg.safe, percent) for the window from the next call on */
void fb_safe(int percent);
/* gl_state.c: the back buffer kept across a swap or not (cfg.preserve), from the next frame without a
 * draw on: 1 when it is kept at the window's size (its rows fit a framebuffer) or when off */
int fb_preserve(int on);
/* gl_draw.c: the back buffer is kept now: every frame starts as the one before it ended */
int pv_active(void);
/* gl_draw.c, gl_fast.c: lines drawn by GL's rule for single-sampled lines (SPEC D40): the frame
 * has no multisampling, or GL_MULTISAMPLE is off */
#define LINE_ALIASED() (!(g->cfg.msaa && g->gl_multisample))
/* and how far its ties go along the minor axis (256ths of a pixel): toward GL's lower window
 * coordinates, down a flat line's (the framebuffer's y grows downward: +), left on a steep one's
 * (-; SPEC D43); the model's too */
#define LINE_TIE 1

/* gl_tex.c */
int bind_for_draw(void);
gltex *tex_get(GLuint id, int create);
GLuint tex_names_snapshot(uint8_t *bits, GLuint limit, int *big);
void tex_names_next(GLuint next);
void tex_frame_end(void);
void tex_init(void);
void tex_memory(size_t *cpu, size_t *core, unsigned *count);
void tex_dump(FILE *f);

#endif
