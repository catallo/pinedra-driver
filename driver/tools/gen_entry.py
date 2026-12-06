#!/usr/bin/env python3
"""The GL entry points of the driver thread (doc/DRIVER_THREAD.md), generated from
include/pinedra_gl.h:

    gen_entry.py            writes src/gl_rename.h and src/gl_entry.c

- src/gl_rename.h renames the driver's own GL functions to pndi_gl* (gl_int.h includes it first),
  so the driver's code calls itself directly.
- src/gl_entry.c holds the exported gl* functions. Without the thread (pnd_threaded 0) each calls
  its pndi_ function; with it, it records the call in the queue (src/thread.c): an id, the
  arguments, the memory a pointer argument points to (fixed sizes: FIXED; sizes by the parameter:
  BY_PNAME). The calls in MANUAL are written by hand in src/entry.c as entry_gl*: what has no
  fixed size (vertex arrays and draws, pixels, lists of names), what returns something (queries,
  names) and what keeps the game's side's state. entry_dispatch() executes a recorded call in the
  driver thread.
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..")

# pointer arguments of a fixed count of elements
FIXED = {
    "glClipPlane": 4, "glClipPlanef": 4, "glVertex2iv": 2, "glVertex3iv": 3, "glVertex2sv": 2, "glVertex3sv": 3,
    "glLoadMatrixf": 16, "glLoadMatrixd": 16, "glMultMatrixf": 16, "glMultMatrixd": 16, "glLoadTransposeMatrixf": 16,
    "glColor4fv": 4, "glColor3fv": 3, "glColor4ubv": 4, "glColor3ubv": 3, "glColor4dv": 4, "glColor3dv": 3,
    "glNormal3dv": 3, "glTexCoord2dv": 2, "glVertex3dv": 3, "glVertex2dv": 2, "glMultiTexCoord2fvARB": 2,
    "glNormal3fv": 3, "glTexCoord2fv": 2, "glMultiTexCoord2fv": 2, "glVertex3fv": 3, "glVertex2fv": 2,
    "glVertex4fv": 4, "glTexCoord4fv": 4, "glMultiTexCoord4fv": 4, "glMultiTexCoord4fvARB": 4,
    "glPolygonStipple": 128,
}
# pointer arguments whose count the parameter decides: (expression, the largest count)
BY_PNAME = {
    "glPointParameterfv": ("pname == GL_POINT_DISTANCE_ATTENUATION ? 3 : 1", 3),
    "glFogfv": ("pname == GL_FOG_COLOR ? 4 : 1", 4),
    "glFogiv": ("pname == GL_FOG_COLOR ? 4 : 1", 4),
    "glLightfv": ("pname == GL_SPOT_DIRECTION ? 3 : pname == GL_AMBIENT || pname == GL_DIFFUSE || "
                  "pname == GL_SPECULAR || pname == GL_POSITION ? 4 : 1", 4),
    "glLightModelfv": ("pname == GL_LIGHT_MODEL_AMBIENT ? 4 : 1", 4),
    "glMaterialfv": ("pname == GL_SHININESS ? 1 : 4", 4),
    "glTexParameteriv": ("pname == GL_TEXTURE_BORDER_COLOR ? 4 : 1", 4),
    "glTexParameterfv": ("pname == GL_TEXTURE_BORDER_COLOR ? 4 : 1", 4),
    "glTexEnvfv": ("pname == GL_TEXTURE_ENV_COLOR ? 4 : 1", 4),
    "glTexEnviv": ("pname == GL_TEXTURE_ENV_COLOR ? 4 : 1", 4),
    "glTexGeniv": ("pname == GL_TEXTURE_GEN_MODE ? 1 : 4", 4),
    "glTexGenfv": ("pname == GL_TEXTURE_GEN_MODE ? 1 : 4", 4),
    "glTexGendv": ("pname == GL_TEXTURE_GEN_MODE ? 1 : 4", 4),
}
# written by hand (src/thread.c, entry_gl*)
MANUAL = {
    # returns and outputs
    "glGenLists", "glIsList", "glGetString", "glIsEnabled", "glGetError", "glGetTexEnviv", "glGetTexEnvfv",
    "glGetLightfv", "glGetLightiv", "glGetMaterialfv", "glGetClipPlane", "glGetIntegerv", "glGetFloatv",
    "glGetDoublev", "glGetBooleanv", "glReadPixels", "glGetTexLevelParameteriv", "glGetTexLevelParameterfv",
    "glGetTexImage", "glGetTexParameteriv", "glGetTexParameterfv", "glGetTexGenfv", "glIsTexture",
    "glDrawPixels", "glGetPointerv",
    "glGenFramebuffersEXT", "glDeleteFramebuffersEXT", "glCheckFramebufferStatusEXT", "glGetPolygonStipple",
    "glGenRenderbuffersEXT", "glDeleteRenderbuffersEXT",
    "glIsRenderbufferEXT", "glIsFramebufferEXT", "glGetRenderbufferParameterivEXT",
    "glGetFramebufferAttachmentParameterivEXT",
    "glGenTextures",
    # sizes of their own
    "glCallLists", "glBitmap", "glPrioritizeTextures", "glDeleteTextures", "glTexImage2D", "glTexSubImage2D",
    "glCompressedTexImage2D", "glColorTableEXT", "glColorSubTableEXT",
    # palette queries
    "glGetColorTableEXT", "glGetColorTableParameterivEXT", "glGetColorTableParameterfvEXT",
    # the vertex arrays: kept on the game's side, copied at the draws
    "glVertexPointer", "glNormalPointer", "glColorPointer", "glTexCoordPointer", "glInterleavedArrays",
    "glEnableClientState", "glDisableClientState", "glClientActiveTexture", "glClientActiveTextureARB",
    "glPushClientAttrib", "glPopClientAttrib", "glDrawArrays", "glDrawElements", "glDrawRangeElements",
    "glArrayElement", "glLockArraysEXT", "glUnlockArraysEXT", "glFogCoordPointer", "glOrderKeyPointerPND",
    "glPointSizePointerOES",
    # the unpack state (the size of pixels), glFinish (returns at once), glPointParameterfv (the
    # extent: a trace's count of values)
    "glPixelStorei", "glFinish", "glPointParameterfv",
}

# calls that change the shadow of the state the queries read (src/shadow.c): with the thread,
# shadow_gl* first
SHADOW = {
    "glMatrixMode", "glLoadIdentity", "glLoadMatrixf", "glLoadMatrixd", "glMultMatrixf", "glMultMatrixd",
    "glLoadTransposeMatrixf", "glPushMatrix", "glPopMatrix", "glTranslatef", "glTranslated", "glScalef",
    "glScaled", "glRotatef", "glRotated", "glOrtho", "glOrthof", "glFrustum", "glFrustumf", "gluPerspective",
    "gluLookAt", "glActiveTexture", "glActiveTextureARB", "glBindTexture", "glTexEnvi", "glTexEnvf",
    "glTexEnvfv", "glTexEnviv", "glBlendFunc", "glBlendFuncSeparate", "glViewport", "glLightfv",
    "glPushAttrib", "glPopAttrib", "glNewList", "glEndList", "glDeleteLists", "glCallList", "glListBase",
    # the switches (glIsEnabled, 0.5.33)
    "glEnable", "glDisable",
    # the current colour (GL_CURRENT_COLOR)
    "glColor4f", "glColor3f", "glColor4fv", "glColor3fv", "glColor4ub", "glColor3ub", "glColor4ubv", "glColor3ubv",
    "glColor4d", "glColor3d", "glColor4dv", "glColor3dv",
}

# calls that change nothing when the shadow holds their values already (shadow_same_gl*, inline in
# src/thread.h; src/shadow.c): not recorded then
SAME = {"glMatrixMode", "glLoadMatrixf", "glViewport"}

TYPES = {"GLenum", "GLboolean", "GLbitfield", "GLbyte", "GLshort", "GLint", "GLsizei", "GLubyte", "GLushort",
         "GLuint", "GLfloat", "GLclampf", "GLdouble", "GLclampd"}


def parse():
    h = open(os.path.join(ROOT, "include", "pinedra_gl.h")).read()
    # the library's front (src/front.c, src/buffer.c) is no part of the driver's own calls
    h = h.split("/* ==== the library's front", 1)[0]
    h = re.sub(r"/\*.*?\*/", "", h, flags=re.S)
    out = []
    for rt, name, args in re.findall(r"^([A-Za-z][\w\s\*]*?)\b(glu?[A-Z]\w*)\s*\(([^;]*?)\)\s*;", h, flags=re.M):
        args = " ".join(args.split())
        params = []
        if args != "void":
            for a in args.split(","):
                a = a.strip()
                m = re.match(r"^(const\s+)?(\w+)\s*(\**)\s*(\w+)$", a)   # ** only for calls written by hand
                if not m:
                    sys.exit("cannot parse argument %r of %s" % (a, name))
                params.append({"const": bool(m.group(1)), "type": m.group(2), "ptr": m.group(3) == "*",
                               "name": m.group(4), "decl": a})
        out.append({"ret": " ".join(rt.split()), "name": name, "params": params, "args": args})
    return out


def gen(funcs):
    names = [f["name"] for f in funcs]
    rename = ["/* gl_rename.h - generated by tools/gen_entry.py: the driver's own GL functions are",
              " * pndi_gl* (doc/DRIVER_THREAD.md); the exported gl* are src/gl_entry.c's. */",
              "#ifndef GL_RENAME_H", "#define GL_RENAME_H"]
    rename += ["#define %s pndi_%s" % (n, n) for n in names]
    rename += ["#endif", ""]

    c = ["/* gl_entry.c - generated by tools/gen_entry.py from include/pinedra_gl.h: the exported GL",
         " * functions. Without the driver thread each calls the driver's pndi_ function; with it, it",
         " * records the call in the queue (src/thread.c), and entry_dispatch() executes it in the driver",
         " * thread. Calls without a fixed size, with a result or with state of the game's side are",
         " * src/thread.c's entry_gl*. */",
         "#include <string.h>",
         "",
         '#include "../include/pinedra_gl.h"',
         '#include "thread.h"',
         ""]
    c.append("/* the driver's functions (src/gl_rename.h) */")
    for f in funcs:
        c.append("%s pndi_%s(%s);" % (f["ret"], f["name"], f["args"]))
    c.append("")
    c.append("/* the shadow (src/shadow.c) */")
    for f in funcs:
        if f["name"] in SHADOW:
            c.append("void shadow_%s(%s);" % (f["name"], f["args"]))
    c.append("")
    c.append("/* the entries written by hand (src/entry.c) */")
    for f in funcs:
        if f["name"] in MANUAL:
            c.append("%s entry_%s(%s);" % (f["ret"], f["name"], f["args"]))
    c.append("")
    c.append("enum {")
    c.append("    ID_NONE,")
    for f in funcs:
        if f["name"] not in MANUAL:
            c.append("    ID_%s," % f["name"])
    c.append("};")
    c.append("")
    disp = ["void entry_dispatch(uint32_t id, const void *p)", "{", "    switch (id) {"]
    for f in funcs:
        n, ps = f["name"], f["params"]
        call_args = ", ".join(p["name"] for p in ps)
        if n in MANUAL:
            c.append("%s %s(%s)" % (f["ret"], n, f["args"]))
            c.append("{")
            c.append("    %sentry_%s(%s);" % ("return " if f["ret"] != "void" else "", n, call_args))
            c.append("}")
            c.append("")
            continue
        if f["ret"] != "void" or any(p["ptr"] and not p["const"] for p in ps):
            sys.exit("%s returns something and is not MANUAL" % n)
        ptrs = [p for p in ps if p["ptr"]]
        if len(ptrs) > 1 or (ptrs and n not in FIXED and n not in BY_PNAME):
            sys.exit("%s has pointer arguments without a size rule" % n)
        # the record: the values, then the pointed-to elements
        fields = []
        for p in ps:
            if p["ptr"]:
                k = FIXED[n] if n in FIXED else BY_PNAME[n][1]
                fields.append("    %s %s[%d];" % (p["type"], p["name"], k))
            else:
                fields.append("    %s %s;" % (p["type"], p["name"]))
        if fields:
            c.append("struct a_%s {" % n)
            c += fields
            c.append("};")
            c.append("")
        c.append("%s %s(%s)" % (f["ret"], n, f["args"]))
        c.append("{")
        c.append("    if (!pnd_threaded) {")
        c.append("        pndi_%s(%s);" % (n, call_args))
        c.append("        return;")
        c.append("    }")
        if n in SAME:
            c.append("    if (shadow_same_%s(%s))" % (n, call_args))
            c.append("        return;")
        if n in SHADOW:
            c.append("    shadow_%s(%s);" % (n, call_args))
        if fields:
            c.append("    struct a_%s *r_ = q_alloc(ID_%s, sizeof *r_);" % (n, n))
            for p in ps:
                if p["ptr"]:
                    cnt = str(FIXED[n]) if n in FIXED else "(%s)" % BY_PNAME[n][0]
                    c.append("    memcpy(r_->%s, %s, (size_t)%s * sizeof *%s);" % (p["name"], p["name"], cnt, p["name"]))
                else:
                    c.append("    r_->%s = %s;" % (p["name"], p["name"]))
        else:
            c.append("    q_alloc(ID_%s, 0);" % n)
        c.append("    q_commit();")
        c.append("}")
        c.append("")
        disp.append("    case ID_%s: {" % n)
        if fields:
            disp.append("        const struct a_%s *r_ = p;" % n)
            disp.append("        pndi_%s(%s);" % (n, ", ".join("r_->%s" % p["name"] for p in ps)))
        else:
            disp.append("        (void)p;")
            disp.append("        pndi_%s();" % n)
        disp.append("        break;")
        disp.append("    }")
    disp += ["    default:", "        entry_dispatch_manual(id, p);", "    }", "}", ""]
    c += disp
    return "\n".join(rename), "\n".join(c)


def main():
    funcs = parse()
    rename, entry = gen(funcs)
    open(os.path.join(ROOT, "src", "gl_rename.h"), "w").write(rename)
    open(os.path.join(ROOT, "src", "gl_entry.c"), "w").write(entry)
    print("%d functions, %d by hand" % (len(funcs), sum(1 for f in funcs if f["name"] in MANUAL)))


if __name__ == "__main__":
    main()
