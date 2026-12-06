# OpenGL on Pinedra

The driver is OpenGL 1.x with the fixed-function pipeline: `glGetString(GL_VERSION)` says
`1.4 Pinedra <driver version>`. Programs written for desktop OpenGL 1.1 to 1.5 (or GL ES 1.1)
mostly run unchanged. There are no shaders: anything with GLSL, ARB programs or GL 2.0+ needs
its fixed-function path (many engines have one: the `gl1` renderers).

`gl-functions.md` (generated from the library) lists every function and extension the driver
has, and what of OpenGL 1.0 to 1.5 is missing.

## Context and frames

- With SDL2: `SDL_GL_CreateContext`, `SDL_GL_SwapWindow`, `SDL_GL_SetSwapInterval`. The window's
  size is the framebuffer's.
- Without SDL: `pnd_gl_open(w, h)`, `pnd_gl_swap()`, `pnd_gl_close()` (`05-driver-calls.md`).
- One context a process, double (in fact up to quadruple) buffered, with depth, stencil and two
  samples a pixel.
- GLX and EGL: the few GLX calls loaders make without a display (`glXGetProcAddress`,
  `glXQueryVersion` and similar) answer, there is no X11 and no EGL.

## What's there

- Immediate mode (`glBegin`/`glEnd`), vertex arrays (`glDrawArrays`, `glDrawElements` with byte,
  short and int indices, `glDrawRangeElements`, `glMultiDrawArrays`, `glLockArraysEXT`), display
  lists, vertex buffer objects (`GL_ARB_vertex_buffer_object`, kept on the CPU side).
- Matrices and stacks, 8 lights, materials, `GL_COLOR_MATERIAL`, normalisation, fog (linear, exp,
  exp2, fog coordinates), user clip planes, `glTexGen`, texture matrices, projective texture
  coordinates.
- Two texture units, `GL_COMBINE` (with `ARB_texture_env_dot3`, `env_add`, `mirrored_repeat`),
  mipmaps, LOD bias, paletted textures (`GL_EXT_paletted_texture`, shared palettes, the OES
  compressed paletted formats), 1D textures, 16-bit internal formats.
- Blending (`glBlendColor`, `glBlendEquation`; `glBlendFuncSeparate` takes the color factors for alpha too, the GPU has one pair: a separate alpha pair needs a second pass with the color mask off), alpha test, depth, stencil,
  scissor, colour and depth masks, polygon offset, dashed lines (`glLineStipple`), the polygon
  stipple (`glPolygonStipple`), the accumulation buffer (`glAccum`, 16 bits a component, on the
  CPU: some milliseconds an operation).
- Reading what was drawn: `glReadPixels`, `glCopyTexImage2D` and `glCopyTexSubImage2D` see the
  frame drawn so far (while depth or stencil is in use in the frame, the frame before). Copies onto
  the window and into RGB and RGBA textures without mipmaps are made by the GPU from a program's
  second frame on.
- Pixels through the raster position: `glDrawPixels`, `glBitmap`, `glCopyPixels` (colour),
  `glRasterPos*`, `glWindowPos*`, `glPixelZoom`.
- Render targets: `GL_EXT_framebuffer_object` and `GL_EXT_framebuffer_blit` (render to a texture),
  on Pinedra's current core.
- GL ES 1.1's point sprites and point size arrays (`GL_OES_point_sprite`, also named
  `GL_ARB_point_sprite`, and `GL_OES_point_size_array`; driver 0.5.62): `glEnable(GL_POINT_SPRITE_OES)`
  with `glTexEnvi(GL_POINT_SPRITE_OES, GL_COORD_REPLACE_OES, GL_TRUE)` gives a point the whole
  texture, its first row at the top; `glPointSizePointerOES(GL_FLOAT, ...)` with
  `GL_POINT_SIZE_ARRAY_OES` sizes each point of `glDrawArrays` and `glDrawElements`. A particle a
  point costs the driver about half of what two triangles do.
- Evaluators (`glMap*`, `glEvalCoord*`). `glRenderMode(GL_SELECT)` is accepted but draws nothing
  and writes no hit records (`GL_FEEDBACK` the same): enough for programs that only switch modes.
- The driver's own extensions for ports of hardware of the late 90s (`pinedra.h`, driver 0.5.44):
  `GL_PND_ordered_translucency` (the driver orders translucent triangles back to front, and cuts
  those deep in depth, in its own thread: `GL_ORDERED_TRANSLUCENCY_PND`, keys of your own by
  `glOrderKeyPointerPND` or `glOrderKeyfPND`), `GL_PND_window_vertices` (vertices as window x, y,
  depth and 1/w, no matrices: `GL_WINDOW_VERTICES_PND`, `glWindowOriginPND`), BGRA colour arrays
  (`GL_ARB_vertex_array_bgra`) and a minimum triangle area (`glCullMinAreaPND`). See
  `09-emulators.md`, and for the ordering `11-ordered-translucency.md`.

## What isn't

- Shaders of any kind, GL 2.0 and later.
- Colour index mode. Pixel rectangles of depth, stencil or colour indices.
- Reading textures back (`glGetTexImage`) and `glGetTexParameter*` (stubs).
- Secondary colour (`GL_EXT_secondary_color`): use a second texture unit or a second pass.
- Occlusion queries, 3D textures, the imaging subset (convolution, histogram, colour tables of
  GL 1.2), anisotropic filtering, compressed textures other than the paletted ones.

A call the driver doesn't support (a stub, or arguments it doesn't take) is ignored and counted:
`PND_STATS=1` prints the count when the program ends.

## Things that differ from a PC driver

- **Precision:** the core's depth buffer is 24 bits, its colours 8 bits a channel. Textures of
  16-bit internal formats (`GL_RGB565`, `GL_RGBA4`, `GL_RGB5_A1`) stay 16 bits, the player can
  have others stored in 16 bits too (`PND_TEX16`).
- **Non-power-of-two textures** are padded or resampled by the driver (the extension says so,
  `ARB_texture_non_power_of_two`), mipmapping them costs a resample.
- **Lines** are drawn as quads of their width (`glLineWidth`, at least one pixel).
- **Two samples a pixel** are on unless the program's environment has `PND_MSAA=0`: `GL_SAMPLES`
  says 2. `glDisable(GL_MULTISAMPLE)` turns them off from the frame after the next swap and
  `glEnable` back on (driver 0.5.49): an anti-aliasing switch in your options takes effect at once.
  Lines and points follow from their next draw. Without the context's multisampling
  (`PND_MSAA=0`) `glEnable` gives none.
- **`glFinish`** and the queries the driver can't answer on your side wait for the driver thread
  (`02-the-gpu.md`): avoid them in the frame loop.
- **The swap** returns early: the driver thread and the core finish the frame while you build
  the next one (`02-the-gpu.md`).

## Getting the fast path

The driver has a fast path (binary32 maths, indexed draws) and an exact one (the reference
model's double precision). Most draws take the fast one by themselves. A draw takes the exact
path when it uses projective texture coordinates (q other than 1). See `09-emulators.md` for
the texture-upload fast path and what makes draws cheap.
