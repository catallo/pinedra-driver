/* shadow.c - The game's side's shadow of the state its queries read, with the driver thread
 * (doc/DRIVER_THREAD.md): the matrix stacks and the matrix mode, the active texture unit and each
 * unit's binding and environment mode, the blend factors, the viewport, the lights' positions,
 * the current colour (PrBoom+ asks for it in every frame with a tint over the screen) and
 * the display list being compiled. Warzone 2100 asks for some of them 177 times a frame; with a
 * wait for the driver thread at each, the game's thread would wait for all the work queued before.
 *
 * Each shadow_gl* does to the shadow what the driver's gl* does to these fields, line by line,
 * with the driver's matrix arithmetic (gl_state.c mat_*): the same bits. The display lists are
 * mirrored as the driver keeps them (gl_list.c): the same operations recorded under the same
 * condition (LISTED: while a list is compiled; with GL_COMPILE not executed), replayed by index
 * with the same conversions; only the operations that change the shadow are kept. glPushAttrib's
 * groups are mirrored for the shadow's fields. Called on the game's side before the call is
 * recorded (src/gl_entry.c, src/entry.c). */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gl_int.h"
#include "thread.h"

#define DEG2RAD_ (3.14159265358979323846 / 180.0)
#define ATTRIB_MAX_ 16                  /* the driver's ATTRIB_MAX */

typedef struct {
    mstack mv, proj, tex[2];
    GLenum matrix_mode;
    int active_unit;
    GLuint unit_tex[2];
    GLenum env_mode[2];
    GLenum blend_src, blend_dst;
    double viewport[4], vp_scale[2], vp_user[4];
    int safe;
    double light_pos[8][4];
    double cur_color[4];
    GLuint list_compiling;
    int list_execute;
    GLuint list_base;
    /* the switches (glEnable, glIsEnabled): as the driver's g->enabled, texgen_on, gl_multisample */
    uint32_t enabled;
    uint8_t texgen_on;
    int gl_multisample;
} shadow;

static shadow sh;

typedef struct {
    GLbitfield mask;
    GLenum matrix_mode, blend_src, blend_dst;
    GLuint unit_tex[2];
    GLenum env_mode[2];
    int active_unit;
    double viewport[4], vp_user[4];
    double light_pos[8][4];
    double cur_color[4];
    GLuint list_base;
    uint32_t enabled;
    uint8_t texgen_on;
    int gl_multisample;
} sattrib;

static sattrib sstack[ATTRIB_MAX_];
static int sn;

/* the display lists: the driver's records (op, the values) of the operations that change the
 * shadow */
typedef struct {
    int op, n;
    double a[LIST_VALUES];
} scall;

/* the calls packed one after the other, as the driver's lists (gl_int.h, lpack) */
typedef struct {
    uint8_t *b;
    size_t len, cap;
} slist;

static slist *lists;
static size_t nlists;

static slist *list_get_(GLuint id, int create)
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

/* 1: not executed (GL_COMPILE) */
static int record(int op, const double *a, int n)
{
    slist *l = list_get_(sh.list_compiling, 1);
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
    return !sh.list_execute;
}

#define SLISTED(op, ...) do { if (sh.list_compiling) { const double a_[] = { __VA_ARGS__ }; \
        if (record(op, a_, (int)(sizeof a_ / sizeof a_[0]))) return; } } while (0)
#define SLISTED0(op) do { if (sh.list_compiling && record(op, NULL, 0)) return; } while (0)
#define SLISTEDM(op, m) do { if (sh.list_compiling) { double a_[16]; \
        for (int i_ = 0; i_ < 16; i_++) a_[i_] = (m)[i_]; \
        if (record(op, a_, 16)) return; } } while (0)
#define SLISTEDV(op, n, v, ...) do { if (sh.list_compiling) { double a_[20] = { __VA_ARGS__ }; \
        int h_ = (int)(sizeof (double[]){ __VA_ARGS__ } / sizeof (double)); \
        for (int i_ = 0; i_ < (n); i_++) a_[h_ + i_] = (v)[i_]; \
        if (record(op, a_, h_ + (n))) return; } } while (0)

static void hot_resync_(int matrices_too);

void shadow_start(void)
{
    sh.mv = g->mv, sh.proj = g->proj, sh.tex[0] = g->tex[0], sh.tex[1] = g->tex[1];
    sh.enabled = g->enabled, sh.texgen_on = g->texgen_on, sh.gl_multisample = g->gl_multisample;
    sh.matrix_mode = g->matrix_mode;
    sh.active_unit = g->active_unit;
    for (int u = 0; u < 2; u++)
        sh.unit_tex[u] = g->unit_tex[u], sh.env_mode[u] = g->env[u].mode;
    sh.blend_src = g->blend_src, sh.blend_dst = g->blend_dst;
    memcpy(sh.viewport, g->viewport, sizeof sh.viewport);
    sh.vp_scale[0] = g->cfg.vp_scale[0], sh.vp_scale[1] = g->cfg.vp_scale[1];
    memcpy(sh.vp_user, g->vp_user, sizeof sh.vp_user);
    sh.safe = g->sa[2] != 0;
    for (int i = 0; i < 8; i++)
        memcpy(sh.light_pos[i], g->lights[i].position, sizeof sh.light_pos[i]);
    memcpy(sh.cur_color, g->cur_color, sizeof sh.cur_color);
    sh.list_compiling = g->list_compiling;
    sh.list_execute = g->list_execute;
    sh.list_base = g->list_base;
    sn = 0;
    hot_resync_(0);
    shadow_hot.off = getenv("PND_SAME") && getenv("PND_SAME")[0] == '0';
}

/* ------------------------------------------------------- matrices */

static int hot_stack_(void);

static mstack *sstack_(void)
{
    shadow_hot.ok &= ~(16 << hot_stack_());     /* whatever the caller does to the stack: not the matrix loaded last */
    return mat_select(sh.matrix_mode, sh.active_unit, &sh.mv, &sh.proj, sh.tex);
}

void shadow_glMatrixMode(GLenum mode)
{
    SLISTED(L_MATRIX_MODE, mode);
    sh.matrix_mode = mode;
    shadow_hot.mode = mode, shadow_hot.ok |= 1;
}

void shadow_glLoadIdentity(void)
{
    SLISTED0(L_LOAD_IDENTITY);
    mat_identity(sstack_());
}

void shadow_glLoadMatrixd(const GLdouble *m)
{
    SLISTEDM(L_LOAD_MATRIX, m);
    mat_load(sstack_(), m);
}

void shadow_glLoadMatrixf(const GLfloat *m)
{
    SLISTEDM(L_LOAD_MATRIX, m);
    double d[16];
    for (int i = 0; i < 16; i++)
        d[i] = m[i];
    mat_load(sstack_(), d);
    int i = hot_stack_();
    memcpy(shadow_hot.m[i], m, sizeof shadow_hot.m[i]);
    shadow_hot.ok |= 16 << i;
}

/* ---- calls that change nothing -----------------------------------------------------------------
 *
 * Descent 3 sets the viewport, both matrix modes and both matrices anew before every polygon,
 * the same values each time: 1,250 calls a frame of 300 polygons that went through the queue and
 * made the driver's thread take its matrices' products for changed. The shadow is the driver's
 * state bit for bit, so a call whose values it holds already is not recorded: gl_entry.c asks
 * shadow_same_gl* (thread.h) before it records glMatrixMode, glLoadMatrixf and glViewport. Never
 * while a list is compiled: the call belongs into the list. What the checks read is kept here in
 * shadow_hot as the calls go by: the mode, the viewport, each stack's matrix while nothing else
 * has touched the stack (sstack_ is every matrix call's way to its stack). */
shadow_hot_t shadow_hot __attribute__((aligned(64)));

static int hot_stack_(void)
{
    return sh.matrix_mode == GL_TEXTURE ? 2 + sh.active_unit : sh.matrix_mode == GL_PROJECTION ? 1 : 0;
}

/* the mode, the unit, the list and the viewport from the shadow (the start, glPopAttrib) */
static void hot_resync_(int matrices_too)
{
    shadow_hot_t *h = &shadow_hot;
    h->mode = sh.matrix_mode, h->unit = sh.active_unit, h->compiling = sh.list_compiling != 0;
    h->ok = (matrices_too ? h->ok & 0xF0 : 0) | 1;
    int whole = 1;
    for (int i = 0; i < 4; i++) {
        h->vp[i] = (GLint)sh.vp_user[i];
        whole &= (double)h->vp[i] == sh.vp_user[i];
    }
    if (whole)
        h->ok |= 2;
}

void shadow_glMultMatrixd(const GLdouble *m)
{
    SLISTEDM(L_MULT_MATRIX, m);
    mat_mult(sstack_(), m);
}

void shadow_glMultMatrixf(const GLfloat *m)
{
    SLISTEDM(L_MULT_MATRIX, m);
    double d[16];
    for (int i = 0; i < 16; i++)
        d[i] = m[i];
    mat_mult(sstack_(), d);
}

void shadow_glLoadTransposeMatrixf(const GLfloat *m)
{
    double d[16];
    for (int i = 0; i < 16; i++)
        d[i] = m[(i % 4) * 4 + i / 4];
    mat_load(sstack_(), d);
}

void shadow_glPushMatrix(void)
{
    SLISTED0(L_PUSH_MATRIX);
    mat_push(sstack_());
}

void shadow_glPopMatrix(void)
{
    SLISTED0(L_POP_MATRIX);
    mat_pop(sstack_());
}

void shadow_glTranslated(GLdouble x, GLdouble y, GLdouble z)
{
    SLISTED(L_TRANSLATE, x, y, z);
    mat_translate(sstack_(), x, y, z);
}

void shadow_glTranslatef(GLfloat x, GLfloat y, GLfloat z) { shadow_glTranslated(x, y, z); }

void shadow_glScaled(GLdouble x, GLdouble y, GLdouble z)
{
    SLISTED(L_SCALE, x, y, z);
    mat_scale(sstack_(), x, y, z);
}

void shadow_glScalef(GLfloat x, GLfloat y, GLfloat z) { shadow_glScaled(x, y, z); }

void shadow_glRotated(GLdouble angle, GLdouble x, GLdouble y, GLdouble z)
{
    SLISTED(L_ROTATE, angle, x, y, z);
    mat_rotate(sstack_(), angle, x, y, z);
}

void shadow_glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z) { shadow_glRotated(angle, x, y, z); }

void shadow_glOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
    SLISTED(L_ORTHO, l, r, b, t, n, f);
    mat_ortho(sstack_(), l, r, b, t, n, f);
}

void shadow_glOrthof(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f) { shadow_glOrtho(l, r, b, t, n, f); }

void shadow_glFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
    SLISTED(L_FRUSTUM, l, r, b, t, n, f);
    mat_frustum(sstack_(), l, r, b, t, n, f);
}

void shadow_glFrustumf(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f) { shadow_glFrustum(l, r, b, t, n, f); }

void shadow_gluPerspective(GLdouble fovy, GLdouble aspect, GLdouble n, GLdouble f)
{
    double t = n * tan(fovy * DEG2RAD_ / 2);
    shadow_glFrustum(-t * aspect, t * aspect, -t, t, n, f);
}

void shadow_gluLookAt(GLdouble ex, GLdouble ey, GLdouble ez, GLdouble cx, GLdouble cy, GLdouble cz,
                      GLdouble ux, GLdouble uy, GLdouble uz)
{
    mat_lookat(sstack_(), ex, ey, ez, cx, cy, cz, ux, uy, uz);
    shadow_glTranslated(-ex, -ey, -ez);
}

/* ------------------------------------------------------- textures, blending, viewport, lights */

void shadow_glActiveTexture(GLenum unit)
{
    SLISTED(L_ACTIVE_TEXTURE, unit);
    sh.active_unit = (int)(unit - GL_TEXTURE0) & 1;
    shadow_hot.unit = sh.active_unit;
}

void shadow_glActiveTextureARB(GLenum unit) { shadow_glActiveTexture(unit); }

void shadow_glBindTexture(GLenum target, GLuint id)
{
    if (id)
        entry_name_bound(id);   /* a bind makes the name (entry.c: the names glGenTextures leaves out) */
    SLISTED(L_BIND_TEXTURE, target, id);
    sh.unit_tex[sh.active_unit] = id;
}

/* glDeleteTextures: a unit bound to a deleted texture is bound to 0 (not recorded in lists) */
void shadow_delete_textures(GLsizei n, const GLuint *ids)
{
    for (GLsizei i = 0; i < n; i++)
        for (int u = 0; u < 2; u++)
            if (sh.unit_tex[u] == ids[i])
                sh.unit_tex[u] = 0;
}

static void env(GLenum target, GLenum pname, double value)
{
    if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_MODE)
        sh.env_mode[sh.active_unit] = (GLenum)(long)value;
}

void shadow_glTexEnvi(GLenum target, GLenum pname, GLint value)
{
    SLISTED(L_TEXENVI, target, pname, value);
    env(target, pname, value);
}

void shadow_glTexEnvf(GLenum target, GLenum pname, GLfloat value)
{
    SLISTED(L_TEXENVF, target, pname, value);
    env(target, pname, value);
}

void shadow_glTexEnvfv(GLenum target, GLenum pname, const GLfloat *v)
{
    SLISTEDV(L_TEXENVFV, pname == GL_TEXTURE_ENV_COLOR ? 4 : 1, v, target, pname);
    if (!(target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_COLOR))
        env(target, pname, v[0]);
}

void shadow_glTexEnviv(GLenum target, GLenum pname, const GLint *v)
{
    /* the driver records it only for the color */
    if (pname == GL_TEXTURE_ENV_COLOR)
        SLISTEDV(L_TEXENVFV, 4, v, target, pname);
    if (!(target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_COLOR))
        env(target, pname, v[0]);
}

void shadow_glBlendFunc(GLenum src, GLenum dst)
{
    SLISTED(L_BLEND_FUNC, src, dst);
    sh.blend_src = src, sh.blend_dst = dst;
}

void shadow_glBlendFuncSeparate(GLenum src, GLenum dst, GLenum srca, GLenum dsta)
{
    (void)srca, (void)dsta;
    shadow_glBlendFunc(src, dst);
}

void shadow_glViewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
    SLISTED(L_VIEWPORT, x, y, w, h);
    double sx = sh.vp_scale[0], sy = sh.vp_scale[1];
    sh.viewport[0] = x * sx, sh.viewport[1] = y * sy, sh.viewport[2] = w * sx, sh.viewport[3] = h * sy;
    sh.vp_user[0] = x, sh.vp_user[1] = y, sh.vp_user[2] = w, sh.vp_user[3] = h;
    shadow_hot.vp[0] = x, shadow_hot.vp[1] = y, shadow_hot.vp[2] = w, shadow_hot.vp[3] = h, shadow_hot.ok |= 2;
}

/* the current colour: the driver's functions (gl_state.c), every one of them through glColor4d,
 * which goes into a list being compiled (0.5.25; before, glColor4d and the float forms that call
 * it alone did) */
static void color_(double r, double gg, double b, double a)
{
    sh.cur_color[0] = r, sh.cur_color[1] = gg, sh.cur_color[2] = b, sh.cur_color[3] = a;
}

void shadow_glColor4d(GLdouble r, GLdouble gg, GLdouble b, GLdouble a)
{
    SLISTED(L_COLOR, r, gg, b, a);
    color_(r, gg, b, a);
}
/* every color call through shadow_glColor4d, as the driver's (0.5.25) */
void shadow_glColor3d(GLdouble r, GLdouble gg, GLdouble b) { shadow_glColor4d(r, gg, b, 1.0); }
void shadow_glColor4dv(const GLdouble *v) { shadow_glColor4d(v[0], v[1], v[2], v[3]); }
void shadow_glColor3dv(const GLdouble *v) { shadow_glColor4d(v[0], v[1], v[2], 1.0); }
void shadow_glColor4f(GLfloat r, GLfloat gg, GLfloat b, GLfloat a) { shadow_glColor4d(r, gg, b, a); }
void shadow_glColor3f(GLfloat r, GLfloat gg, GLfloat b) { shadow_glColor3d(r, gg, b); }
void shadow_glColor4fv(const GLfloat *v) { shadow_glColor4d(v[0], v[1], v[2], v[3]); }
void shadow_glColor3fv(const GLfloat *v) { shadow_glColor3d(v[0], v[1], v[2]); }
void shadow_glColor4ub(GLubyte r, GLubyte gg, GLubyte b, GLubyte a) { shadow_glColor4d(r / 255.0, gg / 255.0, b / 255.0, a / 255.0); }
void shadow_glColor3ub(GLubyte r, GLubyte gg, GLubyte b) { shadow_glColor4ub(r, gg, b, 255); }
void shadow_glColor4ubv(const GLubyte *v) { shadow_glColor4ub(v[0], v[1], v[2], v[3]); }
void shadow_glColor3ubv(const GLubyte *v) { shadow_glColor4ub(v[0], v[1], v[2], 255); }

static int nvals_(GLenum pname)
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

void shadow_glLightfv(GLenum lt, GLenum pname, const GLfloat *v)
{
    SLISTEDV(L_LIGHTFV, nvals_(pname), v, lt, pname);
    if (pname != GL_POSITION || lt < GL_LIGHT0 || lt >= GL_LIGHT0 + 8)
        return;
    double d[4] = { 0 };
    for (int i = 0; i < 4; i++)
        d[i] = v[i];
    m_vec(mtop(&sh.mv), d, sh.light_pos[lt - GL_LIGHT0]);
}

/* ------------------------------------------------------- the attribute stack */

static void groups(sattrib *a, int save)
{
#define F(f) (save ? memcpy(&a->f, &sh.f, sizeof a->f) : memcpy(&sh.f, &a->f, sizeof sh.f))
    GLbitfield m = a->mask;
    if (m & GL_CURRENT_BIT)
        F(cur_color);
    if (m & GL_LIGHTING_BIT)
        F(light_pos);
    if (m & GL_VIEWPORT_BIT)
        F(viewport), F(vp_user);
    if (m & GL_TRANSFORM_BIT)
        F(matrix_mode);
    if (m & GL_COLOR_BUFFER_BIT)
        F(blend_src), F(blend_dst);
    if (m & GL_TEXTURE_BIT)
        F(unit_tex), F(env_mode), F(active_unit), F(texgen_on);
    if (m & GL_LIST_BIT)
        F(list_base);
    if (m & GL_MULTISAMPLE_BIT)
        F(gl_multisample);
    /* each group's switches, as the driver's attrib_groups has them */
#define CAPS(c) (save ? 0 : (sh.enabled = (sh.enabled & ~(uint32_t)(c)) | (a->enabled & (uint32_t)(c))))
    if (m & GL_POLYGON_BIT)
        CAPS(CAPB(CAP_CULL_FACE) | CAPB(CAP_POLYGON_OFFSET_FILL));
    if (m & GL_LIGHTING_BIT)
        CAPS(CAPB(CAP_LIGHTING) | CAPB(CAP_COLOR_MATERIAL) | (0xFFu << CAP_LIGHT0));
    if (m & GL_FOG_BIT)
        CAPS(CAPB(CAP_FOG));
    if (m & GL_DEPTH_BUFFER_BIT)
        CAPS(CAPB(CAP_DEPTH_TEST));
    if (m & GL_STENCIL_BUFFER_BIT)
        CAPS(CAPB(CAP_STENCIL_TEST));
    if (m & GL_TRANSFORM_BIT)
        CAPS(CAPB(CAP_NORMALIZE) | CAPB(CAP_RESCALE_NORMAL) | (((1u << MAX_CLIP_PLANES) - 1) << CAP_CLIP0));
    if (m & GL_COLOR_BUFFER_BIT)
        CAPS(CAPB(CAP_ALPHA_TEST) | CAPB(CAP_BLEND) | CAPB(CAP_COLOR_LOGIC_OP));
    if (m & GL_TEXTURE_BIT)
        CAPS(CAPB(CAP_TEX2D0) | CAPB(CAP_TEX2D1));
    if (m & GL_SCISSOR_BIT)
        CAPS(CAPB(CAP_SCISSOR_TEST));
    if (m & GL_MULTISAMPLE_BIT)
        CAPS(CAPB(CAP_SAMPLE_ALPHA_TO_COVERAGE) | CAPB(CAP_SAMPLE_COVERAGE));
#undef CAPS
#undef F
}

void shadow_glPushAttrib(GLbitfield mask)
{
    SLISTED(L_PUSH_ATTRIB, mask);
    if (sn == ATTRIB_MAX_)
        return;
    sattrib *a = &sstack[sn++];
    a->mask = mask;
    a->enabled = sh.enabled, a->texgen_on = sh.texgen_on;
    groups(a, 1);
}

void shadow_glPopAttrib(void)
{
    SLISTED0(L_POP_ATTRIB);
    if (!sn)
        return;
    sattrib *a = &sstack[--sn];
    groups(a, 0);
    if (a->mask & GL_ENABLE_BIT)
        sh.enabled = a->enabled, sh.texgen_on = a->texgen_on;
    hot_resync_(1);
}

/* ------------------------------------------------------- switches */

/* glEnable and glDisable on the shadow (0.5.33): what the driver's enable does to its switches,
 * so that glIsEnabled is answered on the game's side. Warzone 2100 asks about four times a frame,
 * and each answer waited for the driver thread to execute all that was queued: 29 % of its
 * frames' time, the two threads one after the other (PND_PROF) */
static void shadow_enable(GLenum cap, int on)
{
    SLISTED(L_ENABLE, cap, on);
    if (cap == GL_TEXTURE_2D || cap == GL_TEXTURE_1D) {
        uint32_t b = CAPB(CAP_TEX2D0 + sh.active_unit);
        sh.enabled = on ? sh.enabled | b : sh.enabled & ~b;
        return;
    }
    if (cap >= GL_TEXTURE_GEN_S && cap <= GL_TEXTURE_GEN_Q) {
        unsigned bit = 1u << (4 * sh.active_unit + (int)(cap - GL_TEXTURE_GEN_S));
        sh.texgen_on = (uint8_t)(on ? sh.texgen_on | bit : sh.texgen_on & ~bit);
        return;
    }
    int c = cap_bit_index(cap);
    if (c >= 0)
        sh.enabled = on ? sh.enabled | CAPB(c) : sh.enabled & ~CAPB(c);
    if (cap == GL_MULTISAMPLE)
        sh.gl_multisample = on;
}

void shadow_glEnable(GLenum cap) { shadow_enable(cap, 1); }
void shadow_glDisable(GLenum cap) { shadow_enable(cap, 0); }

/* glIsEnabled's answer for a switch the shadow keeps, as the driver's is_on; -1 for another */
int shadow_is_on(GLenum cap)
{
    if (cap == GL_TEXTURE_2D || cap == GL_TEXTURE_1D)
        return (int)(sh.enabled >> (CAP_TEX2D0 + sh.active_unit) & 1);
    if (cap >= GL_TEXTURE_GEN_S && cap <= GL_TEXTURE_GEN_Q)
        return (sh.texgen_on >> (4 * sh.active_unit + (int)(cap - GL_TEXTURE_GEN_S))) & 1;
    if (cap == GL_MULTISAMPLE)
        return sh.gl_multisample != 0;
    int c = cap_bit_index(cap);
    return c >= 0 ? (int)(sh.enabled >> c & 1) : -1;
}

/* ------------------------------------------------------- display lists */

void shadow_glNewList(GLuint id, GLenum mode)
{
    slist *l = list_get_(id, 1);
    l->len = 0;
    sh.list_compiling = id;
    sh.list_execute = mode == GL_COMPILE_AND_EXECUTE;
    shadow_hot.compiling = id != 0;
}

void shadow_glEndList(void)
{
    sh.list_compiling = 0;
    shadow_hot.compiling = 0;
}

void shadow_glDeleteLists(GLuint id, GLsizei n)
{
    for (GLuint i = id; i < id + (GLuint)n; i++) {
        slist *l = list_get_(i, 0);
        if (l) {
            free(l->b);
            memset(l, 0, sizeof *l);
        }
    }
}

static void replay(const scall *c)
{
    const double *a = c->a;
    float f[LIST_VALUES];
    for (int i = 0; i < c->n; i++)
        f[i] = (float)a[i];
    GLenum e0 = (GLenum)a[0], e1 = (GLenum)a[1];
    switch (c->op) {
    case L_MATRIX_MODE: shadow_glMatrixMode(e0); break;
    case L_LOAD_IDENTITY: shadow_glLoadIdentity(); break;
    case L_LOAD_MATRIX: shadow_glLoadMatrixd(a); break;
    case L_MULT_MATRIX: shadow_glMultMatrixd(a); break;
    case L_PUSH_MATRIX: shadow_glPushMatrix(); break;
    case L_POP_MATRIX: shadow_glPopMatrix(); break;
    case L_TRANSLATE: shadow_glTranslated(a[0], a[1], a[2]); break;
    case L_SCALE: shadow_glScaled(a[0], a[1], a[2]); break;
    case L_ROTATE: shadow_glRotated(a[0], a[1], a[2], a[3]); break;
    case L_ORTHO: shadow_glOrtho(a[0], a[1], a[2], a[3], a[4], a[5]); break;
    case L_FRUSTUM: shadow_glFrustum(a[0], a[1], a[2], a[3], a[4], a[5]); break;
    case L_BIND_TEXTURE: shadow_glBindTexture(e0, (GLuint)a[1]); break;
    case L_ACTIVE_TEXTURE: shadow_glActiveTexture(e0); break;
    case L_BLEND_FUNC: shadow_glBlendFunc(e0, e1); break;
    case L_COLOR: shadow_glColor4d(a[0], a[1], a[2], a[3]); break;
    case L_TEXENVI: shadow_glTexEnvi(e0, e1, (GLint)a[2]); break;
    case L_TEXENVF: shadow_glTexEnvf(e0, e1, f[2]); break;
    case L_TEXENVFV: shadow_glTexEnvfv(e0, e1, f + 2); break;
    case L_LIGHTFV: shadow_glLightfv(e0, e1, f + 2); break;
    case L_VIEWPORT: shadow_glViewport((GLint)a[0], (GLint)a[1], (GLsizei)a[2], (GLsizei)a[3]); break;
    case L_ENABLE: shadow_enable(e0, a[1] != 0.0); break;
    case L_PUSH_ATTRIB: shadow_glPushAttrib((GLbitfield)a[0]); break;
    case L_POP_ATTRIB: shadow_glPopAttrib(); break;
    case L_CALL_LIST: shadow_glCallList((GLuint)a[0]); break;
    case L_LIST_BASE: shadow_glListBase((GLuint)a[0]); break;
    case L_CALL_OFFSET: shadow_call_offset((GLuint)a[0]); break;
    }
}

/* as gl_list.c's run: a list's calls, not recorded into a list being compiled */
static void run(GLuint id)
{
    GLuint compiling = sh.list_compiling;
    sh.list_compiling = 0;
    for (size_t off = 0; id < nlists && off < lists[id].len;) {
        scall c;
        off += lunpack(lists[id].b + off, &c.op, c.a, &c.n);
        replay(&c);
    }
    sh.list_compiling = compiling;
}

void shadow_glCallList(GLuint id)
{
    SLISTED(L_CALL_LIST, id);
    run(id);
}

/* gl_list.c's glListBase and list_call_offset */
void shadow_glListBase(GLuint base)
{
    SLISTED(L_LIST_BASE, base);
    sh.list_base = base;
}

void shadow_call_offset(GLuint off)
{
    SLISTED(L_CALL_OFFSET, off);
    run(sh.list_base + off);
}

/* ------------------------------------------------------- the answers */

/* pnd_gl_safe: with a visible area the queries answer the program's viewport, without it the
 * driver's, which is then the program's */
void shadow_safe(int on)
{
    sh.safe = on;
    if (!on) {
        sh.vp_scale[0] = sh.vp_scale[1] = 1.0;
        memcpy(sh.viewport, sh.vp_user, sizeof sh.viewport);
    }
}

/* glGet*'s values (as the driver's query()): their count, 0 for a name the shadow does not keep */
int shadow_query(GLenum pname, double *v)
{
    const mat4 *m = NULL;
    switch (pname) {
    case GL_MODELVIEW_MATRIX: m = mtop(&sh.mv); break;
    case GL_PROJECTION_MATRIX: m = mtop(&sh.proj); break;
    case GL_TEXTURE_MATRIX: m = mtop(&sh.tex[sh.active_unit]); break;
    case GL_VIEWPORT:
        for (int i = 0; i < 4; i++)
            v[i] = sh.safe ? sh.vp_user[i] : sh.viewport[i];
        return 4;
    case GL_MATRIX_MODE: v[0] = sh.matrix_mode; return 1;
    case GL_LIST_INDEX: v[0] = sh.list_compiling; return 1;
    case GL_LIST_BASE: v[0] = sh.list_base; return 1;
    case GL_BLEND_SRC: v[0] = sh.blend_src; return 1;
    case GL_BLEND_DST: v[0] = sh.blend_dst; return 1;
    case GL_CURRENT_COLOR:              /* as floats or doubles only (entry.c) */
        memcpy(v, sh.cur_color, sizeof sh.cur_color);
        return 4;
    case GL_TEXTURE_BINDING_1D:         /* the 2D binding (0.5.25) */
    case GL_TEXTURE_BINDING_2D: v[0] = sh.unit_tex[sh.active_unit]; return 1;
    default: {
        /* a switch asked by glGet* (Jedi Academy's quick sprites ask for GL_CULL_FACE every frame):
         * as the driver's query, whose cases name none of them, answers it (is_on) */
        int on = shadow_is_on(pname);
        if (on < 0)
            return 0;
        v[0] = on;
        return 1;
    }
    }
    memcpy(v, m->m, 16 * sizeof(double));
    return 16;
}

/* glGetLightfv(GL_POSITION) and glGetTexEnv*(GL_TEXTURE_ENV_MODE): 0 if the shadow does not keep it */
int shadow_light_position(GLenum lt, GLenum pname, GLfloat *params)
{
    if (pname != GL_POSITION || lt < GL_LIGHT0 || lt >= GL_LIGHT0 + 8)
        return 0;
    for (int i = 0; i < 4; i++)
        params[i] = (GLfloat)sh.light_pos[lt - GL_LIGHT0][i];
    return 1;
}

int shadow_env_mode(GLenum pname, GLenum *mode)
{
    if (pname != GL_TEXTURE_ENV_MODE)
        return 0;
    *mode = sh.env_mode[sh.active_unit];
    return 1;
}
