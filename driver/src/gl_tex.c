/* gl_tex.c - Texture objects, pixel unpacking, mipmaps and uploads in the
 * block layout (model/pinedra/gl/driver.py "textures", host.upload_texture,
 * texture.texel_address). Every upload goes to new memory (copy-on-write: a
 * frame in flight may still read the old one); a block returns to the heap
 * once the fence of the last frame that bound it has passed. A texture that
 * sub-images change keeps its image on the CPU and has only what changed
 * encoded again (upload_sub). */
#include <malloc.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#if defined(__ARM_NEON) && defined(__arm__)
#include <arm_neon.h>
#endif

#include <stdatomic.h>
#include "gl_int.h"
#include "thread.h"

/* ------------------------------------------------------------- heap */

typedef struct { uint32_t base, size, fence; } blk;

static blk *free_list, *later;
static size_t nfree, nlater, cap_free, cap_later;

static void heap_insert(uint32_t base, uint32_t size)
{
    size_t i = 0;
    while (i < nfree && free_list[i].base < base)
        i++;
    if (i > 0 && free_list[i - 1].base + free_list[i - 1].size == base) {
        free_list[i - 1].size += size;
        if (i < nfree && base + size == free_list[i].base) {
            free_list[i - 1].size += free_list[i].size;
            memmove(&free_list[i], &free_list[i + 1], (nfree - i - 1) * sizeof(blk));
            nfree--;
        }
        return;
    }
    if (i < nfree && base + size == free_list[i].base) {
        free_list[i].base = base;
        free_list[i].size += size;
        return;
    }
    if (nfree == cap_free) {
        cap_free = cap_free ? 2 * cap_free : 64;
        free_list = realloc(free_list, cap_free * sizeof(blk));
    }
    memmove(&free_list[i + 1], &free_list[i], (nfree - i) * sizeof(blk));
    free_list[i] = (blk){ base, size, 0 };
    nfree++;
}

static void heap_collect(uint32_t done)
{
    size_t k = 0;
    for (size_t i = 0; i < nlater; i++) {
        if ((int32_t)(done - later[i].fence) >= 0)
            heap_insert(later[i].base, later[i].size);
        else
            later[k++] = later[i];
    }
    nlater = k;
}

static void heap_free_after(uint32_t base, uint32_t size, uint32_t fence)
{
    if (!size)
        return;
    if (nlater == cap_later) {
        cap_later = cap_later ? 2 * cap_later : 64;
        later = realloc(later, cap_later * sizeof(blk));
    }
    later[nlater++] = (blk){ base, size, fence };
}

/* first fit, 64-byte aligned (sizes are multiples of 64); 0 when nothing fits */
static uint32_t heap_alloc(uint32_t size)
{
    for (int tries = 0;; tries++) {
        for (size_t i = 0; i < nfree; i++)
            if (free_list[i].size >= size) {
                uint32_t b = free_list[i].base;
                if (b + size - pnd_tex_start() > g->st.tex_heap_top)
                    g->st.tex_heap_top = b + size - pnd_tex_start();
                free_list[i].base += size;
                free_list[i].size -= size;
                if (!free_list[i].size) {
                    memmove(&free_list[i], &free_list[i + 1], (nfree - i - 1) * sizeof(blk));
                    nfree--;
                }
                return b;
            }
        if (!nlater || tries > 64)
            return 0;
        /* wait for the oldest block still held by a frame in flight */
        uint32_t f = later[0].fence;
        for (size_t i = 1; i < nlater; i++)
            if ((int32_t)(later[i].fence - f) < 0)
                f = later[i].fence;
        if ((int32_t)(f - g->fence_value) > 0) {
            /* held by the frame being built: it has to go out first */
            return 0;
        }
        g->st.tex_heap_waits++;
        dev_fence_wait(g->dev, f);
        heap_collect(dev_fence_read(g->dev));
    }
}

/* the fence after which nothing reads t's current block */
static uint32_t tex_release_fence(const gltex *t)
{
    return t->used_in_frame >= 0 ? (uint32_t)t->used_in_frame + 1 : 0;
}

static void stage_reset(void);

void tex_init(void)
{
    nfree = nlater = 0;
    /* from 0x3500_0000, or behind a bin heap of more than 16 MB in the window (dev.c, pnd_tex_start) */
    heap_insert(pnd_tex_start(), PND_TEX + PND_TEX_SIZE - pnd_tex_start());
    stage_reset();                      /* an offer of the context before named a block of its heap */
}

/* paletted textures' images made with other palettes (below, pal_apply) */
#define PAL_VARS 8

struct palvar {
    pndpal *pal;                        /* the palette it was made with (NULL: none); the variant's own */
    int sfmt;
    uint32_t mem_base, mem_size, desc[8], crc_tex, crc_pal;
    double tc_scale[2];
    int32_t used_in_frame;
};

static void tex_free_levels(gltex *t);

/* the context ends: every texture's memory on the CPU (a program that makes its renderer anew,
 * as SDL does for every SDL_CreateRenderer, kept them all: 9 MB each time in sdl_2d_bench, which
 * the kernel ended after 41 renderers) */
void tex_destroy_all(void)
{
    for (int b = 0; b < 1024; b++) {
        for (gltex *t = g->tex_hash[b], *n; t; t = n) {
            n = t->next;
            tex_free_levels(t);
            for (int l = 0; l < MAX_LEVELS; l++)
                free(t->pidx[l]);
            free(t->own_pal);
            free(t->pal_cur);
            for (int i = 0; i < t->npvar; i++)
                free(t->pvar[i].pal);
            free(t->pvar);
            free(t->palette);
            free(t->img);
            free(t);
        }
        g->tex_hash[b] = NULL;
    }
    free(g->shared_pal);
    g->shared_pal = NULL;
}

static int upload(gltex *t);

/* Textures of other sizes than powers of two, defined since the last swap and not drawn yet, are
 * uploaded now, at the swap, while the texture heap has room to spare (EAGER_FREE). A game defines
 * its textures while it loads a level, and uploaded only when first drawn, each cost its frame the
 * upload: Quake II's models' skins (288 x 195 and the like: stretched to powers of two, their
 * levels made, 60 ms each before the stretch was made of integers, 12 since) stopped the game for
 * a moment whenever a model first showed, five of them 300 ms. At the swap after the loading they
 * are part of the loading. Only those: every texture so filled the heap in Jedi Outcast's trace
 * with textures it never draws, and later ones found no room (its sizes are powers of two, as
 * Quake III's line makes them). One uploaded so keeps its levels on the CPU (upload releases only
 * those of powers of two), so tex_evict can take its block back when the heap runs out. */
#define EAGER_FREE (48u << 20)
static unsigned tex_new;                /* such level 0s defined since the last swap's uploads */

static void tex_upload_new(void)
{
    if (!tex_new)
        return;
    tex_new = 0;
    for (int b = 0; b < 1024; b++)
        for (gltex *t = g->tex_hash[b]; t; t = t->next) {
            if (!t->dirty || t->has_desc || !(t->has & 1) || t->pidx[0])
                continue;               /* a paletted one: its palette is the draw's (pal_apply) */
            int w = t->lv[0].w, h = t->lv[0].h;
            if (!((w & (w - 1)) || (h & (h - 1))))
                continue;
            uint64_t room = 0;
            for (size_t i = 0; i < nfree; i++)
                room += free_list[i].size;
            if (room < EAGER_FREE)
                return;
            if (upload(t))
                t->eager = 1;
        }
}

/* the blocks of the textures uploaded ahead and still not drawn, back to the heap (no packet names
 * them); they are uploaded again when a draw takes them. 0 when there was none */
static int tex_evict(void)
{
    int n = 0;
    for (int b = 0; b < 1024; b++)
        for (gltex *t = g->tex_hash[b]; t; t = t->next)
            if (t->eager && t->mem_size && !t->dropped) {
                heap_insert(t->mem_base, t->mem_size);
                t->mem_base = t->mem_size = 0;
                t->has_desc = 0, t->dirty = 1, t->eager = 0, t->sub_only = 0;
                n++;
            }
    return n;
}

void tex_frame_end(void)
{
    heap_collect(dev_fence_read(g->dev));
    tex_upload_new();
}

/* ---------------------------------------------------------- objects */

static void tex_free_levels(gltex *t)
{
    for (int l = 0; l < MAX_LEVELS; l++) {
        free(t->lv[l].rgba);
        t->lv[l].rgba = NULL;
    }
    t->has = 0;
    t->dropped = 0;
    t->lv_stale = 0;
}

static void restore(gltex *t);
static void unstale(gltex *t);
static void rows_restore(gltex *t);
static void target_restore(gltex *t);
static void target_desc(gltex *t);
static int next_pot(int n);
static void encode_rect(int fmt, uint8_t *dst, int w, const int *r, const uint8_t *src, size_t stride, int sx, int sy);
static void encode_rect_s(int fmt, uint8_t *dst, int w, const int *r, const uint8_t *src, size_t stride, int sx, int sy, int swap);
static int min_filter_of(const gltex *t);
static int min_filter_for(const gltex *t, int w, int h, int fmt);
static int fmt_bpp(int fmt);
static void block_dims(int bpp, int *bw, int *bh);
static uint32_t level_bytes(int fmt, int w, int h);
static int droppable(int fmt);
static void encode_level_to(int fmt, uint8_t *dst, const uint8_t *src, size_t stride, int w, int h, int swap);
static uint8_t *image_at(uint32_t base, uint32_t n, uint8_t **buf);
static void image_done(uint32_t base, uint8_t *buf, uint32_t n);
static void desc_set(gltex *t, uint32_t tbase, uint32_t pal, int w, int h, int n, int fmt, int mf);
static void image_adopt(gltex *t, uint32_t base, uint32_t size, uint32_t used);
static int keep_all_textures(void);
static void pad_edges(gltex *t, const int *r, const uint8_t *src, size_t stride, int sx, int sy, int swap);

static void pal_vars_clear(gltex *t);
static void pal_forget(gltex *t);

/* a change that needs its image built anew (upload); a paletted texture's images made with other
 * palettes no longer hold it either */
static void tex_changed(gltex *t)
{
    t->dirty = 1;
    t->sub_only = 0;
    if (t->npvar)
        pal_vars_clear(t);
}

/* a sub-image's rectangle of level lvl (in the level): what upload_sub encodes again */
static void sub_mark(gltex *t, int lvl, int x0, int y0, int x1, int y1)
{
    int *r = t->sub_rect[lvl];
    if (r[0] >= r[2] || r[1] >= r[3])
        r[0] = x0, r[1] = y0, r[2] = x1, r[3] = y1;
    else {
        r[0] = x0 < r[0] ? x0 : r[0], r[1] = y0 < r[1] ? y0 : r[1];
        r[2] = x1 > r[2] ? x1 : r[2], r[3] = y1 > r[3] ? y1 : r[3];
    }
    t->dirty = 1;
}

gltex *tex_get(GLuint id, int create)
{
    gltex **b = &g->tex_hash[id & 1023];
    for (gltex *t = *b; t; t = t->next)
        if (t->id == id)
            return t;
    if (!create)
        return NULL;
    gltex *t = calloc(1, sizeof *t);
    t->id = id;
    t->min_filter = 4;          /* GL's default NEAREST_MIPMAP_LINEAR */
    t->mag_filter = 1;
    t->fmt = FMT_RGBA8888;
    t->base_class = CLASS_RGBA;
    t->dirty = 1;
    t->used_in_frame = -1;
    t->tc_scale[0] = t->tc_scale[1] = 1.0;
    t->next = *b;
    *b = t;
    return t;
}

/* the textures' memory: the levels the driver keeps on the CPU (as allocated) and their images in
   the core's memory (the statistics, PND_STATS) */
/* every texture with its sizes, a line each (PND_TEXDUMP, glue.c: at each statistics line; 2026-12-01,
 * Hexen's textures grew by 7 MB a minute while their number stayed): its name, level 0's size, its
 * levels, format, the bytes of its levels on the CPU, its image's, its block in the core's memory,
 * palette variants, and its state (target, keep, eager, dropped, the frame that used it last) */
void tex_dump(FILE *f)
{
    for (int b = 0; b < 1024; b++)
        for (const gltex *t = g->tex_hash[b]; t; t = t->next) {
            size_t lv = 0, img = t->img ? malloc_usable_size(t->img) : 0, pv = 0;
            int nl = 0;
            for (int l = 0; l < MAX_LEVELS; l++)
                if (t->lv[l].rgba)
                    lv += malloc_usable_size(t->lv[l].rgba), nl++;
            for (int i = 0; i < t->npvar; i++)
                pv += t->pvar[i].mem_size;
            fprintf(f, "%u %dx%d has=%x lv=%d fmt=%d cpu_lv=%zu img=%zu core=%u pvar=%d/%zu target=%d keep=%d "
                    "eager=%d dropped=%d used=%d\n", t->id, t->lv[0].w, t->lv[0].h, t->has, nl, t->fmt, lv, img,
                    t->mem_size, t->npvar, pv, t->target, t->keep, t->eager, t->dropped, t->used_in_frame);
        }
}

void tex_memory(size_t *cpu, size_t *core, unsigned *count)
{
    *cpu = *core = 0, *count = 0;
    for (int b = 0; b < 1024; b++)
        for (const gltex *t = g->tex_hash[b]; t; t = t->next) {
            for (int l = 0; l < MAX_LEVELS; l++)
                if (t->lv[l].rgba)
                    *cpu += malloc_usable_size(t->lv[l].rgba);
            if (t->palette)
                *cpu += malloc_usable_size(t->palette);
            if (t->img)
                *cpu += malloc_usable_size(t->img);
            for (int l = 0; l < MAX_LEVELS; l++)
                if (t->pidx[l])
                    *cpu += malloc_usable_size(t->pidx[l]);
            *core += t->mem_size;
            for (int i = 0; i < t->npvar; i++)
                *core += t->pvar[i].mem_size;
            (*count)++;
        }
}

static void tex_delete(GLuint id)
{
    gltex **p = &g->tex_hash[id & 1023];
    for (gltex *t = *p; t; p = &t->next, t = t->next)
        if (t->id == id) {
            *p = t->next;
            heap_free_after(t->mem_base, t->mem_size, tex_release_fence(t));
            pal_forget(t);
            free(t->own_pal);
            free(t->pvar);
            tex_free_levels(t);
            free(t->palette);
            free(t->img);
            free(t);
            return;
        }
}

static gltex *cur_tex(void)
{
    return tex_get(g->unit_tex[g->active_unit], 1);
}

static GLuint gen_next = 1;

void glGenTextures(GLsizei n, GLuint *ids)
{
    for (GLsizei i = 0; i < n; i++) {
        while (tex_get(gen_next, 0))
            gen_next++;
        ids[i] = gen_next;
        tex_get(gen_next++, 1);
    }
}

/* For the driver thread's entries (entry.c, entry_glGenTextures), which give out names on the
   game's side: the names in use below limit as bits, whether one is at or above it, and the
   name glGenTextures would try next; and that name back when the thread stops. */
GLuint tex_names_snapshot(uint8_t *bits, GLuint limit, int *big)
{
    for (int b = 0; b < 1024; b++)
        for (gltex *t = g->tex_hash[b]; t; t = t->next) {
            if (t->id < limit)
                bits[t->id >> 3] |= (uint8_t)(1u << (t->id & 7));
            else
                *big = 1;
        }
    return gen_next;
}

void tex_names_next(GLuint next)
{
    if (next > gen_next)
        gen_next = next;
}

void pnd_gl_gen_textures_given(GLsizei n, const GLuint *ids)
{
    for (GLsizei i = 0; i < n; i++)
        tex_get(ids[i], 1);
}

void glDeleteTextures(GLsizei n, const GLuint *ids)
{
    for (GLsizei i = 0; i < n; i++) {
        tex_delete(ids[i]);
        for (int u = 0; u < 2; u++)
            if (g->unit_tex[u] == ids[i])
                g->unit_tex[u] = 0;
    }
}

void glBindTexture(GLenum target, GLuint id)
{
    LISTED(L_BIND_TEXTURE, target, id);
    (void)target;
    tex_get(id, 1)->bound = 1;
    if (g->unit_tex[g->active_unit] != id)
        flush_draw();
    g->unit_tex[g->active_unit] = id;
}

GLboolean glIsTexture(GLuint id)
{
    gltex *t = id ? tex_get(id, 0) : NULL;
    return t && t->bound ? GL_TRUE : GL_FALSE;
}

void glTexParameteri(GLenum target, GLenum pname, GLint value)
{
    glTexParameterf(target, pname, (GLfloat)value);
}

static int wrap_mode(long v)
{
    switch (v) {
    case GL_REPEAT: return 0;
    case GL_CLAMP: case GL_CLAMP_TO_EDGE: case GL_CLAMP_TO_BORDER: return 1;
    case GL_MIRRORED_REPEAT: return 2;
    }
    return 0;
}

static int min_filter(long v)
{
    switch (v) {
    case GL_NEAREST: return 0;
    case GL_LINEAR: return 1;
    case GL_NEAREST_MIPMAP_NEAREST: return 2;
    case GL_LINEAR_MIPMAP_NEAREST: return 3;
    case GL_NEAREST_MIPMAP_LINEAR: return 4;
    case GL_LINEAR_MIPMAP_LINEAR: return 5;
    }
    return 1;
}

/* A parameter changed that leaves T's image as it is: its descriptor alone made anew (1). The image
 * of a texture of powers of two depends only on whether its filter (min_filter_of, MF0 before)
 * takes mipmaps; the others' on their wrap modes too (pad_to_pot or resample_to_pot). An image
 * whose level stays only in the core's memory (released, tex_image_direct) so is not read back for
 * a filter set after it, as programs set them. The model uploads it again: the same bytes. */
static int param_only(gltex *t, int mf0)
{
    int mf = min_filter_of(t);
    if (!t->has_desc || t->dirty || !t->mem_size || t->target || t->rows || !(t->has & 1)
        || (t->lv[0].w & (t->lv[0].w - 1)) || (t->lv[0].h & (t->lv[0].h - 1)) || (mf >= 2) != (mf0 >= 2))
        return 0;
    t->desc[1] = (t->desc[1] & ~(3u << 16 | 3u << 18 | 7u << 20 | 1u << 23)) | (uint32_t)t->wrap_s << 16
               | (uint32_t)t->wrap_t << 18 | (uint32_t)mf << 20 | (uint32_t)t->mag_filter << 23;
    t->desc[3] = (uint32_t)t->lod_bias & 0xFFFF;
    t->serial = ++g->desc_serial;
    if (t->npvar)
        pal_vars_clear(t);              /* their descriptors are the old ones */
    return 1;
}

static void tex_parameter(GLenum pname, double value)
{
    gltex *t = cur_tex();
    long iv = (long)value;
    int exact = (double)iv == value;
    int *f, v;
    switch (pname) {
    case GL_TEXTURE_WRAP_S: f = &t->wrap_s, v = exact ? wrap_mode(iv) : 0; break;
    case GL_TEXTURE_WRAP_T: f = &t->wrap_t, v = exact ? wrap_mode(iv) : 0; break;
    case GL_TEXTURE_MIN_FILTER: f = &t->min_filter, v = exact ? min_filter(iv) : 1; break;
    case GL_TEXTURE_MAG_FILTER: f = &t->mag_filter, v = value == GL_NEAREST ? 0 : 1; break;
    case GL_GENERATE_MIPMAP: f = &t->generate_mipmap, v = value != 0; break;
    case GL_TEXTURE_LOD_BIAS: {
        long b = rne(value * 256);
        f = &t->lod_bias, v = b < -32768 ? -32768 : b > 32767 ? 32767 : (int)b;
        break;
    }
    default:
        return;
    }
    /* the value it has already: nothing to upload again (Warzone 2100 sets its menu backdrop's
     * filters every frame, 4 MB a frame through the copy thread before) */
    if (*f == v)
        return;
    int mf0 = min_filter_of(t);
    *f = v;
    if (pname != GL_GENERATE_MIPMAP && param_only(t, mf0))
        return;
    tex_changed(t);
}

void glTexParameterf(GLenum target, GLenum pname, GLfloat value)
{
    (void)target;
    tex_parameter(pname, value);
}

void glTexParameteriv(GLenum target, GLenum pname, const GLint *v) { glTexParameteri(target, pname, v[0]); }
void glTexParameterfv(GLenum target, GLenum pname, const GLfloat *v) { glTexParameterf(target, pname, v[0]); }

static void tex_env(GLenum target, GLenum pname, double value)
{
    if (target == GL_POINT_SPRITE_OES) {
        if (pname == GL_COORD_REPLACE_OES)
            g->coord_replace[g->active_unit] = value != 0.0;    /* (no register: the points' draw) */
        return;
    }
    if (target != GL_TEXTURE_ENV)
        return;
    texenv *e = &g->env[g->active_unit];
    GLenum v = (GLenum)(long)value;
    switch (pname) {
    case GL_TEXTURE_ENV_MODE: e->mode = v; break;
    case GL_COMBINE_RGB: e->combine_rgb = v; break;
    case GL_COMBINE_ALPHA: e->combine_a = v; break;
    case GL_SRC0_RGB: case GL_SRC1_RGB: case GL_SRC2_RGB: e->src_rgb[pname - GL_SRC0_RGB] = v; break;
    case GL_SRC0_ALPHA: case GL_SRC1_ALPHA: case GL_SRC2_ALPHA: e->src_a[pname - GL_SRC0_ALPHA] = v; break;
    case GL_OPERAND0_RGB: case GL_OPERAND1_RGB: case GL_OPERAND2_RGB: e->op_rgb[pname - GL_OPERAND0_RGB] = v; break;
    case GL_OPERAND0_ALPHA: case GL_OPERAND1_ALPHA: case GL_OPERAND2_ALPHA: e->op_a[pname - GL_OPERAND0_ALPHA] = v; break;
    case GL_RGB_SCALE: e->scale_rgb = (int)(long)value; break;
    case GL_ALPHA_SCALE: e->scale_a = (int)(long)value; break;
    default: return;
    }
    sync_texenv(g->active_unit);
}

void glTexEnvi(GLenum target, GLenum pname, GLint value)
{
    LISTED(L_TEXENVI, target, pname, value);
    tex_env(target, pname, value);
}
void glTexEnvf(GLenum target, GLenum pname, GLfloat value)
{
    LISTED(L_TEXENVF, target, pname, value);
    tex_env(target, pname, value);
}

void glTexEnvfv(GLenum target, GLenum pname, const GLfloat *v)
{
    LISTEDV(L_TEXENVFV, pname == GL_TEXTURE_ENV_COLOR ? 4 : 1, v, target, pname);
    if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_COLOR) {
        double *c = g->env[g->active_unit].color;
        c[0] = v[0], c[1] = v[1], c[2] = v[2], c[3] = v[3];
        sync_texenv(g->active_unit);
    } else
        tex_env(target, pname, v[0]);
}

void glTexEnviv(GLenum target, GLenum pname, const GLint *v)
{
    if (pname == GL_TEXTURE_ENV_COLOR)
        LISTEDV(L_TEXENVFV, 4, v, target, pname);
    if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_COLOR) {
        double *c = g->env[g->active_unit].color;
        c[0] = v[0], c[1] = v[1], c[2] = v[2], c[3] = v[3];
        sync_texenv(g->active_unit);
    } else
        tex_env(target, pname, v[0]);
}

/* ---------------------------------------------------- pixel unpacking */

static int expand5(int v) { return (v << 3) | (v >> 2); }
static int expand6(int v) { return (v << 2) | (v >> 4); }

static void px(uint8_t *o, int r, int gg, int b, int a)
{
    o[0] = (uint8_t)r, o[1] = (uint8_t)gg, o[2] = (uint8_t)b, o[3] = (uint8_t)a;
}

/* The bytes decode_pixels reads of a w x h rectangle at most (the last row's pixels, the rows before
 * it whole), by the unpack state given; 0 for a format or type it does not read. The driver thread
 * copies this much of the game's pixels (entry.c). */
size_t pixels_span(int w, int h, GLenum fmt, GLenum type, int alignment, int row_length)
{
    int ncomp;
    if (fmt == GL_COLOR_INDEX) {        /* indices (decode_indices): bytes by their type */
        int sz = type == GL_UNSIGNED_BYTE || type == GL_BYTE ? 1 : type == GL_UNSIGNED_SHORT || type == GL_SHORT ? 2
               : type == GL_UNSIGNED_INT || type == GL_INT ? 4 : 0;
        if (!sz || w <= 0 || h <= 0)
            return 0;
        size_t row_px = row_length ? (size_t)row_length : (size_t)w;
        size_t al = alignment > 0 ? (size_t)alignment : 1;
        return (size_t)(h - 1) * ((row_px * sz + al - 1) / al * al) + (size_t)w * sz;
    }
    switch (fmt) {
    case GL_RGBA: case GL_BGRA: ncomp = 4; break;
    case GL_RGB: case GL_BGR: ncomp = 3; break;
    case GL_LUMINANCE: case GL_ALPHA: case GL_INTENSITY: ncomp = 1; break;
    case GL_LUMINANCE_ALPHA: ncomp = 2; break;
    default: return 0;
    }
    int bpp;
    switch (type) {
    case GL_UNSIGNED_SHORT_5_6_5: case GL_UNSIGNED_SHORT_4_4_4_4: case GL_UNSIGNED_SHORT_5_5_5_1:
    case GL_UNSIGNED_SHORT_5_6_5_REV: case GL_UNSIGNED_SHORT_4_4_4_4_REV: case GL_UNSIGNED_SHORT_1_5_5_5_REV:
        bpp = 2; break;
    case GL_UNSIGNED_INT_8_8_8_8: case GL_UNSIGNED_INT_8_8_8_8_REV: bpp = 4; break;
    case GL_UNSIGNED_BYTE: bpp = ncomp; break;
    default: return 0;
    }
    if (w <= 0 || h <= 0)
        return 0;
    size_t row_px = row_length ? (size_t)row_length : (size_t)w;
    size_t al = alignment > 0 ? (size_t)alignment : 1;
    size_t row_bytes = (row_px * bpp + al - 1) / al * al;
    return (size_t)(h - 1) * row_bytes + (size_t)w * bpp;
}

/* the bytes of a pixel of a GL format and type; 0 where the model returns None */
static int pixel_bytes(GLenum fmt, GLenum type)
{
    int ncomp;
    switch (fmt) {
    case GL_RGBA: case GL_BGRA: ncomp = 4; break;
    case GL_RGB: case GL_BGR: ncomp = 3; break;
    case GL_LUMINANCE: case GL_ALPHA: case GL_INTENSITY: ncomp = 1; break;
    case GL_LUMINANCE_ALPHA: ncomp = 2; break;
    default: return 0;
    }
    switch (type) {
    case GL_UNSIGNED_SHORT_5_6_5: case GL_UNSIGNED_SHORT_4_4_4_4: case GL_UNSIGNED_SHORT_5_5_5_1:
    case GL_UNSIGNED_SHORT_5_6_5_REV: case GL_UNSIGNED_SHORT_4_4_4_4_REV: case GL_UNSIGNED_SHORT_1_5_5_5_REV:
        return 2;
    case GL_UNSIGNED_INT_8_8_8_8: case GL_UNSIGNED_INT_8_8_8_8_REV: return 4;
    case GL_UNSIGNED_BYTE: return ncomp;
    }
    return 0;
}

/* a GL pixel rectangle as RGBA texels into OUT, row 0 first, a row every STRIDE bytes (bpp:
   pixel_bytes, not 0) */
static void decode_into(int w, int h, GLenum fmt, GLenum type, int bpp, const uint8_t *data, size_t len,
                        uint8_t *out, size_t stride)
{
    size_t row_px = g->unpack_row_length ? (size_t)g->unpack_row_length : (size_t)w;
    size_t al = g->unpack_alignment > 0 ? (size_t)g->unpack_alignment : 1;
    size_t row_bytes = (row_px * bpp + al - 1) / al * al;
    for (int y = 0; y < h; y++) {
        /* bytes in memory R, G, B, A: GL_RGBA as bytes, or as GL_UNSIGNED_INT_8_8_8_8_REV on this
         * little-endian CPU */
        int bytes4 = type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_INT_8_8_8_8_REV;
        if (fmt == GL_RGBA && bytes4 && y * row_bytes + (size_t)w * 4 <= len) {
            memcpy(out + (size_t)y * stride, data + y * row_bytes, (size_t)w * 4);      /* the row as it is */
            continue;
        }
        /* B, G, R, A in memory (SDL2's ARGB8888 textures arrive as GL_BGRA, 8_8_8_8_REV): the row
         * with red and blue exchanged, 16 texels at a time (a texel and a switch at a time, a
         * 640 x 480 texture written every frame took 12 ms of each here) */
        if (fmt == GL_BGRA && bytes4 && y * row_bytes + (size_t)w * 4 <= len) {
            const uint8_t *p = data + y * row_bytes;
            uint8_t *q = out + (size_t)y * stride;
            int x = 0;
#if defined(__ARM_NEON) && defined(__arm__)
            for (; x + 16 <= w; x += 16) {
                uint8x16x4_t v = vld4q_u8(p + (size_t)x * 4);
                uint8x16_t t = v.val[0];
                v.val[0] = v.val[2], v.val[2] = t;
                vst4q_u8(q + (size_t)x * 4, v);
            }
#endif
            for (; x < w; x++)
                px(q + (size_t)x * 4, p[(size_t)x * 4 + 2], p[(size_t)x * 4 + 1], p[(size_t)x * 4], p[(size_t)x * 4 + 3]);
            continue;
        }
        for (int x = 0; x < w; x++) {
            size_t o = y * row_bytes + (size_t)x * bpp;
            uint8_t *q = out + (size_t)y * stride + (size_t)x * 4;
            if (o + bpp > len) {
                px(q, 0, 0, 0, 0);
                continue;
            }
            const uint8_t *p = data + o;
            if (type == GL_UNSIGNED_BYTE) {
                switch (fmt) {
                case GL_RGBA: px(q, p[0], p[1], p[2], p[3]); break;
                case GL_BGRA: px(q, p[2], p[1], p[0], p[3]); break;
                case GL_RGB: px(q, p[0], p[1], p[2], 255); break;
                case GL_BGR: px(q, p[2], p[1], p[0], 255); break;
                case GL_LUMINANCE: px(q, p[0], p[0], p[0], 255); break;
                case GL_ALPHA: px(q, 0, 0, 0, p[0]); break;
                case GL_INTENSITY: px(q, p[0], p[0], p[0], p[0]); break;
                default: px(q, p[0], p[0], p[0], p[1]); break;
                }
            } else if (bpp == 2) {
                int v = p[0] | p[1] << 8;
                switch (type) {
                case GL_UNSIGNED_SHORT_5_6_5:
                    px(q, expand5((v >> 11) & 31), expand6((v >> 5) & 63), expand5(v & 31), 255); break;
                case GL_UNSIGNED_SHORT_4_4_4_4:
                    px(q, (v >> 12) * 17, ((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17); break;
                case GL_UNSIGNED_SHORT_5_5_5_1:
                    px(q, expand5((v >> 11) & 31), expand5((v >> 6) & 31), expand5((v >> 1) & 31), v & 1 ? 255 : 0); break;
                case GL_UNSIGNED_SHORT_1_5_5_5_REV:
                    px(q, expand5(v & 31), expand5((v >> 5) & 31), expand5((v >> 10) & 31), v & 0x8000 ? 255 : 0); break;
                case GL_UNSIGNED_SHORT_4_4_4_4_REV:
                    px(q, (v & 15) * 17, ((v >> 4) & 15) * 17, ((v >> 8) & 15) * 17, (v >> 12) * 17); break;
                default:
                    px(q, expand5(v & 31), expand6((v >> 5) & 63), expand5((v >> 11) & 31), 255); break;
                }
                /* the four-component packings name the format's components in its order: with GL_BGRA
                 * blue where red is with GL_RGBA (ARGB4444 is GL_BGRA, 4_4_4_4_REV; ARGB1555 GL_BGRA,
                 * 1_5_5_5_REV). Red and blue came out exchanged before 0.5.29 */
                if (fmt == GL_BGRA) {
                    uint8_t t = q[0];
                    q[0] = q[2], q[2] = t;
                }
            } else {
                uint32_t v;
                memcpy(&v, p, 4);
                uint8_t c[4];
                if (type == GL_UNSIGNED_INT_8_8_8_8_REV)
                    c[0] = v & 255, c[1] = (v >> 8) & 255, c[2] = (v >> 16) & 255, c[3] = v >> 24;
                else
                    c[0] = v >> 24, c[1] = (v >> 16) & 255, c[2] = (v >> 8) & 255, c[3] = v & 255;
                if (fmt == GL_BGRA)
                    px(q, c[2], c[1], c[0], c[3]);
                else
                    px(q, c[0], c[1], c[2], c[3]);
            }
        }
    }
}

/* a GL pixel rectangle as RGBA texels, row 0 first; NULL where the model returns None */
static uint8_t *decode_pixels(int w, int h, GLenum fmt, GLenum type, const uint8_t *data, size_t len)
{
    int bpp = pixel_bytes(fmt, type);
    if (!data || !bpp)
        return NULL;
    uint8_t *out = malloc((size_t)w * h * 4);
    decode_into(w, h, fmt, type, bpp, data, len, out, (size_t)w * 4);
    return out;
}

uint8_t *tex_decode_pixels(int w, int h, GLenum fmt, GLenum type, const void *data, size_t len)
{
    return w > 0 && h > 0 ? decode_pixels(w, h, fmt, type, data, len) : NULL;
}

static int is_intensity(GLint f)
{
    return f == GL_INTENSITY || f == GL_INTENSITY4 || f == GL_INTENSITY8 || f == GL_INTENSITY12 || f == GL_INTENSITY16;
}

static int base_class(GLint f)
{
    if (f == GL_ALPHA || f == GL_ALPHA4 || f == GL_ALPHA8)
        return CLASS_A;
    if (f == GL_LUMINANCE || f == GL_LUMINANCE4 || f == GL_LUMINANCE8 || f == GL_LUMINANCE12 || f == GL_LUMINANCE16 || f == 1)
        return CLASS_L;
    if (f == GL_LUMINANCE_ALPHA || f == GL_LUMINANCE4_ALPHA4 || f == GL_LUMINANCE6_ALPHA2 || f == GL_LUMINANCE8_ALPHA8
        || f == 2 || is_intensity(f))
        return CLASS_LA;
    if (f == GL_RGB || f == GL_RGB4 || f == GL_RGB5 || f == GL_RGB8 || f == GL_RGB10 || f == GL_RGB12 || f == GL_RGB16
        || f == GL_RGB565 || f == 3)
        return CLASS_RGB;
    return CLASS_RGBA;
}

static int storage_format(GLint internal, int cls)
{
    if (cls == CLASS_A)
        return FMT_A8;
    if (cls == CLASS_L)
        return FMT_L8;
    if (cls == CLASS_LA)
        return FMT_LA88;
    if (internal == GL_RGB5 || internal == GL_RGB565)
        return FMT_RGB565;
    if (internal == GL_RGBA4)
        return FMT_RGBA4444;
    if (internal == GL_RGB5_A1)
        return FMT_RGBA5551;
    return FMT_RGBA8888;
}

/* ---------------------------------------------------- paletted textures (SPEC D35) */

/* EXT_paletted_texture and EXT_shared_texture_palette, and OES_compressed_paletted_texture's
 * formats, on the host (0.5.28): the core loads no palette (its P8 decodes through an empty one,
 * SPEC D35), so a paletted texture keeps its levels' indices and its own palette, and at every draw
 * its levels are what the indices give through the palette in effect then (the shared one while
 * GL_SHARED_TEXTURE_PALETTE_EXT is on, else its own), stored in that palette's format. A palette
 * never set is the extensions' initial one, one RGBA entry of 1.0 (pal_default; the shared
 * palette's state table says "empty", its text "All palettes are initially..." as a texture's).
 * An index is masked to the table's width. The images
 * made with other palettes are kept, up to PAL_VARS a texture, so that a texture drawn with several
 * palettes in turn (a palette chosen per draw) costs a BIND_TEXTURE where it comes back to one, not
 * an expansion and an upload. The model (Driver._pal_apply) expands again every time: the packets
 * are the same (the canonical log names an image by its bytes).
 *
 * What it is for: ports of games whose art is 8- or 4-bit and whose renderer picks a texture's
 * palette per draw, as arcade hardware of the late 90s does (palette RAM in banks of 256 or 16
 * entries, each polygon naming its bank). Asked for by a porter (2026-11-19); such a port sets the
 * palette before each draw (glColorTableEXT on the texture, or the shared palette) and gets the
 * kept images back. The games ported so far expand their art
 * themselves and do not use it. No PC driver offers these extensions any more: a port needs another
 * path on the PC (doc/DRIVER_GUIDE_NOTES.md). */

static int is_index_format(GLint f)
{
    return f >= GL_COLOR_INDEX1_EXT && f <= GL_COLOR_INDEX16_EXT;
}

static int index_bytes(GLenum type)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: case GL_BYTE: return 1;
    case GL_UNSIGNED_SHORT: case GL_SHORT: return 2;
    case GL_UNSIGNED_INT: case GL_INT: return 4;
    }
    return 0;
}

/* N bytes from SRC to DST, each and M */
static void copy_masked(uint8_t *dst, const uint8_t *src, size_t n, uint8_t m)
{
    size_t i = 0;
#if defined(__ARM_NEON) && defined(__arm__)
    const uint8x16_t vm = vdupq_n_u8(m);
    for (; i + 16 <= n; i += 16)
        vst1q_u8(dst + i, vandq_u8(vld1q_u8(src + i), vm));
#endif
    for (; i < n; i++)
        dst[i] = src[i] & m;
}

/* GL_COLOR_INDEX pixels as indices of 8 bits (each index's low byte and M), by the unpack state,
 * into OUT (w x h bytes; NULL: new memory); NULL where the model's _decode_indices returns None */
static uint8_t *decode_indices(int w, int h, GLenum type, const uint8_t *data, size_t len, uint8_t m, uint8_t *out)
{
    int sz = index_bytes(type);
    if (!data || !sz)
        return NULL;
    size_t row_px = g->unpack_row_length ? (size_t)g->unpack_row_length : (size_t)w;
    size_t al = g->unpack_alignment > 0 ? (size_t)g->unpack_alignment : 1;
    size_t row_bytes = (row_px * sz + al - 1) / al * al;
    if (!out)
        out = malloc((size_t)w * h);
    for (int y = 0; y < h; y++) {
        size_t o0 = y * row_bytes;
        if (sz == 1 && o0 + (size_t)w <= len) {         /* a row of bytes whole: as it is */
            copy_masked(out + (size_t)y * w, data + o0, (size_t)w, m);
            continue;
        }
        for (int x = 0; x < w; x++) {
            size_t o = o0 + (size_t)x * sz;
            out[(size_t)y * w + x] = o + sz <= len ? data[o] & m : 0;
        }
    }
    return out;
}

/* the same palette for the levels: width, class, format and the entries within the width */
static int pal_same(const pndpal *a, const pndpal *b)
{
    if (!a || !b)
        return a == b;
    return a->n == b->n && a->cls == b->cls && a->fmt == b->fmt && !memcmp(a->e, b->e, (size_t)a->n * 4);
}

/* SRC copied into DST (NULL: a new one; SRC NULL: DST freed, NULL): its header and its n entries,
 * all that anything reads of a palette (a whole copy is 1 KB, three of them a draw where the
 * palette changes from draw to draw) */
static pndpal *pal_dup(pndpal *dst, const pndpal *src)
{
    if (!src) {
        free(dst);
        return NULL;
    }
    if (!dst)
        dst = malloc(sizeof *dst);
    if (dst != src) {
        dst->n = src->n, dst->cls = src->cls, dst->fmt = src->fmt, dst->internal = src->internal;
        memcpy(dst->e, src->e, (size_t)src->n * 4);
    }
    return dst;
}

static const pndpal pal_default = { .e = { { 255, 255, 255, 255 } }, .n = 1, .cls = CLASS_RGBA,
                                    .fmt = FMT_RGBA8888, .internal = GL_RGBA };

static const pndpal *pal_effective(const gltex *t)
{
    const pndpal *p = ON(CAP_SHARED_PALETTE) ? g->shared_pal : t->own_pal;
    return p ? p : &pal_default;
}

/* level l's texels from its indices through p (NULL: 0) */
static void pal_expand_level(gltex *t, int l, const pndpal *p)
{
    level *L = &t->lv[l];
    size_t n = (size_t)L->w * L->h;
    if (!L->rgba)
        L->rgba = malloc(n * 4);
    if (!p) {
        memset(L->rgba, 0, n * 4);
        return;
    }
    uint32_t lut[256];
    memcpy(lut, p->e, (size_t)p->n * 4);
    const uint8_t *ix = t->pidx[l];
    uint32_t *o = (uint32_t *)(void *)L->rgba;
    unsigned m = (unsigned)p->n - 1;
    for (size_t i = 0; i < n; i++)
        o[i] = lut[ix[i] & m];
}

/* P becomes the palette T's levels are made with (pal_cur), its class and format the texture's */
static void pal_take(gltex *t, const pndpal *p)
{
    t->base_class = p ? p->cls : CLASS_RGBA;
    t->fmt = p ? p->fmt : FMT_RGBA8888;
    t->pal_cur = pal_dup(t->pal_cur, p);
    t->pal_set = 1;
}

/* every level's texels through p, which the texture remembers (pal_cur) */
static void pal_expand(gltex *t, const pndpal *p)
{
    for (int l = 0; l < MAX_LEVELS; l++)
        if (t->pidx[l])
            pal_expand_level(t, l, p);
    pal_take(t, p);
    t->dropped = 0, t->lv_stale = 0;
}

/* a kept image's block, once the frames that drew with it are done, and its palette */
static void pvar_free(struct palvar *v)
{
    if (v->mem_size)
        heap_free_after(v->mem_base, v->mem_size, v->used_in_frame >= 0 ? (uint32_t)v->used_in_frame + 1 : 0);
    free(v->pal);
    v->pal = NULL;
}

static void pal_vars_clear(gltex *t)
{
    for (int i = 0; i < t->npvar; i++)
        pvar_free(&t->pvar[i]);
    t->npvar = 0;
}

/* no paletted texture any more: its indices, the palette its levels were made with, its kept images
 * (its own palette stays: the texture object's) */
static void pal_forget(gltex *t)
{
    for (int l = 0; l < MAX_LEVELS; l++) {
        free(t->pidx[l]);
        t->pidx[l] = NULL;
    }
    free(t->pal_cur);
    t->pal_cur = NULL;
    t->pal_set = 0;
    pal_vars_clear(t);
}

/* level LVL of T as indices (IX, w x h, taken over), BITS bits each. The levels' texels are made
 * from the indices only when something needs them (restore); the image straight from the indices
 * (pal_upload) */
static void define_index_level(gltex *t, int lvl, int w, int h, uint8_t *ix, int bits)
{
    if (lvl == 0) {
        pal_forget(t);
        tex_free_levels(t);
        free(t->palette);
        t->palette = NULL;
        t->rows = t->rows_stale = t->rows_never = 0;
        t->idx_bits = bits;
        if (t->target && g->rt_tex == 0)
            t->target = 0, t->has_desc = 0;
    } else if (!t->pidx[0]) {
        free(ix);                       /* indices for a texture that is no paletted one */
        return;
    }
    free(t->pidx[lvl]);
    t->pidx[lvl] = ix;
    free(t->lv[lvl].rgba);
    t->lv[lvl] = (level){ w, h, NULL };
    t->has |= 1u << lvl;
    t->lv_stale &= ~(1u << lvl);
    if (lvl == 0) {
        pal_take(t, pal_effective(t));
        t->dropped = 1;
    } else if (!t->dropped)
        pal_expand_level(t, lvl, t->pal_cur);
    tex_changed(t);
}

static void tex_image_index(int lvl, GLint internal, int w, int h, GLenum format, GLenum type, const void *pixels,
                            size_t ext)
{
    if (internal == GL_COLOR_INDEX12_EXT || internal == GL_COLOR_INDEX16_EXT)
        pnd_gl_unsupported("glTexImage2D index bits");      /* palettes have 256 entries at most */
    int bits = internal == GL_COLOR_INDEX1_EXT ? 1 : internal == GL_COLOR_INDEX2_EXT ? 2
             : internal == GL_COLOR_INDEX4_EXT ? 4 : 8;
    uint8_t m = (uint8_t)((1u << bits) - 1);
    /* a level defined again in its size: the indices into its memory (in the cache still where it
     * comes back every frame; new memory took the 64 x 64 indices 10 us, its lines read in before
     * they were written) */
    gltex *t = cur_tex();
    uint8_t *own = NULL;
    if (format == GL_COLOR_INDEX && pixels && index_bytes(type) && t->pidx[lvl] && t->lv[lvl].w == w && t->lv[lvl].h == h)
        own = t->pidx[lvl], t->pidx[lvl] = NULL;
    uint8_t *ix = format == GL_COLOR_INDEX ? decode_indices(w, h, type, pixels, ext, m, own) : NULL;
    if (!ix) {
        ix = calloc((size_t)w * h, 1);
        if (pixels)
            pnd_gl_unsupported("glTexImage2D index format");
    }
    define_index_level(t, lvl, w, h, ix, bits);
}

/* indices into a paletted texture's level; anything else into one is an error, as are indices into
 * another texture */
static void sub_image_index(gltex *t, int lvl, int xoff, int yoff, int w, int h, GLenum format, GLenum type,
                            const void *pixels, size_t ext)
{
    if (!t->pidx[0] || format != GL_COLOR_INDEX || !t->pidx[lvl])
        return;
    uint8_t m = (uint8_t)((1u << t->idx_bits) - 1);
    uint8_t *ix = decode_indices(w, h, type, pixels, ext, m, NULL);
    if (!ix)
        return;
    const level *L = &t->lv[lvl];
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int u = xoff + x, v = yoff + y;
            if (u >= 0 && u < L->w && v >= 0 && v < L->h)
                t->pidx[lvl][(size_t)v * L->w + u] = ix[(size_t)y * w + x];
        }
    free(ix);
    if (!t->dropped)
        pal_expand_level(t, lvl, t->pal_cur);
    tex_changed(t);
}

/* At a draw: a paletted texture's levels through the palette in effect where that is another than
 * the one they were made with. The image made with that one is kept; one made with the new one
 * before is bound again, else the image is made anew from the indices (upload, pal_upload). */
static void pal_apply(gltex *t)
{
    const pndpal *p = pal_effective(t);
    if (t->pal_set && pal_same(p, t->pal_cur))
        return;
    if (t->pal_set && t->has_desc && !t->dirty && t->mem_size && !t->target && !t->rows) {
        if (!t->pvar)
            t->pvar = calloc(PAL_VARS, sizeof *t->pvar);
        if (t->npvar == PAL_VARS) {     /* the oldest goes */
            pvar_free(&t->pvar[0]);
            memmove(t->pvar, t->pvar + 1, sizeof *t->pvar * (PAL_VARS - 1));
            t->npvar--;
        }
        struct palvar *v = &t->pvar[t->npvar++];
        v->pal = t->pal_cur;            /* the texture's copy goes with the image */
        t->pal_cur = NULL;
        v->mem_base = t->mem_base, v->mem_size = t->mem_size;
        memcpy(v->desc, t->desc, sizeof v->desc);
        v->crc_tex = t->crc_tex, v->crc_pal = t->crc_pal, v->sfmt = t->sfmt;
        v->tc_scale[0] = t->tc_scale[0], v->tc_scale[1] = t->tc_scale[1];
        v->used_in_frame = t->used_in_frame;
        t->mem_base = t->mem_size = 0;  /* the block is the kept image's now */
        t->has_desc = 0;
    }
    /* the levels' texels on the CPU are made from the indices when something needs them (restore) */
    for (int l = 0; l < MAX_LEVELS; l++) {
        free(t->lv[l].rgba);
        t->lv[l].rgba = NULL;
    }
    t->dropped = 1, t->lv_stale = 0;
    free(t->img);
    t->img = NULL, t->sub_only = 0;
    for (int i = 0; i < t->npvar; i++) {
        struct palvar *v = &t->pvar[i];
        if (!pal_same(p, v->pal))
            continue;
        if (t->mem_size)
            heap_free_after(t->mem_base, t->mem_size, tex_release_fence(t));
        t->mem_base = v->mem_base, t->mem_size = v->mem_size;
        memcpy(t->desc, v->desc, sizeof t->desc);
        t->crc_tex = v->crc_tex, t->crc_pal = v->crc_pal, t->sfmt = v->sfmt;
        t->tc_scale[0] = v->tc_scale[0], t->tc_scale[1] = v->tc_scale[1];
        if ((int32_t)(v->used_in_frame - t->used_in_frame) > 0)
            t->used_in_frame = v->used_in_frame;
        free(t->pal_cur);
        t->pal_cur = v->pal;            /* the image's copy is the texture's again */
        v->pal = NULL;
        memmove(v, v + 1, sizeof *v * (size_t)(t->npvar - i - 1));
        t->npvar--;
        t->base_class = t->pal_cur ? t->pal_cur->cls : CLASS_RGBA;
        t->fmt = t->pal_cur ? t->pal_cur->fmt : FMT_RGBA8888;
        t->pal_set = 1;
        t->has_desc = 1, t->dirty = 0;
        t->serial = ++g->desc_serial;
        g->st.pal_reuses++;
        return;
    }
    pal_take(t, p);
    t->dirty = 1;                       /* not tex_changed: the kept images stay */
    g->st.pal_expansions++;
}

/* a palette from glColorTableEXT's arguments; 0 where GL refuses it (the model's _palette) */
static int make_palette(pndpal *p, GLenum internal, int width, int count, GLenum format, GLenum type,
                        const void *data, size_t len)
{
    int bpp = pixel_bytes(format, type);
    if (!data || !bpp) {
        pnd_gl_unsupported("glColorTableEXT format");
        return 0;
    }
    decode_into(count, 1, format, type, bpp, data, len, &p->e[0][0], (size_t)count * 4);
    if (is_intensity((GLint)internal))
        for (int i = 0; i < count; i++)
            p->e[i][1] = p->e[i][2] = p->e[i][3] = p->e[i][0];
    p->n = width, p->cls = base_class((GLint)internal), p->fmt = storage_format((GLint)internal, p->cls);
    p->internal = internal;
    return 1;
}

/* the palette a target names: the bound texture's own (CREATE: the texture made if need be), or
 * the shared one; NULL for another target */
static pndpal **pal_target(GLenum target, int create)
{
    if (target == GL_TEXTURE_2D || target == GL_TEXTURE_1D) {
        gltex *t = create ? cur_tex() : tex_get(g->unit_tex[g->active_unit], 0);
        return t ? &t->own_pal : NULL;
    }
    return target == GL_SHARED_TEXTURE_PALETTE_EXT ? &g->shared_pal : NULL;
}

void glColorTableEXT(GLenum target, GLenum internal, GLsizei width, GLenum format, GLenum type, const GLvoid *table)
{
    size_t ext = take_extent();
    if (width <= 0 || width > 256 || (width & (width - 1))) {
        pnd_gl_unsupported("glColorTableEXT width");
        return;
    }
    pndpal p;
    pndpal **dst = pal_target(target, 1);
    if (!dst || !make_palette(&p, internal, width, width, format, type, table, ext))
        return;
    *dst = pal_dup(*dst, &p);
}

void glColorSubTableEXT(GLenum target, GLsizei start, GLsizei count, GLenum format, GLenum type, const GLvoid *data)
{
    size_t ext = take_extent();
    pndpal **dst = pal_target(target, 0), p;
    if (!dst || count <= 0 || start < 0 || start + count > (*dst ? (*dst)->n : 1))
        return;
    if (!*dst) {                        /* the initial palette, changed */
        *dst = malloc(sizeof **dst);
        **dst = pal_default;
    }
    if (!make_palette(&p, (*dst)->internal, (*dst)->n, count, format, type, data, ext))
        return;
    memcpy((*dst)->e[start], p.e, (size_t)count * 4);
}

void glGetColorTableEXT(GLenum target, GLenum format, GLenum type, GLvoid *data)
{
    pndpal **pp = pal_target(target, 0);
    const pndpal *p = !pp ? NULL : *pp ? *pp : &pal_default;
    if (!p || !data)
        return;
    if (type != GL_UNSIGNED_BYTE) {
        pnd_gl_unsupported("glGetColorTableEXT type");
        return;
    }
    uint8_t *o = data;
    for (int i = 0; i < p->n; i++) {
        const uint8_t *e = p->e[i];
        switch (format) {
        case GL_RGBA: o[0] = e[0], o[1] = e[1], o[2] = e[2], o[3] = e[3], o += 4; break;
        case GL_BGRA: o[0] = e[2], o[1] = e[1], o[2] = e[0], o[3] = e[3], o += 4; break;
        case GL_RGB: o[0] = e[0], o[1] = e[1], o[2] = e[2], o += 3; break;
        case GL_BGR: o[0] = e[2], o[1] = e[1], o[2] = e[0], o += 3; break;
        case GL_LUMINANCE: *o++ = e[0]; break;
        case GL_ALPHA: *o++ = e[3]; break;
        case GL_LUMINANCE_ALPHA: o[0] = e[0], o[1] = e[3], o += 2; break;
        default:
            pnd_gl_unsupported("glGetColorTableEXT format");
            return;
        }
    }
}

void glGetColorTableParameterivEXT(GLenum target, GLenum pname, GLint *v)
{
    pndpal **pp = pal_target(target, 0);
    const pndpal *p = !pp ? NULL : *pp ? *pp : &pal_default;
    int cls = p ? p->cls : -1, inten = p && is_intensity((GLint)p->internal);
    switch (pname) {
    case GL_COLOR_TABLE_FORMAT_EXT: v[0] = p ? (GLint)p->internal : GL_RGBA; break;
    case GL_COLOR_TABLE_WIDTH_EXT: v[0] = p ? p->n : 0; break;
    case GL_COLOR_TABLE_RED_SIZE_EXT:
    case GL_COLOR_TABLE_GREEN_SIZE_EXT:
    case GL_COLOR_TABLE_BLUE_SIZE_EXT: v[0] = cls == CLASS_RGB || cls == CLASS_RGBA ? 8 : 0; break;
    case GL_COLOR_TABLE_ALPHA_SIZE_EXT: v[0] = !inten && (cls == CLASS_RGBA || cls == CLASS_LA || cls == CLASS_A) ? 8 : 0; break;
    case GL_COLOR_TABLE_LUMINANCE_SIZE_EXT: v[0] = !inten && (cls == CLASS_L || cls == CLASS_LA) ? 8 : 0; break;
    case GL_COLOR_TABLE_INTENSITY_SIZE_EXT: v[0] = inten ? 8 : 0; break;
    default: v[0] = 0; break;
    }
}

void glGetColorTableParameterfvEXT(GLenum target, GLenum pname, GLfloat *v)
{
    GLint i;
    glGetColorTableParameterivEXT(target, pname, &i);
    v[0] = (GLfloat)i;
}

/* level LVL of T from TEXELS (RGBA, w x h, taken over) with INTERNAL as its internal format */
static void define_level(gltex *t, int lvl, GLint internal, int w, int h, uint8_t *texels)
{
    if (t->pidx[0]) {                   /* a color level: no paletted texture any more */
        if (lvl != 0)
            restore(t);
        pal_forget(t);
    }
    if (lvl != 0)
        restore(t);
    if (lvl == 0) {
        t->base_class = base_class(internal);
        t->fmt = storage_format(internal, t->base_class);
        free(t->palette);
        t->palette = NULL;
        tex_free_levels(t);
        t->rows = t->rows_stale = t->rows_never = 0;
    }
    if (is_intensity(internal))
        for (size_t i = 0; i < (size_t)w * h; i++)
            texels[4 * i + 1] = texels[4 * i + 2] = texels[4 * i + 3] = texels[4 * i];
    if (lvl == 0 && t->target && g->rt_tex == 0)
        t->target = 0, t->copy_target = 0, t->has_desc = 0;     /* defined anew: a texture again (upload frees the surface) */
    free(t->lv[lvl].rgba);
    t->lv[lvl] = (level){ w, h, texels };
    t->lv_stale &= ~(1u << lvl);
    t->has |= 1u << lvl;
    if (lvl == 0 && ((w & (w - 1)) || (h & (h - 1))))
        tex_new++;
    tex_changed(t);
}

/* glTexImage2D's level 0 straight into the core's memory (0.5.30): a texture of powers of two
 * whose image is that level alone (its filter takes no mipmaps, nor does PND_MIPMAPS give it any),
 * stored in a format that holds it exactly (droppable), not changed by sub-images before (keep) nor
 * a render target. Such a level was released at its first draw (upload); now it is not kept on the
 * CPU at all, and the application's pixels are encoded into the image in one pass: RGBA (or BGRA
 * into RGBA8888) bytes as they are, anything else decoded a band of a block's rows at a time. A
 * filter, wrap mode or bias set afterwards changes the descriptor only (param_only); whatever
 * needs the level on the CPU reads it back once (restore), and the texture keeps its levels from
 * then on. The packets are the model's: it uploads at the draw, the same bytes. 0: not so, the
 * level is defined as before. */
static int tex_image_direct(gltex *t, GLint internal, int w, int h, GLenum format, GLenum type,
                            const uint8_t *data, size_t len)
{
    int bpp = pixel_bytes(format, type);
    if (!data || !bpp || (w & (w - 1)) || (h & (h - 1)) || t->target || t->keep || t->pidx[0] || keep_all_textures())
        return 0;
    int cls = base_class(internal), fmt = storage_format(internal, cls), inten = is_intensity(internal);
    int mf = min_filter_for(t, w, h, fmt);
    if (!droppable(fmt) || mf >= 2)
        return 0;
    uint32_t used = level_bytes(fmt, w, h), size = (used + 63) & ~63u;
    uint32_t base = heap_alloc(size);
    if (!base && tex_evict())
        base = heap_alloc(size);
    if (!base)
        return 0;                       /* the draw's upload tries again */
    size_t row_px = g->unpack_row_length ? (size_t)g->unpack_row_length : (size_t)w;
    size_t al = g->unpack_alignment > 0 ? (size_t)g->unpack_alignment : 1;
    size_t row_bytes = (row_px * (size_t)bpp + al - 1) / al * al;
    size_t span = (size_t)(h - 1) * row_bytes + (size_t)w * bpp;
    int bytes4 = type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_INT_8_8_8_8_REV;
    uint8_t *buf, *img = image_at(base, used, &buf);
    if (bytes4 && span <= len && !inten && (format == GL_RGBA || (format == GL_BGRA && fmt == FMT_RGBA8888)))
        encode_level_to(fmt, img, data, row_bytes, w, h, format == GL_BGRA);
    else {
        int bw, bh;
        block_dims(fmt_bpp(fmt), &bw, &bh);
        if (w < bw || h < bh)
            memset(img, 0, used);
        int rows = h < bh ? h : bh;
        uint8_t *band = malloc((size_t)w * rows * 4);
        for (int y0 = 0; y0 < h; y0 += rows) {
            size_t o = (size_t)y0 * row_bytes;
            decode_into(w, rows, format, type, bpp, o < len ? data + o : data, o < len ? len - o : 0, band, (size_t)w * 4);
            if (inten)
                for (size_t i = 0; i < (size_t)w * rows; i++)
                    band[4 * i + 1] = band[4 * i + 2] = band[4 * i + 3] = band[4 * i];
            encode_rect_s(fmt, img, w, (const int[4]){ 0, y0, w, y0 + rows }, band, (size_t)w * 4, 0, y0, 0);
        }
        free(band);
    }
    if (g->canon)
        t->crc_tex = crc32_buf(0, img, used), t->crc_pal = 0;
    image_done(base, buf, used);
    /* the texture as define_level, upload and the release leave it */
    t->base_class = cls, t->fmt = fmt, t->sfmt = fmt;
    free(t->palette);
    t->palette = NULL;
    tex_free_levels(t);
    t->rows = t->rows_stale = t->rows_never = 0;
    t->lv[0] = (level){ w, h, NULL };
    t->has = 1, t->dropped = 1;
    if (t->npvar)
        pal_vars_clear(t);
    free(t->img);
    t->img = NULL, t->sub_only = 0, t->img_pad_w = 0;
    t->tc_scale[0] = t->tc_scale[1] = 1.0;
    desc_set(t, base, 0, w, h, 1, fmt, mf);
    image_adopt(t, base, size, used);
    g->st.tex_direct++;
    return 1;
}

void glTexImage2D(GLenum target, GLint lvl, GLint internal, GLsizei w, GLsizei h, GLint border,
                  GLenum format, GLenum type, const GLvoid *pixels)
{
    (void)border;
    size_t ext = take_extent();
    if (target != GL_TEXTURE_2D || w <= 0 || h <= 0 || lvl < 0 || lvl >= MAX_LEVELS)
        return;
    if (is_index_format(internal)) {
        tex_image_index(lvl, internal, w, h, format, type, pixels, ext);
        return;
    }
    if (lvl == 0 && tex_image_direct(cur_tex(), internal, w, h, format, type, pixels, ext))
        return;
    uint8_t *texels = decode_pixels(w, h, format, type, pixels, ext);
    if (!texels) {
        texels = calloc((size_t)w * h, 4);
        /* without data (NULL) the level is only allocated, its contents undefined */
        if (pixels)
            pnd_gl_unsupported("glTexImage2D format");
    }
    define_level(cur_tex(), lvl, internal, w, h, texels);
}

/* the rectangle (xoff, yoff, w, h) of level LVL of T from TEXELS (RGBA, w x h, taken over), what
   lies outside the level left out */
static void replace_texels(gltex *t, int lvl, int xoff, int yoff, int w, int h, uint8_t *texels)
{
    restore(t);
    unstale(t);
    t->keep = 1;
    level *L = &t->lv[lvl];
    int x0 = xoff < 0 ? -xoff : 0, x1 = xoff + w > L->w ? L->w - xoff : w;
    int y0 = yoff < 0 ? -yoff : 0, y1 = yoff + h > L->h ? L->h - yoff : h;
    for (int y = y0; y < y1 && x0 < x1; y++)
        memcpy(L->rgba + ((size_t)(yoff + y) * L->w + xoff + x0) * 4, texels + ((size_t)y * w + x0) * 4,
               (size_t)(x1 - x0) * 4);
    free(texels);
    if (x0 < x1 && y0 < y1)
        sub_mark(t, lvl, xoff + x0, yoff + y0, xoff + x1, yoff + y1);
    t->dirty = 1;
}

/* ---- textures written whole every frame (an emulator's or a video's picture, a software
 * renderer's frame: SDL_UpdateTexture) -----------------------------------------------------------
 *
 * A clamped texture without mipmaps and with level 0 alone that gets that whole level anew as
 * RGBA or BGRA bytes (glTexSubImage2D) is kept in the core's memory in rows from then on (texture
 * format 8, a core of identity level 10: SPEC 8.2), the picture the first tw x th of twp x thp as
 * a padded image's: the application's rows go into new memory as they are (BGRA is the format's
 * byte order: a copy; RGBA with red and blue exchanged), the row's last texel once more behind
 * it and the last row once more below (what a bilinear tap at the edge reads; the padded image
 * repeated them across all of the padding, which nothing reads). Until then the picture was
 * sorted into the image's 4 x 4 blocks on the CPU and the padded image written whole: 640 x 480
 * 1.2 MB sorted and 2 MB (1024 x 512) written each frame. The level's texels on the CPU are old
 * from then on (rows_stale); whatever needs them reads them back from the core's memory once
 * (rows_restore: slow, the memory is mapped for writing), and the texture is an ordinary one
 * again for good (rows_never). */
/* the rows of a w x h picture at base, twp = wp texels a row: each row's w texels, then the last
 * one once more (twice behind an even width: whole 64-bit words) where the padded width has room,
 * and the last row once more where the padded height has. mem: stored there by the caller's own
 * thread (dev_direct), else through dev_write. crc: the canonical log's checksum, over the whole
 * twp x thp image with zeros where nothing is written, as the model's driver has it. */
static void rows_store(uint32_t base, uint8_t *mem, const uint8_t *src, size_t stride, int swap, int w, int h, int wp,
                       int hp, uint32_t *crcp)
{
    int rows = h < hp ? h + 1 : h;
    uint32_t rb = (uint32_t)wp * 4u;
    int pads = w < wp ? (w & 1 ? 1 : 2) : 0;
    int direct = !swap && !(w & 1);     /* the application's row as it is */
    uint32_t *tmp = direct ? NULL : malloc(((size_t)w + 2) * 4);
    uint8_t *zero = crcp ? calloc(1, rb) : NULL;
    uint32_t crc = 0;
    for (int y = 0; y < rows; y++) {
        const uint8_t *s = src + (size_t)(y < h ? y : h - 1) * stride;
        uint32_t a = base + rb * (uint32_t)y;
        uint32_t e[2];
        const void *rowp = s;
        if (!direct) {
            int x = 0;
            if (swap) {
#if defined(__ARM_NEON) && defined(__arm__)
                const uint32x4_t ga = vdupq_n_u32(0xFF00FF00u), lo = vdupq_n_u32(0xFFu);
                for (; x + 4 <= w; x += 4) {
                    uint32x4_t v = vreinterpretq_u32_u8(vld1q_u8(s + (size_t)x * 4));
                    vst1q_u32(tmp + x, vorrq_u32(vandq_u32(v, ga), vorrq_u32(vandq_u32(vshrq_n_u32(v, 16), lo),
                                                                         vshlq_n_u32(vandq_u32(v, lo), 16))));
                }
#endif
                for (; x < w; x++) {
                    uint32_t v;
                    memcpy(&v, s + (size_t)x * 4, 4);
                    tmp[x] = (v & 0xFF00FF00u) | (v >> 16 & 0xFFu) | (v & 0xFFu) << 16;
                }
            } else
                memcpy(tmp, s, (size_t)w * 4);
            tmp[w] = tmp[w + 1] = tmp[w - 1];
            rowp = tmp;
            if (mem)
                memcpy(mem + rb * (size_t)y, tmp, ((size_t)w + (size_t)pads) * 4);
            else
                dev_write(g->dev, a, tmp, ((size_t)w + (size_t)pads) * 4);
        } else {
            memcpy(&e[0], s + (size_t)(w - 1) * 4, 4);
            e[1] = e[0];
            if (mem) {
                memcpy(mem + rb * (size_t)y, s, (size_t)w * 4);
                if (pads)
                    memcpy(mem + rb * (size_t)y + (size_t)w * 4, e, 8);
            } else {
                dev_write(g->dev, a, s, (size_t)w * 4);
                if (pads)
                    dev_write(g->dev, a + (uint32_t)w * 4u, e, 8);
            }
        }
        if (crcp) {
            memcpy(&e[0], (const uint8_t *)rowp + (size_t)(w - 1) * 4, 4);
            e[1] = e[0];
            crc = crc32_buf(crc, rowp, (size_t)w * 4);
            crc = crc32_buf(crc, e, (size_t)pads * 4);
            crc = crc32_buf(crc, zero, ((size_t)wp - (size_t)w - (size_t)pads) * 4);
        }
    }
    for (int y = rows; crcp && y < hp; y++)
        crc = crc32_buf(crc, zero, rb);
    if (crcp)
        *crcp = crc;
    free(zero);
    free(tmp);
}

static uint32_t rows_size(int w, int h, int *wp, int *hp)
{
    *wp = next_pot(w < 16 ? 16 : w), *hp = next_pot(h);
    return ((uint32_t)*wp * 4u * (uint32_t)(h < *hp ? h + 1 : h) + 63) & ~63u;
}

/* ---- staged rows: the application's thread stores the picture itself ---------------------------
 *
 * With the driver's thread a texture's new image is copied into the queue and from there into the
 * core's memory: for 640 x 480 written every frame the first copy alone was 3 ms of the
 * application's thread (1.2 MB, a third of such a frame). A texture that got its whole image in
 * rows twice running is offered the block for its next image ahead (the driver's thread owns the
 * heap; one offer at a time): the application's glTexSubImage2D (entry.c) takes the offer when
 * the bound texture and the size are the offer's, stores the rows there through the
 * write-combined mapping, and queues the block's address instead of the picture. When the record
 * comes through and the texture still fits, the block is its image (rows_adopt); when not (its
 * parameters or its levels changed in between), the picture is read back from the block and goes
 * the ordinary way. PND_ROWS_DIRECT=0: no offers. */
static struct {
    _Atomic int state;                  /* 0 none, 1 offered, 2 the application has it */
    GLuint name;
    int w, h, wp, hp;
    uint32_t base, size;
} stage;

static void stage_reset(void)
{
    atomic_store(&stage.state, 0);
}

static void stage_revoke(void)
{
    int one = 1;
    if (atomic_compare_exchange_strong(&stage.state, &one, 0))
        heap_insert(stage.base, stage.size);
}

static void stage_offer(const gltex *t)
{
    static int on = -1;
    if (on < 0)
        on = !(getenv("PND_ROWS_DIRECT") && getenv("PND_ROWS_DIRECT")[0] == '0');
    if (!on || !pnd_threaded || g->canon || !dev_direct(g->dev, PND_TEX))
        return;
    stage_revoke();
    if (atomic_load(&stage.state))
        return;                         /* the application is at it */
    int wp, hp;
    uint32_t size = rows_size(t->lv[0].w, t->lv[0].h, &wp, &hp);
    uint32_t base = heap_alloc(size);
    if (!base)
        return;
    stage.name = t->id, stage.w = t->lv[0].w, stage.h = t->lv[0].h, stage.wp = wp, stage.hp = hp;
    stage.base = base, stage.size = size;
    atomic_store(&stage.state, 1);
}

/* the application's thread: the picture into the offered block; 0 when there is no offer for it */
int tex_stage_take(GLuint name, int w, int h, const void *pixels, size_t stride, int swap, uint32_t out[2])
{
    int one = 1;
    if (atomic_load_explicit(&stage.state, memory_order_relaxed) != 1
        || !atomic_compare_exchange_strong(&stage.state, &one, 2))
        return 0;
    if (stage.name != name || stage.w != w || stage.h != h) {
        atomic_store(&stage.state, 1);
        return 0;
    }
    int wp = stage.wp, hp = stage.hp;
    out[0] = stage.base, out[1] = stage.size;
    atomic_store(&stage.state, 0);      /* the block is this call's now */
    rows_store(out[0], dev_direct(g->dev, out[0]), pixels, stride, swap, w, h, wp, hp, NULL);
    dev_direct_sync(g->dev);
    return 1;
}

/* block (base, size) holds t's new image in rows */
static void rows_adopt(gltex *t, uint32_t base, uint32_t size, int wp, int hp, uint32_t crc)
{
    int w = t->lv[0].w, h = t->lv[0].h;
    int again = t->rows && t->rows_stale;
    if (t->mem_size)
        heap_free_after(t->mem_base, t->mem_size, tex_release_fence(t));
    t->mem_base = base, t->mem_size = size;
    free(t->img);
    t->img = NULL, t->sub_only = 0, t->img_pad_w = 0, t->lv_stale = 0, t->eager = 0, t->keep = 1, t->dropped = 0;
    memset(t->sub_rect, 0, sizeof t->sub_rect);
    t->rows = 1, t->rows_stale = 1;
    t->tw = w, t->th = h, t->twp = wp, t->thp = hp;
    target_desc(t);
    t->crc_tex = crc;
    g->st.tex_uploads++;
    g->st.tex_upload_bytes += (uint32_t)w * 4u * (uint32_t)h;
    if (again)
        stage_offer(t);
}

static int rows_upload(gltex *t, const uint8_t *src, size_t stride, int swap)
{
    int w = t->lv[0].w, h = t->lv[0].h, wp, hp;
    uint32_t size = rows_size(w, h, &wp, &hp);
    uint32_t base = heap_alloc(size);
    if (!base) {
        stage_revoke();
        base = heap_alloc(size);
    }
    if (!base && tex_evict())
        base = heap_alloc(size);
    if (!base)
        return 0;                       /* the ordinary way reports it */
    uint32_t crc = 0;
    rows_store(base, NULL, src, stride, swap, w, h, wp, hp, g->canon ? &crc : NULL);
    rows_adopt(t, base, size, wp, hp, crc);
    return 1;
}

static int rows_fit(const gltex *t);

/* the driver's thread: the record of a picture the application stored in an offered block */
void tex_staged(GLsizei w, GLsizei h, uint32_t base, uint32_t size)
{
    gltex *t = cur_tex();
    int wp, hp;
    if ((t->has & 1) && t->lv[0].w == w && t->lv[0].h == h && rows_size(w, h, &wp, &hp) == size && rows_fit(t)
        && (!t->rows || t->rows_stale)) {
        flush_draw();
        rows_adopt(t, base, size, wp, hp, 0);
        return;
    }
    /* not this texture's any more: the picture back from the block, and the ordinary way */
    rows_size(w, h, &wp, &hp);
    uint8_t *px = malloc((size_t)w * h * 4);
    dev_drain(g->dev);
    for (int y = 0; y < h; y++)
        dev_read(g->dev, base + (uint32_t)wp * 4u * (uint32_t)y, px + (size_t)y * w * 4, (size_t)w * 4);
    heap_insert(base, size);
    int rl = g->unpack_row_length, al = g->unpack_alignment;
    g->unpack_row_length = 0, g->unpack_alignment = 4;
    g->extent = SIZE_MAX;
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, px);
    g->unpack_row_length = rl, g->unpack_alignment = al;
    free(px);
}

/* level 0's texels on the CPU again from the rows in the core's memory */
static void rows_restore(gltex *t)
{
    int w = t->lv[0].w, h = t->lv[0].h;
    dev_drain(g->dev);
    if (!t->lv[0].rgba)
        t->lv[0].rgba = malloc((size_t)w * h * 4);
    uint32_t *o = (uint32_t *)(void *)t->lv[0].rgba;
    for (int y = 0; y < h; y++) {
        uint32_t *row = o + (size_t)y * w;
        dev_read(g->dev, t->mem_base + (uint32_t)t->twp * 4u * (uint32_t)y, row, (size_t)w * 4);
        for (int x = 0; x < w; x++) {
            uint32_t v = row[x];
            row[x] = (v & 0xFF00FF00u) | (v >> 16 & 0xFFu) | (v & 0xFFu) << 16;
        }
    }
    t->rows_stale = 0;
    t->rows_never = 1;
    if (stage.name == t->id)
        stage_revoke();
    t->dirty = 1;
}

/* the texture may be kept in rows: as upload keeps a padded image (clamped, no mipmaps, 32 bits
 * a texel), on a core that reads the format */
static int rows_fit(const gltex *t)
{
    static int on = -1;                 /* PND_ROWS=0: none (comparisons) */
    if (on < 0)
        on = !(getenv("PND_ROWS") && getenv("PND_ROWS")[0] == '0');
    if (!on)
        return 0;
    return t->fmt == FMT_RGBA8888 && t->wrap_s == 1 && t->wrap_t == 1 && t->min_filter < 2 && !t->target && !t->rows_never
        && t->has == 1 && dev_core_version(g->dev) >= 10;
}

void glTexSubImage2D(GLenum target, GLint lvl, GLint xoff, GLint yoff, GLsizei w, GLsizei h,
                     GLenum format, GLenum type, const GLvoid *pixels)
{
    (void)target;
    size_t ext = take_extent();
    gltex *t = cur_tex();
    if (lvl < 0 || lvl >= MAX_LEVELS || !(t->has >> lvl & 1) || w < 0 || h < 0)
        return;
    if (t->pidx[0] || format == GL_COLOR_INDEX) {
        sub_image_index(t, lvl, xoff, yoff, w, h, format, type, pixels, ext);
        return;
    }
    int bpp = pixel_bytes(format, type);
    level *L = &t->lv[lvl];
    int inside = pixels && bpp && xoff >= 0 && yoff >= 0 && xoff + w <= L->w && yoff + h <= L->h;
    int *r = t->sub_rect[lvl];
    int bytes4 = type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_INT_8_8_8_8_REV;   /* R, G, B, A (or B, G, R, A) in memory */
    if (inside && w && h && lvl == 0 && !xoff && !yoff && w == L->w && h == L->h && bytes4
        && (format == GL_RGBA || format == GL_BGRA) && rows_fit(t)
        && (!t->rows || t->rows_stale)) {
        size_t row_px = g->unpack_row_length ? (size_t)g->unpack_row_length : (size_t)w;
        size_t al = g->unpack_alignment > 0 ? (size_t)g->unpack_alignment : 1;
        size_t row_bytes = (row_px * 4 + al - 1) / al * al;
        if ((size_t)(h - 1) * row_bytes + (size_t)w * 4 <= ext && rows_upload(t, pixels, row_bytes, format == GL_BGRA ? 0 : 1))
            return;
    }
    if (inside && w && h && t->sub_only && t->img && t->fmt == FMT_RGBA8888 && lvl < t->img_n
        && (format == GL_RGBA || format == GL_BGRA) && bytes4 && (r[0] >= r[2] || r[1] >= r[3])) {
        /* RGBA or BGRA bytes into a kept RGBA image, its level unchanged since: the rows as they are
         * (as decode_into gives them) straight into the image's blocks, the level's texels taken
         * back from there only where they are needed (unstale): Jedi Outcast's 512 x 512 sub-images
         * went through the level and the image, a megabyte copied each time; SDL2's renderer sends
         * a whole 640 x 480 picture as BGRA every frame, into a padded image (pad_edges) */
        size_t row_px = g->unpack_row_length ? (size_t)g->unpack_row_length : (size_t)w;
        size_t al = g->unpack_alignment > 0 ? (size_t)g->unpack_alignment : 1;
        size_t row_bytes = (row_px * 4 + al - 1) / al * al;
        if ((size_t)(h - 1) * row_bytes + (size_t)w * 4 <= ext) {
            int rr[4] = { xoff, yoff, xoff + w, yoff + h }, swap = format == GL_BGRA;
            encode_rect_s(t->fmt, t->img + t->img_off[lvl], t->img_pad_w ? t->img_pad_w : L->w, rr, pixels, row_bytes,
                          xoff, yoff, swap);
            if (t->img_pad_w)
                pad_edges(t, rr, pixels, row_bytes, xoff, yoff, swap);
            t->lv_stale |= 1u << lvl;
            t->dirty = 1;
            return;
        }
    }
    if (inside) {
        /* inside the level: decoded where replace_texels would copy it (Jedi Outcast's and Academy's
         * 512 x 512 RGBA sub-images: a megabyte allocated, decoded and copied each) */
        restore(t);
        unstale(t);
        t->keep = 1;
        decode_into(w, h, format, type, bpp, pixels, ext, L->rgba + ((size_t)yoff * L->w + xoff) * 4,
                    (size_t)L->w * 4);
        if (w && h)
            sub_mark(t, lvl, xoff, yoff, xoff + w, yoff + h);
        t->dirty = 1;
        return;
    }
    uint8_t *texels = decode_pixels(w, h, format, type, pixels, ext);
    if (texels)
        replace_texels(t, lvl, xoff, yoff, w, h, texels);
}

/* Copies from the framebuffer into a texture take what was drawn so far, or the frame before
 * while the window's part holds depth or stencil (read_frame, gl_draw.c read_surface, SPEC D41:
 * Jedi Outcast takes the background of its distortion effects this way). Without a frame
 * (emulated) the texels are 0, as in the model. */
/* The core can copy into the texture (copy_to_texture): its level 0 alone (glCopyTexImage2D
 * leaves it so; glCopyTexSubImage2D asks), sampled without mipmaps and none made for it, colors as
 * they are (RGB or RGBA: a render target's texels are the framebuffer's, where GL takes red alone
 * for luminance), and a wrap mode its rows keep (clamped, or a power of two of at least 16 texels
 * across, as its rows are then). */
static int copy_fits(const gltex *t, int w, int h, int cls)
{
    return copy_core_on() && !t->pidx[0] && t->min_filter < 2 && !t->generate_mipmap
        && (cls == CLASS_RGBA || cls == CLASS_RGB) && (t->wrap_s == 1 || (!(w & (w - 1)) && w >= 16))
        && (t->wrap_t == 1 || !(h & (h - 1))) && dev_core_version(g->dev) >= 10;
}

void glCopyTexImage2D(GLenum target, GLint lvl, GLint internal, GLint x, GLint y, GLsizei w, GLsizei h, GLint border)
{
    (void)border;
    if (target != GL_TEXTURE_2D || w <= 0 || h <= 0 || lvl < 0 || lvl >= MAX_LEVELS)
        return;
    ord_flush();                        /* a read: the ordered set first (SPEC 4.6) */
    gltex *t = cur_tex();
    int cls = base_class(internal);
    if (lvl == 0 && !is_intensity(internal) && copy_fits(t, w, h, cls)) {
        /* by the core: the level anew (cleared) unless it is the core's copy of this size already,
         * then the rectangle into it */
        if (t->target && t->copy_target && t->tw == w && t->th == h) {
            if (t->base_class != cls) {
                t->base_class = cls;
                target_desc(t);
            }
        } else
            define_level(t, 0, internal, w, h, calloc((size_t)w * h, 4));
        if (copy_to_texture(t, 0, 0, x, y, w, h, 1))
            return;
    }
    uint8_t *texels = calloc((size_t)w * h, 4);
    read_frame(x, y, w, h, 4, (size_t)w * 4, texels, 0);
    define_level(t, lvl, internal, w, h, texels);
}

void glCopyTexSubImage2D(GLenum target, GLint lvl, GLint xoff, GLint yoff, GLint x, GLint y, GLsizei w, GLsizei h)
{
    (void)target;
    gltex *t = cur_tex();
    if (lvl < 0 || lvl >= MAX_LEVELS || !(t->has >> lvl & 1) || w <= 0 || h <= 0 || t->pidx[0])
        return;                         /* colors into a paletted texture: an error */
    ord_flush();                        /* a read: the ordered set first (SPEC 4.6) */
    if (lvl == 0) {
        /* by the core: the rectangle cut to the level */
        int lw = t->lv[0].w, lh = t->lv[0].h;
        int cx = xoff < 0 ? -xoff : 0, cy = yoff < 0 ? -yoff : 0;
        int cw = (xoff + w > lw ? lw - xoff : w) - cx, ch = (yoff + h > lh ? lh - yoff : h) - cy;
        if (cw <= 0 || ch <= 0)
            return;
        if (t->has == 1 && copy_fits(t, lw, lh, t->base_class)
            && copy_to_texture(t, xoff + cx, yoff + cy, x + cx, y + cy, cw, ch, cw == lw && ch == lh))
            return;
    }
    uint8_t *texels = calloc((size_t)w * h, 4);
    read_frame(x, y, w, h, 4, (size_t)w * 4, texels, 0);
    replace_texels(t, lvl, xoff, yoff, w, h, texels);
}

/* OES_compressed_paletted_texture: a paletted texture (below, SPEC D35) whose palette is its own, in
 * the format the OES format names (RGB565, RGBA4444 and RGBA5551 stored as such: nothing lost) */
void glCompressedTexImage2D(GLenum target, GLint lvl, GLenum internal, GLsizei w, GLsizei h,
                            GLint border, GLsizei size, const GLvoid *pdata)
{
    (void)target, (void)border, (void)size;
    size_t len = take_extent();
    const uint8_t *data = pdata;
    if (!data || lvl != 0 || w <= 0 || h <= 0)
        return;
    int bits, esize;
    GLenum pint;
    switch (internal) {
    case GL_PALETTE8_RGBA8_OES: bits = 8, esize = 4, pint = GL_RGBA8; break;
    case GL_PALETTE8_RGB8_OES: bits = 8, esize = 3, pint = GL_RGB8; break;
    case GL_PALETTE4_RGBA8_OES: bits = 4, esize = 4, pint = GL_RGBA8; break;
    case GL_PALETTE4_RGB8_OES: bits = 4, esize = 3, pint = GL_RGB8; break;
    case GL_PALETTE8_R5_G6_B5_OES: bits = 8, esize = 2, pint = GL_RGB565; break;
    case GL_PALETTE4_R5_G6_B5_OES: bits = 4, esize = 2, pint = GL_RGB565; break;
    case GL_PALETTE8_RGBA4_OES: bits = 8, esize = 2, pint = GL_RGBA4; break;
    case GL_PALETTE4_RGBA4_OES: bits = 4, esize = 2, pint = GL_RGBA4; break;
    case GL_PALETTE8_RGB5_A1_OES: bits = 8, esize = 2, pint = GL_RGB5_A1; break;
    case GL_PALETTE4_RGB5_A1_OES: bits = 4, esize = 2, pint = GL_RGB5_A1; break;
    default:
        pnd_gl_unsupported("glCompressedTexImage2D format");
        return;
    }
    int n = 1 << bits;
    if (len != SIZE_MAX && len < (size_t)n * esize)
        return;
    pndpal p;
    memset(&p, 0, sizeof p);
    for (int i = 0; i < n; i++) {
        const uint8_t *e = data + i * esize;
        int v = esize == 2 ? e[0] | e[1] << 8 : 0;
        if (esize == 4)
            px(p.e[i], e[0], e[1], e[2], e[3]);
        else if (esize == 3)
            px(p.e[i], e[0], e[1], e[2], 255);
        else if (pint == GL_RGB565)
            px(p.e[i], expand5(v >> 11), expand6((v >> 5) & 63), expand5(v & 31), 255);
        else if (pint == GL_RGBA4)
            px(p.e[i], (v >> 12) * 17, ((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17);
        else
            px(p.e[i], expand5(v >> 11), expand5((v >> 6) & 31), expand5((v >> 1) & 31), v & 1 ? 255 : 0);
    }
    p.n = n, p.cls = base_class((GLint)pint), p.fmt = storage_format((GLint)pint, p.cls), p.internal = pint;
    const uint8_t *idx = data + (size_t)n * esize;
    size_t nidx = len == SIZE_MAX ? (size_t)-1 : len - (size_t)n * esize;
    uint8_t *ind = malloc((size_t)w * h);
    for (size_t i = 0; i < (size_t)w * h; i++) {
        if (bits == 8)
            ind[i] = i < nidx ? idx[i] : 0;
        else {
            uint8_t byte = i / 2 < nidx ? idx[i / 2] : 0;
            ind[i] = i % 2 == 0 ? byte >> 4 : byte & 15;
        }
    }
    gltex *t = cur_tex();
    if (!t->own_pal)
        t->own_pal = malloc(sizeof *t->own_pal);
    *t->own_pal = p;
    define_index_level(t, 0, w, h, ind, bits);
}

/* -------------------------------------------------------------- layout */

static int fmt_bpp(int fmt)
{
    switch (fmt) {
    case FMT_RGBA8888: return 32;
    case FMT_L8: case FMT_A8: case FMT_P8: return 8;
    }
    return 16;
}

static void block_dims(int bpp, int *bw, int *bh)
{
    if (bpp == 32)
        *bw = 4, *bh = 4;
    else if (bpp == 16)
        *bw = 8, *bh = 4;
    else
        *bw = 8, *bh = 8;
}

static uint32_t level_bytes(int fmt, int w, int h)
{
    int bw, bh;
    block_dims(fmt_bpp(fmt), &bw, &bh);
    int wp = w > bw ? w : bw, hp = h > bh ? h : bh;
    return (uint32_t)(wp / bw) * (uint32_t)(hp / bh) * 64;
}

/* blocks are 4 or 8 texels wide and high: shifts, no divides (the A9 has none) */
static uint32_t texel_offset(int fmt, int w, int u, int v)
{
    int bpp = fmt_bpp(fmt), bw, bh;
    block_dims(bpp, &bw, &bh);
    int sw = bw == 8 ? 3 : 2, sh = bh == 8 ? 3 : 2;
    int wp = w > bw ? w : bw;
    uint32_t block = (uint32_t)(v >> sh) * (uint32_t)(wp >> sw) + (uint32_t)(u >> sw);
    uint32_t within = (uint32_t)(v & (bh - 1)) * bw + (uint32_t)(u & (bw - 1));
    return block * 64 + within * bpp / 8;
}

static void encode_texel(int fmt, const uint8_t *c, uint8_t *dst)
{
    int r = c[0], gg = c[1], b = c[2], a = c[3];
    uint32_t v;
    switch (fmt) {
    case FMT_RGBA8888:
        v = r | gg << 8 | b << 16 | (uint32_t)a << 24;
        memcpy(dst, &v, 4);
        return;
    case FMT_RGB565: v = ((r >> 3) << 11) | ((gg >> 2) << 5) | (b >> 3); break;
    case FMT_RGBA5551: v = ((r >> 3) << 11) | ((gg >> 3) << 6) | ((b >> 3) << 1) | (a >= 128 ? 1 : 0); break;
    case FMT_RGBA4444: v = ((r >> 4) << 12) | ((gg >> 4) << 8) | ((b >> 4) << 4) | (a >> 4); break;
    case FMT_LA88: v = r | a << 8; break;
    case FMT_A8: dst[0] = (uint8_t)a; return;
    default: dst[0] = (uint8_t)r; return;   /* L8, P8 (the index) */
    }
    dst[0] = (uint8_t)v, dst[1] = (uint8_t)(v >> 8);
}

/* N texels of RGBA in a row into DST, consecutive (a block's row): encode_texel's bits, the format
   chosen once. A whole block's row (4 texels of 32 bits, 8 of 16 or 8 bits) in NEON registers: as a
   call of memcpy or a loop each, they took most of an upload (a 512 x 512 RGBA image is 65,536
   block rows) */
static inline __attribute__((always_inline)) void encode_run(int fmt, uint8_t *d, const uint8_t *c, int n)
{
#if defined(__ARM_NEON) && defined(__arm__)
    if (n == 4 && fmt == FMT_RGBA8888) {
        vst1q_u8(d, vld1q_u8(c));
        return;
    }
    if (n == 8 && fmt != FMT_RGBA8888) {
        uint8x8x4_t p = vld4_u8(c);             /* r, g, b, a of the 8 texels */
        uint16x8_t v;
        switch (fmt) {
        case FMT_RGB565:
            v = vorrq_u16(vorrq_u16(vshlq_n_u16(vmovl_u8(vshr_n_u8(p.val[0], 3)), 11),
                                    vshlq_n_u16(vmovl_u8(vshr_n_u8(p.val[1], 2)), 5)),
                          vmovl_u8(vshr_n_u8(p.val[2], 3)));
            break;
        case FMT_RGBA5551:
            v = vorrq_u16(vorrq_u16(vshlq_n_u16(vmovl_u8(vshr_n_u8(p.val[0], 3)), 11),
                                    vshlq_n_u16(vmovl_u8(vshr_n_u8(p.val[1], 3)), 6)),
                          vorrq_u16(vshlq_n_u16(vmovl_u8(vshr_n_u8(p.val[2], 3)), 1),
                                    vmovl_u8(vshr_n_u8(p.val[3], 7))));
            break;
        case FMT_RGBA4444:
            v = vorrq_u16(vorrq_u16(vshlq_n_u16(vmovl_u8(vshr_n_u8(p.val[0], 4)), 12),
                                    vshlq_n_u16(vmovl_u8(vshr_n_u8(p.val[1], 4)), 8)),
                          vorrq_u16(vshlq_n_u16(vmovl_u8(vshr_n_u8(p.val[2], 4)), 4),
                                    vmovl_u8(vshr_n_u8(p.val[3], 4))));
            break;
        case FMT_LA88:
            vst2_u8(d, (uint8x8x2_t){ { p.val[0], p.val[3] } });
            return;
        case FMT_A8:
            vst1_u8(d, p.val[3]);
            return;
        default:                                /* L8, P8 (the index) */
            vst1_u8(d, p.val[0]);
            return;
        }
        vst1q_u8(d, vreinterpretq_u8_u16(v));   /* each 16-bit value low byte first, as below */
        return;
    }
#endif
    switch (fmt) {
    case FMT_RGBA8888:
        memcpy(d, c, (size_t)n * 4);            /* r, g, b, a in memory as v's bytes */
        return;
    case FMT_RGB565:
        for (int i = 0; i < n; i++, c += 4, d += 2) {
            uint32_t v = ((c[0] >> 3) << 11) | ((c[1] >> 2) << 5) | (c[2] >> 3);
            d[0] = (uint8_t)v, d[1] = (uint8_t)(v >> 8);
        }
        return;
    case FMT_RGBA5551:
        for (int i = 0; i < n; i++, c += 4, d += 2) {
            uint32_t v = ((c[0] >> 3) << 11) | ((c[1] >> 3) << 6) | ((c[2] >> 3) << 1) | (c[3] >= 128 ? 1 : 0);
            d[0] = (uint8_t)v, d[1] = (uint8_t)(v >> 8);
        }
        return;
    case FMT_RGBA4444:
        for (int i = 0; i < n; i++, c += 4, d += 2) {
            uint32_t v = ((c[0] >> 4) << 12) | ((c[1] >> 4) << 8) | ((c[2] >> 4) << 4) | (c[3] >> 4);
            d[0] = (uint8_t)v, d[1] = (uint8_t)(v >> 8);
        }
        return;
    case FMT_LA88:
        for (int i = 0; i < n; i++, c += 4, d += 2)
            d[0] = c[0], d[1] = c[3];
        return;
    case FMT_A8:
        for (int i = 0; i < n; i++, c += 4)
            d[i] = c[3];
        return;
    default:                                    /* L8, P8 (the index) */
        for (int i = 0; i < n; i++, c += 4)
            d[i] = c[0];
        return;
    }
}

/* the texels R (x0, y0, x1, y1) of a level W texels wide at DST encoded, what texel_offset and
   encode_texel give each texel, from RGBA texels at SRC: texel (u, v) at (v - sy) * STRIDE + (u - sx)
   * 4. A whole level so is its image (encode_level_to): a block's row of texels at a time in NEON
   (the per-texel way took most of Serious Sam's uploads, its 16-bit light maps changing every frame) */
static void encode_rect(int fmt, uint8_t *dst, int w, const int *r, const uint8_t *src, size_t stride, int sx, int sy)
{
    encode_rect_s(fmt, dst, w, r, src, stride, sx, sy, 0);
}

/* swap: the source's texels are B, G, R, A in memory (GL_BGRA), for FMT_RGBA8888 only */
static void encode_rect_s(int fmt, uint8_t *dst, int w, const int *r, const uint8_t *src, size_t stride, int sx, int sy, int swap)
{
    int bpp = fmt_bpp(fmt), bw, bh;
    block_dims(bpp, &bw, &bh);
    int sw = bw == 8 ? 3 : 2, sh = bh == 8 ? 3 : 2;
    uint32_t bpr = (uint32_t)(w > bw ? w : bw) >> sw;
    uint32_t row = (uint32_t)bw * bpp / 8;
    /* a block at a time, its rows one after the other: each block's 64 bytes written in order (a
     * row of texels at a time wrote 16 bytes into each of a row's blocks in turn: twice the time) */
    for (int v0 = r[1]; v0 < r[3];) {
        int v1 = (v0 | (bh - 1)) + 1;                   /* the block row's end */
        v1 = v1 < r[3] ? v1 : r[3];
        uint8_t *db = dst + (uint32_t)(v0 >> sh) * bpr * 64;
        for (int u = r[0]; u < r[2];) {
            int end = (u | (bw - 1)) + 1;               /* the block's end */
            end = end < r[2] ? end : r[2];
            uint8_t *d = db + (uint32_t)(u >> sw) * 64 + (uint32_t)(u & (bw - 1)) * bpp / 8;
#if defined(__ARM_NEON) && defined(__arm__)
            if (fmt == FMT_RGBA8888 && end - u == 4 && v1 - v0 == 4) {     /* a whole block */
                const uint8_t *c = src + (size_t)(v0 - sy) * stride + (size_t)(u - sx) * 4;
                uint8x16_t a = vld1q_u8(c), b = vld1q_u8(c + stride), e = vld1q_u8(c + 2 * stride),
                           f = vld1q_u8(c + 3 * stride);
                if (swap) {
                    /* red and blue exchanged in each 32-bit texel */
                    const uint32x4_t ga = vdupq_n_u32(0xFF00FF00u), lo = vdupq_n_u32(0xFFu);
#define SWAP_RB(x) do { uint32x4_t v_ = vreinterpretq_u32_u8(x); \
                        x = vreinterpretq_u8_u32(vorrq_u32(vandq_u32(v_, ga), vorrq_u32(vandq_u32(vshrq_n_u32(v_, 16), lo), \
                                                 vshlq_n_u32(vandq_u32(v_, lo), 16)))); } while (0)
                    SWAP_RB(a); SWAP_RB(b); SWAP_RB(e); SWAP_RB(f);
#undef SWAP_RB
                }
                vst1q_u8(d, a), vst1q_u8(d + 16, b), vst1q_u8(d + 32, e), vst1q_u8(d + 48, f);
                u = end;
                continue;
            }
#endif
            for (int v = v0; v < v1; v++) {
                const uint8_t *c = src + (size_t)(v - sy) * stride + (size_t)(u - sx) * 4;
                uint8_t sw4[8 * 4];             /* a block's row at most */
                if (swap) {
                    for (int i = 0; i < end - u; i++)
                        sw4[i * 4] = c[i * 4 + 2], sw4[i * 4 + 1] = c[i * 4 + 1], sw4[i * 4 + 2] = c[i * 4], sw4[i * 4 + 3] = c[i * 4 + 3];
                    c = sw4;
                }
                encode_run(fmt, d + (uint32_t)(v & (bh - 1)) * row, c, end - u);
            }
            u = end;
        }
        v0 = v1;
    }
}

/* the texel of the formats whose levels are released after upload (droppable): every channel
   their encoding takes back, the others as an upload of the class gives them (L8 r = g = b, a 255;
   A8 r = g = b = 0; LA88 r = g = b), which encode_texel and box_mip turn into the same bits. The
   16-bit formats PND_TEX16 chose come back as the core decodes them (SPEC 8.2: the high bits
   repeated below), which encode_texel turns into the same 16 bits again. */
static void decode_texel(int fmt, const uint8_t *s, uint8_t *c)
{
    unsigned v = s[0] | (unsigned)s[1] << 8;
    switch (fmt) {
    case FMT_RGBA8888: memcpy(c, s, 4); return;
    case FMT_LA88: c[0] = c[1] = c[2] = s[0], c[3] = s[1]; return;
    case FMT_A8: c[0] = c[1] = c[2] = 0, c[3] = s[0]; return;
    case FMT_RGB565: px(c, expand5(v >> 11), expand6((v >> 5) & 63), expand5(v & 31), 255); return;
    case FMT_RGBA5551: px(c, expand5(v >> 11), expand5((v >> 6) & 31), expand5((v >> 1) & 31), v & 1 ? 255 : 0); return;
    case FMT_RGBA4444: px(c, (v >> 12) * 17, ((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17); return;
    default: c[0] = c[1] = c[2] = s[0], c[3] = 255; return;      /* L8 */
    }
}

/* PND_TEX16: mipmapped textures the application left at 32 bits stored in 16. What a miss in the
   core's texture cache costs is bytes (a line of 64, BUDGET.md), and a minified texture misses
   most: Quake III with its own r_texturebits 16 had the core 11.5 % faster in its heavy frames.
   1: where the alpha stays the application's to the bit; 2: every one (the model driver's tex16) */
static int tex16_mode(void)
{
    static int mode = -1;
    if (mode < 0) {
        const char *e = getenv("PND_TEX16");
        mode = e ? atoi(e) : 0;
        mode = mode < 0 ? 0 : mode > 2 ? 2 : mode;
    }
    return mode;
}

/* PND_MIPMAPS=1 or 2 (0.5.20): mipmaps for the textures a program draws without any. A texture
 * whose minification filter names no mipmaps is sampled from its level 0 however small it is on
 * the screen: neighbouring pixels then take texels far apart, and nearly every pixel pair misses
 * the core's texture cache (Tomb Raider's cave with the rope bridges at 960 x 540: 432,000 misses
 * for 762,000 pixels, the texture path busy for 20 of the frame's 21 ms; doc/BUDGET.md). With the
 * switch such a texture gets the levels the driver makes anyway where a filter asks for them
 * (box-filtered, upload) and is sampled from the nearest of them (1: GL_LINEAR becomes
 * GL_LINEAR_MIPMAP_NEAREST, GL_NEAREST GL_NEAREST_MIPMAP_NEAREST) or between the two nearest (2:
 * GL_LINEAR_MIPMAP_LINEAR, GL_NEAREST_MIPMAP_LINEAR). Not what the program asked for: a picture
 * drawn smaller than its texture is softer, and where a texture holds several pictures side by
 * side (Tomb Raider's pages) their edges take a little of the neighbour's colour in the smaller
 * levels. Not for a texture under MIPS_MIN texels a side, one with a palette, one changed by
 * sub-images, a render target or a picture written whole every frame. */
#define MIPS_MIN 32
static int mips_mode(void)
{
    static int mode = -1;
    if (mode < 0) {
        const char *e = getenv("PND_MIPMAPS");
        mode = e ? atoi(e) : 0;
        mode = mode < 0 ? 0 : mode > 2 ? 2 : mode;
    }
    return mode;
}

/* the minification filter T's image is made and described with: its own, or the switch's (for a
 * level 0 of W x H in format FMT) */
static int min_filter_for(const gltex *t, int w, int h, int fmt)
{
    int mf = t->min_filter;
    if (mf < 2 && mips_mode() && !t->keep && fmt != FMT_P8 && w >= MIPS_MIN && h >= MIPS_MIN)
        mf = (mips_mode() == 2 ? 4 : 2) + mf;
    return mf;
}

static int min_filter_of(const gltex *t)
{
    return t->has & 1 ? min_filter_for(t, t->lv[0].w, t->lv[0].h, t->fmt) : t->min_filter;
}

/* The format of a texture's image with PND_TEX16, by what its N levels hold (the application's and
   the generated ones): RGB565 without an alpha (the class, or every alpha 255, which the format
   decodes to), RGBA5551 when every alpha is 0 or 255; any other alpha keeps RGBA8888 with mode 1
   and is RGBA4444 with mode 2 (as ioquake3's r_texturebits 16 has it). Asked only for a texture
   with mipmaps: lightmaps, the 2D pictures and skies keep their 32 bits. */
static int tex16_format(const gltex *t, const uint8_t *const *lv, const int *lw, const int *lh, int n, int mode)
{
    if (t->base_class == CLASS_RGB)
        return FMT_RGB565;
    int opaque = 1;
    for (int l = 0; l < n; l++) {
        const uint8_t *a = lv[l] + 3;
        for (size_t i = 0, e = (size_t)lw[l] * lh[l]; i < e; i++) {
            if (a[4 * i] == 255)
                continue;
            if (a[4 * i] != 0)
                return mode >= 2 ? FMT_RGBA4444 : FMT_RGBA8888;
            opaque = 0;
        }
    }
    return opaque ? FMT_RGB565 : FMT_RGBA5551;
}

static int droppable(int fmt)
{
    return fmt == FMT_RGBA8888 || fmt == FMT_L8 || fmt == FMT_A8 || fmt == FMT_LA88;
}

/* A released texture's application levels again, decoded from its image in the core's memory, which
   holds them exactly: a level that is released stood in the image as the application gave it (the
   formats keep the channels their encoding uses; the generated levels in between are box-filtered
   again at the next upload, the same way). Slow (the window is uncached); it runs only when a
   released texture changes: a parameter that changes its image, a level redefined, a sub-image. A
   texture brought back keeps its levels from then on (keep). */
static void restore(gltex *t)
{
    if (t->target && t->copy_target && g->rt_tex != t->id) {
        target_restore(t);
        return;
    }
    if (t->rows_stale)
        rows_restore(t);
    if (!t->dropped)
        return;
    if (t->pidx[0]) {                   /* a paletted texture's: from its indices again */
        pal_expand(t, t->pal_cur);
        return;
    }
    dev_drain(g->dev);                  /* the image stored, not still queued for the copy thread */
    uint8_t *img = malloc(t->mem_size);
    dev_read(g->dev, t->mem_base, img, t->mem_size);    /* in bursts through the write-combined mapping */
    const uint8_t *b = img;
    uint32_t off = 0;
    int w = t->lv[0].w, h = t->lv[0].h;
    for (int l = 0; l < MAX_LEVELS && (t->has >> l); l++) {
        if (t->has >> l & 1) {
            uint8_t *rgba = malloc((size_t)w * h * 4);
            for (int v = 0; v < h; v++)
                for (int u = 0; u < w; u++)
                    decode_texel(t->sfmt, b + off + texel_offset(t->sfmt, w, u, v), rgba + ((size_t)v * w + u) * 4);
            t->lv[l].rgba = rgba;
        }
        off += level_bytes(t->sfmt, w, h);
        w = w / 2 > 1 ? w / 2 : 1, h = h / 2 > 1 ? h / 2 : 1;
    }
    free(img);
    t->dropped = 0;
    t->keep = 1;                        /* it changes after upload: no second restore */
}

/* the stale levels' texels again from the kept image (RGBA, glTexSubImage2D): before anything reads
   or changes a level */
static void unstale(gltex *t)
{
    if (!t->lv_stale)
        return;
    int w = t->lv[0].w, h = t->lv[0].h;
    for (int l = 0; l < MAX_LEVELS; l++) {
        if (t->lv_stale >> l & 1) {
            const uint8_t *b = t->img + t->img_off[l];
            uint8_t *rgba = t->lv[l].rgba;
            int iw = t->img_pad_w ? t->img_pad_w : w;       /* the image's width: padded, level 0 only */
            for (int v = 0; v < h; v++)
                for (int u = 0; u < w; u += 4)
                    memcpy(rgba + ((size_t)v * w + u) * 4, b + texel_offset(FMT_RGBA8888, iw, u, v),
                           (size_t)(w - u < 4 ? w - u : 4) * 4);
        }
        w = w / 2 > 1 ? w / 2 : 1, h = h / 2 > 1 ? h / 2 : 1;
    }
    t->lv_stale = 0;
}

/* ------------------------------------------------------------- mipmaps */

static uint8_t *box_mip(const uint8_t *src, int w, int h, int *nw, int *nh)
{
    *nw = w / 2 > 1 ? w / 2 : 1, *nh = h / 2 > 1 ? h / 2 : 1;
    uint8_t *out = malloc((size_t)*nw * *nh * 4);
    for (int y = 0; y < *nh; y++) {
        int x = 0;
#if defined(__ARM_NEON) && defined(__arm__)
        /* sixteen texels of two rows into eight, a channel a register: the same sums, (acc + 2) / 4
         * (a texel and a channel at a time, a skin's levels took about 9 ms of its upload) */
        if (h >= 2) {
            const uint8_t *r0 = src + (size_t)(2 * y) * w * 4, *r1 = r0 + (size_t)w * 4;
            uint8_t *o = out + (size_t)y * *nw * 4;
            for (; x + 8 <= *nw && 2 * x + 16 <= w; x += 8) {
                uint8x16x4_t a = vld4q_u8(r0 + 8 * x), c = vld4q_u8(r1 + 8 * x);
                uint8x8x4_t q;
                q.val[0] = vrshrn_n_u16(vaddq_u16(vpaddlq_u8(a.val[0]), vpaddlq_u8(c.val[0])), 2);
                q.val[1] = vrshrn_n_u16(vaddq_u16(vpaddlq_u8(a.val[1]), vpaddlq_u8(c.val[1])), 2);
                q.val[2] = vrshrn_n_u16(vaddq_u16(vpaddlq_u8(a.val[2]), vpaddlq_u8(c.val[2])), 2);
                q.val[3] = vrshrn_n_u16(vaddq_u16(vpaddlq_u8(a.val[3]), vpaddlq_u8(c.val[3])), 2);
                vst4_u8(o + 4 * x, q);
            }
        }
#endif
        for (; x < *nw; x++)
            for (int c = 0; c < 4; c++) {
                int acc = 0;
                for (int dy = 0; dy < 2; dy++)
                    for (int dx = 0; dx < 2; dx++) {
                        int sx = 2 * x + dx < w - 1 ? 2 * x + dx : w - 1;
                        int sy = 2 * y + dy < h - 1 ? 2 * y + dy : h - 1;
                        acc += src[((size_t)sy * w + sx) * 4 + c];
                    }
                out[((size_t)y * *nw + x) * 4 + c] = (uint8_t)((acc + 2) / 4);
            }
    }
    return out;
}

static int next_pot(int n)
{
    int p = 1;
    while (p < n)
        p <<= 1;
    return p;
}

static uint8_t *pad_to_pot(const uint8_t *src, int w, int h, int *wp, int *hp)
{
    *wp = next_pot(w), *hp = next_pot(h);
    uint8_t *out = malloc((size_t)*wp * *hp * 4);
    for (int y = 0; y < *hp; y++) {
        int sy = y < h - 1 ? y : h - 1;
        for (int x = 0; x < *wp; x++) {
            int sx = x < w - 1 ? x : w - 1;
            memcpy(out + ((size_t)y * *wp + x) * 4, src + ((size_t)sy * w + sx) * 4, 4);
        }
    }
    return out;
}

/* A texture of another size than powers of two, stretched to the next ones: bilinear, the model's
 * arithmetic (model/pinedra/gl: each texel from its four neighbors, weights tx and ty in binary64,
 * rounded half to even). Those sums are exact in binary64: the weights are multiples of 1 / (2 wp)
 * and 1 / (2 hp), the texels 8 bits, so the same result comes from integers, a row at a time: each
 * source row stretched across once (kept for the two output rows that share it), then the two rows
 * weighted and rounded. In binary64 a texel and a channel at a time, a Quake II model's skin (288 x
 * 195 to 512 x 256) took 60 ms of the frame its model first showed in: the game stood still. */
static uint8_t *resample_to_pot(const uint8_t *src, int w, int h, int *wpo, int *hpo)
{
    int wp = next_pot(w), hp = next_pot(h);
    *wpo = wp, *hpo = hp;
    uint8_t *out = malloc((size_t)wp * hp * 4);
    int ld = 1, le = 1;                 /* log2 of the weights' denominators 2 wp, 2 hp */
    while ((1 << ld) < 2 * wp)
        ld++;
    while ((1 << le) < 2 * hp)
        le++;
    uint32_t D = 1u << ld, E = 1u << le;
    /* each column's source columns and weight (times D), the same for every row */
    int *xs = malloc((size_t)wp * 2 * sizeof *xs);
    uint16_t *wx = malloc((size_t)wp * 2 * sizeof *wx);        /* a column's two weights: D - X, X */
    for (int x = 0; x < wp; x++) {
        double fx = (x + 0.5) * w / wp - 0.5;
        int x0 = (int)floor(fx);
        x0 = x0 < w - 1 ? x0 : w - 1;
        x0 = x0 > 0 ? x0 : 0;
        int x1 = x0 + 1 < w - 1 ? x0 + 1 : w - 1;
        double tx = fx - x0;
        tx = tx < 1.0 ? tx : 1.0;
        tx = tx > 0.0 ? tx : 0.0;
        xs[2 * x] = x0 * 4, xs[2 * x + 1] = x1 * 4;
        wx[2 * x + 1] = (uint16_t)(tx * D), wx[2 * x] = (uint16_t)(D - wx[2 * x + 1]);
    }
    /* two source rows stretched across: row[k] holds source row have[k], times D */
    uint32_t *row[2] = { malloc((size_t)wp * 4 * sizeof(uint32_t)), malloc((size_t)wp * 4 * sizeof(uint32_t)) };
    int have[2] = { -1, -1 };
    int k = ld + le;
    uint32_t half = 1u << (k - 1), mask = (1u << k) - 1;
    (void)le;
    for (int y = 0; y < hp; y++) {
        double fy = (y + 0.5) * h / hp - 0.5;
        int y0 = (int)floor(fy);
        y0 = y0 < h - 1 ? y0 : h - 1;
        y0 = y0 > 0 ? y0 : 0;
        int y1 = y0 + 1 < h - 1 ? y0 + 1 : h - 1;
        double ty = fy - y0;
        ty = ty < 1.0 ? ty : 1.0;
        ty = ty > 0.0 ? ty : 0.0;
        uint32_t Y = (uint32_t)(ty * E);
        const uint32_t *r[2];
        int need[2] = { y0, y1 };
        for (int i = 0; i < 2; i++) {
            int slot = have[0] == need[i] ? 0 : have[1] == need[i] ? 1 : -1;
            if (slot < 0) {
                slot = i == 0 ? (have[0] == y1 ? 1 : 0) : (r[0] == row[0] ? 1 : 0);
                const uint8_t *sr = src + (size_t)need[i] * w * 4;
                uint32_t *d = row[slot];
                for (int x = 0; x < wp; x++) {
                    const uint8_t *p0 = sr + xs[2 * x], *p1 = sr + xs[2 * x + 1];
#if defined(__ARM_NEON) && defined(__arm__)
                    /* the two texels' channels in one register, each texel times its weight */
                    uint32x2_t tt = vld1_dup_u32((const uint32_t *)(const void *)p0);
                    tt = vld1_lane_u32((const uint32_t *)(const void *)p1, tt, 1);
                    uint16x8_t t16 = vmovl_u8(vreinterpret_u8_u32(tt));
                    uint32x4_t acc = vmull_u16(vget_low_u16(t16), vld1_dup_u16(wx + 2 * x));
                    vst1q_u32(d + 4 * x, vmlal_u16(acc, vget_high_u16(t16), vld1_dup_u16(wx + 2 * x + 1)));
#else
                    uint32_t Xn = wx[2 * x], X = wx[2 * x + 1];
                    d[4 * x] = p0[0] * Xn + p1[0] * X, d[4 * x + 1] = p0[1] * Xn + p1[1] * X;
                    d[4 * x + 2] = p0[2] * Xn + p1[2] * X, d[4 * x + 3] = p0[3] * Xn + p1[3] * X;
#endif
                }
                have[slot] = need[i];
            }
            r[i] = row[slot];
        }
        uint8_t *o = out + (size_t)y * wp * 4;
        int n = wp * 4, i = 0;
#if defined(__ARM_NEON) && defined(__arm__)
        uint32x4_t vh1 = vdupq_n_u32(half - 1), one = vdupq_n_u32(1);
        int32x4_t sh = vdupq_n_s32(-k), she = vdupq_n_s32(le);
        uint32x4_t wy1 = vdupq_n_u32(Y);
        /* four values: N = r0 (E - Y) + r1 Y as r0 E + (r1 - r0) Y (one multiplication, modulo
         * 2^32: N itself is below it), rounded half to even: (N + half - 1 + (the value is odd)) >> k */
#define RS4(j) ({ \
            uint32x4_t a_ = vld1q_u32(r[0] + i + 4 * (j)); \
            uint32x4_t N_ = vmlaq_u32(vshlq_u32(a_, she), vsubq_u32(vld1q_u32(r[1] + i + 4 * (j)), a_), wy1); \
            uint32x4_t odd_ = vandq_u32(vshlq_u32(N_, sh), one); \
            vmovn_u32(vshlq_u32(vaddq_u32(vaddq_u32(N_, vh1), odd_), sh)); })
        for (; i + 16 <= n; i += 16) {
            uint16x4_t q0 = RS4(0), q1 = RS4(1), q2 = RS4(2), q3 = RS4(3);
            vst1q_u8(o + i, vcombine_u8(vmovn_u16(vcombine_u16(q0, q1)), vmovn_u16(vcombine_u16(q2, q3))));
        }
#undef RS4
#endif
        for (; i < n; i++) {
            uint32_t N = r[0][i] * (E - Y) + r[1][i] * Y, v = N >> k, rem = N & mask;
            o[i] = (uint8_t)(v + (rem > half || (rem == half && (v & 1))));
        }
    }
    free(xs);
    free(wx);
    free(row[0]);
    free(row[1]);
    return out;
}

/* ------------------------------------------------------------- upload */

static int log2i(int v)
{
    int l = 0;
    while ((1 << (l + 1)) <= v)
        l++;
    return l;
}

/* A kept texture changed by sub-images only since its last upload: the rectangles encoded again
 * into the image kept from it, which goes into new memory as upload's would (the bytes the same:
 * upload_sub is taken only where every level in the image is the application's, so a rectangle
 * changes nothing else). Quake II's and Half-Life's light maps change a few texels of 128 x 128
 * each time, Serious Sam's animated textures every level: upload encoded every level whole. */
/* The same for a texture of another size than powers of two whose image is its level 0 padded
 * (upload: clamped, no mipmaps): the rectangle into the padded image, and the padding beside it
 * where it reaches the level's right or lower edge, as pad_to_pot fills it (the edge's texels
 * repeated), so the image's bytes are those a whole upload makes. SDL2's renderer gives a
 * 640 x 480 or 320 x 240 texture anew every frame (an emulator's or a video's picture): each
 * frame allocated, padded and encoded 1024 x 512 from scratch. */
static void sub_padded(gltex *t)
{
    int *r = t->sub_rect[0];
    if (r[0] < r[2] && r[1] < r[3]) {
        encode_rect(t->fmt, t->img, t->img_pad_w, r, t->lv[0].rgba, (size_t)t->lv[0].w * 4, 0, 0);
        pad_edges(t, r, t->lv[0].rgba, (size_t)t->lv[0].w * 4, 0, 0, 0);
    }
    r[0] = r[1] = r[2] = r[3] = 0;
}

/* the padding beside the rectangle r of a padded image, where r reaches the level's right or lower
 * edge; the rectangle's texels at src (texel (x, y) at src + (y - sy) * stride + (x - sx) * 4; swap:
 * B, G, R, A in memory) */
static void pad_edges(gltex *t, const int *r, const uint8_t *src, size_t stride, int sx, int sy, int swap)
{
    int w = t->lv[0].w, h = t->lv[0].h, wp = t->img_pad_w, hp = next_pot(h);
#define TEXEL(x, y) (src + (size_t)((y) - sy) * stride + (size_t)((x) - sx) * 4)
    int x1 = r[2];
    if (r[2] == w && wp > w) {          /* the right edge's texel across the padding, row by row */
        int pw = wp - w, rows = r[3] - r[1];
        uint32_t *tmp = malloc((size_t)pw * rows * 4);
        for (int y = 0; y < rows; y++) {
            uint32_t e;
            memcpy(&e, TEXEL(w - 1, r[1] + y), 4);
            if (swap)
                e = (e & 0xFF00FF00u) | (e >> 16 & 0xFFu) | (e & 0xFFu) << 16;
            uint32_t *d = tmp + (size_t)y * pw;
            for (int x = 0; x < pw; x++)
                d[x] = e;
        }
        int rr[4] = { w, r[1], wp, r[3] };
        encode_rect(t->fmt, t->img, wp, rr, (const uint8_t *)tmp, (size_t)pw * 4, w, r[1]);
        free(tmp);
        x1 = wp;
    }
    if (r[3] == h && hp > h) {          /* the last row, as padded, down the padding */
        int cols = x1 - r[0], ph = hp - h;
        uint32_t *tmp = malloc((size_t)cols * ph * 4);
        for (int x = 0; x < cols; x++) {
            int px_ = r[0] + x < w - 1 ? r[0] + x : w - 1;
            uint32_t e;
            memcpy(&e, TEXEL(px_, h - 1), 4);
            if (swap)
                e = (e & 0xFF00FF00u) | (e >> 16 & 0xFFu) | (e & 0xFFu) << 16;
            tmp[x] = e;
        }
        for (int y = 1; y < ph; y++)
            memcpy(tmp + (size_t)y * cols, tmp, (size_t)cols * 4);
        int rr[4] = { r[0], h, x1, hp };
        encode_rect(t->fmt, t->img, wp, rr, (const uint8_t *)tmp, (size_t)cols * 4, r[0], h);
        free(tmp);
    }
#undef TEXEL
}

static int upload_sub(gltex *t)
{
    int w = t->lv[0].w;
    if (t->img_pad_w)
        sub_padded(t);
    for (int l = 0; l < MAX_LEVELS && !t->img_pad_w; l++) {
        int *r = t->sub_rect[l];
        if (l < t->img_n && r[0] < r[2] && r[1] < r[3])
            encode_rect(t->fmt, t->img + t->img_off[l], w, r, t->lv[l].rgba, (size_t)w * 4, 0, 0);
        r[0] = r[1] = r[2] = r[3] = 0;
        w = w / 2 > 1 ? w / 2 : 1;
    }
    uint32_t used = t->img_bytes, size = (used + 63) & ~63u;
    uint32_t base = heap_alloc(size);
    if (!base && tex_evict())
        base = heap_alloc(size);
    if (!base) {
        fprintf(stderr, "pinedra: texture heap exhausted (%u bytes)\n", size);
        return 0;
    }
    dev_write(g->dev, base, t->img, used);
    if (t->mem_size)
        heap_free_after(t->mem_base, t->mem_size, tex_release_fence(t));
    t->mem_base = base, t->mem_size = size;
    t->desc[0] = base;                  /* the rest as before: no parameter or level changed */
    if (g->canon)
        t->crc_tex = crc32_buf(0, t->img, used);
    t->serial = ++g->desc_serial;
    t->dirty = 0;
    g->st.tex_uploads++;
    g->st.tex_upload_bytes += used;
    return 1;
}

/* A render target's descriptor: its surface as a texture of format 8 (SPEC §8.2, D25: the
 * framebuffer's rows, 0xAARRGGBB), one level, the picture the lower left tw x th of twp x thp. A
 * mipmap filter has no levels to go by: its filter within a level. */
static void target_desc(gltex *t)
{
    int minf = t->min_filter >= 2 ? (t->min_filter & 1) : t->min_filter;
    t->desc[0] = t->mem_base;
    t->desc[1] = (uint32_t)log2i(t->twp) | (uint32_t)log2i(t->thp) << 4 | 8u << 12 | (uint32_t)t->wrap_s << 16
               | (uint32_t)t->wrap_t << 18 | (uint32_t)minf << 20 | (uint32_t)t->mag_filter << 23
               | (uint32_t)t->base_class << 24;
    t->desc[2] = 0;
    t->desc[3] = (uint32_t)t->lod_bias & 0xFFFF;
    t->desc[4] = t->desc[5] = t->desc[6] = t->desc[7] = 0;
    t->tc_scale[0] = (double)t->tw / t->twp, t->tc_scale[1] = (double)t->th / t->thp;
    if (t->target)
        t->crc_tex = 0;                 /* (a texture in rows keeps its image's: rows_upload) */
    t->crc_pal = 0;
    t->has_desc = 1;
    t->serial = ++g->desc_serial;
    t->dirty = 0;
}

/* The texture becomes a render target (glFramebufferTexture2DEXT): a surface of its own in the
 * texture heap, rows of twp = the next power of two of its width (16 at least) texels, thp rows,
 * cleared (GL leaves a new target undefined; beside the picture it stays so). What the texture
 * held is gone, as its image. 1 when it is one. */
int tex_target_make(gltex *t)
{
    return tex_target_from(t, 0);
}

int tex_target_from(gltex *t, int keep)
{
    if (!t || !(t->has & 1))
        return 0;
    if (t->target)
        return 1;
    restore(t);
    unstale(t);
    int w = t->lv[0].w, h = t->lv[0].h, wp = next_pot(w < 16 ? 16 : w), hp = next_pot(h);
    uint32_t size = (uint32_t)wp * 4u * (uint32_t)hp;
    uint32_t base = heap_alloc(size);
    if (!base && tex_evict())
        base = heap_alloc(size);
    if (!base) {
        fprintf(stderr, "pinedra: texture heap exhausted (%u bytes for a render target)\n", size);
        return 0;
    }
    uint8_t *zero = calloc(1, size);
    if (keep && t->lv[0].rgba) {
        /* level 0 in the surface's rows, 0xAARRGGBB (B, G, R, A in memory): a copy of a part keeps
         * the rest of the texture */
        const uint8_t *src = t->lv[0].rgba;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                const uint8_t *p = src + ((size_t)y * w + x) * 4;
                uint8_t *q = zero + ((size_t)y * wp + x) * 4;
                q[0] = p[2], q[1] = p[1], q[2] = p[0], q[3] = p[3];
            }
    }
    dev_write(g->dev, base, zero, size);
    free(zero);
    if (t->mem_size)
        heap_free_after(t->mem_base, t->mem_size, tex_release_fence(t));
    t->mem_base = base, t->mem_size = size;
    free(t->img);
    t->img = NULL, t->sub_only = 0, t->img_pad_w = 0, t->eager = 0, t->keep = 1;
    t->rows = t->rows_stale = 0;
    t->target = 1, t->tw = w, t->th = h, t->twp = wp, t->thp = hp, t->target_fresh = !keep;
    target_desc(t);
    return 1;
}

/* A texture the core copied into (copy_target) back onto the CPU, before the CPU changes it or
 * needs its levels: its rows once the core has written them, as level 0, and the texture an
 * ordinary one again (uploaded at its next draw). A render target of a framebuffer object stays
 * one: what is drawn into it is its own (as before). */
static void target_restore(gltex *t)
{
    int w = t->tw, h = t->th;
    pnd_read_wait();
    uint8_t *px = malloc((size_t)w * h * 4);
    if (!px)
        return;
    for (int y = 0; y < h; y++) {
        uint8_t *row = px + (size_t)y * w * 4;
        dev_read(g->dev, t->mem_base + (uint32_t)t->twp * 4u * (uint32_t)y, row, (size_t)w * 4);
        for (int x = 0; x < w; x++) {
            uint8_t b = row[x * 4];
            row[x * 4] = row[x * 4 + 2], row[x * 4 + 2] = b;
        }
    }
    free(t->lv[0].rgba);
    t->lv[0].rgba = px, t->lv[0].w = w, t->lv[0].h = h;
    t->lv_stale = 0, t->dropped = 0;
    if (t->mem_size)
        heap_free_after(t->mem_base, t->mem_size, tex_release_fence(t));
    t->mem_base = t->mem_size = 0;
    t->target = 0, t->copy_target = 0, t->has_desc = 0, t->keep = 1;
    tex_changed(t);
}

/* A framebuffer of the window's as a texture (the back buffer kept, gl_draw.c pv_copy): a render
 * target's image that is no block of the heap's (mem_size 0: nothing frees or evicts it), W x H
 * pixels in rows of STRIDE bytes (a power of two pixels: format 8 addresses rows so, SPEC D25),
 * clamped, nearest texels. A new descriptor each time, so it is bound anew. */
void tex_view_fb(gltex *t, uint32_t base, int w, int h, uint32_t stride)
{
    t->has |= 1;
    t->lv[0].w = w, t->lv[0].h = h;
    t->mem_base = base, t->mem_size = 0;
    t->keep = 1, t->eager = 0, t->rows = t->rows_stale = 0;
    t->wrap_s = t->wrap_t = 1;          /* clamped */
    t->min_filter = t->mag_filter = 0;  /* nearest */
    t->target = 1, t->tw = w, t->th = h, t->twp = (int)(stride / 4u), t->thp = next_pot(h), t->target_fresh = 0;
    target_desc(t);
}

/* ---- images straight into the core's memory (0.5.30) --------------------------------------------
 *
 * An image was built whole on the CPU (a cleared buffer, the levels encoded into it a row of texels
 * at a time) and then copied into the core's memory: for a texture defined anew and drawn, the
 * application's pixels were copied four times (its level on the CPU, the image, the core's memory,
 * and with the driver thread the queue before), 93 us for a 64 x 64 RGBA texture on the MiSTer's ARM
 * where one pass takes 31 (tools/naobench.c). Now the levels are encoded block by block (each
 * block's 64 bytes in order: whole lines for the write-combined mapping) straight into the block
 * in the core's memory where this thread stores there itself (dev_direct; else into a buffer that
 * dev_write copies, as before); the image stays on the CPU only where upload_sub needs it. A
 * level 0 that is all of its image and is released after upload anyway (tex_image_direct) does not
 * stay on the CPU in between, and a paletted texture's image is made from its indices without its
 * texels (pal_upload). The bytes are the same: a level smaller than a block is cleared first. */

/* a level of W x H RGBA texels at SRC (a row every STRIDE bytes; swap: B, G, R, A, for FMT_RGBA8888
 * only) into its blocks at DST, block by block (encode_rect_s), its bytes beside the texels 0 */
static void encode_level_to(int fmt, uint8_t *dst, const uint8_t *src, size_t stride, int w, int h, int swap)
{
    int bw, bh;
    block_dims(fmt_bpp(fmt), &bw, &bh);
    if (w < bw || h < bh)
        memset(dst, 0, level_bytes(fmt, w, h));
    encode_rect_s(fmt, dst, w, (const int[4]){ 0, 0, w, h }, src, stride, 0, 0, swap);
}

/* a block of SIZE bytes in the texture heap, 0 where there is none */
static uint32_t tex_block(uint32_t size)
{
    uint32_t base = heap_alloc(size);
    if (!base && tex_evict())
        base = heap_alloc(size);
    if (!base)
        fprintf(stderr, "pinedra: texture heap exhausted (%u bytes)\n", size);
    return base;
}

/* where an image of N bytes for the block at BASE is built: the core's memory itself where this
 * thread stores there (dev_direct), else a buffer (*BUF) that image_done copies there */
static uint8_t *image_at(uint32_t base, uint32_t n, uint8_t **buf)
{
    uint8_t *p = dev_direct(g->dev, base);
    *buf = p ? NULL : malloc(n);
    return p ? p : *buf;
}

static void image_done(uint32_t base, uint8_t *buf, uint32_t n)
{
    if (buf) {
        dev_write(g->dev, base, buf, n);
        free(buf);
    } else
        dev_direct_done(g->dev);
}

/* T's descriptor: its image's N levels of W x H on from TBASE, format FMT, sampled with MF; PAL the
 * palette's address (P8) or 0 */
static void desc_set(gltex *t, uint32_t tbase, uint32_t pal, int w, int h, int n, int fmt, int mf)
{
    t->desc[0] = tbase;
    t->desc[1] = (uint32_t)log2i(w) | (uint32_t)log2i(h) << 4 | (uint32_t)(n - 1) << 8 | (uint32_t)fmt << 12
               | (uint32_t)t->wrap_s << 16 | (uint32_t)t->wrap_t << 18 | (uint32_t)mf << 20
               | (uint32_t)t->mag_filter << 23 | (uint32_t)t->base_class << 24;
    t->desc[2] = pal;
    t->desc[3] = (uint32_t)t->lod_bias & 0xFFFF;
    t->desc[4] = t->desc[5] = t->desc[6] = t->desc[7] = 0;
}

/* T's new image in the block BASE, SIZE (its old block back to the heap once the frames that read it
 * are done), described: what every upload ends with */
static void image_adopt(gltex *t, uint32_t base, uint32_t size, uint32_t used)
{
    if (t->mem_size)
        heap_free_after(t->mem_base, t->mem_size, tex_release_fence(t));
    t->mem_base = base, t->mem_size = size;
    t->has_desc = 1;
    t->serial = ++g->desc_serial;
    t->dirty = 0, t->eager = 0;
    g->st.tex_uploads++;
    g->st.tex_upload_bytes += used;
}

/* PND_KEEP_TEXTURES=1: no texture's levels released (comparisons) */
static int keep_all_textures(void)
{
    static int keep_all = -1;
    if (keep_all < 0)
        keep_all = getenv("PND_KEEP_TEXTURES") && getenv("PND_KEEP_TEXTURES")[0] == '1';
    return keep_all;
}

/* a level (W x H indices at IX) into its blocks at DST through LUT: index i's texel, encoded (BYTES
 * each), at (i & M) (M 15: a palette of 16 entries at most, LUT 16 entries, the index's low bits
 * through them) */
static void pal_level(uint8_t *dst, int bytes, const uint8_t *ix, int w, int h, const uint8_t *lut, unsigned m)
{
    int bw = bytes == 4 ? 4 : 8, bh = bytes == 1 ? 8 : 4;
    if (w < bw || h < bh) {             /* smaller than a block: texel by texel */
        memset(dst, 0, 64);
        for (int v = 0; v < h; v++)
            for (int u = 0; u < w; u++)
                memcpy(dst + (v * bw + u) * bytes, lut + (ix[(size_t)v * w + u] & m) * bytes, (size_t)bytes);
        return;
    }
#if defined(__ARM_NEON) && defined(__arm__)
    if (m == 15) {
        /* the table's bytes as 16-entry tables (vtbl2), one a byte of the texel */
        uint8x8x2_t tb[4];
        for (int k = 0; k < bytes; k++) {
            uint8_t col[16];
            for (int j = 0; j < 16; j++)
                col[j] = lut[j * bytes + k];
            tb[k].val[0] = vld1_u8(col), tb[k].val[1] = vld1_u8(col + 8);
        }
        /* a block's rows made in registers first, then stored with plain 16-byte stores in order
         * (vst2 and vst4 combined worse in the write-combined mapping: 330 MB/s against 570) */
        const uint8x8_t m = vdup_n_u8(15);
        for (int by = 0; by < h; by += bh)
            for (int bx = 0; bx < w; bx += bw, dst += 64) {
                const uint8_t *s = ix + (size_t)by * w + bx;
                if (bytes == 2) {               /* 8 x 4 texels, a row 16 bytes */
                    uint8x16_t q[4];
                    for (int r = 0; r < 4; r++) {
                        uint8x8_t i = vand_u8(vld1_u8(s + (size_t)r * w), m);
                        uint8x8x2_t z = vzip_u8(vtbl2_u8(tb[0], i), vtbl2_u8(tb[1], i));
                        q[r] = vcombine_u8(z.val[0], z.val[1]);
                    }
                    vst1q_u8(dst, q[0]), vst1q_u8(dst + 16, q[1]), vst1q_u8(dst + 32, q[2]), vst1q_u8(dst + 48, q[3]);
                } else if (bytes == 4) {        /* 4 x 4 texels, two rows in 8 lanes */
                    uint8x16_t q[4];
                    for (int r = 0; r < 4; r += 2) {
                        uint32_t a, b;
                        memcpy(&a, s + (size_t)r * w, 4), memcpy(&b, s + (size_t)(r + 1) * w, 4);
                        uint8x8_t i = vand_u8(vreinterpret_u8_u32(vset_lane_u32(b, vdup_n_u32(a), 1)), m);
                        uint8x8x2_t lo = vzip_u8(vtbl2_u8(tb[0], i), vtbl2_u8(tb[1], i));    /* bytes 0, 1 */
                        uint8x8x2_t hi = vzip_u8(vtbl2_u8(tb[2], i), vtbl2_u8(tb[3], i));    /* bytes 2, 3 */
                        uint16x4x2_t t0 = vzip_u16(vreinterpret_u16_u8(lo.val[0]), vreinterpret_u16_u8(hi.val[0]));
                        uint16x4x2_t t1 = vzip_u16(vreinterpret_u16_u8(lo.val[1]), vreinterpret_u16_u8(hi.val[1]));
                        q[r] = vreinterpretq_u8_u16(vcombine_u16(t0.val[0], t0.val[1]));
                        q[r + 1] = vreinterpretq_u8_u16(vcombine_u16(t1.val[0], t1.val[1]));
                    }
                    vst1q_u8(dst, q[0]), vst1q_u8(dst + 16, q[1]), vst1q_u8(dst + 32, q[2]), vst1q_u8(dst + 48, q[3]);
                } else                          /* 8 x 8 texels, two rows in 16 bytes */
                    for (int r = 0; r < 8; r += 2)
                        vst1q_u8(dst + 8 * r, vcombine_u8(vtbl2_u8(tb[0], vand_u8(vld1_u8(s + (size_t)r * w), m)),
                                                          vtbl2_u8(tb[0], vand_u8(vld1_u8(s + (size_t)(r + 1) * w), m))));
            }
        return;
    }
#endif
    for (int by = 0; by < h; by += bh)
        for (int bx = 0; bx < w; bx += bw, dst += 64) {
            uint8_t *d = dst;
            for (int r = 0; r < bh; r++) {
                const uint8_t *s = ix + (size_t)(by + r) * w + bx;
                if (bytes == 2)
                    for (int c = 0; c < bw; c++, d += 2)
                        memcpy(d, lut + 2 * (s[c] & m), 2);
                else if (bytes == 4)
                    for (int c = 0; c < bw; c++, d += 4)
                        memcpy(d, lut + 4 * (s[c] & m), 4);
                else
                    for (int c = 0; c < bw; c++)
                        *d++ = lut[s[c] & m];
            }
        }
}

/* A paletted texture's image straight from its indices: each palette entry encoded once in the
 * image's format, the levels' indices through that table into the block in the core's memory (the
 * texels the indices give through pal_cur, encoded: the same bytes). Its levels' texels stay
 * unmade (dropped: restore makes them from the indices). Not where the image needs levels the
 * application did not give (box_mip makes them from texels) or a size other than powers of two,
 * nor with PND_TEX16 (a format chosen by the texels): 0, and upload makes the texels. */
static int pal_upload(gltex *t, int mf)
{
    int w = t->lv[0].w, h = t->lv[0].h;
    if ((w & (w - 1)) || (h & (h - 1)))
        return 0;
    int n = 1, lw[MAX_LEVELS], lh[MAX_LEVELS];
    lw[0] = w, lh[0] = h;
    while (mf >= 2 && (lw[n - 1] > 1 || lh[n - 1] > 1) && n < MAX_LEVELS) {
        int ew = lw[n - 1] / 2 > 1 ? lw[n - 1] / 2 : 1, eh = lh[n - 1] / 2 > 1 ? lh[n - 1] / 2 : 1;
        if (!(t->has >> n & 1) || !t->pidx[n] || t->lv[n].w != ew || t->lv[n].h != eh)
            return 0;
        lw[n] = ew, lh[n] = eh, n++;
    }
    int fmt = t->fmt;
    if (fmt == FMT_RGBA8888 && n > 1 && tex16_mode())
        return 0;
    int bytes = fmt_bpp(fmt) / 8;
    /* the table: the palette's entries (an index's through index & (n - 1)), 16 at least */
    const pndpal *p = t->pal_cur;
    int pn = p ? p->n : 1, ln = pn < 16 ? 16 : pn;
    uint8_t lut[256 * 4];
    for (int j = 0; j < ln; j++) {
        static const uint8_t none[4];
        encode_texel(fmt, p ? p->e[j & (pn - 1)] : none, lut + j * bytes);
    }
    uint32_t used = 0, off[MAX_LEVELS];
    for (int l = 0; l < n; l++) {
        off[l] = used;
        used += level_bytes(fmt, lw[l], lh[l]);
    }
    uint32_t size = (used + 63) & ~63u, base = tex_block(size);
    if (!base)
        return -1;
    uint8_t *buf, *img = image_at(base, used, &buf);
    for (int l = 0; l < n; l++)
        pal_level(img + off[l], bytes, t->pidx[l], lw[l], lh[l], lut, (unsigned)ln - 1);
    if (g->canon)
        t->crc_tex = crc32_buf(0, img, used), t->crc_pal = 0;
    image_done(base, buf, used);
    for (int l = 0; l < MAX_LEVELS; l++) {
        free(t->lv[l].rgba);
        t->lv[l].rgba = NULL;
    }
    t->dropped = 1, t->lv_stale = 0;
    free(t->img);
    t->img = NULL, t->sub_only = 0, t->img_pad_w = 0;
    t->sfmt = fmt;
    t->tc_scale[0] = t->tc_scale[1] = 1.0;
    desc_set(t, base, 0, w, h, n, fmt, mf);
    image_adopt(t, base, size, used);
    g->st.tex_direct++;
    return 1;
}

/* (Re)upload a dirty texture into new memory; 0 when it has no level 0 or no memory */
static int upload(gltex *t)
{
    if (!(t->has & 1))
        return 0;
    if (t->target) {                    /* its image is what was rendered: only the parameters change */
        target_desc(t);
        return 1;
    }
    if (t->rows) {
        if (t->rows_stale && rows_fit(t)) {     /* its image is in the core's memory: only the parameters change */
            target_desc(t);
            return 1;
        }
        t->rows = 0;                    /* an ordinary texture again (restore reads the rows back) */
        t->rows_never = 1;
    }
    if (t->sub_only && t->img)
        return upload_sub(t);
    int mf = min_filter_of(t);  /* the filter: the texture's, or PND_MIPMAPS' for one without mipmaps */
    if (t->pidx[0] && !t->lv_stale) {
        int r = pal_upload(t, mf);
        if (r)
            return r > 0;
    }
    restore(t);
    unstale(t);
    int w = t->lv[0].w, h = t->lv[0].h;
    const uint8_t *texels = t->lv[0].rgba;
    uint8_t *own = NULL;
    int pot = 1;                /* level 0 stored as the application gave it */
    int padded = 0;             /* or padded to powers of two (pad_to_pot) */
    uint32_t from_app = 1;      /* the application's levels the image holds */
    t->tc_scale[0] = t->tc_scale[1] = 1.0;
    if ((w & (w - 1)) || (h & (h - 1))) {
        int wp, hp;
        if (t->wrap_s == 1 && t->wrap_t == 1 && t->fmt != FMT_P8) {
            own = pad_to_pot(texels, w, h, &wp, &hp);
            t->tc_scale[0] = (double)w / wp, t->tc_scale[1] = (double)h / hp;
            padded = 1;
        } else
            own = resample_to_pot(texels, w, h, &wp, &hp);
        texels = own;
        w = wp, h = hp;
        pot = 0;
        if (t->has & ~1u) {     /* the application's NPOT mipmaps cannot be used */
            for (int l = 1; l < MAX_LEVELS; l++) {
                free(t->lv[l].rgba);
                t->lv[l].rgba = NULL;
            }
            t->has = 1;
        }
    }
    /* the levels: the application's where they fit, box-filtered otherwise */
    const uint8_t *lv[MAX_LEVELS];
    uint8_t *made[MAX_LEVELS] = { 0 };
    int lw[MAX_LEVELS], lh[MAX_LEVELS], n = 1;
    lv[0] = texels, lw[0] = w, lh[0] = h;
    int cw = w, ch = h;
    while (mf >= 2 && (cw > 1 || ch > 1) && n < MAX_LEVELS) {
        int ew = cw / 2 > 1 ? cw / 2 : 1, eh = ch / 2 > 1 ? ch / 2 : 1;
        if ((t->has >> n & 1) && t->lv[n].w == ew && t->lv[n].h == eh && t->fmt != FMT_P8) {
            lv[n] = t->lv[n].rgba;
            from_app |= 1u << n;
            cw = ew, ch = eh;
        } else
            lv[n] = made[n] = box_mip(lv[n - 1], cw, ch, &cw, &ch);
        lw[n] = cw, lh[n] = ch;
        n++;
    }
    /* the image's format: the texture's, or 16 bits for 32 (PND_TEX16) */
    int fmt = t->fmt, t16 = 0;
    if (fmt == FMT_RGBA8888 && n > 1 && tex16_mode()) {
        fmt = tex16_format(t, lv, lw, lh, n, tex16_mode());
        t16 = fmt != t->fmt;
    }
    /* the image: palette (P8), then the levels one after the other */
    uint32_t pal = t->fmt == FMT_P8 ? 1024 : 0, used = 0, off[MAX_LEVELS];
    for (int l = 0; l < n; l++) {
        off[l] = used;
        used += level_bytes(fmt, lw[l], lh[l]);
    }
    uint32_t size = (pal + used + 63) & ~63u;
    uint32_t base = tex_block(size);
    if (!base) {
        for (int l = 0; l < n; l++)
            free(made[l]);
        free(own);
        return 0;
    }
    t->sfmt = fmt;
    /* a texture changed by sub-images keeps its image for upload_sub, where the image holds only
     * the application's levels as they are (no palette, no generated or resampled level); a padded
     * level 0 without further levels too (sub_padded); not an image in 16 bits for 32: what a
     * sub-image brings may need another format, and the next upload chooses anew. Any other image
     * is built where it goes */
    int keep_img = t->keep && (pot || (padded && n == 1)) && !pal && !t16 && from_app == (1u << n) - 1;
    uint8_t *buf = NULL, *img = keep_img ? malloc(pal + used) : image_at(base, pal + used, &buf);
    if (pal)
        for (int i = 0; i < 256; i++)
            encode_texel(FMT_RGBA8888, t->palette[i], img + 4 * i);
    for (int l = 0; l < n; l++)
        encode_level_to(fmt, img + pal + off[l], lv[l], (size_t)lw[l] * 4, lw[l], lh[l], 0);
    for (int l = 0; l < n; l++)
        free(made[l]);
    free(own);
    if (g->canon) {
        t->crc_tex = crc32_buf(0, img + pal, used);
        t->crc_pal = pal ? crc32_buf(0, img, 1024) : 0;
    }
    if (keep_img)
        dev_write(g->dev, base, img, pal + used);
    else
        image_done(base, buf, pal + used);
    desc_set(t, base + pal, pal ? base : 0, w, h, n, fmt, mf);
    free(t->img);
    t->img = NULL, t->sub_only = 0, t->img_pad_w = 0;
    if (keep_img) {
        t->img = img, t->img_bytes = used, t->img_n = n, t->sub_only = 1;
        t->img_pad_w = padded ? w : 0;
        memcpy(t->img_off, off, sizeof off[0] * (size_t)n);
        memset(t->sub_rect, 0, sizeof t->sub_rect);
    }
    image_adopt(t, base, size, used);
    /* the levels are released where the image holds them exactly and nothing changes them after
       upload: Jedi Academy's 720 textures held 188 MB of the ARM's memory beside their images in
       the core's (2026-11-01); restore brings them back when they are needed. An image in 16 bits
       for 32 holds its levels as the texture is from now on: brought back from it they give the
       same image again, whatever format is chosen then */
    if (!keep_all_textures() && !t->keep && pot && (droppable(fmt) || t16) && !(t->has & ~from_app)) {
        for (int l = 0; l < MAX_LEVELS; l++) {
            free(t->lv[l].rgba);
            t->lv[l].rgba = NULL;
        }
        t->dropped = 1;
    }
    return 1;
}

/* the draw's texture flags; BIND_TEXTURE where a unit's texture changed */
int tex_bind_stage(int stage, GLuint name)
{
    gltex *t = tex_get(name, 0);
    if (!t || !(t->has & 1))
        return 0;
    if (t->dirty || !t->has_desc) {
        if (!upload(t))
            return 0;
    }
    if (g->bound_serial[stage] != t->serial || !t->has_desc) {
        flush_draw();
        cmd_bind_texture(stage, t);
        g->st.tex_binds++;
        g->bound_serial[stage] = t->serial;
    }
    t->used_in_frame = (int32_t)g->frame;
    t->eager = 0;
    g->unit_scale[stage][0] = t->tc_scale[0], g->unit_scale[stage][1] = t->tc_scale[1];
    return 1;
}

int bind_for_draw(void)
{
    int flags = 0;
    for (int u = 0; u < 2; u++) {
        if (!ON(CAP_TEX2D0 + u))
            continue;
        gltex *t = tex_get(g->unit_tex[u], 0);
        if (!t || !(t->has & 1))
            continue;
        if (t->pidx[0])
            pal_apply(t);
        if (t->dirty || !t->has_desc) {
            if (!upload(t))
                continue;
            flush_draw();
            cmd_bind_texture(u, t);
            g->st.tex_binds++;
            g->bound_serial[u] = t->serial;
        } else if (g->bound_serial[u] != t->serial) {
            flush_draw();
            cmd_bind_texture(u, t);
            g->st.tex_binds++;
            g->bound_serial[u] = t->serial;
        }
        t->used_in_frame = (int32_t)g->frame;
        t->eager = 0;
        g->unit_scale[u][0] = t->tc_scale[0], g->unit_scale[u][1] = t->tc_scale[1];
        flags |= u == 0 ? DRAW_TEX0 : DRAW_TEX1;
    }
    return flags;
}
