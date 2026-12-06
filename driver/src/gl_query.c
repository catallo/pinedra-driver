/* gl_query.c - What a live application asks the driver (the replays skip these calls):
 * strings and extensions, state queries, the framebuffer read back, and the entry points by
 * name. Calls for features the core does not have are accepted and ignored. */
#define _GNU_SOURCE
#if defined(__ARM_NEON) && defined(__arm__)
#include <arm_neon.h>
#endif
#include <dlfcn.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gl_int.h"

/* Not GL_EXT_blend_func_separate (0.5.73): the core has one pair of blend factors for color and alpha,
 * so glBlendFuncSeparate (OpenGL 1.4's, kept) applies the color pair to both; a port took the extension
 * at its word and drew its alpha wrong.
 * GL_ARB_texture_non_power_of_two: the driver pads or resamples (gl_tex.c), as the traced
 * driver's answer made Quake II upload such textures. GL_EXT_compiled_vertex_array: locking is
 * a hint, which the driver takes as a no-op (Quake III asks for the extension). */
static const char extensions[] =
    "GL_ARB_multitexture GL_ARB_point_parameters GL_EXT_point_parameters GL_EXT_compiled_vertex_array "
    "GL_ARB_texture_non_power_of_two GL_ARB_texture_env_add GL_EXT_texture_env_add "
    "GL_ARB_texture_env_combine GL_EXT_texture_env_combine GL_ARB_texture_env_dot3 "
    "GL_ARB_texture_mirrored_repeat GL_EXT_blend_color GL_EXT_blend_subtract "
    "GL_EXT_multi_draw_arrays GL_EXT_fog_coord GL_EXT_paletted_texture GL_EXT_shared_texture_palette "
    "GL_OES_compressed_paletted_texture GL_ARB_vertex_array_bgra GL_PND_ordered_translucency GL_PND_window_vertices "
    "GL_OES_point_sprite GL_ARB_point_sprite GL_OES_point_size_array";

#ifndef PND_VERSION
#define PND_VERSION "dev"               /* built without driver/VERSION (driver/Makefile passes it) */
#endif

const GLubyte *glGetString(GLenum name)
{
    switch (name) {
    case GL_VENDOR: return (const GLubyte *)"Pinedra";
    case GL_RENDERER: return (const GLubyte *)"Pinedra GPU";
    /* the driver's own version (driver/VERSION, SemVer), as games print this string at their start */
    case GL_VERSION: return (const GLubyte *)"1.4 Pinedra " PND_VERSION;
    case GL_EXTENSIONS: {
        /* render targets need a core that knows texture format 8 and frames that are not shown;
         * buffer objects (buffer.c) are offered unless PND_VBO=0: a program that reads their name
         * draws by another path of its own */
        static char ext[sizeof extensions + 128];
        if (!ext[0]) {
            const char *vbo = getenv("PND_VBO");
            snprintf(ext, sizeof ext, "%s%s%s", extensions,
                     dev_core_version(g->dev) >= 10 ? " GL_EXT_framebuffer_object GL_EXT_framebuffer_blit" : "",
                     vbo && vbo[0] == '0' ? "" : " GL_ARB_vertex_buffer_object");
        }
        return (const GLubyte *)ext;
    }
    }
    return NULL;
}

/* 1 or 0 for a capability, -1 for a name the driver does not know */
static int is_on(GLenum cap)
{
    switch (cap) {
    case GL_CULL_FACE: return ON(CAP_CULL_FACE);
    case GL_DEPTH_TEST: return ON(CAP_DEPTH_TEST);
    case GL_STENCIL_TEST: return ON(CAP_STENCIL_TEST);
    case GL_ALPHA_TEST: return ON(CAP_ALPHA_TEST);
    case GL_BLEND: return ON(CAP_BLEND);
    case GL_SCISSOR_TEST: return ON(CAP_SCISSOR_TEST);
    case GL_FOG: return ON(CAP_FOG);
    case GL_LIGHTING: return ON(CAP_LIGHTING);
    case GL_NORMALIZE: return ON(CAP_NORMALIZE);
    case GL_RESCALE_NORMAL: return ON(CAP_RESCALE_NORMAL);
    case GL_COLOR_MATERIAL: return ON(CAP_COLOR_MATERIAL);
    case GL_COLOR_LOGIC_OP: return ON(CAP_COLOR_LOGIC_OP);
    case GL_POLYGON_OFFSET_FILL: return ON(CAP_POLYGON_OFFSET_FILL);
    case GL_SAMPLE_ALPHA_TO_COVERAGE: return ON(CAP_SAMPLE_ALPHA_TO_COVERAGE);  /* (asked as unknown before 0.5.33) */
    case GL_SAMPLE_COVERAGE: return ON(CAP_SAMPLE_COVERAGE);
    case GL_TEXTURE_1D: /* the 2D switch (0.5.25) */
    case GL_TEXTURE_2D: return ON(CAP_TEX2D0 + g->active_unit);
    case GL_SHARED_TEXTURE_PALETTE_EXT: return ON(CAP_SHARED_PALETTE);
    case GL_TEXTURE_GEN_S: case GL_TEXTURE_GEN_T: case GL_TEXTURE_GEN_R: case GL_TEXTURE_GEN_Q:
        return (g->texgen_on >> (4 * g->active_unit + (int)(cap - GL_TEXTURE_GEN_S))) & 1;
    case GL_MULTISAMPLE: return g->gl_multisample;
    case GL_LINE_STIPPLE: return g->stipple_on;
    case GL_POLYGON_STIPPLE: return g->pstipple_on;
    case GL_VERTEX_ARRAY: return g->arr_vertex.enabled;
    case GL_NORMAL_ARRAY: return g->arr_normal.enabled;
    case GL_COLOR_ARRAY: return g->arr_color.enabled;
    case GL_TEXTURE_COORD_ARRAY: return g->arr_tex[g->client_unit].enabled;
    case GL_FOG_COORDINATE_ARRAY: return g->arr_fog.enabled;
    case GL_ORDERED_TRANSLUCENCY_PND: return g->ord_on;
    case GL_WINDOW_VERTICES_PND: return g->win_on;
    case GL_ORDER_KEY_ARRAY_PND: return g->arr_key.enabled;
    case GL_POINT_SIZE_ARRAY_OES: return g->arr_psize.enabled;
    case GL_POINT_SPRITE_OES: return g->sprite_on;
    }
    if (cap >= GL_LIGHT0 && cap < GL_LIGHT0 + 8)
        return ON(CAP_LIGHT0 + (int)(cap - GL_LIGHT0));
    if (cap >= GL_CLIP_PLANE0 && cap < GL_CLIP_PLANE0 + MAX_CLIP_PLANES)
        return ON(CAP_CLIP0 + (int)(cap - GL_CLIP_PLANE0));
    return -1;
}

GLboolean glIsEnabled(GLenum cap)
{
    int on = is_on(cap);
    if (on < 0)
        pnd_gl_unsupported("glIsEnabled");
    return on > 0 ? GL_TRUE : GL_FALSE;
}

/* a query's values as doubles; the count, 0 for a query the driver does not know */
static int query(GLenum pname, double *v)
{
    const mat4 *m = NULL;
    switch (pname) {
    case GL_MODELVIEW_MATRIX: m = mtop(&g->mv); break;
    case GL_PROJECTION_MATRIX: m = mtop(&g->proj); break;
    case GL_TEXTURE_MATRIX: m = mtop(&g->tex[g->active_unit]); break;
    case GL_VIEWPORT:
        for (int i = 0; i < 4; i++)
            v[i] = g->sa[2] ? g->vp_user[i] : g->viewport[i];
        return 4;
    case GL_SCISSOR_BOX:
        for (int i = 0; i < 4; i++)
            v[i] = g->sa[2] ? g->sc_user[i] : g->scissor[i];
        return 4;
    case GL_CURRENT_COLOR:
        memcpy(v, g->cur_color, 4 * sizeof(double));
        return 4;
    case GL_CURRENT_RASTER_POSITION: memcpy(v, g->rp_pos, 4 * sizeof(double)); return 4;
    case GL_CURRENT_RASTER_POSITION_VALID: v[0] = g->rp_valid; return 1;
    case GL_CURRENT_RASTER_COLOR: memcpy(v, g->rp_color, 4 * sizeof(double)); return 4;
    case GL_CURRENT_RASTER_TEXTURE_COORDS: memcpy(v, g->rp_tex, 4 * sizeof(double)); return 4;
    case GL_CURRENT_RASTER_DISTANCE: v[0] = g->rp_dist; return 1;
    case GL_ZOOM_X: v[0] = g->pixel_zoom[0]; return 1;
    case GL_LINE_STIPPLE_PATTERN: v[0] = g->stipple_pattern; return 1;
    case GL_LINE_STIPPLE_REPEAT: v[0] = g->stipple_factor; return 1;
    case GL_ACCUM_RED_BITS: case GL_ACCUM_GREEN_BITS: case GL_ACCUM_BLUE_BITS: case GL_ACCUM_ALPHA_BITS:
        v[0] = 16; return 1;
    case GL_ACCUM_CLEAR_VALUE: memcpy(v, g->accum_clear, 4 * sizeof(double)); return 4;
    case GL_ZOOM_Y: v[0] = g->pixel_zoom[1]; return 1;
    case GL_MATRIX_MODE: v[0] = g->matrix_mode; return 1;
    case GL_MAX_TEXTURE_SIZE: v[0] = 2048; return 1;
    case GL_FRAMEBUFFER_BINDING_EXT: v[0] = (int)g->fbo_bound; return 1;
    case GL_READ_FRAMEBUFFER_BINDING_EXT: v[0] = (int)g->fbo_read; return 1;
    case GL_RENDERBUFFER_BINDING_EXT: v[0] = (int)g->rb_bound; return 1;
    case GL_MAX_RENDERBUFFER_SIZE_EXT: v[0] = 2048; return 1;
    case GL_MAX_COLOR_ATTACHMENTS_EXT: v[0] = 1; return 1;
    case GL_MAX_TEXTURE_UNITS: v[0] = 2; return 1;
    case GL_MAX_LIGHTS: v[0] = 8; return 1;
    case GL_MAX_CLIP_PLANES: v[0] = MAX_CLIP_PLANES; return 1;
    case GL_MAX_MODELVIEW_STACK_DEPTH: case GL_MAX_PROJECTION_STACK_DEPTH: case GL_MAX_TEXTURE_STACK_DEPTH:
        v[0] = STACK_MAX; return 1;
    case GL_MAX_VIEWPORT_DIMS: v[0] = 8192, v[1] = 8192; return 2;
    case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: case GL_STENCIL_BITS:
        v[0] = 8; return 1;
    case GL_ALPHA_BITS: v[0] = g->cfg.no_alpha && !g->fbo_bound ? 0 : 8; return 1;     /* D51 */
    case GL_DEPTH_BITS: v[0] = 24; return 1;
    case GL_SAMPLE_BUFFERS: v[0] = g->cfg.msaa ? 1 : 0; return 1;
    /* the core's samples a pixel: two since core 1.0.0 (identity level 13, SPEC D29), four before
     * (0.5.24; the model's, emulated, two) */
    case GL_SAMPLES: v[0] = g->cfg.msaa ? (dev_core_version(g->dev) >= 13 ? 2 : 4) : 0; return 1;
    case GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT: v[0] = 1; return 1;
    case GL_UNPACK_ALIGNMENT: v[0] = g->unpack_alignment; return 1;
    case GL_PACK_ALIGNMENT: v[0] = g->pack_alignment; return 1;
    case GL_DEPTH_FUNC: v[0] = g->depth_func; return 1;
    case GL_POINT_SIZE: v[0] = g->point_size; return 1;
    /* state that libraries save and put back (QuesoGLC around each string) */
    case GL_CURRENT_NORMAL:
        memcpy(v, g->cur_normal, 3 * sizeof(double));
        return 3;
    case GL_CURRENT_TEXTURE_COORDS:
        memcpy(v, g->cur_tex[g->active_unit], 4 * sizeof(double));
        return 4;
    case GL_LINE_WIDTH: v[0] = g->line_width; return 1;
    case GL_LIST_INDEX: v[0] = g->list_compiling; return 1;
    case GL_LIST_BASE: v[0] = g->list_base; return 1;
    case GL_LIST_MODE: v[0] = !g->list_compiling ? 0 : g->list_execute ? GL_COMPILE_AND_EXECUTE : GL_COMPILE; return 1;
    case GL_CULL_FACE_MODE: v[0] = g->cull_face; return 1;
    case GL_FRONT_FACE: v[0] = g->front_face; return 1;
    case GL_POLYGON_MODE: v[0] = g->poly_mode[0], v[1] = g->poly_mode[1]; return 2;
    case GL_SHADE_MODEL: v[0] = g->shade_flat ? GL_FLAT : GL_SMOOTH; return 1;
    case GL_DEPTH_RANGE: v[0] = g->depth_range[0], v[1] = g->depth_range[1]; return 2;
    case GL_DEPTH_WRITEMASK: v[0] = g->depth_mask; return 1;
    case GL_DEPTH_CLEAR_VALUE: v[0] = g->clear_depth; return 1;
    case GL_STENCIL_CLEAR_VALUE: v[0] = g->clear_stencil; return 1;
    case GL_STENCIL_FUNC: v[0] = g->st_func; return 1;
    case GL_STENCIL_VALUE_MASK: v[0] = g->st_cmask; return 1;
    case GL_STENCIL_FAIL: v[0] = g->st_sfail; return 1;
    case GL_STENCIL_PASS_DEPTH_FAIL: v[0] = g->st_dpfail; return 1;
    case GL_STENCIL_PASS_DEPTH_PASS: v[0] = g->st_dppass; return 1;
    case GL_STENCIL_REF: v[0] = g->st_ref; return 1;
    case GL_STENCIL_WRITEMASK: v[0] = g->st_wmask; return 1;
    case GL_ALPHA_TEST_FUNC: v[0] = g->alpha_func; return 1;
    case GL_ALPHA_TEST_REF: v[0] = g->alpha_ref; return 1;
    case GL_BLEND_SRC: v[0] = g->blend_src; return 1;
    case GL_BLEND_DST: v[0] = g->blend_dst; return 1;
    case GL_BLEND_EQUATION: v[0] = g->blend_eq; return 1;
    case GL_BLEND_COLOR:
        memcpy(v, g->blend_color, 4 * sizeof(double));
        return 4;
    case GL_LOGIC_OP_MODE: v[0] = g->logic_op; return 1;
    case GL_COLOR_CLEAR_VALUE:
        memcpy(v, g->clear_color, 4 * sizeof(double));
        return 4;
    case GL_COLOR_WRITEMASK:
        for (int i = 0; i < 4; i++)
            v[i] = g->color_mask[i];
        return 4;
    case GL_POLYGON_OFFSET_FACTOR: v[0] = g->poly_offset[0]; return 1;
    case GL_POLYGON_OFFSET_UNITS: v[0] = g->poly_offset[1]; return 1;
    case GL_FOG_MODE: v[0] = g->fog_mode; return 1;
    case GL_FOG_COORDINATE_SOURCE: v[0] = g->fog_src; return 1;
    case GL_CURRENT_FOG_COORDINATE: v[0] = g->cur_fogc; return 1;
    case GL_FOG_DENSITY: v[0] = g->fog_density; return 1;
    case GL_FOG_START: v[0] = g->fog_start; return 1;
    case GL_FOG_END: v[0] = g->fog_end; return 1;
    case GL_FOG_COLOR:
        memcpy(v, g->fog_color, 4 * sizeof(double));
        return 4;
    case GL_UNPACK_ROW_LENGTH: v[0] = g->unpack_row_length; return 1;
    case GL_TEXTURE_BINDING_1D: /* the 2D binding (0.5.25) */
    case GL_TEXTURE_BINDING_2D: v[0] = g->unit_tex[g->active_unit]; return 1;
    case GL_ACTIVE_TEXTURE: v[0] = GL_TEXTURE0 + g->active_unit; return 1;
    case GL_CLIENT_ACTIVE_TEXTURE: v[0] = GL_TEXTURE0 + g->client_unit; return 1;
    case GL_ORDER_SHALLOW_PND: v[0] = g->ord_shallow; return 1;
    case GL_ORDER_DEEP_PND: v[0] = g->ord_deep; return 1;
    case GL_ORDER_CUTS_PND: v[0] = g->ord_cuts; return 1;
    case GL_ORDER_PARTS_PND: v[0] = g->ord_parts; return 1;
    }
    if (m) {
        memcpy(v, m->m, 16 * sizeof(double));
        return 16;
    }
    /* an unknown name answers 0 and counts as unsupported (PND_STATS) */
    int on = is_on(pname);
    if (on < 0)
        pnd_gl_unsupported("glGet");
    v[0] = on > 0;
    return 1;
}

void glGetFloatv(GLenum pname, GLfloat *params)
{
    double v[16];
    int n = query(pname, v);
    for (int i = 0; i < n; i++)
        params[i] = (GLfloat)v[i];
}

void glGetDoublev(GLenum pname, GLdouble *params)
{
    double v[16];
    int n = query(pname, v);
    for (int i = 0; i < n; i++)
        params[i] = v[i];
}

void glGetIntegerv(GLenum pname, GLint *params)
{
    double v[16];
    int n = query(pname, v);
    for (int i = 0; i < n; i++)
        params[i] = (GLint)v[i];
}

void glGetBooleanv(GLenum pname, GLboolean *params)
{
    double v[16];
    int n = query(pname, v);
    for (int i = 0; i < n; i++)
        params[i] = v[i] != 0.0;
}

void glDrawBuffer(GLenum mode) { (void)mode; }
/* the front buffer: the frame shown (read_surface); the back buffer and the color attachment:
 * what is being drawn */
void glReadBuffer(GLenum mode)
{
    g->read_front = mode == GL_FRONT || mode == GL_FRONT_LEFT || mode == GL_FRONT_RIGHT;
}
/* the state a program may read back (Warzone 2100 asks for the texture mode and the light's
 * position every frame) */
void glGetTexEnvfv(GLenum target, GLenum pname, GLfloat *params)
{
    const texenv *e = &g->env[g->active_unit];
    if (target == GL_POINT_SPRITE_OES) {
        if (pname == GL_COORD_REPLACE_OES)
            params[0] = (GLfloat)g->coord_replace[g->active_unit];
        return;
    }
    if (pname == GL_TEXTURE_ENV_COLOR)
        for (int i = 0; i < 4; i++)
            params[i] = (GLfloat)e->color[i];
    else if (pname == GL_TEXTURE_ENV_MODE)
        params[0] = (GLfloat)e->mode;
}

void glGetTexEnviv(GLenum target, GLenum pname, GLint *params)
{
    const texenv *e = &g->env[g->active_unit];
    if (target == GL_POINT_SPRITE_OES) {
        if (pname == GL_COORD_REPLACE_OES)
            params[0] = g->coord_replace[g->active_unit];
        return;
    }
    if (pname == GL_TEXTURE_ENV_COLOR)
        for (int i = 0; i < 4; i++)
            params[i] = (GLint)(e->color[i] * 2147483647.0);
    else if (pname == GL_TEXTURE_ENV_MODE)
        params[0] = (GLint)e->mode;
}

void glGetLightfv(GLenum lt, GLenum pname, GLfloat *params)
{
    if (lt < GL_LIGHT0 || lt >= GL_LIGHT0 + 8)
        return;
    const light *l = &g->lights[lt - GL_LIGHT0];
    const double *v = NULL;
    int n = 1;
    switch (pname) {
    case GL_AMBIENT: v = l->ambient, n = 4; break;
    case GL_DIFFUSE: v = l->diffuse, n = 4; break;
    case GL_SPECULAR: v = l->specular, n = 4; break;
    case GL_POSITION: v = l->position, n = 4; break;
    case GL_SPOT_DIRECTION: v = l->spot_dir, n = 3; break;
    case GL_SPOT_EXPONENT: v = &l->spot_exp; break;
    case GL_SPOT_CUTOFF: v = &l->spot_cutoff; break;
    case GL_CONSTANT_ATTENUATION: v = &l->att[0]; break;
    case GL_LINEAR_ATTENUATION: v = &l->att[1]; break;
    case GL_QUADRATIC_ATTENUATION: v = &l->att[2]; break;
    default: return;
    }
    for (int i = 0; i < n; i++)
        params[i] = (GLfloat)v[i];
}

void glGetLightiv(GLenum lt, GLenum pname, GLint *params)
{
    GLfloat f[4] = { 0 };
    glGetLightfv(lt, pname, f);
    int n = pname == GL_SPOT_DIRECTION ? 3 : (pname == GL_AMBIENT || pname == GL_DIFFUSE || pname == GL_SPECULAR
                                              || pname == GL_POSITION) ? 4 : 1;
    for (int i = 0; i < n; i++)
        params[i] = (GLint)f[i];
}

void glGetMaterialfv(GLenum face, GLenum pname, GLfloat *params)
{
    const material *m = &g->mat[face == GL_BACK ? 1 : 0];
    const double *v = NULL;
    int n = 4;
    switch (pname) {
    case GL_AMBIENT: v = m->ambient; break;
    case GL_DIFFUSE: v = m->diffuse; break;
    case GL_SPECULAR: v = m->specular; break;
    case GL_EMISSION: v = m->emission; break;
    case GL_SHININESS: v = &m->shininess, n = 1; break;
    default: return;
    }
    for (int i = 0; i < n; i++)
        params[i] = (GLfloat)v[i];
}

void glGetClipPlane(GLenum plane, GLdouble *equation)
{
    int i = (int)plane - GL_CLIP_PLANE0;
    if (i >= 0 && i < MAX_CLIP_PLANES)
        for (int k = 0; k < 4; k++)
            equation[k] = g->user_plane[i][k];
}


/* glGetPointerv and glInterleavedArrays are the program's side's (entry.c): the arrays' pointers
 * are known there, and under them the buffer objects. */

/* glTexGen's state of the active unit: the mode, or a plane as it is kept (an eye plane in eye
 * coordinates) */
void glGetTexGenfv(GLenum coord, GLenum pname, GLfloat *params)
{
    int c = (int)(coord - GL_S);
    if (c < 0 || c > 3)
        return;
    const texgen *t = &g->tg[g->active_unit];
    if (pname == GL_TEXTURE_GEN_MODE) {
        params[0] = (GLfloat)t->mode[c];
        return;
    }
    const double *p = pname == GL_OBJECT_PLANE ? t->obj[c] : pname == GL_EYE_PLANE ? t->eye[c] : NULL;
    for (int i = 0; p && i < 4; i++)
        params[i] = (GLfloat)p[i];
}

/* Linked but not called in play: QuakeSpasm reads textures back only for its imagedump command
 * and a texture's parameters only to test anisotropic filtering, which the driver does not
 * announce. The output stays as it was. */
void glGetTexImage(GLenum target, GLint level, GLenum format, GLenum type, GLvoid *pixels)
{
    pnd_gl_unsupported("glGetTexImage");
}

void glGetTexParameteriv(GLenum target, GLenum pname, GLint *params)
{
    pnd_gl_unsupported("glGetTexParameteriv");
}

void glGetTexParameterfv(GLenum target, GLenum pname, GLfloat *params)
{
    pnd_gl_unsupported("glGetTexParameterfv");
}

/* Linked but not called: Warzone 2100's stencil shadows call the two-sided stencil extensions only
 * when announced. */
void glActiveStencilFaceEXT(GLenum face)
{
    pnd_gl_unsupported("glActiveStencilFaceEXT");
}

void glStencilOpSeparateATI(GLenum face, GLenum sfail, GLenum dpfail, GLenum dppass)
{
    pnd_gl_unsupported("glStencilOpSeparateATI");
}

/* The rectangle (x, y, w, h) of the surface read (gl_draw.c read_surface, SPEC D41: what the
 * program has drawn into it, or the frame before), GL's rows bottom up, NCOMP bytes a pixel (3:
 * RGB, 4: RGBA), ROW bytes a row, once the core has written it. Slow: the window is uncached.
 * Without a frame (emulated, or none finished yet) OUT stays as it is. */
static int read_frame_at(GLint x, GLint y, GLsizei w, GLsizei h, int ncomp, size_t row, uint8_t *out, int bgra);

void read_frame(GLint x, GLint y, GLsizei w, GLsizei h, int ncomp, size_t row, uint8_t *out, int bgra)
{
    /* the window without alpha reads alpha 1 (PND_ALPHA_BITS=0, D51); a render target its own */
    if (read_frame_at(x, y, w, h, ncomp, row, out, bgra) && ncomp == 4 && g->cfg.no_alpha && !g->fbo_read)
        for (GLsizei r = 0; r < h; r++)
            for (GLsizei c = 0; c < w; c++)
                out[(size_t)r * row + (size_t)c * 4 + 3] = 0xFF;
}

/* 1 when OUT was written */
static int read_frame_at(GLint x, GLint y, GLsizei w, GLsizei h, int ncomp, size_t row, uint8_t *out, int bgra)
{
    rsurf rs;
    if (!read_surface(&rs, RS_CPU) || dev_emulated(g->dev))
        return 0;
    uint32_t fb = rs.base;
    /* with a visible area the program's window's pixels: each the framebuffer's under its centre
     * (unscaled: the pixel itself) */
    const int *sa = rs.sa;
    int safe = sa[2] != 0;
    double kx = safe ? (double)sa[2] / rs.win_w : 1.0, ky = safe ? (double)sa[3] / rs.win_h : 1.0;
    double oy = safe ? rs.h - sa[1] - sa[3] : 0.0;
    if (!safe && x >= 0 && y >= 0 && w > 0 && h > 0 && x + w <= rs.w && y + h <= rs.h) {
        /* the rectangle inside the frame, pixel for pixel: a row at a time out of the core's
         * memory (dev_read), then its bytes in the order asked for */
        uint32_t *tmp = ncomp == 4 ? NULL : malloc((size_t)w * 4);
        for (int r = 0; r < h; r++) {
            uint8_t *dst = out + (size_t)r * row;
            uint32_t line = (uint32_t)(rs.yup ? y + r : rs.h - 1 - (y + r));
            uint32_t a = fb + line * rs.stride + 4u * (uint32_t)x;
            if (ncomp == 4) {
                dev_read(g->dev, a, dst, (size_t)w * 4);        /* B, G, R, A */
                if (!bgra) {
                    int c = 0;
#if defined(__ARM_NEON) && defined(__arm__)
                    const uint32x4_t ga = vdupq_n_u32(0xFF00FF00u), lo = vdupq_n_u32(0xFFu);
                    for (; c + 4 <= w; c += 4) {
                        uint32x4_t v = vreinterpretq_u32_u8(vld1q_u8(dst + (size_t)c * 4));
                        vst1q_u8(dst + (size_t)c * 4, vreinterpretq_u8_u32(vorrq_u32(vandq_u32(v, ga),
                                 vorrq_u32(vandq_u32(vshrq_n_u32(v, 16), lo), vshlq_n_u32(vandq_u32(v, lo), 16)))));
                    }
#endif
                    for (; c < w; c++) {
                        uint8_t t = dst[c * 4];
                        dst[c * 4] = dst[c * 4 + 2], dst[c * 4 + 2] = t;
                    }
                }
            } else {
                dev_read(g->dev, a, tmp, (size_t)w * 4);
                for (int c = 0; c < w; c++) {
                    uint32_t px = tmp[c];
                    dst[c * 3 + 0] = (uint8_t)(px >> 16), dst[c * 3 + 1] = (uint8_t)(px >> 8), dst[c * 3 + 2] = (uint8_t)px;
                }
            }
        }
        free(tmp);
        return 1;
    }
    for (int r = 0; r < h; r++) {
        int sy = rs.yup ? y + r : rs.h - 1 - (safe ? (int)floor(oy + (y + r + 0.5) * ky) : y + r);
        uint8_t *dst = out + (size_t)r * row;
        for (int c = 0; c < w; c++) {
            int sx = safe ? sa[0] + (int)floor((x + c + 0.5) * kx) : x + c;
            uint32_t px = 0;
            if (sx >= 0 && sx < rs.w && sy >= 0 && sy < rs.h)
                px = *(volatile uint32_t *)dev_ptr(g->dev, fb + (uint32_t)sy * rs.stride + 4u * (uint32_t)sx);
            /* the framebuffer word is 0xAARRGGBB */
            dst[c * ncomp + 0] = (uint8_t)(px >> 16);
            dst[c * ncomp + 1] = (uint8_t)(px >> 8);
            dst[c * ncomp + 2] = (uint8_t)px;
            if (ncomp == 4)
                dst[c * ncomp + 3] = (uint8_t)(px >> 24);
            if (bgra) {
                uint8_t t = dst[c * ncomp];
                dst[c * ncomp] = dst[c * ncomp + 2], dst[c * ncomp + 2] = t;
            }
        }
    }
    return 1;
}

/* what was drawn so far, or the frame before (read_frame) */
void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, GLvoid *pixels)
{
    /* RGB and RGBA bytes, and BGRA (SDL2's renderer reads GL_BGRA as GL_UNSIGNED_INT_8_8_8_8_REV:
     * on this little-endian CPU the bytes B, G, R, A, as GL_UNSIGNED_BYTE gives them); rows
     * GL_PACK_ROW_LENGTH pixels apart when that is set */
    int rev = type == GL_UNSIGNED_INT_8_8_8_8_REV && (format == GL_RGBA || format == GL_BGRA);
    if ((type != GL_UNSIGNED_BYTE && !rev) || (format != GL_RGB && format != GL_RGBA && format != GL_BGRA))
        return;
    int ncomp = format == GL_RGB ? 3 : 4;
    size_t len = g->pack_row_length > 0 ? (size_t)g->pack_row_length : (size_t)w;
    size_t row = (len * ncomp + g->pack_alignment - 1) / g->pack_alignment * g->pack_alignment;
    read_frame(x, y, w, h, ncomp, row, pixels, format == GL_BGRA);
}

/* ------------------------------------------------------------ texture levels */

/* a level's size and the bits of its components as stored (8 for every component of its base
   format; intensity textures are stored as luminance and alpha) */
void glGetTexLevelParameteriv(GLenum target, GLint lvl, GLenum pname, GLint *v)
{
    static const GLint base[] = { [CLASS_RGBA] = GL_RGBA, [CLASS_RGB] = GL_RGB, [CLASS_L] = GL_LUMINANCE,
                                  [CLASS_LA] = GL_LUMINANCE_ALPHA, [CLASS_A] = GL_ALPHA };
    gltex *t = tex_get(g->unit_tex[g->active_unit], 0);
    int has = t && (target == GL_TEXTURE_2D || target == GL_TEXTURE_1D) && lvl >= 0 && lvl < MAX_LEVELS && ((t->has >> lvl) & 1);
    int cls = has ? t->base_class : -1;
    switch (pname) {
    case GL_TEXTURE_WIDTH: v[0] = has ? t->lv[lvl].w : 0; break;
    case GL_TEXTURE_HEIGHT: v[0] = has ? t->lv[lvl].h : 0; break;
    case GL_TEXTURE_INTERNAL_FORMAT:
        v[0] = !has ? 1 : t->pidx[0] ? (t->idx_bits == 1 ? GL_COLOR_INDEX1_EXT : t->idx_bits == 2 ? GL_COLOR_INDEX2_EXT
                                         : t->idx_bits == 4 ? GL_COLOR_INDEX4_EXT : GL_COLOR_INDEX8_EXT) : base[cls];
        break;
    case GL_TEXTURE_INDEX_SIZE_EXT: v[0] = has && t->pidx[0] ? t->idx_bits : 0; break;
    case GL_TEXTURE_RED_SIZE:
    case GL_TEXTURE_GREEN_SIZE:
    case GL_TEXTURE_BLUE_SIZE: v[0] = (cls == CLASS_RGB || cls == CLASS_RGBA) ? 8 : 0; break;
    case GL_TEXTURE_ALPHA_SIZE: v[0] = (cls == CLASS_RGBA || cls == CLASS_LA || cls == CLASS_A) ? 8 : 0; break;
    case GL_TEXTURE_LUMINANCE_SIZE: v[0] = (cls == CLASS_L || cls == CLASS_LA) ? 8 : 0; break;
    default: v[0] = 0; break;
    }
}

void glGetTexLevelParameterfv(GLenum target, GLint lvl, GLenum pname, GLfloat *v)
{
    GLint i;
    glGetTexLevelParameteriv(target, lvl, pname, &i);
    v[0] = (GLfloat)i;
}

/* every texture lives in the texture heap: priorities change nothing */
void glPrioritizeTextures(GLsizei n, const GLuint *textures, const GLclampf *priorities)
{
}

/* GLX as a program finds it without a window system: GL loaders (Warzone 2100's GLee, the GLEW
 * in QuesoGLC) look the entry points up by name with glXGetProcAddressARB; there is no display,
 * so they skip the GLX extensions. */
typedef void (*glx_proc)(void);

glx_proc glXGetProcAddressARB(const GLubyte *name)
{
    void *p = pnd_gl_get_proc((const char *)name);
    if (!p)
        p = dlsym(RTLD_DEFAULT, (const char *)name);
    return (glx_proc)p;
}

glx_proc glXGetProcAddress(const GLubyte *name)
{
    return glXGetProcAddressARB(name);
}

void *glXGetCurrentDisplay(void)
{
    return NULL;
}

const char *glXQueryExtensionsString(void *dpy, int screen)
{
    (void)dpy, (void)screen;
    return "";
}

/* GLEW starts with these: GLX 1.2, the version it needs (a lower one fails its start), and no
 * GLX extensions */
int glXQueryVersion(void *dpy, int *major, int *minor)
{
    *major = 1, *minor = 2;
    return 1;
}

const char *glXGetClientString(void *dpy, int name)
{
    return "";
}
