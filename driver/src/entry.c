/* entry.c - The GL calls of the driver thread written by hand (doc/DRIVER_THREAD.md): those
 * src/gl_entry.c cannot record with a fixed size, those that return something, those whose state
 * the game's side keeps. Without the thread each calls the driver (pndi_) at once.
 *
 * With the thread the game's side keeps what the driver's take_extent, its vertex arrays and its
 * unpack state are when a call is recorded: the arrays and the unpack state as the driver sets
 * them (gl_draw.c set_pointer, gl_state.c glPixelStorei and the client attribute stack), the
 * extent until the call that takes it. A draw then copies exactly what the driver may read of the
 * game's memory: of each enabled array the bytes of the elements the draw spans, clipped to the
 * array's length; its indices; pixels by pixels_span. The driver thread points its arrays at the
 * copies (shifted so that element i stays at i * stride: the driver's bounds checks against the
 * array's length come out the same) and calls the driver. Queries and new names still wait for
 * the driver thread (pnd_thread_sync) and ask the driver. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gl_int.h"
#include "thread.h"

#if defined(__ARM_NEON) && defined(__arm__)
#include <arm_neon.h>
#endif

enum {
    ID_DRAW = ID_HAND, ID_PIXEL_STORE, ID_TEX_IMAGE, ID_TEX_SUB_IMAGE, ID_TEX_STAGED, ID_COMPRESSED, ID_CALL_LISTS,
    ID_DELETE_TEXTURES, ID_PRIORITIZE, ID_POINT_PARAMETERFV, ID_PUSH_CLIENT, ID_POP_CLIENT, ID_GEN_TEXTURES,
    ID_DRAW_SHORT, ID_COLOR_TABLE, ID_COLOR_SUB_TABLE, ID_FINISH,
};

/* The texture names in use, on the game's side: glGenTextures gives a name out without waiting
 * for the driver thread. It waited until the thread had worked off everything queued, the frames
 * held back for the vertical sync among them: a game that makes a texture while it plays (Duke
 * Nukem 3D: every picture of an enemy at its first sight) stood for one to four refreshes each
 * time, with every frame still shown once and in order. The names are the driver's own
 * (gl_tex.c, glGenTextures: the lowest free one from the last given on), from a set of the names
 * made by glGenTextures and glBindTexture and not deleted since; a name at or above NAME_LIMIT
 * bound by the game ends that, and glGenTextures waits again. */
#define NAME_LIMIT (1u << 20)
static uint8_t name_bits[NAME_LIMIT / 8];
static GLuint name_next = 1;
static int name_big;

void entry_name_bound(GLuint id)
{
    if (id >= NAME_LIMIT)
        name_big = 1;
    else
        name_bits[id >> 3] |= (uint8_t)(1u << (id & 7));
}

#define AL8(n) (((n) + 7) & ~(size_t)7)
static const uint8_t no_data[16];       /* a pointer that is not NULL, for an array nothing is read of */
#define CLIENT_MAX 16                   /* the driver's ATTRIB_MAX */

/* ------------------------------------------------------- the game's side's state */

static size_t ext_next = SIZE_MAX;      /* g->extent */
#define NARR 8
static array_ptr ga[NARR];              /* g->arr_vertex, arr_normal, arr_color, arr_tex[0], arr_tex[1], arr_fog, arr_key, arr_psize */
static int ga_changed = 1;              /* an array is another than at the last draw recorded whole (record_draw) */
static int ga_drawn_ok;                 /* the driver's side has the arrays of that draw */
static int ga_unit;                     /* g->client_unit */

/* A short draw record's plan (record_draw): which bytes of the game's memory it copies, where in
 * the record each lands, and the arrays' offsets it writes. It follows from the arrays and the
 * draw's first and last element alone, and holds for the next draws with the same ones while the
 * arrays stay as they are (ga_ver). Descent 3 draws polygon after polygon of 3 to 10 vertices from
 * its arrays, 0 to n - 1 each time: working the plan out was three quarters of record_draw's time,
 * 6 % of the game's thread. NPLAN plans, by the first and last element. */
typedef struct {
    unsigned ver;                       /* ga_ver it was made for, 0 none */
    long lo, hi;
    int ng;
    uint32_t need;                      /* q_alloc's size */
    const uint8_t *g0[NARR];            /* the groups' bytes in the game's memory */
    uint32_t len[NARR], go[NARR];       /* their length and their place in the record */
    int32_t a[NARR][2];                 /* rdraw_short's a[] */
} dplan;
#define NPLAN 16
static dplan plans[NPLAN];
static unsigned ga_ver = 1;

/* the arrays have changed: the next draw is recorded whole, and no plan holds */
static void ga_touch(void)
{
    ga_changed = 1;
    if (++ga_ver == 0)
        memset(plans, 0, sizeof plans), ga_ver = 1;
}
static int unpack_alignment, unpack_row_length, pack_alignment;

typedef struct {
    GLbitfield mask;
    int unpack_alignment, unpack_row_length, pack_alignment;
    array_ptr a[NARR];
    int unit;
} gclient;

static gclient gstack[CLIENT_MAX];
static int gn;

void thread_extent(size_t bytes)
{
    ext_next = bytes;
}

static size_t take_ext(void)
{
    size_t e = ext_next;
    ext_next = SIZE_MAX;
    return e;
}

static array_ptr *const *dst_arrays(void)
{
    static array_ptr *d[NARR];
    d[0] = &g->arr_vertex, d[1] = &g->arr_normal, d[2] = &g->arr_color, d[3] = &g->arr_tex[0], d[4] = &g->arr_tex[1];
    d[5] = &g->arr_fog, d[6] = &g->arr_key, d[7] = &g->arr_psize;
    return d;
}

/* the extent, and the arrays and their unit, where they are kept: with the driver thread here,
 * without it in the driver */
static void set_ext(size_t bytes)
{
    if (pnd_threaded)
        ext_next = bytes;
    else
        g->extent = bytes;
}

size_t entry_take_extent(void)
{
    return pnd_threaded ? take_ext() : take_extent();
}

static array_ptr *cur_array(int k)
{
    return pnd_threaded ? &ga[k] : dst_arrays()[k];
}

static int cur_unit(void)
{
    return pnd_threaded ? ga_unit : g->client_unit;
}

/* ------------------------------------------------------- buffer objects under the arrays
 *
 * An array set while a buffer object is bound to GL_ARRAY_BUFFER reads from that buffer: its
 * pointer is an offset into the buffer's data store (buffer.c), and the store can move or change
 * its size at any glBufferData. So the buffer's name and the offset are kept here for each array,
 * and before every draw each such array is pointed at the store as it is then, the store's rest as
 * its length. The indices of a draw with a buffer bound to GL_ELEMENT_ARRAY_BUFFER likewise. The
 * driver never hears of buffer objects: it gets the calls and the bytes it would get from a
 * program that kept the same data in its own memory. With the driver thread and without. */
typedef struct { GLuint buf; size_t off; } abind;
static abind gb[NARR];
static int gb_any;                      /* an array reads from a buffer object */

static void gb_count(void)
{
    gb_any = 0;
    for (int k = 0; k < NARR; k++)
        gb_any |= gb[k].buf != 0;
}

static struct {
    GLbitfield mask;
    abind b[NARR];
    GLuint array, element;
} bstack[CLIENT_MAX];                   /* glPushClientAttrib's: the driver's stack has the pointers */
static int bn;

/* a buffer's bytes from an offset on, NULL when there are none */
static const uint8_t *buffer_at(GLuint id, size_t off, size_t *rest)
{
    size_t size;
    const uint8_t *st = buffer_store(id, &size);
    *rest = st && off < size ? size - off : 0;
    return *rest ? st + off : NULL;
}

/* gl*Pointer's pointer as the driver is to see it; for a buffer's the extent with it */
static const GLvoid *array_bind(int k, const GLvoid *ptr)
{
    gb[k].buf = buffer_bound(GL_ARRAY_BUFFER);
    gb[k].off = (size_t)(uintptr_t)ptr;
    gb_count();
    if (!gb[k].buf)
        return ptr;
    size_t rest;
    const uint8_t *p = buffer_at(gb[k].buf, gb[k].off, &rest);
    set_ext(rest);
    return p ? p : no_data;
}

/* before a draw: the arrays that read from buffers, at the stores as they are now */
static void arrays_resolve(void)
{
    if (!gb_any)
        return;
    for (int k = 0; k < NARR; k++) {
        if (!gb[k].buf)
            continue;
        size_t rest;
        const uint8_t *p = buffer_at(gb[k].buf, gb[k].off, &rest);
        array_ptr *a = cur_array(k);
        if (!p)
            p = no_data;
        if (a->data != p || a->len != rest) {
            a->data = p, a->len = rest;
            ga_touch();
        }
    }
}

/* glDeleteBuffers: an array that read from the buffer has nothing to read */
void entry_buffer_gone(GLuint id)
{
    for (int k = 0; k < NARR; k++) {
        if (gb[k].buf != id)
            continue;
        array_ptr *a = cur_array(k);
        gb[k].buf = 0;
        a->data = no_data, a->len = 0;
        ga_touch();
    }
    gb_count();
}

static void bstack_push(GLbitfield mask)
{
    if (bn == CLIENT_MAX)
        return;                         /* as the driver's stack: a push too many is dropped */
    bstack[bn].mask = mask;
    memcpy(bstack[bn].b, gb, sizeof gb);
    bstack[bn].array = buffer_bound(GL_ARRAY_BUFFER), bstack[bn].element = buffer_bound(GL_ELEMENT_ARRAY_BUFFER);
    bn++;
}

static void bstack_pop(void)
{
    if (!bn)
        return;
    bn--;
    if (!(bstack[bn].mask & GL_CLIENT_VERTEX_ARRAY_BIT))
        return;
    memcpy(gb, bstack[bn].b, sizeof gb);
    gb_count();
    buffer_bind(GL_ARRAY_BUFFER, bstack[bn].array);
    buffer_bind(GL_ELEMENT_ARRAY_BUFFER, bstack[bn].element);
}

/* glGet's buffer bindings: the targets' (buffer.c) and each array's */
static int binding_query(GLenum pname, double *v)
{
    switch (pname) {
    case GL_VERTEX_ARRAY_BUFFER_BINDING: v[0] = gb[0].buf; return 1;
    case GL_NORMAL_ARRAY_BUFFER_BINDING: v[0] = gb[1].buf; return 1;
    case GL_COLOR_ARRAY_BUFFER_BINDING: v[0] = gb[2].buf; return 1;
    case GL_TEXTURE_COORD_ARRAY_BUFFER_BINDING: v[0] = gb[3 + cur_unit()].buf; return 1;
    case GL_FOG_COORDINATE_ARRAY_BUFFER_BINDING: v[0] = gb[5].buf; return 1;
    case GL_POINT_SIZE_ARRAY_BUFFER_BINDING_OES: v[0] = gb[7].buf; return 1;
    /* (the size array's type and stride from here: the driver keeps no array's for glGet) */
    case GL_POINT_SIZE_ARRAY_TYPE_OES: v[0] = cur_array(7)->type; return 1;
    case GL_POINT_SIZE_ARRAY_STRIDE_OES: v[0] = cur_array(7)->stride; return 1;
    case GL_INDEX_ARRAY_BUFFER_BINDING: case GL_EDGE_FLAG_ARRAY_BUFFER_BINDING:
    case GL_SECONDARY_COLOR_ARRAY_BUFFER_BINDING: case GL_WEIGHT_ARRAY_BUFFER_BINDING:
        v[0] = 0;
        return 1;
    }
    return buffer_query(pname, v);
}

/* the driver thread is not running: the game's side starts from the driver's state */
void entry_thread_start(void)
{
    array_ptr *const *d = dst_arrays();
    for (int k = 0; k < NARR; k++)
        ga[k] = *d[k];
    ga_touch();
    ga_unit = g->client_unit;
    ga_drawn_ok = 0;
    unpack_alignment = g->unpack_alignment, unpack_row_length = g->unpack_row_length;
    pack_alignment = g->pack_alignment;
    ext_next = g->extent;
    gn = 0;
    memset(name_bits, 0, sizeof name_bits);
    name_big = 0;
    name_next = tex_names_snapshot(name_bits, NAME_LIMIT, &name_big);
    shadow_start();
}

/* the driver thread has gone: the driver takes the game's side's state back (its arrays point at
 * copies that are gone) */
void entry_thread_stop(void)
{
    array_ptr *const *d = dst_arrays();
    for (int k = 0; k < NARR; k++)
        *d[k] = ga[k];
    g->client_unit = ga_unit;
    g->extent = ext_next;
    tex_names_next(name_next);
}

/* ------------------------------------------------------- vertex arrays */

static void set_ptr(array_ptr *a, GLint size, GLenum type, GLsizei stride, const GLvoid *ptr)
{
    size_t ext = take_ext(), len = ptr ? ext : 0;
    /* the same array again (Descent 3 sets its three before every polygon): the draw's record need
     * not carry the arrays (record_draw) */
    if (a->size != size || a->type != type || a->stride != stride || a->data != (const uint8_t *)ptr || a->len != len)
        ga_touch();
    a->size = size, a->type = type, a->stride = stride;
    a->data = ptr;
    a->len = len;
}

void entry_glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr)
{
    ptr = array_bind(0, ptr);
    if (!pnd_threaded) {
        pndi_glVertexPointer(size, type, stride, ptr);
        return;
    }
    set_ptr(&ga[0], size, type, stride, ptr);
}

void entry_glNormalPointer(GLenum type, GLsizei stride, const GLvoid *ptr)
{
    ptr = array_bind(1, ptr);
    if (!pnd_threaded) {
        pndi_glNormalPointer(type, stride, ptr);
        return;
    }
    set_ptr(&ga[1], 3, type, stride, ptr);
}

void entry_glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr)
{
    ptr = array_bind(2, ptr);
    if (!pnd_threaded) {
        pndi_glColorPointer(size, type, stride, ptr);
        return;
    }
    set_ptr(&ga[2], size, type, stride, ptr);
}

void entry_glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr)
{
    ptr = array_bind(3 + cur_unit(), ptr);
    if (!pnd_threaded) {
        pndi_glTexCoordPointer(size, type, stride, ptr);
        return;
    }
    set_ptr(&ga[3 + ga_unit], size, type, stride, ptr);
}

void entry_glFogCoordPointer(GLenum type, GLsizei stride, const GLvoid *ptr)
{
    ptr = array_bind(5, ptr);
    if (!pnd_threaded) {
        pndi_glFogCoordPointer(type, stride, ptr);
        return;
    }
    set_ptr(&ga[5], 1, type, stride, ptr);
}

void entry_glOrderKeyPointerPND(GLenum type, GLsizei stride, const GLvoid *ptr)
{
    ptr = array_bind(6, ptr);
    if (!pnd_threaded) {
        pndi_glOrderKeyPointerPND(type, stride, ptr);
        return;
    }
    if (type != GL_FLOAT) {             /* as the driver's: binary32 keys alone */
        take_ext();
        return;
    }
    set_ptr(&ga[6], 1, type, stride, ptr);
}

void entry_glPointSizePointerOES(GLenum type, GLsizei stride, const GLvoid *ptr)
{
    ptr = array_bind(7, ptr);
    if (!pnd_threaded) {
        pndi_glPointSizePointerOES(type, stride, ptr);
        return;
    }
    if (type != GL_FLOAT) {             /* as the driver's: binary32 sizes alone */
        take_ext();
        return;
    }
    set_ptr(&ga[7], 1, type, stride, ptr);
}

static void client_state(GLenum cap, int on)
{
    array_ptr *a = cap == GL_VERTEX_ARRAY ? &ga[0] : cap == GL_NORMAL_ARRAY ? &ga[1]
                 : cap == GL_COLOR_ARRAY ? &ga[2] : cap == GL_TEXTURE_COORD_ARRAY ? &ga[3 + ga_unit]
                 : cap == GL_FOG_COORDINATE_ARRAY ? &ga[5] : cap == GL_ORDER_KEY_ARRAY_PND ? &ga[6]
                 : cap == GL_POINT_SIZE_ARRAY_OES ? &ga[7] : NULL;
    if (a && a->enabled != on)
        a->enabled = on, ga_touch();
}

void entry_glEnableClientState(GLenum cap)
{
    if (!pnd_threaded) {
        pndi_glEnableClientState(cap);
        return;
    }
    client_state(cap, 1);
}

void entry_glDisableClientState(GLenum cap)
{
    if (!pnd_threaded) {
        pndi_glDisableClientState(cap);
        return;
    }
    client_state(cap, 0);
}

void entry_glClientActiveTexture(GLenum unit)
{
    if (!pnd_threaded) {
        pndi_glClientActiveTexture(unit);
        return;
    }
    ga_unit = (int)(unit - GL_TEXTURE0) & 1;
}

void entry_glClientActiveTextureARB(GLenum unit)
{
    entry_glClientActiveTexture(unit);
}

void entry_glPushClientAttrib(GLbitfield mask)
{
    bstack_push(mask);
    if (!pnd_threaded) {
        pndi_glPushClientAttrib(mask);
        return;
    }
    if (gn < CLIENT_MAX) {
        gclient *c = &gstack[gn++];
        c->mask = mask;
        c->unpack_alignment = unpack_alignment, c->unpack_row_length = unpack_row_length;
        c->pack_alignment = pack_alignment;
        memcpy(c->a, ga, sizeof ga);
        c->unit = ga_unit;
    }
    ga_drawn_ok = 0;                    /* the driver's side's arrays go through its own stack */
    GLbitfield *r = q_alloc(ID_PUSH_CLIENT, sizeof mask);
    *r = mask;
    q_commit();
}

void entry_glPopClientAttrib(void)
{
    bstack_pop();
    if (!pnd_threaded) {
        pndi_glPopClientAttrib();
        return;
    }
    if (gn) {
        gclient *c = &gstack[--gn];
        if (c->mask & GL_CLIENT_PIXEL_STORE_BIT)
            unpack_alignment = c->unpack_alignment, unpack_row_length = c->unpack_row_length,
            pack_alignment = c->pack_alignment;
        if (c->mask & GL_CLIENT_VERTEX_ARRAY_BIT) {
            memcpy(ga, c->a, sizeof ga);
            ga_unit = c->unit;
            ga_touch();
        }
    }
    ga_drawn_ok = 0;
    q_alloc(ID_POP_CLIENT, 0);
    q_commit();
}

void entry_glLockArraysEXT(GLint first, GLsizei count)
{
    if (!pnd_threaded)
        pndi_glLockArraysEXT(first, count);
}

void entry_glUnlockArraysEXT(void)
{
    if (!pnd_threaded)
        pndi_glUnlockArraysEXT();
}

/* the draws: the driver's call, its arrays' state and the copies */
enum { K_ARRAYS, K_ELEMENTS, K_ARRAY_ELEMENT };

typedef struct {
    array_ptr a;                        /* the game's side's; its data is replaced by the copy's */
    int64_t off;                        /* the copy: its offset in the record, -1 for none */
    int64_t base;                       /* the copy holds the array's bytes from base on */
} rarr;

typedef struct {
    uint32_t kind;
    GLenum mode, itype;
    GLint first;                        /* glDrawArrays' first, glArrayElement's index */
    GLsizei count;
    int has_indices;
    size_t iext;                        /* the indices' extent */
    int64_t ioff;                       /* the indices' copy, -1 for none */
    rarr a[NARR];
} rdraw;

/* A glDrawArrays whose arrays are the ones of the draw recorded before (their pointers, formats,
 * strides): only the draw and where each array's copy lies. The driver's side keeps the arrays
 * as the last whole record set them. Descent 3 draws polygon after polygon from one array, 300
 * and more a frame: 64 bytes of record for 280, and the arrays' descriptions neither written nor
 * read. PND_SAME=0 records every draw whole. */
typedef struct {
    GLenum mode;
    GLint first;
    GLsizei count;
    int32_t pad;
    struct { int32_t off, base; } a[NARR];        /* each array's copy: its offset in the record (-1 none), its first byte */
} rdraw_short;

_Static_assert(sizeof ((dplan *)0)->a == sizeof ((rdraw_short *)0)->a, "a plan's offsets are a short record's");

static int type_bytes(GLenum t)
{
    switch (t) {
    case GL_UNSIGNED_BYTE: case GL_BYTE: return 1;
    case GL_UNSIGNED_SHORT: case GL_SHORT: return 2;
    case GL_UNSIGNED_INT: case GL_INT: case GL_FLOAT: return 4;
    case GL_DOUBLE: return 8;
    }
    return 0;
}

/* of array a the bytes of elements lo..hi, clipped to its length: [*b0, *b1) */
static void span(const array_ptr *a, long lo, long hi, size_t *b0, size_t *b1)
{
    *b0 = *b1 = 0;
    if (!a->enabled || !a->data || lo < 0 || hi < lo)
        return;
    /* (a color array of GL_BGRA: four bytes, SPEC 4.7) */
    size_t es = (size_t)(a->size == GL_BGRA ? 4 : a->size) * (size_t)type_bytes(a->type);
    size_t st = a->stride ? (size_t)a->stride : es;
    size_t s0 = (size_t)lo * st, s1 = (size_t)hi * st + es;
    if (a->len != SIZE_MAX && s1 > a->len)
        s1 = a->len;
    if (s1 > s0)
        *b0 = s0, *b1 = s1;
}

/* The arrays' bytes a draw may read are copied into its record. Arrays that lie in one another's
 * bytes (interleaved: OpenLara's position, normal, color and texture coordinates share a structure
 * of 32 bytes) are copied once, together, each at the place it has in the game's memory: copied
 * array by array, the same bytes went through the queue four times a draw, 1.2 MB a frame, and
 * the driver thread read each array from a copy of its own, every one a cache miss. A copy keeps
 * its bytes' alignment (the driver's loads of whole floats). */
#define NEAR 64                         /* bytes between two arrays' ranges that are copied along */
static void record_draw(uint32_t kind, GLenum mode, GLint first, GLsizei count, GLenum itype,
                        const void *indices, size_t ibytes, size_t iext, long lo, long hi)
{
    static int short_on = -1;
    if (short_on < 0)
        short_on = !(getenv("PND_SAME") && getenv("PND_SAME")[0] == '0');
    int brief = short_on && ga_drawn_ok && !ga_changed && kind == K_ARRAYS;
    dplan *pl = NULL;
    if (brief) {                        /* the arrays and the elements of a draw before: its plan */
        pl = &plans[(unsigned long)(lo * 7 + hi) & (NPLAN - 1)];
        if (pl->ver == ga_ver && pl->lo == lo && pl->hi == hi) {
            uint8_t *p = q_alloc(ID_DRAW_SHORT, pl->need);
            rdraw_short *rs = (rdraw_short *)p;
            rs->mode = mode, rs->first = first, rs->count = count, rs->pad = 0;
            for (int i = 0; i < pl->ng; i++)
                memcpy(p + pl->go[i], pl->g0[i], pl->len[i]);
            memcpy(rs->a, pl->a, sizeof rs->a);
            q_commit();
            return;
        }
    }
    size_t hdr = brief ? sizeof(rdraw_short) : sizeof(rdraw);
    size_t b0[NARR], b1[NARR], need = hdr + AL8(ibytes);
    const uint8_t *g0[NARR], *g1[NARR];       /* the groups: the bytes [g0, g1) of the game's memory */
    int grp[NARR], ng = 0;
    for (int k = 0; k < NARR; k++) {
        span(&ga[k], lo, hi, &b0[k], &b1[k]);
        grp[k] = -1;
    }
    for (int k = 0; k < NARR; k++) {
        if (b1[k] <= b0[k] || grp[k] >= 0)
            continue;
        const uint8_t *s = ga[k].data + b0[k], *e = ga[k].data + b1[k];
        grp[k] = ng;
        for (int again = 1; again;) {
            again = 0;
            for (int j = k + 1; j < NARR; j++) {
                if (b1[j] <= b0[j] || grp[j] >= 0)
                    continue;
                const uint8_t *sj = ga[j].data + b0[j], *ej = ga[j].data + b1[j];
                if ((uintptr_t)sj <= (uintptr_t)e + NEAR && (uintptr_t)s <= (uintptr_t)ej + NEAR) {
                    s = (uintptr_t)sj < (uintptr_t)s ? sj : s, e = (uintptr_t)ej > (uintptr_t)e ? ej : e;
                    grp[j] = ng, again = 1;
                }
            }
        }
        g0[ng] = s, g1[ng] = e;
        need += AL8((size_t)(e - s)) + 8;
        ng++;
    }
    for (int k = 0; k < NARR && brief; k++)
        if (b0[k] > INT32_MAX)
            brief = 0, need += sizeof(rdraw) - hdr, hdr = sizeof(rdraw);
    uint8_t *p = q_alloc(brief ? ID_DRAW_SHORT : ID_DRAW, need);
    rdraw *r = (rdraw *)p;
    rdraw_short *rs = (rdraw_short *)p;
    size_t o = hdr, go[NARR];
    if (brief)
        rs->mode = mode, rs->first = first, rs->count = count, rs->pad = 0;
    else {
        r->kind = kind, r->mode = mode, r->itype = itype, r->first = first, r->count = count;
        r->has_indices = indices != NULL, r->iext = iext, r->ioff = -1;
    }
    if (ibytes) {
        memcpy(p + o, indices, ibytes);
        r->ioff = (int64_t)o;
        o += AL8(ibytes);
    }
    for (int i = 0; i < ng; i++) {
        o += ((uintptr_t)g0[i] - (uintptr_t)(p + o)) & 7;
        memcpy(p + o, g0[i], (size_t)(g1[i] - g0[i]));
        go[i] = o;
        o = AL8(o + (size_t)(g1[i] - g0[i]));
    }
    for (int k = 0; k < NARR; k++) {
        int64_t off = -1, base = 0;
        if (grp[k] >= 0) {
            off = (int64_t)(go[grp[k]] + (size_t)(ga[k].data + b0[k] - g0[grp[k]]));
            base = (int64_t)b0[k];
        }
        if (brief)
            rs->a[k].off = (int32_t)off, rs->a[k].base = (int32_t)base;
        else
            r->a[k].a = ga[k], r->a[k].off = off, r->a[k].base = base;
    }
    if (!brief)
        ga_drawn_ok = 1, ga_changed = 0;
    else if (need <= UINT32_MAX) {      /* the plan for the next such draws (q_alloc's records start at
                                         * multiples of 8: the copies' places hold for every record) */
        pl->ver = ga_ver, pl->lo = lo, pl->hi = hi, pl->ng = ng, pl->need = (uint32_t)need;
        for (int i = 0; i < ng; i++)
            pl->g0[i] = g0[i], pl->len[i] = (uint32_t)(g1[i] - g0[i]), pl->go[i] = (uint32_t)go[i];
        memcpy(pl->a, rs->a, sizeof pl->a);
    }
    q_commit();
}

void entry_glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    arrays_resolve();
    if (!pnd_threaded) {
        pndi_glDrawArrays(mode, first, count);
        return;
    }
    record_draw(K_ARRAYS, mode, first, count, 0, NULL, 0, SIZE_MAX, first, (long)first + count - 1);
}

/* the smallest and the largest of n indices of ts bytes, little-endian at any alignment; in NEON
 * four or eight at a time (one by one, this was nearly all of the driver's share of the game's
 * thread in Quake III and Elite Force, 4 % of it) */
void index_range(const uint8_t *ip, size_t n, int ts, uint32_t *lo, uint32_t *hi)
{
    uint32_t mn = UINT32_MAX, mx = 0;
    size_t k = 0;
#if defined(__ARM_NEON) && defined(__arm__)
    if (ts == 4 && n >= 4) {
        uint32x4_t vmn = vdupq_n_u32(UINT32_MAX), vmx = vdupq_n_u32(0);
        for (; k + 4 <= n; k += 4) {
            uint32x4_t v = vreinterpretq_u32_u8(vld1q_u8(ip + 4 * k));
            vmn = vminq_u32(vmn, v), vmx = vmaxq_u32(vmx, v);
        }
        uint32x2_t a = vpmin_u32(vget_low_u32(vmn), vget_high_u32(vmn));
        uint32x2_t b = vpmax_u32(vget_low_u32(vmx), vget_high_u32(vmx));
        mn = vget_lane_u32(vpmin_u32(a, a), 0), mx = vget_lane_u32(vpmax_u32(b, b), 0);
    } else if (ts == 2 && n >= 8) {
        uint16x8_t vmn = vdupq_n_u16(UINT16_MAX), vmx = vdupq_n_u16(0);
        for (; k + 8 <= n; k += 8) {
            uint16x8_t v = vreinterpretq_u16_u8(vld1q_u8(ip + 2 * k));
            vmn = vminq_u16(vmn, v), vmx = vmaxq_u16(vmx, v);
        }
        uint16x4_t a = vpmin_u16(vget_low_u16(vmn), vget_high_u16(vmn));
        uint16x4_t b = vpmax_u16(vget_low_u16(vmx), vget_high_u16(vmx));
        a = vpmin_u16(a, a), b = vpmax_u16(b, b);
        mn = vget_lane_u16(vpmin_u16(a, a), 0), mx = vget_lane_u16(vpmax_u16(b, b), 0);
    }
#endif
    for (; k < n; k++) {
        uint32_t i = ts == 1 ? ip[k] : ts == 2 ? le16(ip + 2 * k) : le32(ip + 4 * k);
        mn = i < mn ? i : mn;
        mx = i > mx ? i : mx;
    }
    *lo = mn, *hi = mx;
}

void entry_glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
    GLuint eb = buffer_bound(GL_ELEMENT_ARRAY_BUFFER);
    if (eb) {
        /* the indices are an offset into that buffer */
        size_t rest;
        indices = buffer_at(eb, (size_t)(uintptr_t)indices, &rest);
        if (!indices)
            return;
        set_ext(rest);
    }
    arrays_resolve();
    if (!pnd_threaded) {
        pndi_glDrawElements(mode, count, type, indices);
        return;
    }
    size_t ext = take_ext();
    int ts = type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : type == GL_UNSIGNED_INT ? 4 : 0;
    size_t n = count > 0 && ts && indices ? (size_t)count : 0;
    if (n && ext != SIZE_MAX && ext / ts < n)
        n = ext / ts;
    long lo = 0, hi = -1;
    if (n) {
        uint32_t mn, mx;
        index_range(indices, n, ts, &mn, &mx);
        lo = (long)mn, hi = (long)mx;
    }
    record_draw(K_ELEMENTS, mode, 0, count, type, indices, n * (size_t)ts, ext, lo, hi);
}

void entry_glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const GLvoid *indices)
{
    (void)start, (void)end;
    entry_glDrawElements(mode, count, type, indices);       /* the driver's does the same */
}

void entry_glArrayElement(GLint i)
{
    arrays_resolve();
    if (!pnd_threaded) {
        pndi_glArrayElement(i);
        return;
    }
    record_draw(K_ARRAY_ELEMENT, 0, i, 0, 0, NULL, 0, SIZE_MAX, i, i);
}

static void exec_draw_short(const uint8_t *p)
{
    const rdraw_short *r = (const rdraw_short *)p;
    array_ptr *const *d = dst_arrays();
    for (int k = 0; k < NARR; k++) {
        if (r->a[k].off >= 0)
            d[k]->data = p + r->a[k].off - r->a[k].base;
        else if (d[k]->data)
            d[k]->data = no_data;
    }
    pndi_glDrawArrays(r->mode, r->first, r->count);
}

static void exec_draw(const uint8_t *p)
{
    const rdraw *r = (const rdraw *)p;
    array_ptr *const *d = dst_arrays();
    for (int k = 0; k < NARR; k++) {
        *d[k] = r->a[k].a;
        if (r->a[k].off >= 0)
            d[k]->data = p + r->a[k].off - r->a[k].base;
        else if (d[k]->data)
            d[k]->data = no_data;
    }
    switch (r->kind) {
    case K_ARRAYS:
        pndi_glDrawArrays(r->mode, r->first, r->count);
        break;
    case K_ELEMENTS:
        g->extent = r->iext;
        pndi_glDrawElements(r->mode, r->count, r->itype, !r->has_indices ? NULL : r->ioff >= 0 ? p + r->ioff : no_data);
        break;
    case K_ARRAY_ELEMENT:
        pndi_glArrayElement(r->first);
        break;
    }
}

/* ------------------------------------------------------- pixels */

void entry_glPixelStorei(GLenum pname, GLint value)
{
    if (!pnd_threaded) {
        pndi_glPixelStorei(pname, value);
        return;
    }
    if (pname == GL_UNPACK_ALIGNMENT)
        unpack_alignment = value;
    else if (pname == GL_UNPACK_ROW_LENGTH)
        unpack_row_length = value;
    else if (pname == GL_PACK_ALIGNMENT)
        pack_alignment = value;
    GLint *r = q_alloc(ID_PIXEL_STORE, 2 * sizeof(GLint));
    r[0] = (GLint)pname, r[1] = value;
    q_commit();
}

typedef struct {
    GLenum target, format, type, internal;
    GLint level, xoff, yoff, border;
    GLsizei w, h, size;
    int has;                            /* the pointer was not NULL */
    size_t ext, n;                      /* the extent; the bytes copied after the header */
} rtex;

static void record_tex(uint32_t id, const rtex *t, const void *data)
{
    uint8_t *p = q_alloc(id, sizeof(rtex) + t->n);
    memcpy(p, t, sizeof *t);
    if (t->n)
        memcpy(p + sizeof(rtex), data, t->n);
    q_commit();
}

static const void *tex_data(const uint8_t *p)
{
    const rtex *t = (const rtex *)p;
    return !t->has ? NULL : t->n ? (const void *)(p + sizeof(rtex)) : (const void *)no_data;
}

void entry_glTexImage2D(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint border,
                        GLenum format, GLenum type, const GLvoid *pixels)
{
    if (!pnd_threaded) {
        pndi_glTexImage2D(target, level, internal, w, h, border, format, type, pixels);
        return;
    }
    rtex t = { target, format, type, (GLenum)internal, level, 0, 0, border, w, h, 0, pixels != NULL, take_ext(), 0 };
    if (pixels) {
        t.n = pixels_span(w, h, format, type, unpack_alignment, unpack_row_length);
        if (t.ext != SIZE_MAX && t.n > t.ext)
            t.n = t.ext;
    }
    record_tex(ID_TEX_IMAGE, &t, pixels);
}

void entry_glTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff, GLsizei w, GLsizei h,
                           GLenum format, GLenum type, const GLvoid *pixels)
{
    if (!pnd_threaded) {
        pndi_glTexSubImage2D(target, level, xoff, yoff, w, h, format, type, pixels);
        return;
    }
    rtex t = { target, format, type, 0, level, xoff, yoff, 0, w, h, 0, pixels != NULL, take_ext(), 0 };
    if (pixels) {
        t.n = pixels_span(w, h, format, type, unpack_alignment, unpack_row_length);
        if (t.ext != SIZE_MAX && t.n > t.ext)
            t.n = t.ext;
    }
    /* a whole level 0 in four bytes a texel, for a texture with a block offered for it: stored there
     * by this thread, and the block's address recorded instead of the picture (gl_tex.c) */
    if (pixels && !level && !xoff && !yoff && w > 0 && h > 0 && (format == GL_RGBA || format == GL_BGRA)
        && (type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_INT_8_8_8_8_REV)) {
        size_t row_px = unpack_row_length ? (size_t)unpack_row_length : (size_t)w;
        size_t al = unpack_alignment > 0 ? (size_t)unpack_alignment : 1;
        size_t row_bytes = (row_px * 4 + al - 1) / al * al;
        double name;
        uint32_t blk[2];
        if ((size_t)(h - 1) * row_bytes + (size_t)w * 4 <= t.n && shadow_query(GL_TEXTURE_BINDING_2D, &name) == 1
            && tex_stage_take((GLuint)name, w, h, pixels, row_bytes, format == GL_RGBA, blk)) {
            uint32_t *r = q_alloc(ID_TEX_STAGED, 4 * sizeof(uint32_t));
            r[0] = (uint32_t)w, r[1] = (uint32_t)h, r[2] = blk[0], r[3] = blk[1];
            q_commit();
            return;
        }
    }
    record_tex(ID_TEX_SUB_IMAGE, &t, pixels);
}

void entry_glCompressedTexImage2D(GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h,
                                  GLint border, GLsizei size, const GLvoid *data)
{
    if (!pnd_threaded) {
        pndi_glCompressedTexImage2D(target, level, internal, w, h, border, size, data);
        return;
    }
    rtex t = { target, 0, 0, internal, level, 0, 0, border, w, h, size, data != NULL, take_ext(), 0 };
    if (data)
        t.n = t.ext != SIZE_MAX ? t.ext : size > 0 ? (size_t)size : 0;
    record_tex(ID_COMPRESSED, &t, data);
}

/* palettes (EXT_paletted_texture): the entries copied as the texture uploads' pixels; the queries
 * wait for the driver thread */
void entry_glColorTableEXT(GLenum target, GLenum internal, GLsizei width, GLenum format, GLenum type,
                           const GLvoid *table)
{
    if (!pnd_threaded) {
        pndi_glColorTableEXT(target, internal, width, format, type, table);
        return;
    }
    rtex t = { target, format, type, internal, 0, 0, 0, 0, width, 1, 0, table != NULL, take_ext(), 0 };
    if (table) {
        t.n = pixels_span(width, 1, format, type, unpack_alignment, unpack_row_length);
        if (t.ext != SIZE_MAX && t.n > t.ext)
            t.n = t.ext;
    }
    record_tex(ID_COLOR_TABLE, &t, table);
}

void entry_glColorSubTableEXT(GLenum target, GLsizei start, GLsizei count, GLenum format, GLenum type,
                              const GLvoid *data)
{
    if (!pnd_threaded) {
        pndi_glColorSubTableEXT(target, start, count, format, type, data);
        return;
    }
    rtex t = { target, format, type, 0, 0, start, 0, 0, count, 1, 0, data != NULL, take_ext(), 0 };
    if (data) {
        t.n = pixels_span(count, 1, format, type, unpack_alignment, unpack_row_length);
        if (t.ext != SIZE_MAX && t.n > t.ext)
            t.n = t.ext;
    }
    record_tex(ID_COLOR_SUB_TABLE, &t, data);
}

void entry_glGetColorTableEXT(GLenum target, GLenum format, GLenum type, GLvoid *data)
{
    if (pnd_threaded)
        pnd_thread_sync();
    pndi_glGetColorTableEXT(target, format, type, data);
}

void entry_glGetColorTableParameterivEXT(GLenum target, GLenum pname, GLint *v)
{
    if (pnd_threaded)
        pnd_thread_sync();
    pndi_glGetColorTableParameterivEXT(target, pname, v);
}

void entry_glGetColorTableParameterfvEXT(GLenum target, GLenum pname, GLfloat *v)
{
    if (pnd_threaded)
        pnd_thread_sync();
    pndi_glGetColorTableParameterfvEXT(target, pname, v);
}

/* ------------------------------------------------------- lists of names, a point parameter */

void entry_glCallLists(GLsizei n, GLenum type, const GLvoid *lists)
{
    if (!pnd_threaded) {
        pndi_glCallLists(n, type, lists);
        return;
    }
    int ts = type == GL_FLOAT ? 4 : type_bytes(type);
    size_t bytes = n > 0 && lists && type != GL_DOUBLE ? (size_t)n * (size_t)ts : 0;
    /* the shadow runs the lists as the driver's glCallLists does */
    for (GLsizei i = 0; bytes && i < n; i++) {
        GLuint id;
        switch (type) {
        case GL_UNSIGNED_BYTE: id = ((const GLubyte *)lists)[i]; break;
        case GL_BYTE: id = (GLuint)((const GLbyte *)lists)[i]; break;
        case GL_UNSIGNED_SHORT: id = ((const GLushort *)lists)[i]; break;
        case GL_SHORT: id = (GLuint)((const GLshort *)lists)[i]; break;
        case GL_UNSIGNED_INT: id = ((const GLuint *)lists)[i]; break;
        case GL_INT: id = (GLuint)((const GLint *)lists)[i]; break;
        case GL_FLOAT: id = (GLuint)((const GLfloat *)lists)[i]; break;
        default: id = 0, i = n; continue;
        }
        shadow_call_offset(id);
    }
    struct { GLsizei n; GLenum type; int has; } *r = q_alloc(ID_CALL_LISTS, 16 + bytes);
    r->n = n, r->type = type, r->has = lists != NULL;
    if (bytes)
        memcpy((uint8_t *)r + 16, lists, bytes);
    q_commit();
}

void entry_glDeleteTextures(GLsizei n, const GLuint *ids)
{
    if (!pnd_threaded) {
        pndi_glDeleteTextures(n, ids);
        return;
    }
    size_t k = n > 0 && ids ? (size_t)n : 0;
    shadow_delete_textures((GLsizei)k, ids);
    for (size_t i = 0; i < k; i++)
        if (ids[i] < NAME_LIMIT)
            name_bits[ids[i] >> 3] &= (uint8_t)~(1u << (ids[i] & 7));
    GLsizei *r = q_alloc(ID_DELETE_TEXTURES, 8 + k * sizeof(GLuint));
    r[0] = (GLsizei)k;
    if (k)
        memcpy((uint8_t *)r + 8, ids, k * sizeof(GLuint));
    q_commit();
}

void entry_glPrioritizeTextures(GLsizei n, const GLuint *textures, const GLclampf *priorities)
{
    if (!pnd_threaded) {
        pndi_glPrioritizeTextures(n, textures, priorities);
        return;
    }
    size_t k = n > 0 && textures && priorities ? (size_t)n : 0;
    GLsizei *r = q_alloc(ID_PRIORITIZE, 8 + k * (sizeof(GLuint) + sizeof(GLclampf)));
    r[0] = (GLsizei)k;
    if (k) {
        memcpy((uint8_t *)r + 8, textures, k * sizeof(GLuint));
        memcpy((uint8_t *)r + 8 + k * sizeof(GLuint), priorities, k * sizeof(GLclampf));
    }
    q_commit();
}

void entry_glPointParameterfv(GLenum pname, const GLfloat *params)
{
    if (!pnd_threaded) {
        pndi_glPointParameterfv(pname, params);
        return;
    }
    /* the driver takes the extent (a trace's count of values) only for the distance attenuation */
    size_t ext = SIZE_MAX, k = 1;
    if (pname == GL_POINT_DISTANCE_ATTENUATION) {
        ext = take_ext();
        k = ext == SIZE_MAX ? 3 : ext / sizeof(GLfloat) < 3 ? ext / sizeof(GLfloat) : 3;
    }
    struct { GLenum pname; size_t ext; GLfloat v[3]; } *r = q_alloc(ID_POINT_PARAMETERFV, sizeof *r);
    r->pname = pname, r->ext = ext;
    memset(r->v, 0, sizeof r->v);
    memcpy(r->v, params, k * sizeof(GLfloat));
    q_commit();
}

/* ------------------------------------------------------- calls without a wait */

void entry_glFinish(void)
{
    if (!pnd_threaded) {
        pndi_glFinish();                /* the driver's returns at once too */
        return;
    }
    /* queued, so that an ordered set collected so far is drawn there (SPEC 4.6); the game's thread
     * goes on at once as before */
    q_alloc(ID_FINISH, 0);
    q_commit();
}

GLenum entry_glGetError(void)
{
    if (!pnd_threaded)
        return pndi_glGetError();
    return 0;                           /* the driver's is always GL_NO_ERROR */
}

void entry_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, GLvoid *pixels)
{
    /* the driver reads RGB, RGBA and BGRA bytes only (the color of the last frame); the rest, the
     * depth Serious Sam reads for its lens flares, returns at once */
    int rev = type == GL_UNSIGNED_INT_8_8_8_8_REV && (format == GL_RGBA || format == GL_BGRA);
    if (pnd_threaded && (type == GL_UNSIGNED_BYTE || rev) && (format == GL_RGB || format == GL_RGBA || format == GL_BGRA))
        pnd_thread_sync();
    else if (pnd_threaded)
        return;
    pndi_glReadPixels(x, y, w, h, format, type, pixels);
}

/* ------------------------------------------------------- the driver thread's side */

void entry_dispatch_hand(uint32_t id, const void *pv)
{
    const uint8_t *p = pv;
    switch (id) {
    case ID_DRAW:
        exec_draw(p);
        break;
    case ID_DRAW_SHORT:
        exec_draw_short(p);
        break;
    case ID_PIXEL_STORE:
        pndi_glPixelStorei((GLenum)((const GLint *)p)[0], ((const GLint *)p)[1]);
        break;
    case ID_TEX_IMAGE: {
        const rtex *t = (const rtex *)p;
        g->extent = t->ext;
        pndi_glTexImage2D(t->target, t->level, (GLint)t->internal, t->w, t->h, t->border, t->format, t->type, tex_data(p));
        break;
    }
    case ID_TEX_SUB_IMAGE: {
        const rtex *t = (const rtex *)p;
        g->extent = t->ext;
        pndi_glTexSubImage2D(t->target, t->level, t->xoff, t->yoff, t->w, t->h, t->format, t->type, tex_data(p));
        break;
    }
    case ID_TEX_STAGED: {
        const uint32_t *r = (const uint32_t *)p;
        tex_staged((GLsizei)r[0], (GLsizei)r[1], r[2], r[3]);
        break;
    }
    case ID_COMPRESSED: {
        const rtex *t = (const rtex *)p;
        g->extent = t->ext;
        pndi_glCompressedTexImage2D(t->target, t->level, t->internal, t->w, t->h, t->border, t->size, tex_data(p));
        break;
    }
    case ID_COLOR_TABLE: {
        const rtex *t = (const rtex *)p;
        g->extent = t->ext;
        pndi_glColorTableEXT(t->target, t->internal, t->w, t->format, t->type, tex_data(p));
        break;
    }
    case ID_COLOR_SUB_TABLE: {
        const rtex *t = (const rtex *)p;
        g->extent = t->ext;
        pndi_glColorSubTableEXT(t->target, t->xoff, t->w, t->format, t->type, tex_data(p));
        break;
    }
    case ID_CALL_LISTS: {
        const struct { GLsizei n; GLenum type; int has; } *r = (const void *)p;
        pndi_glCallLists(r->n, r->type, r->has ? (const void *)(p + 16) : NULL);
        break;
    }
    case ID_DELETE_TEXTURES: {
        GLsizei k = *(const GLsizei *)p;
        pndi_glDeleteTextures(k, (const GLuint *)(p + 8));
        break;
    }
    case ID_GEN_TEXTURES: {
        GLsizei k = *(const GLsizei *)p;
        pnd_gl_gen_textures_given(k, (const GLuint *)(p + 8));
        break;
    }
    case ID_PRIORITIZE: {
        GLsizei k = *(const GLsizei *)p;
        pndi_glPrioritizeTextures(k, (const GLuint *)(p + 8), (const GLclampf *)(p + 8 + (size_t)k * sizeof(GLuint)));
        break;
    }
    case ID_POINT_PARAMETERFV: {
        const struct { GLenum pname; size_t ext; GLfloat v[3]; } *r = (const void *)p;
        if (r->pname == GL_POINT_DISTANCE_ATTENUATION)
            g->extent = r->ext;
        pndi_glPointParameterfv(r->pname, r->v);
        break;
    }
    case ID_PUSH_CLIENT:
        pndi_glPushClientAttrib(*(const GLbitfield *)p);
        break;
    case ID_POP_CLIENT:
        pndi_glPopClientAttrib();
        break;
    case ID_FINISH:
        pndi_glFinish();
        break;
    }
}

/* ------------------------------------------------------- queries: from the shadow (shadow.c) what
 * it keeps, the rest and new names by a wait for the driver thread. PND_SHADOW_CHECK=1 asks the
 * driver too and prints where the shadow's answer differs (a check). */

static int shadow_check = -1;

static int checking(void)
{
    if (shadow_check < 0) {
        const char *e = getenv("PND_SHADOW_CHECK");
        shadow_check = e && e[0] == '1';
    }
    return shadow_check;
}

static void check_answer(const char *call, GLenum p, const void *shadow, const void *driver, size_t n)
{
    static unsigned reported;
    if (!memcmp(shadow, driver, n) || reported >= 50)
        return;
    reported++;
    fprintf(stderr, "pinedra: the shadow's %s(0x%04x) differs from the driver's:", call, p);
    for (size_t i = 0; i < n / 4; i++)
        fprintf(stderr, " %08x/%08x", ((const uint32_t *)shadow)[i], ((const uint32_t *)driver)[i]);
    fputc('\n', stderr);
}

/* the driver's answer beside the shadow's */
#define CHECK(call, p, type, v, n, drv) do { if (checking()) { type d_[16]; pnd_thread_sync(); drv; \
        check_answer(call, p, v, d_, (size_t)(n) * sizeof(type)); } } while (0)

void entry_glGetIntegerv(GLenum p, GLint *v)
{
    double d[16];
    if (binding_query(p, d)) {
        v[0] = (GLint)d[0];
        return;
    }
    /* a colour as integers is scaled by the driver: not from the shadow */
    int n = pnd_threaded && p != GL_CURRENT_COLOR ? shadow_query(p, d) : 0;
    if (n) {
        for (int i = 0; i < n; i++)
            v[i] = (GLint)d[i];
        CHECK("glGetIntegerv", p, GLint, v, n, pndi_glGetIntegerv(p, d_));
        return;
    }
    if (pnd_threaded)
        pnd_thread_sync();
    pndi_glGetIntegerv(p, v);
}

void entry_glGetFloatv(GLenum p, GLfloat *v)
{
    double d[16];
    if (binding_query(p, d)) {
        v[0] = (GLfloat)d[0];
        return;
    }
    int n = pnd_threaded ? shadow_query(p, d) : 0;
    if (n) {
        for (int i = 0; i < n; i++)
            v[i] = (GLfloat)d[i];
        CHECK("glGetFloatv", p, GLfloat, v, n, pndi_glGetFloatv(p, d_));
        return;
    }
    if (pnd_threaded)
        pnd_thread_sync();
    pndi_glGetFloatv(p, v);
}

void entry_glGetDoublev(GLenum p, GLdouble *v)
{
    double d[16];
    if (binding_query(p, d)) {
        v[0] = (GLdouble)d[0];
        return;
    }
    int n = pnd_threaded ? shadow_query(p, d) : 0;
    if (n) {
        for (int i = 0; i < n; i++)
            v[i] = d[i];
        CHECK("glGetDoublev", p, GLdouble, v, n, pndi_glGetDoublev(p, d_));
        return;
    }
    if (pnd_threaded)
        pnd_thread_sync();
    pndi_glGetDoublev(p, v);
}

void entry_glGetBooleanv(GLenum p, GLboolean *v)
{
    double d[16];
    if (binding_query(p, d)) {
        v[0] = d[0] != 0.0;
        return;
    }
    int n = pnd_threaded && p != GL_CURRENT_COLOR ? shadow_query(p, d) : 0;
    if (n) {
        for (int i = 0; i < n; i++)
            v[i] = d[i] != 0.0;
        CHECK("glGetBooleanv", p, GLboolean, v, n, pndi_glGetBooleanv(p, d_));
        return;
    }
    if (pnd_threaded)
        pnd_thread_sync();
    pndi_glGetBooleanv(p, v);
}

void entry_glGetLightfv(GLenum l, GLenum p, GLfloat *v)
{
    if (pnd_threaded && shadow_light_position(l, p, v)) {
        CHECK("glGetLightfv", p, GLfloat, v, 4, pndi_glGetLightfv(l, p, d_));
        return;
    }
    if (pnd_threaded)
        pnd_thread_sync();
    pndi_glGetLightfv(l, p, v);
}

void entry_glGetTexEnviv(GLenum t, GLenum p, GLint *v)
{
    GLenum mode;
    if (pnd_threaded && shadow_env_mode(p, &mode)) {
        v[0] = (GLint)mode;
        CHECK("glGetTexEnviv", p, GLint, v, 1, pndi_glGetTexEnviv(t, p, d_));
        return;
    }
    if (pnd_threaded)
        pnd_thread_sync();
    pndi_glGetTexEnviv(t, p, v);
}

void entry_glGetTexEnvfv(GLenum t, GLenum p, GLfloat *v)
{
    GLenum mode;
    if (pnd_threaded && shadow_env_mode(p, &mode)) {
        v[0] = (GLfloat)mode;
        CHECK("glGetTexEnvfv", p, GLfloat, v, 1, pndi_glGetTexEnvfv(t, p, d_));
        return;
    }
    if (pnd_threaded)
        pnd_thread_sync();
    pndi_glGetTexEnvfv(t, p, v);
}

#define SYNCED(call) do { if (pnd_threaded) pnd_thread_sync(); call; } while (0)

void entry_glBitmap(GLsizei w, GLsizei h, GLfloat xo, GLfloat yo, GLfloat xm, GLfloat ym, const GLubyte *b)
{ SYNCED(pndi_glBitmap(w, h, xo, yo, xm, ym, b)); }
void entry_glDrawPixels(GLsizei w, GLsizei h, GLenum f, GLenum t, const GLvoid *p) { SYNCED(pndi_glDrawPixels(w, h, f, t, p)); }
void entry_glGetPolygonStipple(GLubyte *m) { SYNCED(pndi_glGetPolygonStipple(m)); }
/* an array's pointer as the program gave it: for an array in a buffer object the offset */
void entry_glGetPointerv(GLenum pname, GLvoid **params)
{
    int k = pname == GL_VERTEX_ARRAY_POINTER ? 0 : pname == GL_NORMAL_ARRAY_POINTER ? 1 : pname == GL_COLOR_ARRAY_POINTER ? 2
          : pname == GL_TEXTURE_COORD_ARRAY_POINTER ? 3 + cur_unit() : pname == GL_FOG_COORDINATE_ARRAY_POINTER ? 5
          : pname == GL_POINT_SIZE_ARRAY_POINTER_OES ? 7 : -1;
    if (k < 0)
        *params = NULL;                 /* arrays and buffers the driver has none of */
    else
        *params = (GLvoid *)(gb[k].buf ? (uintptr_t)gb[k].off : (uintptr_t)cur_array(k)->data);
}
void entry_glGenFramebuffersEXT(GLsizei n, GLuint *ids) { SYNCED(pndi_glGenFramebuffersEXT(n, ids)); }
void entry_glDeleteFramebuffersEXT(GLsizei n, const GLuint *ids) { SYNCED(pndi_glDeleteFramebuffersEXT(n, ids)); }
void entry_glGenRenderbuffersEXT(GLsizei n, GLuint *ids) { SYNCED(pndi_glGenRenderbuffersEXT(n, ids)); }
void entry_glDeleteRenderbuffersEXT(GLsizei n, const GLuint *ids) { SYNCED(pndi_glDeleteRenderbuffersEXT(n, ids)); }
GLenum entry_glCheckFramebufferStatusEXT(GLenum target) { if (pnd_threaded) pnd_thread_sync(); return pndi_glCheckFramebufferStatusEXT(target); }
GLboolean entry_glIsRenderbufferEXT(GLuint rb) { if (pnd_threaded) pnd_thread_sync(); return pndi_glIsRenderbufferEXT(rb); }
GLboolean entry_glIsFramebufferEXT(GLuint fb) { if (pnd_threaded) pnd_thread_sync(); return pndi_glIsFramebufferEXT(fb); }
void entry_glGetRenderbufferParameterivEXT(GLenum target, GLenum pname, GLint *params)
{ SYNCED(pndi_glGetRenderbufferParameterivEXT(target, pname, params)); }
void entry_glGetFramebufferAttachmentParameterivEXT(GLenum target, GLenum attachment, GLenum pname, GLint *params)
{ SYNCED(pndi_glGetFramebufferAttachmentParameterivEXT(target, attachment, pname, params)); }
/* glInterleavedArrays: the arrays of one structure, enabled and set as OpenGL 1.1's table 2.5 has
 * them (texture coordinates, color, normal, position in this order; a color of four bytes takes
 * the place of one float). */
void entry_glInterleavedArrays(GLenum format, GLsizei stride, const GLvoid *pointer)
{
    static const struct { GLenum format; uint8_t st, sc, bytes, normal, sv; } formats[] = {
        { GL_V2F, 0, 0, 0, 0, 2 }, { GL_V3F, 0, 0, 0, 0, 3 }, { GL_C4UB_V2F, 0, 4, 1, 0, 2 },
        { GL_C4UB_V3F, 0, 4, 1, 0, 3 }, { GL_C3F_V3F, 0, 3, 0, 0, 3 }, { GL_N3F_V3F, 0, 0, 0, 1, 3 },
        { GL_C4F_N3F_V3F, 0, 4, 0, 1, 3 }, { GL_T2F_V3F, 2, 0, 0, 0, 3 }, { GL_T4F_V4F, 4, 0, 0, 0, 4 },
        { GL_T2F_C4UB_V3F, 2, 4, 1, 0, 3 }, { GL_T2F_C3F_V3F, 2, 3, 0, 0, 3 }, { GL_T2F_N3F_V3F, 2, 0, 0, 1, 3 },
        { GL_T2F_C4F_N3F_V3F, 2, 4, 0, 1, 3 }, { GL_T4F_C4F_N3F_V4F, 4, 4, 0, 1, 4 },
    };
    size_t ext = entry_take_extent();
    for (size_t i = 0; i < sizeof formats / sizeof formats[0]; i++) {
        if (formats[i].format != format)
            continue;
        size_t pc = 4u * formats[i].st, pn = pc + (formats[i].bytes ? 4u : 4u * formats[i].sc);
        size_t pv = pn + (formats[i].normal ? 12u : 0u), all = pv + 4u * formats[i].sv;
        GLsizei st = stride ? stride : (GLsizei)all;
        uintptr_t p = (uintptr_t)pointer;
#define REST(off) set_ext(ext == SIZE_MAX ? SIZE_MAX : ext > (off) ? ext - (off) : 0)
        if (formats[i].st) {
            entry_glEnableClientState(GL_TEXTURE_COORD_ARRAY);
            REST(0);
            entry_glTexCoordPointer(formats[i].st, GL_FLOAT, st, (const GLvoid *)p);
        } else
            entry_glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        if (formats[i].sc) {
            entry_glEnableClientState(GL_COLOR_ARRAY);
            REST(pc);
            entry_glColorPointer(formats[i].sc, formats[i].bytes ? GL_UNSIGNED_BYTE : GL_FLOAT, st, (const GLvoid *)(p + pc));
        } else
            entry_glDisableClientState(GL_COLOR_ARRAY);
        if (formats[i].normal) {
            entry_glEnableClientState(GL_NORMAL_ARRAY);
            REST(pn);
            entry_glNormalPointer(GL_FLOAT, st, (const GLvoid *)(p + pn));
        } else
            entry_glDisableClientState(GL_NORMAL_ARRAY);
        entry_glEnableClientState(GL_VERTEX_ARRAY);
        REST(pv);
        entry_glVertexPointer(formats[i].sv, GL_FLOAT, st, (const GLvoid *)(p + pv));
#undef REST
        return;
    }
}
GLuint entry_glGenLists(GLsizei n) { if (pnd_threaded) pnd_thread_sync(); return pndi_glGenLists(n); }
GLboolean entry_glIsList(GLuint list) { if (pnd_threaded) pnd_thread_sync(); return pndi_glIsList(list); }
const GLubyte *entry_glGetString(GLenum name) { if (pnd_threaded) pnd_thread_sync(); return pndi_glGetString(name); }
GLboolean entry_glIsEnabled(GLenum cap)
{
    if (pnd_threaded) {
        /* the arrays are the program's side's: the driver has those of the last draw */
        int k = cap == GL_VERTEX_ARRAY ? 0 : cap == GL_NORMAL_ARRAY ? 1 : cap == GL_COLOR_ARRAY ? 2
              : cap == GL_TEXTURE_COORD_ARRAY ? 3 + ga_unit : cap == GL_FOG_COORDINATE_ARRAY ? 5
              : cap == GL_ORDER_KEY_ARRAY_PND ? 6 : cap == GL_POINT_SIZE_ARRAY_OES ? 7 : -1;
        if (k >= 0)
            return ga[k].enabled ? GL_TRUE : GL_FALSE;
        /* the switches from the shadow (0.5.33) */
        int on = shadow_is_on(cap);
        if (on >= 0) {
            GLboolean r = on ? GL_TRUE : GL_FALSE;
            CHECK("glIsEnabled", cap, GLboolean, &r, 1, d_[0] = pndi_glIsEnabled(cap));
            return r;
        }
        pnd_thread_sync();
    }
    return pndi_glIsEnabled(cap);
}
GLboolean entry_glIsTexture(GLuint id) { if (pnd_threaded) pnd_thread_sync(); return pndi_glIsTexture(id); }
void entry_glGetTexGenfv(GLenum c, GLenum p, GLfloat *v) { SYNCED(pndi_glGetTexGenfv(c, p, v)); }
void entry_glGenTextures(GLsizei n, GLuint *ids)
{
    if (!pnd_threaded) {
        pndi_glGenTextures(n, ids);
        return;
    }
    if (n <= 0 || !ids)
        return;
    if (name_big || name_next + (GLuint)n >= NAME_LIMIT - 1024) {
        pnd_thread_sync();
        pndi_glGenTextures(n, ids);
        for (GLsizei i = 0; i < n; i++)
            entry_name_bound(ids[i]);
        return;
    }
    for (GLsizei i = 0; i < n; i++) {
        while (name_next < NAME_LIMIT - 1 && (name_bits[name_next >> 3] >> (name_next & 7) & 1))
            name_next++;
        ids[i] = name_next;
        entry_name_bound(name_next++);
    }
    GLsizei *r = q_alloc(ID_GEN_TEXTURES, 8 + (size_t)n * sizeof(GLuint));
    r[0] = n;
    memcpy((uint8_t *)r + 8, ids, (size_t)n * sizeof(GLuint));
    q_commit();
}
void entry_glGetLightiv(GLenum l, GLenum p, GLint *v) { SYNCED(pndi_glGetLightiv(l, p, v)); }
void entry_glGetMaterialfv(GLenum f, GLenum p, GLfloat *v) { SYNCED(pndi_glGetMaterialfv(f, p, v)); }
void entry_glGetClipPlane(GLenum pl, GLdouble *e) { SYNCED(pndi_glGetClipPlane(pl, e)); }
void entry_glGetTexLevelParameteriv(GLenum t, GLint l, GLenum p, GLint *v) { SYNCED(pndi_glGetTexLevelParameteriv(t, l, p, v)); }
void entry_glGetTexLevelParameterfv(GLenum t, GLint l, GLenum p, GLfloat *v) { SYNCED(pndi_glGetTexLevelParameterfv(t, l, p, v)); }
void entry_glGetTexImage(GLenum t, GLint l, GLenum f, GLenum ty, GLvoid *p) { SYNCED(pndi_glGetTexImage(t, l, f, ty, p)); }
void entry_glGetTexParameteriv(GLenum t, GLenum p, GLint *v) { SYNCED(pndi_glGetTexParameteriv(t, p, v)); }
void entry_glGetTexParameterfv(GLenum t, GLenum p, GLfloat *v) { SYNCED(pndi_glGetTexParameterfv(t, p, v)); }
