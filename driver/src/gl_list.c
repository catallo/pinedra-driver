/* gl_list.c - Display lists, as the driver model keeps them (model/pinedra/gl/driver.py): the
 * calls made between glNewList and glEndList are recorded, with their arguments, and replayed in
 * order by glCallList; GL_COMPILE_AND_EXECUTE carries them out while recording too.
 *
 * A function takes part when it starts with LISTED (gl_int.h): the vertex, color, normal and
 * texture coordinate calls (their variants go through these), matrices, the state setters, the
 * attribute stack and glCallList itself. The values are kept as doubles, which hold every GL
 * argument exactly; data behind a pointer (a matrix, a light's position) is copied. Client state
 * (arrays, pixel store) is never recorded, as GL defines it. */
#include <stdlib.h>
#include <string.h>

#include "gl_int.h"

typedef struct {
    int op, n;
    double a[LIST_VALUES];
} lcall;

/* the calls packed one after the other (gl_int.h, lpack) */
typedef struct {
    uint8_t *b;
    size_t len, cap;
    int defined;
    long begin_at;              /* where the last glBegin's record starts, -1 none */
} dlist;

static dlist *lists;
static size_t nlists;
static GLuint next_list = 1;

static dlist *list_get(GLuint id, int create)
{
    if (id >= nlists) {
        if (!create)
            return NULL;
        size_t n = nlists ? nlists : 64;
        while (n <= id)
            n *= 2;
        lists = realloc(lists, n * sizeof *lists);
        memset(lists + nlists, 0, (n - nlists) * sizeof *lists);
        nlists = n;
    }
    return &lists[id];
}

static void list_compact(dlist *l, size_t start);

int list_record(int op, const double *a, int n)
{
    dlist *l = list_get(g->list_compiling, 1);
    size_t at = l->len;
    int f32;
    if (n > LIST_VALUES)
        n = LIST_VALUES;
    size_t need = lpack_size(a, n, &f32);
    if (l->len + need > l->cap) {
        size_t cap = l->cap ? l->cap : 256;
        while (l->len + need > cap)
            cap *= 2;
        l->b = realloc(l->b, cap);
        l->cap = cap;
    }
    lpack(l->b + l->len, op, a, n, f32);
    l->len += need;
    if (op == L_BEGIN)
        l->begin_at = (long)at;
    else if (op == L_END && l->begin_at >= 0) {
        size_t b = (size_t)l->begin_at;
        l->begin_at = -1;
        list_compact(l, b);
    }
    return !g->list_execute;
}

/* A glBegin ... glEnd of vertices and their attributes alone (colors, normals, texture coordinates
 * of either unit, fog coordinates), every attribute it sets set before its first vertex: the same
 * vertices as an array record (gl_draw.c, list_arrays_values), then the records that set the
 * attributes to the values the calls left (0.5.25). Played back as immediate calls, a list's
 * primitives took about twice as long as from arrays (GLExcess's scene 3 compiles a 127 x 127
 * grid, and programs drawing gears, pipes, tori...). The values are the ones the calls would set:
 * a record of binary32 texture coordinates passes through binary32, as its playback does. The
 * exact path draws arrays and immediate vertices into the same packets (tools/listtest.sh, scene
 * i), so the model, which plays the calls back, gives the same; anything else in the span (a
 * material, a list called) leaves it as it is. */
enum { CK_COLOR, CK_NORMAL, CK_TEX0, CK_TEX1, CK_FOG, CK_N };
static void list_compact(dlist *l, size_t start)
{
    lcall c;
    size_t off = start;
    off += lunpack(l->b + off, &c.op, c.a, &c.n);
    if (c.op != L_BEGIN)
        return;
    GLenum mode = (GLenum)c.a[0];
    static const int comps[CK_N] = { 4, 3, 4, 4, 1 };
    double cur[CK_N][4] = { { 0 } };
    unsigned seen = 0, before_first = 0;
    size_t last_at[CK_N] = { 0 }, last_len[CK_N] = { 0 };
    long nv = 0, cap = 0;
    double *pos = NULL, *val[CK_N] = { NULL };
    int ok = 1;
    while (ok && off < l->len) {
        size_t at = off;
        off += lunpack(l->b + off, &c.op, c.a, &c.n);
        int k = -1;
        double v[4] = { 0, 0, 0, 1 };
        switch (c.op) {
        case L_END:
            break;
        case L_VERTEX:
            if (!nv)
                before_first = seen;
            if (nv == cap) {
                cap = cap ? 2 * cap : 64;
                pos = realloc(pos, (size_t)cap * 4 * sizeof *pos);
                for (int j = 0; j < CK_N; j++)
                    val[j] = realloc(val[j], (size_t)cap * 4 * sizeof *val[j]);
            }
            for (int j = 0; j < 4; j++)
                pos[nv * 4 + j] = c.a[j];
            for (int j = 0; j < CK_N; j++)
                memcpy(&val[j][nv * 4], cur[j], sizeof cur[j]);
            nv++;
            continue;
        case L_COLOR: k = CK_COLOR, memcpy(v, c.a, 4 * sizeof *v); break;
        case L_NORMAL: k = CK_NORMAL, memcpy(v, c.a, 3 * sizeof *v); break;
        case L_FOGCOORD: k = CK_FOG, v[0] = c.a[0]; break;
        case L_TEXCOORD2: k = CK_TEX0, v[0] = c.a[0], v[1] = c.a[1], v[2] = 0.0; break;
        case L_TEXCOORD3: k = CK_TEX0, v[0] = (float)c.a[0], v[1] = (float)c.a[1], v[2] = (float)c.a[2]; break;
        case L_TEXCOORD4:
            k = CK_TEX0, v[0] = (float)c.a[0], v[1] = (float)c.a[1], v[2] = (float)c.a[2], v[3] = (float)c.a[3];
            break;
        case L_MULTITEXCOORD:
            if (c.a[0] != GL_TEXTURE0 && c.a[0] != GL_TEXTURE1) {
                ok = 0;
                break;
            }
            k = c.a[0] == GL_TEXTURE0 ? CK_TEX0 : CK_TEX1;
            v[0] = (float)c.a[1], v[1] = (float)c.a[2];
            if (c.n >= 5)
                v[2] = (float)c.a[3], v[3] = (float)c.a[4];
            break;
        default:
            ok = 0;
            break;
        }
        if (c.op == L_END)
            break;
        if (k >= 0) {
            memcpy(cur[k], v, sizeof v);
            seen |= 1u << k;
            last_at[k] = at, last_len[k] = off - at;
        }
    }
    /* an attribute first set after a vertex leaves the vertices before it the current value of
     * the time the list runs: no array holds that */
    if (!ok || nv < 1 || (seen & ~before_first)) {
        free(pos);
        for (int j = 0; j < CK_N; j++)
            free(val[j]);
        return;
    }
    /* the records that leave the current values, kept aside, then the span replaced */
    size_t keep = 0;
    for (int j = 0; j < CK_N; j++)
        keep += last_len[j];
    uint8_t *tail = malloc(keep + 1);
    size_t t = 0;
    for (int j = 0; j < CK_N; j++)
        if (seen >> j & 1)
            memcpy(tail + t, l->b + last_at[j], last_len[j]), t += last_len[j];
    l->len = start;
    const double *vals[7] = { pos, NULL, NULL, NULL, NULL, NULL, NULL };
    int ac[7] = { 4, 3, 4, 4, 4, 1, 1 };
    /* list_arr's order: vertex, normal, color, texture coordinates 0 and 1, fog, keys (none: a key
     * set in the span leaves it as it is) */
    if (seen >> CK_NORMAL & 1)
        vals[1] = NULL;
    double *nrm = NULL, *fog = NULL;
    if (seen >> CK_NORMAL & 1) {
        nrm = malloc((size_t)nv * 3 * sizeof *nrm);
        for (long i = 0; i < nv; i++)
            for (int j = 0; j < 3; j++)
                nrm[i * 3 + j] = val[CK_NORMAL][i * 4 + j];
        vals[1] = nrm;
    }
    if (seen >> CK_COLOR & 1)
        vals[2] = val[CK_COLOR];
    if (seen >> CK_TEX0 & 1)
        vals[3] = val[CK_TEX0];
    if (seen >> CK_TEX1 & 1)
        vals[4] = val[CK_TEX1];
    if (seen >> CK_FOG & 1) {
        fog = malloc((size_t)nv * sizeof *fog);
        for (long i = 0; i < nv; i++)
            fog[i] = val[CK_FOG][i * 4];
        vals[5] = fog;
    }
    (void)comps;
    list_arrays_values(mode, nv, vals, ac);
    /* the attributes as the calls left them */
    if (l->len + t > l->cap) {
        size_t cap2 = l->cap ? l->cap : 256;
        while (l->len + t > cap2)
            cap2 *= 2;
        l->b = realloc(l->b, cap2);
        l->cap = cap2;
    }
    memcpy(l->b + l->len, tail, t);
    l->len += t;
    free(tail);
    free(pos), free(nrm), free(fog);
    for (int j = 0; j < CK_N; j++)
        free(val[j]);
}

int list_record_blob(int op, const void *data, size_t bytes)
{
    dlist *l = list_get(g->list_compiling, 1);
    size_t need = lpack_blob_size(bytes);
    if (l->len + need > l->cap) {
        size_t cap = l->cap ? l->cap : 256;
        while (l->len + need > cap)
            cap *= 2;
        l->b = realloc(l->b, cap);
        l->cap = cap;
    }
    lpack_blob(l->b + l->len, op, data, bytes);
    l->len += need;
    return !g->list_execute;
}

GLuint glGenLists(GLsizei n)
{
    GLuint base = next_list;
    next_list += (GLuint)n;
    return base;
}

void glNewList(GLuint id, GLenum mode)
{
    dlist *l = list_get(id, 1);
    l->len = 0;
    l->defined = 1;
    l->begin_at = -1;
    g->list_compiling = id;
    g->list_execute = mode == GL_COMPILE_AND_EXECUTE;
}

void glEndList(void)
{
    g->list_compiling = 0;
}

void glDeleteLists(GLuint id, GLsizei n)
{
    for (GLuint i = id; i < id + (GLuint)n; i++) {
        dlist *l = list_get(i, 0);
        if (l) {
            free(l->b);
            memset(l, 0, sizeof *l);
        }
    }
}

GLboolean glIsList(GLuint id)
{
    dlist *l = list_get(id, 0);
    return l && l->defined ? GL_TRUE : GL_FALSE;
}

static void replay(const lcall *c)
{
    const double *a = c->a;
    float f[LIST_VALUES];
    for (int i = 0; i < c->n; i++)
        f[i] = (float)a[i];
    GLenum e0 = (GLenum)a[0], e1 = (GLenum)a[1];
    switch (c->op) {
    case L_BEGIN: glBegin(e0); break;
    case L_END: glEnd(); break;
    case L_VERTEX: glVertex4d(a[0], a[1], a[2], a[3]); break;
    case L_COLOR: glColor4d(a[0], a[1], a[2], a[3]); break;
    case L_NORMAL: glNormal3d(a[0], a[1], a[2]); break;
    case L_TEXCOORD2: glTexCoord2d(a[0], a[1]); break;
    case L_TEXCOORD3: glTexCoord3f(f[0], f[1], f[2]); break;
    case L_TEXCOORD4: glTexCoord4f(f[0], f[1], f[2], f[3]); break;
    case L_MULTITEXCOORD:
        if (c->n >= 5)
            glMultiTexCoord4f(e0, f[1], f[2], f[3], f[4]);
        else
            glMultiTexCoord2f(e0, f[1], f[2]);
        break;
    case L_MATRIX_MODE: glMatrixMode(e0); break;
    case L_LOAD_IDENTITY: glLoadIdentity(); break;
    case L_LOAD_MATRIX: glLoadMatrixd(a); break;
    case L_MULT_MATRIX: glMultMatrixd(a); break;
    case L_PUSH_MATRIX: glPushMatrix(); break;
    case L_POP_MATRIX: glPopMatrix(); break;
    case L_TRANSLATE: glTranslated(a[0], a[1], a[2]); break;
    case L_SCALE: glScaled(a[0], a[1], a[2]); break;
    case L_ROTATE: glRotated(a[0], a[1], a[2], a[3]); break;
    case L_ORTHO: glOrtho(a[0], a[1], a[2], a[3], a[4], a[5]); break;
    case L_FRUSTUM: glFrustum(a[0], a[1], a[2], a[3], a[4], a[5]); break;
    case L_ENABLE: (a[1] != 0.0 ? glEnable : glDisable)(e0); break;
    case L_BIND_TEXTURE: glBindTexture(e0, (GLuint)a[1]); break;
    case L_ACTIVE_TEXTURE: glActiveTexture(e0); break;
    case L_BLEND_FUNC: glBlendFunc(e0, e1); break;
    case L_BLEND_COLOR: glBlendColor(f[0], f[1], f[2], f[3]); break;
    case L_ALPHA_FUNC: glAlphaFunc(e0, f[1]); break;
    case L_DEPTH_FUNC: glDepthFunc(e0); break;
    case L_DEPTH_MASK: glDepthMask((GLboolean)a[0]); break;
    case L_COLOR_MASK: glColorMask((GLboolean)a[0], (GLboolean)a[1], (GLboolean)a[2], (GLboolean)a[3]); break;
    case L_SHADE_MODEL: glShadeModel(e0); break;
    case L_CULL_FACE: glCullFace(e0); break;
    case L_FRONT_FACE: glFrontFace(e0); break;
    case L_POLYGON_OFFSET: glPolygonOffset(f[0], f[1]); break;
    case L_LINE_WIDTH: glLineWidth(f[0]); break;
    case L_POINT_SIZE: glPointSize(f[0]); break;
    case L_TEXENVI: glTexEnvi(e0, e1, (GLint)a[2]); break;
    case L_TEXENVF: glTexEnvf(e0, e1, f[2]); break;
    case L_TEXENVFV: glTexEnvfv(e0, e1, f + 2); break;
    case L_FOGF: glFogf(e0, f[1]); break;
    case L_FOGI: glFogi(e0, (GLint)a[1]); break;
    case L_FOGFV: glFogfv(e0, f + 1); break;
    case L_LIGHTF: glLightf(e0, e1, f[2]); break;
    case L_LIGHTFV: glLightfv(e0, e1, f + 2); break;
    case L_LIGHT_MODELF: glLightModelf(e0, f[1]); break;
    case L_LIGHT_MODELFV: glLightModelfv(e0, f + 1); break;
    case L_MATERIALF: glMaterialf(e0, e1, f[2]); break;
    case L_MATERIALFV: glMaterialfv(e0, e1, f + 2); break;
    case L_COLOR_MATERIAL: glColorMaterial(e0, e1); break;
    case L_CLIP_PLANE: glClipPlane(e0, a + 1); break;
    case L_TEXGEN: glTexGendv(e0, e1, a + 2); break;
    case L_VIEWPORT: glViewport((GLint)a[0], (GLint)a[1], (GLsizei)a[2], (GLsizei)a[3]); break;
    case L_DEPTH_RANGE: glDepthRange(a[0], a[1]); break;
    case L_SCISSOR: glScissor((GLint)a[0], (GLint)a[1], (GLsizei)a[2], (GLsizei)a[3]); break;
    case L_CLEAR: glClear((GLbitfield)a[0]); break;
    case L_CLEAR_COLOR: glClearColor(f[0], f[1], f[2], f[3]); break;
    case L_CLEAR_DEPTH: glClearDepth(a[0]); break;
    case L_STENCIL_FUNC: glStencilFunc(e0, (GLint)a[1], (GLuint)a[2]); break;
    case L_STENCIL_OP: glStencilOp(e0, e1, (GLenum)a[2]); break;
    case L_STENCIL_MASK: glStencilMask((GLuint)a[0]); break;
    case L_PUSH_ATTRIB: glPushAttrib((GLbitfield)a[0]); break;
    case L_POP_ATTRIB: glPopAttrib(); break;
    case L_CALL_LIST: glCallList((GLuint)a[0]); break;
    case L_LIST_BASE: glListBase((GLuint)a[0]); break;
    case L_FOGCOORD: glFogCoordd(a[0]); break;
    case L_POLYGON_MODE: glPolygonMode(e0, e1); break;
    case L_CALL_OFFSET: list_call_offset((GLuint)a[0]); break;
    case L_RASTER_POS: glRasterPos4d(a[0], a[1], a[2], a[3]); break;
    case L_WINDOW_POS: glWindowPos3d(a[0], a[1], a[2]); break;
    case L_PIXEL_ZOOM: glPixelZoom(f[0], f[1]); break;
    case L_LINE_STIPPLE: glLineStipple((GLint)a[0], (GLushort)a[1]); break;
    case L_ACCUM: glAccum(e0, f[1]); break;
    case L_CLEAR_ACCUM: glClearAccum(f[0], f[1], f[2], f[3]); break;
    case L_COPY_PIXELS: glCopyPixels((GLint)a[0], (GLint)a[1], (GLsizei)a[2], (GLsizei)a[3], (GLenum)a[4]); break;
    case L_ORDER_KEY: glOrderKeyfPND(f[0]); break;
    case L_ORDER_PARAM: glOrderParameterfPND(e0, f[1]); break;
    case L_WINDOW_ORIGIN: glWindowOriginPND(e0); break;
    case L_CULL_MIN_AREA: glCullMinAreaPND(f[0]); break;
    }
}

/* A list's calls carried out. Called while another list is compiled (GL_COMPILE_AND_EXECUTE),
 * they are carried out and no more: that list holds the call of this one, which is all OpenGL puts
 * there. (Until 0.5.18 they were recorded into it a second time, one by one, and such a list drew
 * the inner one twice whenever it was called later.) */
static void run(GLuint id)
{
    GLuint compiling = g->list_compiling;
    g->list_compiling = 0;
    /* by offset, the storage read anew each time */
    for (size_t off = 0; id < nlists && off < lists[id].len;) {
        lcall c;
        const uint8_t *p = lists[id].b + off;
        size_t bytes;
        off += lunpack(p, &c.op, c.a, &c.n);
        const uint8_t *blob = lblob(p, &bytes);
        if (blob) {
            if (c.op == L_ARRAYS)
                list_arrays_run(blob, bytes);
            else if (c.op == L_DRAW_PIXELS || c.op == L_BITMAP || c.op == L_POLY_STIPPLE)
                list_pixels_run(c.op, blob, bytes);
        } else
            replay(&c);
    }
    g->list_compiling = compiling;
}

void glCallList(GLuint id)
{
    LISTED(L_CALL_LIST, id);
    run(id);
}

/* glListBase: the number added to every name glCallLists is given (a font's first list, and the
 * text's characters as the names). Part of a list like any state, and of glPushAttrib's
 * GL_LIST_BIT. */
void glListBase(GLuint base)
{
    LISTED(L_LIST_BASE, base);
    g->list_base = base;
}

/* One name of glCallLists. In a list it is kept as given: the base is added when the list runs,
 * with the base of that moment. */
void list_call_offset(GLuint off)
{
    LISTED(L_CALL_OFFSET, off);
    run(g->list_base + off);
}

void glCallLists(GLsizei n, GLenum type, const GLvoid *ids)
{
    for (GLsizei i = 0; i < n; i++) {
        GLuint id;
        switch (type) {
        case GL_UNSIGNED_BYTE: id = ((const GLubyte *)ids)[i]; break;
        case GL_BYTE: id = (GLuint)((const GLbyte *)ids)[i]; break;
        case GL_UNSIGNED_SHORT: id = ((const GLushort *)ids)[i]; break;
        case GL_SHORT: id = (GLuint)((const GLshort *)ids)[i]; break;
        case GL_UNSIGNED_INT: id = ((const GLuint *)ids)[i]; break;
        case GL_INT: id = (GLuint)((const GLint *)ids)[i]; break;
        case GL_FLOAT: id = (GLuint)((const GLfloat *)ids)[i]; break;
        default:
            pnd_gl_unsupported("glCallLists: type");
            return;
        }
        list_call_offset(id);
    }
}
