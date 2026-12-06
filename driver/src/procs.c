/* procs.c - The GL functions a program asks for by name (SDL_GL_GetProcAddress through the SDL
 * driver, glXGetProcAddressARB): the extensions' names and aliases. Compiled without
 * gl_rename.h, so the pointers are the exported entry points (src/gl_entry.c), which go through
 * the driver thread (doc/DRIVER_THREAD.md); the driver's own functions (pndi_) would not. */
#include <string.h>

#include "../include/pinedra_gl.h"

void *pnd_gl_get_proc(const char *name);

typedef struct { const char *name; void *fn; } proc;

#define P(f) { #f, (void *)f }
static const proc procs[] = {
    P(glActiveTexture), { "glActiveTextureARB", (void *)glActiveTexture },
    P(glClientActiveTexture), { "glClientActiveTextureARB", (void *)glClientActiveTexture },
    P(glMultiTexCoord2f), { "glMultiTexCoord2fARB", (void *)glMultiTexCoord2f },
    P(glMultiTexCoord2fv), { "glMultiTexCoord2fvARB", (void *)glMultiTexCoord2fv },
    P(glMultiTexCoord4f), { "glMultiTexCoord4fARB", (void *)glMultiTexCoord4f },
    P(glMultiTexCoord4fv), { "glMultiTexCoord4fvARB", (void *)glMultiTexCoord4fv },
    P(glPointParameterf), { "glPointParameterfARB", (void *)glPointParameterf }, { "glPointParameterfEXT", (void *)glPointParameterf },
    P(glPointParameterfv), { "glPointParameterfvARB", (void *)glPointParameterfv }, { "glPointParameterfvEXT", (void *)glPointParameterfv },
    P(glBlendColor), { "glBlendColorEXT", (void *)glBlendColor },
    P(glBlendEquation), { "glBlendEquationEXT", (void *)glBlendEquation },
    P(glBlendFuncSeparate), { "glBlendFuncSeparateEXT", (void *)glBlendFuncSeparate },
    P(glLockArraysEXT), P(glUnlockArraysEXT), P(glDrawRangeElements), P(glClipPlane), P(glClipPlanef),
    P(glCompressedTexImage2D), P(glSampleCoverage),
    P(glColorTableEXT), P(glColorSubTableEXT), P(glGetColorTableEXT), P(glGetColorTableParameterivEXT),
    P(glGetColorTableParameterfvEXT),
    /* the driver's own (SPEC 4.6, 4.7): GL_PND_ordered_translucency, GL_PND_window_vertices */
    P(glOrderKeyPointerPND), P(glPointSizePointerOES), P(glOrderKeyfPND), P(glOrderParameterfPND), P(glWindowOriginPND), P(glCullMinAreaPND),
    /* OpenGL 1.4's glWindowPos by its extensions' names (ARB_window_pos, MESA_window_pos) */
#define WP(f) { #f "ARB", (void *)f }, { #f "MESA", (void *)f }
    WP(glWindowPos2s), WP(glWindowPos2i), WP(glWindowPos2f), WP(glWindowPos2d), WP(glWindowPos3s),
    WP(glWindowPos3i), WP(glWindowPos3f), WP(glWindowPos3d), WP(glWindowPos2sv), WP(glWindowPos2iv),
    WP(glWindowPos2fv), WP(glWindowPos2dv), WP(glWindowPos3sv), WP(glWindowPos3iv), WP(glWindowPos3fv),
    WP(glWindowPos3dv),
#undef WP
};
#undef P

void *pnd_gl_get_proc(const char *name)
{
    for (size_t i = 0; i < sizeof procs / sizeof procs[0]; i++)
        if (!strcmp(procs[i].name, name))
            return procs[i].fn;
    return NULL;
}
