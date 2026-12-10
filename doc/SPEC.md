# Pinedra GPU — Architecture Specification

Version 0.1 (draft) — 2026-10-24
Status: **normative for the reference model** (`model/`). The reference
model is the executable form of this document; where the two disagree, the
disagreement is a bug in one of them and must be resolved before any RTL is
written against it.

---

## 1. Purpose and scope

Pinedra is a clean-room, fixed-function 3D graphics processor for FPGAs. It
implements the rasterization half of the OpenGL ES 1.1 pipeline in hardware:
everything from screen-space triangles with per-vertex attributes down to
pixels in a framebuffer. Geometry transformation, lighting and clipping stay
on the host CPU, where a NEON-class core does them well and where they are not
the bottleneck (see §3).

The first target device is the Intel Cyclone V SE 5CSEBA6U23I7 on the Terasic
DE10-Nano (MiSTer). The architecture is not tied to it: every size in this
document is a parameter with a stated default.

This document specifies **behaviour**: formats, algorithms, rounding, ordering.
It does not specify micro-architecture (pipeline depths, clock domains, cache
organisation) except where behaviour leaks through (§9.4 bin overflow,
§9.12 resolve timing). Those are design notes marked *Implementation note*.

## 2. Conventions

- **Bit notation.** `[h:l]` is an inclusive bit range, bit 0 is the LSB.
  Multi-word structures are little-endian: word 0 at the lowest address.
- **Fixed point.** `Sm.n` is a two's-complement signed number with `m`
  integer bits (including sign) and `n` fraction bits; `Um.n` is unsigned.
  `U0.8` is an 8-bit fraction in [0, 255/255]. "UNORM8" means `U0.8`
  interpreted as the real number `v/255`.
- **Rounding.** `RNE(x)` rounds to the nearest integer, ties to even.
  `RHU(x)` rounds half up: `floor(x + 1/2)`. `TRUNC(x)` is `floor` for
  non-negative `x` and truncation toward zero otherwise, stated per use.
  `SAT_n(x)` saturates to the range of an `n`-bit two's-complement integer;
  `SATU_n(x)` to `[0, 2^n − 1]`; `SATS_n(x)` symmetrically to
  `[−(2^(n−1) − 1), 2^(n−1) − 1]` (so that the magnitude fits `n − 1` bits).
- **binary32.** IEEE 754 single precision, round-to-nearest-even, **no fused
  multiply-add**, **subnormals flushed to zero on input and output**
  (FTZ/DAZ), **zero results carry no sign** (every zero or flushed result
  is +0, and a result that IEEE 754 would make NaN is +0). Every binary32
  expression in this document is evaluated in the written order, one
  rounding per operator, left to right, with parentheses binding as
  written. Division is correctly rounded.
- **mul8(a, b)** for UNORM8 operands is `RNE(a·b / 255)` computed exactly;
  the identity `((t + 128) + ((t + 128) >> 8)) >> 8` with `t = a·b` produces
  this value for all `a, b` in `[0, 255]` and is the intended implementation.
- **Screen coordinates.** Origin at the top-left corner of the framebuffer,
  `x` to the right, `y` down. Pixel `(px, py)` covers the half-open square
  `[px, px+1) × [py, py+1)`. (The host flips GL's bottom-up `y` in the
  viewport transform; see §6.3.)
- **Normative words.** "must" and "is" are normative; "should" is a
  recommendation; *Implementation note* paragraphs are non-normative.

## 3. Requirements

The requirements come from three measured workloads. Each requirement is
tagged with its source so that later changes can be argued.

### 3.1 Workloads

| Tag | Workload | Evidence |
|---|---|---|
| W-DEMO | 118 small OpenGL demo programs | Census 2026-08-19: 63/117 hacks CPU-emit-bound on the predecessor GPU (CPU setup time ≈ 0.3–0.6 ms per 1000 command words; worst case 163 ms CPU vs 20 ms GPU per frame) |
| W-Q2 | Quake II: Yamagi `gl1`/GLES1 renderer, Q2PRO GL 1.1 / ES 1.1 tier | Both are maintained fixed-function paths; multitexture (lightmaps), alpha test, polygon offset, vertex arrays, 16-bit depth requested |
| W-DX | Descent: DXX-Rebirth (`opengles` build, libGLES_CM), Descent 3 v1.5.0 (GL 1.x, `ARB_multitexture`) | Fixed-function, paletted source art, vertex arrays |
| W-Q3 | Quake III Arena: ioquake3 `opengl1` renderer, demo data | Census 2026-10-29 (doc/WORKLOADS.md): shaders drawn stage by stage with depth `EQUAL`, 112 state packets a frame (twice Quake II), 3.2–3.8 shaded pixels per screen pixel, a user clip plane for portal views |
| W-GLX | GLExcess: Paolo Martella's 2001 OpenGL demo (GPL v2 source of 2003; GLUT, GLU) | Census 2026-11-05 (doc/WORKLOADS.md): immediate mode throughout, generated texture coordinates (mostly sphere maps) in six of its twelve scenes, fog, lighting, additive blending in most passes |

### 3.2 Functional requirements

| ID | Requirement | Source |
|---|---|---|
| F1 | Triangle setup in hardware from per-vertex screen-space data; the host never computes plane equations or edge slopes. | W-DEMO |
| F2 | OpenGL fill convention: shared edges rasterize each sample exactly once, without gaps or double hits, in all orientations; subpixel precision ≥ 1/16 px at sample positions. | all |
| F3 | Guard-band rasterization: vertices anywhere in ±8192 px without host clipping in x/y. The host clips only against near and far planes (`w > 0`, `0 ≤ z ≤ 1`) and the application's user clip planes (F15); where GL would clip at the viewport's edges the scissor cuts instead: the host keeps the scissor registers at the application's scissor box cut to the viewport for draws (D26). | W-DEMO (predecessor's ±1024 window forced full host clipping) |
| F4 | Perspective-correct interpolation of texture coordinates and fog; colors screen-linear, as GL ES 1.1 §3.5 permits (D28, 2026-11-17; until then colors were perspective-correct too, D7). | all |
| F5 | Two texture stages with the full GL ES 1.1 `TexEnv` including `GL_COMBINE` (`DOT3` included). | W-Q2, W-DX (lightmap × base) |
| F6 | Texture filters: nearest, bilinear, all four mipmap modes, trilinear; wrap modes repeat, clamp-to-edge, mirrored repeat; texture sizes 1…2048, power of two. | all |
| F7 | Texture formats: RGBA8888, RGB565, RGBA5551, RGBA4444, L8, A8, LA88, P8 (8-bit palette into RGBA8888). | W-DX (palettes), W-Q2 |
| F8 | Depth: 24-bit, all eight compare functions, write mask, polygon offset. | W-Q2 (requests 16; 24 avoids the predecessor's precision defects) |
| F9 | Stencil: 8-bit, full GL ES 1.1 operations and masks. | forward-looking (Descent 3 / Quake engines use stencil shadows) |
| F10 | Blending: all GL ES 1.1 source/destination factors, equation ADD, plus SUBTRACT / REVERSE_SUBTRACT (OES_blend_subtract); logic ops; color write mask. | all |
| F11 | Alpha test with all eight functions; fog (per-vertex factor); scissor. | W-Q2 |
| F12 | Multisampling: 2 samples per pixel (D29, 2026-11-17; 4 until then), alpha-to-coverage, sample coverage; resolved on write-out. | W-DEMO (quality), cheap in a tile architecture |
| F13 | Framebuffer RGBA8888, any size up to 2048 × 2048 (edge tiles may be partial). Required render sizes are the display modes of the target platform from 480p up: 640 × 480 (480i and 480p), 800 × 600, 1024 × 768, 1280 × 720, 1280 × 1024 and 1920 × 1080 (revised 2026-10-24, D15). | all; the MiSTer framework scans out every mode up to 1080p |
| F14 | In-order semantics: per pixel, fragment operations happen in primitive submission order; a fence after a frame guarantees the framebuffer is complete. | all |
| F15 | User clip planes: six (GL ES 1.1 §2.11 asks for one, desktop GL for six), kept in eye coordinates as GL defines them. The host clips against them before near and far (D21); the GPU sees only clipped triangles. | W-Q3 (portal views) |
| F16 | Texture coordinate generation (desktop GL 1.x §2.11.4; not in GL ES 1.1): `OBJECT_LINEAR` and `EYE_LINEAR` for s, t, r and q, `SPHERE_MAP` for s and t, per texture unit, eye planes kept in eye coordinates. The host generates the coordinates per vertex before the texture matrix (D23); the GPU sees only texture coordinates. | W-GLX (environment maps) |

### 3.3 Performance requirements

| ID | Requirement | Source |
|---|---|---|
| P1 | ≥ 800 k triangles/s sustained setup rate at the design clock (100 MHz, D16). | W-Q2: ≈ 5 k triangles × 60 Hz = 300 k/s; W-DEMO peak ≈ 150 k/s |
| P2 | ≥ 200 M shaded pixels/s with one bilinear texture stage and ≥ 100 M with two stages or trilinear, at the design clock; the texture unit keeps pace with the rasterizer (one quad per two clocks, 800 M samples/s). Revised 2026-10-24 (D13); the first draft budgeted a quarter of this at 62.5 MHz. | Measured shading overdraw (doc/WORKLOADS.md, five frames each): W-DX 2.6 to 3.9 shaded pixels per screen pixel with one stage (mean 3.2), W-Q2 2.0 to 3.1 with two stages (mean 2.5). At 1024×768×60 that is 150 M and 118 M shaded pixels/s. |
| P3 | Host cost per vertex ≤ 40 bytes written to memory, no per-triangle host arithmetic. | W-DEMO |
| P4 | Early depth rejection: a pixel whose covered samples all fail the depth test against the tile as it stands is not shaded, and a quad without a surviving pixel costs no texture cycles. No behavioural effect (§9.10.8). | W-Q2 draws its world roughly front to back: 11 to 37 % of its shaded pixels and 14 to 42 % of its quads fail the depth test (doc/WORKLOADS.md); W-DX draws back to front and gains nothing |
| P5 | Write-out ≥ 125 M pixels/s: a full-frame resolve of 1920 × 1080 at 60 Hz, which at the design clock still needs two pixels per clock (one would give 100 M). The tile load (§4.3) is skipped for tiles that begin with a full clear, so a cleared 1080p frame costs one pass, not two. | F13 at 1080p60 (D15) |

### 3.4 Non-goals (v0.1)

- Programmable shading. (Excludes Descent 3 `main`, D2X-XL.)
- Hardware transform and lighting.
- Render-to-texture other than by copying the resolved framebuffer.
- Non-power-of-two textures, 3D textures, cube maps, compressed formats
  other than driver-side decompression.
- 50 Hz or variable refresh (scanout is outside this document).

## 4. System architecture

### 4.1 Host / GPU split

```
HOST (CPU, driver = OpenGL ES 1.1 library)       PINEDRA (FPGA)
───────────────────────────────────────────      ───────────────────────────────────
matrix stacks, transform, lighting,              command processor (ring in DDR3)
user-plane and near/far clipping, w divide,      vertex fetch (streamed arrays)
viewport mapping, fog factor per vertex,         triangle setup (binary32 → planes)
flat-shading provoking vertex, texgen,           binning into 32×32 tiles
points/lines → triangles, display lists,         per tile: Pineda raster in 2×2 quads
texture upload + format conversion + mips,       plane evaluation, 1/w division
palette decompression, state tracking            texture unit ×2 stages, trilinear
                                                  TexEnv, fog, alpha test
write vertex ring + command ring,                 scissor, stencil, depth, blend, masks
ring doorbell, wait on fences                     MSAA resolve → RGBA8888 framebuffer
```

### 4.2 Memory regions (all in host-visible DRAM)

| Region | Written by | Read by | Content |
|---|---|---|---|
| Command ring | host | GPU | packets (§7) |
| Vertex ring | host | GPU | vertex arrays (§6), index arrays |
| Texture heap | host | GPU | texture levels and palettes (§8) |
| Framebuffers | GPU (resolve) | scanout, host (readback) | RGBA8888 |
| Fence words | GPU | host | 32-bit sequence numbers |
| Bin heap | GPU | GPU | per-tile primitive lists (private, §9.4) |

Base addresses and sizes are registers (§7.3). There is no fixed memory map
in this document; the MiSTer integration fixes one in `core/`.

### 4.3 Frame model

A frame is: optional `CLEAR`, any number of state changes and draws, then
`FRAME_END`. Draws are binned, not rendered, until `FRAME_END` (or a bin
overflow, §9.4). At `FRAME_END` every tile is rendered in submission order,
resolved and written to the color framebuffer. A `FENCE` issued after
`FRAME_END` completes only after the last tile has been written.

**Frames in flight.** The GPU does not wait at `FRAME_END` for the frame to
render: it goes on with the packets that follow and bins the next frame
meanwhile (D19). Frames still render one after another, in submission order,
so a frame whose tiles load the framebuffer sees what the frame before wrote.
Everything a frame renders with is fixed when its packets are consumed: its
framebuffer (`SET_FB`, `FB_CONFIG`), its `DISCARD`, and the state snapshot of
every primitive (§7.3). Nothing the host can observe changes, except that
`CMD_HEAD` may pass a `FRAME_END` before that frame is in memory; the fence
after it still waits for the frame (§9.13).

**Multisampling is a frame's (D49).** A frame renders with `FB_CONFIG` as it
stands at the frame's first record; a change later in the frame is undefined,
and the driver never makes one. The driver writes it at the start of every
frame, before anything of it: multisampled while the context was made with
multisampling and `GL_MULTISAMPLE` is on. `glEnable` and
`glDisable(GL_MULTISAMPLE)` therefore change the triangles' samples from the
frame after the next swap; lines and points follow from their next draw (D40).
`GL_SAMPLE_BUFFERS` and `GL_SAMPLES` keep answering the context's setting.

**Frames that are not shown (D25).** A frame whose `FRAME_END` carries
`OFFSCREEN` (§7.2) is rendered like any other, but an implementation with a
screen keeps showing the frame it showed before. Two uses: a frame that
renders into a surface of its own, to be bound as a texture afterwards
(§8.2, format 8: a render target), and a part of a picture that a later
frame without `DISCARD` goes on with in the same framebuffer, after such a
frame in between.

**Color persists, depth and stencil do not.** When a tile is first touched
in a frame, its color samples are loaded from the framebuffer (every sample
of a pixel takes the pixel's stored RGBA), so partial clears, scissored
draws and applications that draw incrementally without clearing see GL
framebuffer semantics. A frame whose `FRAME_END` carries `DISCARD` (§7.2)
does not load: its touched tiles start with every color sample 0. GL
leaves the back buffer undefined after a buffer swap, so the driver sets
`DISCARD` on frames that follow a swap (D18); a frame ended for a
framebuffer read (§4.4) never carries it. Asked to keep the back buffer
(D39), the driver starts each frame with the frame before it: that
framebuffer, bound as a texture (format 8), drawn over the window. Depth and stencil live only in tiles; there is no
depth/stencil surface in memory, and their contents after `FRAME_END` are
undefined: an application must clear them each frame (all known workloads
do). `CLEAR` outside a frame (before the first draw) is the normal way to
initialize them; a `CLEAR` in the middle of a frame is honoured in order
(it is binned like a primitive covering the scissor rectangle).

*Implementation note:* the load is skipped when the tile's first record is a
`CLEAR` of the color buffer that covers the whole tile with a full color
mask, which is the common case. Under `DISCARD` nothing is loaded: a tile
whose first record is a `CLEAR` of the whole tile (any buffers, any masks)
starts with that clear, any other tile with a sweep that writes the fresh
values. Loading a resolved pixel into both samples
loses the sub-pixel coverage of the previous frame's edges; only frames that
neither clear nor overdraw a region can observe this.

### 4.4 Host obligations under deferred rendering

Because nothing is drawn before `FRAME_END`, every memory object a frame
references must stay unchanged until the fence after that `FRAME_END` has
been observed. The driver, not the GPU, guarantees this:

- **Vertex and index data** are written once per frame into a ring and never
  modified; the ring is recycled only after the frame's fence.
- **Textures and palettes** are copy-on-write: if the application modifies a
  texture (`glTexImage2D`, `glTexSubImage2D`, palette change) that has already
  been referenced by a draw of a frame whose fence the driver has not yet
  observed (the current frame, or the one before it, which may still be
  rendering, §4.3), the driver allocates new storage for the new contents and
  binds that for subsequent draws; the old storage stays valid until that
  frame's fence. Quake II updates its dynamic
  lightmaps this way every frame, so this path is normal, not exceptional.
- **Framebuffer reads** (`glReadPixels`, `glCopyTexImage2D`,
  `glCopyTexSubImage2D`, `glCopyPixels`) end the part of the frame drawn
  so far (a `FRAME_END` that is not shown) and, where the CPU reads, wait at
  a fence; drawing then continues in a new part whose tiles load the color
  that the first part produced (§4.3), so the application sees ordinary GL
  behaviour at the cost of a flush. While the part holds depth or stencil
  values a later draw could test against, a read takes the frame before
  instead (no depth or stencil survives the end); copies into a texture
  and onto the color buffer are made by the GPU where it can read the
  surface (D41).
- **Depth and stencil** are not preserved across `FRAME_END` (§4.3). An
  application that draws over several frames without clearing depth would
  need a depth surface in memory. This is not supported in v0.1; a possible
  extension is an optional per-frame tile depth/stencil spill and reload
  (16 bytes per pixel at 2× MSAA), which would also give such programs
  correct results at a bandwidth cost. Listed under open questions.

The command ring itself is likewise consumed asynchronously; the host may
only overwrite ring words that `CMD_HEAD` has passed.

### 4.5 Determinism

Given the same memory contents and command stream, the framebuffer result is
bit-identical across runs, implementations and the reference model. No stage
may depend on timing, cache state or bin-overflow decisions for its
*results* (only for its *speed*).

### 4.6 Ordered translucency by the host (D45)

**Status: implemented in driver 0.5.44, in the model and the C driver
(2026-11-22); a trial in a program is pending. The names as drafted; the
enumerants below. D48 (the parts' budget with `GL_ORDER_PARTS_PND`, t and
s unrounded, nothing drawn wholly beyond the surface, the contract below):
driver 0.5.47 (2026-11-23).**

Some hardware of the late 1990s orders translucent polygons by itself
before it draws them, so the programs written for it submit them in any
order. A port to GL must order them on the CPU, and in a busy scene that
costs its thread several milliseconds a frame (about 5 ms at 800 MHz for
3,500 triangles, measured in one such port). The host driver can take that
work into its own thread, which runs beside the program's on the other
core and has time to spare in such scenes. Nothing changes on the GPU: the
driver draws the triangles in the order below, each with the state it was
drawn with. A program that never asks for it is not affected.

**Interface.**

- The capability `GL_ORDERED_TRANSLUCENCY_PND` (`glEnable`, `glDisable`,
  `glIsEnabled`, the enable attribute group). Triangles drawn while it is
  on (from `GL_TRIANGLES`, strips, fans, quads and polygons, filled; from
  arrays, immediate mode and display lists alike) are not drawn at once:
  the driver keeps each with the state it was drawn with and draws the
  collected set in the order below when the capability goes off (also by
  `glPopAttrib` or a display list). Points, lines and polygons drawn as
  lines or points are drawn at once, and so is what the driver draws of its
  own (its overlay, pixel rectangles, copies). A read of the framebuffer
  (`glReadPixels`, `glCopyTexImage2D`, `glCopyTexSubImage2D`,
  `glCopyPixels`, `glAccum`, `glBlitFramebufferEXT`), `glFinish`, a swap
  and a change of the surface drawn into (a framebuffer object bound) draw
  the set collected so far first, then go on as usual; the capability stays
  on, and later triangles form a new set. A clear does not end a set. The
  set's triangles are those the filled primitives are made of, after the
  clipping of clip-space vertices (each triangle of a clipped polygon's fan
  is one); a triangle not drawn at all (a window-space corner with an rhw
  or a coordinate that may not be drawn, §4.7; the minimum area) is none, while one without area or
  culled is.
- The **key** of a vertex: a value that is linear on the screen and grows
  toward the viewer, as 1/w does. By default it is 1/w of the vertex's clip
  coordinates (binary32). A program that has its own (a port that computes
  1/w itself, and wants exactly its values) gives them per vertex in a
  client array: `glOrderKeyPointerPND(GLenum type, GLsizei stride, const
  void *pointer)` (type `GL_FLOAT`; another type is not taken) and the
  client state `GL_ORDER_KEY_ARRAY_PND` (the client attribute group);
  `glOrderKeyfPND` sets the current key (the current attribute group) for
  immediate mode, and for array draws without the key array, as GL's
  current values are. Until it is set, a vertex's key is its 1/w. Display
  lists hold `glOrderKeyfPND` and the parameters' calls, and an array draw
  compiled into one keeps its keys. A vertex made by clipping has 1/w as its
  key where both ends of its edge have; else its key is ka + (kb − ka) × s
  with s = t × wb / w, in binary64 and rounded to binary32 (t the clipping's
  parameter from end a to end b, wb and w the clip w of b and of the new
  vertex, a 1/w key as binary32): a value linear on the screen, as 1/w is;
  NaN where w is 0.
- Parameters, `glOrderParameterfPND(GLenum pname, GLfloat value)` and
  `glGetFloatv`: `GL_ORDER_SHALLOW_PND` (1.25), `GL_ORDER_DEEP_PND`
  (1.05), `GL_ORDER_CUTS_PND` (32; 0 turns cutting off),
  `GL_ORDER_PARTS_PND` (1024: the parts a set's cuts may make at least,
  step 4; D48), each kept as the binary32 value given (a triangle with m
  cuts keeps at most the limit when m ≤ it); they are in no attribute
  group.
- Enumerants, of a block no GL header uses: `GL_ORDERED_TRANSLUCENCY_PND`
  0x1D100, `GL_ORDER_KEY_ARRAY_PND` 0x1D101, `GL_ORDER_SHALLOW_PND`
  0x1D102, `GL_ORDER_DEEP_PND` 0x1D103, `GL_ORDER_CUTS_PND` 0x1D104,
  `GL_ORDER_PARTS_PND` 0x1D106 (and §4.7's `GL_WINDOW_VERTICES_PND`
  0x1D105). The extension string names `GL_PND_ordered_translucency`.

**The order.** Everything in binary32 unless said otherwise. A triangle's
corners are what the driver would pack of them (§6.1), as binary32: window
x and y on the surface (x from the left, y counted down from the top row;
up on a render target, whose rows run up), the window depth and the rhw as
packed (with |q|, §6.3), the texture coordinates as packed (divided by q,
scaled for a padded texture; a draw with one texture has 0 for the
second), the color and fog bytes (a flat-shaded triangle has its provoking
vertex's on every corner), and each corner's key. The set is drawn from
these values: a triangle of a set lands where it would have been drawn at
once unless its window values were not binary32 already (from clip
coordinates: within a 256th of a pixel). For a set of n triangles, in the
order they were drawn:

1. A key is **usable** when it is greater than 0 and less than 10^30 (no
   NaN). A triangle with a key that is not usable has the order value 0
   and is neither shallow nor deep. Else its range is kmin, kmax (the least
   and the greatest of its three keys), its **order value** (kmin + kmax)
   × 0.5, its **box** the least and greatest window x and y of its
   corners. It is **shallow** when kmax ≤ kmin × shallow, **deep** when
   kmax > kmin × deep (it can be both).
2. **Groups of shallow triangles.** The shallow triangles are ordered by
   kmin, then by kmax (by their bits, which order positive values as
   their values), keeping their drawn order among equals. In that order
   each joins the group made last when its kmin ≤ the group's kmin × 1.001
   and |its kmax − the group's kmax| ≤ the group's kmax × 0.001: the
   group's box becomes the smallest that holds both boxes, its kmax the
   greater; else it starts a new group with its own kmin, kmax and box.
   Comparisons of boxes take −0 as 0; a NaN fails every comparison.
3. **The cuts of a deep triangle.** A deep triangle that draws nothing
   (zero area on the 1/256 grid of its corners as packed, or a corner that
   is not finite; or culled, §9.3.2, by the CULL register it was drawn
   with) is not cut. Else
   the groups whose kmin is greater than the triangle's kmin / shallow and
   less than its kmax are taken in their order; for each whose box meets
   the triangle's box (closed intervals), its kmin is a cut when it lies
   strictly between the triangle's kmin and kmax, and so is its kmax when
   it differs from its kmin and lies strictly between. At most 2n − 1 cuts
   are taken, the first ones (a limit that cannot bind: the deep triangle's
   own group brings none, and n − 1 groups at most bring two each). The cuts
   are sorted ascending and thinned: a cut is dropped when it is not greater
   than the last one kept × 1.001.
4. **Cutting.** The parts' budget is the limit L, the larger of
   `GL_ORDER_PARTS_PND` and n / 2 + 256 (a real number; a value of the
   parameter that is not greater, or a NaN, leaves n / 2 + 256; D48). The
   deep triangles are cut in their drawn order, while the parts made so far
   are fewer than L, each only when it keeps at most `GL_ORDER_CUTS_PND`
   cuts and its parts would stay within that budget (2m + 1 more for m
   cuts): the parts are counted as the triangles of their fans, those step
   5 leaves undrawn too (a triangle cut at m cuts makes 2m + 1, fewer where
   a corner lies on a cut), and a triangle with m cuts is cut when the parts
   made so far + 2m + 1 ≤ L. The triangle (a flat-shaded one with its
   provoking vertex's colors on every corner) is cut at its cuts in
   ascending order: at each cut c the polygon left is split into the part
   with keys ≤ c and the part with keys ≥ c (a vertex at c goes to both),
   and the first, when it has three corners or more, is a part; what is
   left after the last cut is the last part. A part's polygon is a fan from
   its first corner, each of its triangles with the order value (least key
   + greatest key) × 0.5 of the polygon's corners. An edge from a to b is
   cut in window space, with a the end of the smaller key (at equal keys the
   smaller window x, then y), in binary64 and each result rounded to
   binary32, t and s not (D48): t = (c − ka) / (kb − ka);
   the new vertex's window x, y, z and rhw are a + t × (b − a), its key is
   c; every other attribute (the texture coordinates as packed, the colors
   and the fog factor as packed) is a × (1 − s) + b × s with s = t × kb / c
   (perspective-correct where the key is 1/w), the bytes of the colors and
   the fog factor rounded to the nearest (halves up) and clamped. (The fog
   factor, not a fog coordinate: the factor is what a vertex carries, and
   the GPU interpolates it across the triangle as the part's corners do.)
5. **Drawing.** The triangles not cut and the parts are drawn by
   ascending order value, a stable sort: among equal values in the drawn
   order, a triangle's parts in its place, in the order they were made;
   but a triangle or a part whose three corners all lie beyond one edge of
   the surface (on the framebuffer: every x below the surface's left edge,
   every x above its right edge, every y above its top or every y below its
   bottom; the window's rectangle where the driver places the window;
   compared as binary32, a NaN beyond none) is not drawn: it covers no
   sample (every sample lies a quarter pixel inside its pixel, §9.5.1, a
   corner within 1/512 pixel of where it is, §5.1). It takes part in steps 1
   to 4 as any other (D48).
   Each is drawn with the state its triangle was drawn with: the draw
   registers (`SCISSOR_MIN` to stage 1's `TEXENV` color), the textures
   bound for the stages it textures, its batch's format and flags. After
   the set the registers are as they were before it. A texture is bound as
   it was when the triangle was drawn: one changed while the set is
   collected (`glTexImage2D`, `glTexSubImage2D`, a palette; a program that
   reuses the tiles of a texture pool between its draws) draws the earlier
   triangles with its older image, which stays in memory until the frame
   has been drawn, as for any draw before a change (§4.4).

The result is defined to the bit, so the model and the C driver make the
same packets (§11). With window-space vertices (§4.7) and 1/w as the key,
the boxes, keys and cut corners are the program's own values, so a program
that ordered the same set on the CPU by this rule gets the same triangles
from the driver. From clip-space vertices the window values are the
driver's (§6.3), which can differ in rounding from a program's own.

**What a program hands over, and what it gets (D48).** The order
approximates hardware that sorts each pixel's translucent fragments (far
to near by 1/w, those at one depth in the order sent); it is not that.

- *The program* draws, under the capability, every translucent triangle
  it wants drawn, in its submission order (the order such hardware breaks
  ties in), after its own culling: a triangle it would not draw is not in
  the set. Its keys, where it gives them, are its 1/w or another value
  linear on the screen that grows toward the viewer. Its opaque geometry
  it draws as usual, before the set.
- *The driver* orders the set by the steps above, with the limits of the
  parameters: triangles whose key range is not deep are ordered by the
  middle of their range; deep ones are cut at the depths of the groups of
  shallow triangles in front of and behind them (no more than
  `GL_ORDER_CUTS_PND` cuts a triangle), within the parts' budget, and their
  parts ordered as triangles. What lies wholly off the surface it does not
  draw.
- *It does not* sort fragments by pixel; know triangles it is not given
  (nor make up for a program's culling, of any kind); cut a deep triangle
  at the depths of other deep triangles; or reorder triangles of equal
  order value (they keep the order sent).
- *How close that comes.* Where the triangles that overlap on the screen
  lie apart in depth, or are shallow and the deep ones among them are cut,
  every pixel's fragments come in the hardware's order. They do not where
  two triangles intersect or overlap in a cycle; where deep triangles
  overlap each other in depth (each ordered by its middle); and where a
  deep triangle stays whole because it wants more cuts than allowed or the
  budget is spent. The budget lets every set make at least 1,024 parts, so
  small sets are cut wholly; large ones n / 2 + 256 (D48 has the measured
  errors and costs).

**Cost and where it runs (informative).** The program's thread records the
draws as usual. The driver's thread collects the set and orders it when
the set ends, while the program makes its next frame. Drawing in sorted
order switches state between triangles of different draws: those switches
cost what the program's own sorted drawing costs now. When the capability
is off, one flag test per draw. The C driver's search for a deep
triangle's cuts takes the groups' kmin in their ascending order, each
kmax from a min-heap at its place, and thins the cuts as they come; since
thinning keeps no fewer cuts of a set than of any part of it, the search
stops once they are more than the limit or the budget takes (D45). Its time
grows with the deep triangles times the groups in their key range. The
budget bounds the parts a set adds to the triangles drawn: at most the
larger of `GL_ORDER_PARTS_PND` and n / 2 + 256 (D48 measures what a part
costs); a program that draws many small sets a frame pays it for each.

### 4.7 Window-space vertices (D45)

**Status: implemented in driver 0.5.44, in the model and the C driver
(2026-11-22); a trial in a program is pending. The names as drafted;
`GL_WINDOW_VERTICES_PND` is 0x1D105, and the extension string names
`GL_PND_window_vertices` and `GL_ARB_vertex_array_bgra`. Triangles past
the guard band cut at it (D47): driver 0.5.46, in the model and the C
driver (2026-11-23).**

A program that computes its vertices' screen positions itself (a port of a
game whose hardware took screen coordinates, as many of the 1990s did)
has had to turn them back into clip coordinates for GL, which the driver
then transforms, divides and maps to the screen again: work on both
threads that gives back the values the program had. Under this
capability the program hands the window values over as they are.

- The capability `GL_WINDOW_VERTICES_PND` (the enable attribute group, as
  every capability). While it is on, a vertex's position (x, y, z, w), from
  arrays, `glVertex4f` or display lists, is read as window coordinates: x
  and y in pixels of the surface drawn into, z the window depth in [0, 1]
  (as after the depth range), w the reciprocal of the vertex's clip w (rhw,
  the 1/w that perspective-correct interpolation weighs by).
  `glWindowOriginPND(GLenum origin)`: `GL_LOWER_LEFT` (0x8CA1, the default,
  GL's window coordinates) or `GL_UPPER_LEFT` (0x8CA2, y counted down from
  the top row); in no attribute group, listed in display lists. Where the
  driver maps the program's window onto a framebuffer of another size or
  place (a replay's scale, a CRT's visible area, 240p), the window
  coordinates are mapped as the viewport is. The raster position stays
  GL's (`glWindowPos` gives window ones).
- What does not apply: the modelview and projection matrices, the
  viewport (nor its cut of the scissor, D26) and the depth range,
  lighting, texture coordinate generation, user clip planes and clipping
  against the view volume. The texture matrix applies. Fog takes the fog
  coordinate where its source is `GL_FOG_COORDINATE`, else the distance
  1/rhw, and so does a point's size attenuation. A polygon drawn as lines
  or points (`glPolygonMode`) takes its face from its window positions.
- A triangle is not drawn when one of its corners has an rhw that is not
  greater than 0 or not less than 10^30, or a coordinate that is not
  finite; nor when a corner outside the guard band (below) lies 2^127
  pixels or more from the surface's origin in x or y on the framebuffer, or
  has an rhw less than 2^−126 (D47: binary32's normal range, which the
  ordered set's corners and the rhw the GPU takes keep to, and which keeps
  the cut's homogeneous points far from binary64's limits).
- A triangle with a corner whose x or y on the framebuffer, rounded to the
  1/256 grid, is 8192 pixels or more from the surface's origin (outside the
  guard band of D2, the range §5.1's positions have) is cut where triangles
  from clip coordinates are cut, at ±8000 pixels on the framebuffer
  (D47). Its corners stand for the homogeneous points (x·w, y·w, z·w, w)
  with w = 1/rhw, x, y and z as drawn (on the framebuffer; z clamped to
  [0, 1]), binary64; the four planes cut the polygon in these coordinates
  as they cut clip coordinates; a new corner's colors, texture coordinates,
  fog and key are interpolated with the cut's parameter, as for a vertex
  made by clipping clip coordinates (its key by §4.6's rule for such a
  vertex, a 1/w key being the corner's rhw); its window values are its
  point divided by its w (z clamped to [0, 1]), its rhw 1/w; the polygon is
  drawn as a fan of triangles. A triangle with every corner inside the band
  is drawn as it was. (Until 2026-11-23 such a triangle was not drawn at
  all.) Where the text leaves the arithmetic open (decided with 0.5.46):
  the planes in the order x ≥ −8000, x ≤ 8000, y ≥ −8000, y ≤ 8000, each
  over the polygon in its order (Sutherland–Hodgman), a corner inside a
  plane (its distance d ≥ 0: x·w + 8000·w, 8000·w − x·w, and the same in
  y) kept as it is; the edge from p to q crossing a plane gives the corner
  at t = d_p / (d_p − d_q), every value of it p × (1 − t) + q × t in
  binary64 (not p + (q − p) × t as clipping has it: a window-space
  triangle's w can differ by far more than 2^53 between its corners, where
  that form can give a w of 0); the fog is the factor a vertex carries (from
  its fog coordinate or the distance 1/rhw), interpolated, not computed
  again from the new corner's distance (unlike a vertex made by clipping
  clip coordinates, D50: every w here is positive).
- The face: the cut keeps the triangle's part on the screen (every w is
  positive), so its fan's triangles face as the triangle does; each is
  culled by the GPU on its positions as packed (§9.3.2), as a clipped
  polygon's fan is. Lighting does not apply, so two-sided lighting has
  nothing to choose; a polygon drawn as lines or points takes its face from
  its window positions as given and draws no edge or point with a vertex
  outside the band (below).
- Under ordered translucency (§4.6) such a triangle is one triangle of
  the set: it is ordered, and cut at the depths of the triangles in front
  of it, with its corners as given; the parts that come out of that are
  cut at the band as they are drawn. A program that orders its triangles
  on the CPU by §4.6's rule therefore still gets the same triangles from
  the driver. Its corners in the set are its values as given, as binary32
  (finite: within 2^127). In §4.6 step 3 its area on the 1/256 grid is
  that of its corners as given, exactly (positions of up to 136 bits). As
  the set is drawn, such a triangle left whole and each part cut from one
  are cut at the band as above, from the values the set keeps (§4.6: the
  rhw as packed, with |q|, the texture coordinates as packed, the color and
  fog bytes): w = 1/rhw, the cut in binary64; a new corner's x, y, z, rhw
  and texture coordinates rounded to binary32, its bytes rounded to the
  nearest (halves up, as §4.6's cuts) and clamped; its key is not kept
  (the order is made). A part with every corner inside ±8000 pixels comes
  out as it is.
- The host computes what §6.3 lists from these values directly: x_s = x,
  y_s = H − y (`GL_UPPER_LEFT`: y), z_w = z, rhw = w, each rounded as there.
- Points and lines are drawn from the same window values; a point or a
  segment with a vertex that may not be drawn (an rhw or a coordinate as
  above, or a position outside the band) is not.

Two additions that such programs need, under the capability or not:

- **Colors in BGRA order** (`GL_ARB_vertex_array_bgra`): `glColorPointer`
  with size `GL_BGRA` and type `GL_UNSIGNED_BYTE` takes each color's bytes
  as blue, green, red, alpha, which is the memory order of a 32-bit
  0xAARRGGBB value on a little-endian CPU. With another type such an array
  gives no color (the current one stands).
- **A minimum area**, `glCullMinAreaPND(GLfloat a)` (the polygon
  attribute group, 0 by default; listed): a triangle of a filled polygon
  whose cross product |(b − a) × (c − a)| of its window positions on the
  framebuffer (binary64, before the rounding to the 1/256 grid; each
  triangle of a clipped polygon's fan on its own; a window-space triangle
  as given, before it is cut at the band) is less than a is not
  drawn, whatever the face culling. A value of 0 leaves the rule as before
  (a triangle without area draws nothing); the quads of lines and points
  are not tested. Hardware that dropped thin triangles by such a threshold
  is then matched without a test per triangle in the program.

### 4.8 Window-filling rectangles drawn as clears (D46)

**Status: driver 0.5.45, in the model and the C driver (2026-11-23).**

A program may clear its window by drawing over all of it in one color
(SDL's renderer does for `SDL_RenderFillRect` without a rectangle). The
GPU draws such a rectangle two pixels a clock, where a clear at the
frame's start costs it nothing (§9.11: the tiles start with the value).
The host draws a clear instead when every sample comes out the same:

- **The draw:** triangles (`GL_TRIANGLES`, a strip, fan or polygon of 4
  vertices, quads, a quad strip of 4) that are pairs, at most 16, each
  pair a rectangle over the window: both triangles with their three
  vertices at three different corners of the window (the surface drawn
  into), each within 1/16 pixel of it in x and y as projected (binary64,
  before the 1/256 grid); the corner one leaves out opposite the one the
  other leaves out; the two corners they share at the same positions in
  both. No vertex needs clipping (near, far, the guard band).
- **The color:** every vertex of a pair with the same color bytes as
  packed; the clear takes the last pair's (each pair covers the ones
  before).
- **The state:** no texture unit on; lighting, fog, the alpha, depth and
  stencil tests, the logic op, face culling, sample coverage and alpha to
  coverage off; every color channel written; both faces filled, no
  polygon stipple, no user clip plane; ordered translucency, window-space
  vertices and a minimum area (§4.6, §4.7) off. Blending off, or with the
  equation `ADD`, the source factor `ONE` or `SRC_ALPHA` and the
  destination factor `ZERO` or `ONE_MINUS_SRC_ALPHA`, and then the pair's
  alpha 255 (S·255 + D·0 gives S back exactly, §9.10). The viewport covers
  the window: the draws' scissor rectangle is cut to it, a clear's is not,
  so the scissor test, on or off, limits both alike.
- **Then** the draw is a clear of the color buffer with that color, made
  as `glClear` makes one; the program's clear color stays as it was.

The 1/16 pixel: every sample lies at least 1/4 pixel inside its pixel
(§9.5.1), so edges within 1/16 pixel of the window's stay outside all of
them, and the shared diagonal, the same points in both triangles, gives
each sample on it to one (§9.5.2).

### 4.9 Point sprites and point size arrays (D52)

**Status: driver 0.5.62 (points wholly outside the viewport 0.5.64), in the model and the C driver (2026-11-28).**

GL ES 1.1's `GL_OES_point_sprite` and `GL_OES_point_size_array` (desktop
GL's `GL_ARB_point_sprite` has the same enumerants). Particle systems of
programs written for ES draw each particle as one textured point:

- **Point sprites.** `glEnable(GL_POINT_SPRITE_OES)` (0x8861; the enable
  and point attribute groups) and, for the active texture unit,
  `glTexEnv{i,f,iv,fv}(GL_POINT_SPRITE_OES, GL_COORD_REPLACE_OES, b)`
  (0x8862; `GL_FALSE` by default; the point group; `glGetTexEnv` gives
  it). A point is drawn as without them: the square of half side
  r = max(1/2, size/2) around its window position (x_w, y_w), wound as
  D31 has it, every corner with the vertex's values. While sprites are
  on, a unit with `GL_COORD_REPLACE_OES` takes other texture coordinates
  at the corners: with q = r / size (binary64; 0 where size is not
  positive), s = 1/2 − q at the left corners and 1/2 + q at the right
  ones, t = 1/2 − q at the top ones (the framebuffer's smaller y) and
  1/2 + q at the bottom ones, each times the unit's scale for a padded
  texture, rounded to binary32 as every coordinate. All four corners share
  the vertex's rhw, so the GPU's interpolation gives the pixel at x_f
  GL's s = 1/2 + (x_f + 1/2 − x_w) / size, and t likewise, growing
  downward (the sprite's origin at its upper left, as `OES_point_sprite`
  and GL 2.0's default `GL_UPPER_LEFT`). Neither the texture matrix nor q
  applies to them. A unit without `GL_COORD_REPLACE_OES` keeps the
  vertex's coordinates. The C driver's fast path draws a sprite as the
  square, never as its one-triangle form of a point that holds one pixel.
- **Point size arrays.** `glPointSizePointerOES(type, stride, pointer)`
  (type `GL_FLOAT`; another is not taken) and `GL_POINT_SIZE_ARRAY_OES`
  (0x8B9C) in `glEnableClientState` (the client vertex array group;
  from a buffer object as the other arrays). In a draw from the arrays
  (`glDrawArrays`, `glDrawElements`, `glDrawRangeElements`), each point's
  size before the attenuation is its element's value instead of
  `glPointSize`'s; the derived size follows from it as before (the
  attenuation, the limits, the fade). `glArrayElement`, immediate mode
  and the draws a display list compiled take `glPointSize`'s: ES has
  neither, desktop GL no such array, and a list's array record keeps no
  sizes. The queries: `GL_POINT_SIZE_ARRAY_TYPE_OES` (0x898A),
  `_STRIDE_OES` (0x898B), `_BUFFER_BINDING_OES` (0x8B9F),
  `glGetPointerv`'s `GL_POINT_SIZE_ARRAY_POINTER_OES` (0x898C).
- **Points wholly outside the viewport** (D53, driver 0.5.64): a point
  whose square lies wholly outside the viewport (in window coordinates,
  x_w + r or y_w + r below its lower edges, x_w − r or y_w − r above its
  upper ones) is not drawn: the viewport would cut all of it away (D26),
  so the picture is the same, and nothing of it is packed or binned. One
  whose square reaches in is drawn and cut at the viewport, sliding off
  the edge as on a PC's GL. Points beyond the near or far plane, or with
  w not positive, are not drawn, as before. Window-space points (§4.7) are
  not tested.
- The extension string names `GL_OES_point_sprite`,
  `GL_ARB_point_sprite` and `GL_OES_point_size_array`. The GPU is
  unchanged.

## 5. Numeric formats

### 5.1 Screen space

| Quantity | Format | Notes |
|---|---|---|
| Vertex position x, y | `S14.8` in a 32-bit word (sign-extended) | ±8192 px, 1/256 px resolution. Host rounds with RNE. |
| Sample position | integer multiple of 1/16 px | expressed in 1/256 px units: multiples of 16 |
| Pixel center | `(px·256 + 128, py·256 + 128)` | |
| Edge function | exact integer, ≤ 46 bits | §9.5 |
| Plane coefficients | `S48` integers with class-specific fraction bits | §9.6 |
| Δx, Δy from reference point | integer in 1/16 px, `0 ≤ Δ < 2^15` | §9.6 |

### 5.2 Attributes

| Attribute | Vertex format | Interpolated result | Interpolation |
|---|---|---|---|
| z (window depth) | `U24` (= `RNE(z_w · (2^24 − 1))`, `0 ≤ z_w ≤ 1`) | `U24` | screen-linear |
| 1/w | binary32, `> 0` | normalized `U1.26` mantissa + shared exponent (D17) | screen-linear |
| s, t per stage | binary32 | `S16.16` texture-coordinate units (1.0 = one texture width) | perspective-correct |
| r, g, b, a | UNORM8 | UNORM8 | perspective-correct |
| fog factor f | UNORM8 (1 = no fog) | UNORM8 | perspective-correct |

### 5.3 Pixel data

| Quantity | Format |
|---|---|
| Color in the pipeline | 4 × UNORM8 |
| Tile color sample | RGBA8888 |
| Tile depth sample | `U24` |
| Tile stencil sample | `U8` |
| Framebuffer pixel | 32-bit word `0xAARRGGBB` (A written as resolved alpha) |
| Texel after format decode | 4 × UNORM8 (§8.3 expansion rules) |
| Filter weights | `U0.8` (bilinear), `U0.8` (trilinear level fraction) |

## 6. Vertex formats

### 6.1 Layout

Vertices are consecutive records in the vertex ring. Two formats:

**Format 0 — single texture, 32 bytes**

| Byte | Field | Type |
|---|---|---|
| 0 | x | `S14.8` sign-extended in int32 |
| 4 | y | `S14.8` sign-extended in int32 |
| 8 | z `[23:0]`, fog `[31:24]` | `U24`, UNORM8 |
| 12 | rhw = 1/w | binary32 |
| 16 | color | `[7:0]` r, `[15:8]` g, `[23:16]` b, `[31:24]` a |
| 20 | s0 | binary32 |
| 24 | t0 | binary32 |
| 28 | reserved (must be 0) | |

**Format 1 — two textures, 40 bytes**: as format 0 with `s1` at byte 28,
`t1` at byte 32, reserved at byte 36.

### 6.2 Validity

The host guarantees, and the GPU does not check: `rhw` is a positive normal
binary32 (`2^-126 ≤ rhw < 2^128`); `|x|, |y| < 2^21` in 1/256 units;
`s`, `t` are finite with `|s·rhw|, |t·rhw| < 2^64`. Violations produce
unspecified pixels within the triangle's bounding box but may not hang the
GPU or affect other primitives.

### 6.3 What the host computes (informative)

For a GL vertex with clip coordinates `(xc, yc, zc, wc)` after clipping
against the user planes and then near and far (`-wc ≤ zc ≤ wc`, `wc > 0`),
viewport `(vx, vy, vw, vh)` in GL's bottom-up convention on a framebuffer of
height `H`, depth range `(n, f)`:

```
x_s = vx + (xc/wc + 1) · vw/2                 → x = RNE(x_s · 256)
y_s = H − (vy + (yc/wc + 1) · vh/2)           → y = RNE(y_s · 256)
z_w = n + (zc/wc + 1) · (f − n)/2             → z = RNE(z_w · 16777215)
rhw = 1/wc                                    (binary32)
s, t = texture coordinates after the texture matrix, divided by q
```

Where q is not 1 and may differ between a triangle's corners (projective
coordinates: `glTexGen` on q, a texture matrix whose q row takes s, t or r,
q given with the coordinates), GL divides by q at every pixel, after the
interpolation. The GPU divides the interpolated `s·rhw` by the interpolated
`rhw` (§9.3.5, §9.7), so the host sends `rhw·|q|` in place of `rhw` and `s/q`,
`t/q` as the coordinates: the GPU's division is then GL's (D38). It does so
where the units a draw textures with share that q at the vertex, and where
`rhw·|q|` is a positive normal binary32; otherwise it sends `rhw` and divides
at the corner. A clipped edge interpolates s, t and q before the division.

The fog factor f is computed at each vertex from its fog coordinate, or the
distance |z_e| (its eye z), and the GPU interpolates it. A vertex made by
clipping takes its own: the fog coordinate or the eye position interpolated
along the edge, then f of that, not the ends' factors interpolated (an end
behind the eye is far by its distance). Flat shading gives every corner the
provoking vertex's colors; each keeps its own fog, which GL computes at every
fragment whatever the shade model (D50).

## 7. Command stream

### 7.1 Ring

The command ring is a circular buffer of 32-bit words at `CMD_BASE` of
`CMD_SIZE` words (power of two). The host writes packets and advances
`CMD_TAIL` (word index); the GPU consumes and advances `CMD_HEAD`. Packets
do not wrap: a packet that would cross the end of the ring is preceded by
`NOP`s to the end. The host must never let `CMD_TAIL` pass `CMD_HEAD`.

### 7.2 Packet format

Every packet starts with a header word: `[31:24]` opcode, `[23:16]`
opcode-specific field A, `[15:0]` opcode-specific field B. The length of a
packet is fixed per opcode.

| Opcode | Name | Words | Fields |
|---|---|---|---|
| 0x00 | `NOP` | 1 | — |
| 0x01 | `SET_REG` | 2 | B = register index; word 1 = value |
| 0x02 | `DRAW` | 4 | A = vertex format (0/1), B = flags (§7.4); word 1 = vertex base address (bytes, 4-aligned); word 2 = vertex count (multiple of 3, non-indexed) or index count; word 3 = index base address (0 = non-indexed) |
| 0x03 | `CLEAR` | 1 | A = buffer mask: bit 0 color, bit 1 depth, bit 2 stencil. Uses `CLEAR_COLOR`, `CLEAR_DEPTH`, `CLEAR_STENCIL`, the current scissor and the color/depth/stencil write masks. |
| 0x04 | `FRAME_END` | 1 | render all bins, resolve, write framebuffer. A bit 0 = `DISCARD`: the frame's tiles start with color 0 instead of the framebuffer's pixels (§4.3). A bit 1 = `OFFSCREEN`: the frame is not shown (§4.3, D25) |
| 0x05 | `FENCE` | 3 | word 1 = address (4-aligned); word 2 = value. Written after all previous packets' memory effects are complete. |
| 0x06 | `BIND_TEXTURE` | 9 | A = stage (0/1); words 1–8 = texture descriptor (§8.1) |
| 0x07 | `SET_FB` | 4 | word 1 = color base (64-aligned); word 2 = `[15:0]` width, `[31:16]` height in pixels; word 3 = stride in bytes (multiple of 64) |

Index arrays are 16-bit unsigned, consecutive, index base 2-aligned.
Vertices are assembled as independent triangles `(3i, 3i+1, 3i+2)`. Strips
and fans are the driver's job (indices make them free of vertex duplication).

### 7.3 Registers

All registers are 32 bits. Reset value in the last column. Registers take
effect for all subsequent `DRAW`/`CLEAR` packets (state is captured per
primitive at binning time).

| Idx | Name | Fields | Reset |
|---|---|---|---|
| 0x00 | `SCISSOR_MIN` | `[15:0]` x0, `[31:16]` y0 (inclusive) | 0 |
| 0x01 | `SCISSOR_MAX` | `[15:0]` x1, `[31:16]` y1 (exclusive) | 0xFFFFFFFF |
| 0x02 | `CULL` | `[1:0]` mode: 0 none, 1 back, 2 front, 3 both; `[2]` front face: 0 CCW, 1 CW (in GL's bottom-up sense, see §9.3.2) | 0 |
| 0x03 | `DEPTH` | `[0]` test enable, `[3:1]` func (§9.10.4 codes), `[4]` write mask | 0x00000010 |
| 0x04 | `POLY_OFFSET_FACTOR` | binary32 | 0 |
| 0x05 | `POLY_OFFSET_UNITS` | binary32 | 0 |
| 0x06 | `STENCIL_FUNC` | `[0]` enable, `[3:1]` func, `[15:8]` ref, `[23:16]` compare mask, `[31:24]` write mask | 0xFFFF0000 |
| 0x07 | `STENCIL_OP` | `[2:0]` sfail, `[5:3]` dpfail, `[8:6]` dppass (§9.10.3 codes) | 0 |
| 0x08 | `ALPHA_TEST` | `[0]` enable, `[3:1]` func, `[15:8]` ref | 0 |
| 0x09 | `BLEND` | `[0]` enable, `[4:1]` src factor, `[8:5]` dst factor, `[10:9]` equation (§9.10.5 codes) | 0x00000022 (ONE, ZERO) |
| 0x0A | `BLEND_COLOR` | RGBA8 as in the vertex color word | 0 |
| 0x0B | `LOGIC_OP` | `[0]` enable, `[4:1]` op (§9.10.6) | 0x00000006 (COPY) |
| 0x0C | `COLOR_MASK` | `[0]` r, `[1]` g, `[2]` b, `[3]` a | 0xF |
| 0x0D | `FOG` | `[0]` enable; color in `FOG_COLOR` | 0 |
| 0x0E | `FOG_COLOR` | RGBA8 | 0 |
| 0x0F | `MULTISAMPLE` | `[0]` alpha-to-coverage, `[1]` sample coverage enable, `[2]` sample coverage invert, `[15:8]` sample coverage value UNORM8 | 0 |
| 0x10 | `TEXENV0` | §9.9.1 encoding | REPLACE-equivalent per §9.9 |
| 0x11 | `TEXENV0_COMBINE_RGB` | §9.9.2 | |
| 0x12 | `TEXENV0_COMBINE_A` | §9.9.2 | |
| 0x13 | `TEXENV0_COLOR` | RGBA8 constant | 0 |
| 0x14–0x17 | `TEXENV1_*` | same for stage 1 | |
| 0x18 | `CLEAR_COLOR` | RGBA8 | 0 |
| 0x19 | `CLEAR_DEPTH` | `[23:0]` | 0xFFFFFF |
| 0x1A | `CLEAR_STENCIL` | `[7:0]` | 0 |
| 0x1B | `FB_CONFIG` | `[0]` multisample enable (2×) | 1 |
| 0x20 | `CMD_BASE` | byte address | — |
| 0x21 | `CMD_SIZE` | words (power of two) | — |
| 0x22 | `BIN_BASE` | byte address of the bin heap | — |
| 0x23 | `BIN_SIZE` | bytes | — |

Registers 0x20–0x23 are written through the host control interface, not
through the ring (the ring cannot configure itself). The control interface is
platform-specific (`core/`).

### 7.4 DRAW flags

| Bit | Meaning |
|---|---|
| 0 | stage 0 texturing enabled |
| 1 | stage 1 texturing enabled (requires vertex format 1) |
| 2 | flat shading: all three vertices take the color and fog of vertex 2 of the triangle (the GL provoking vertex). GL's flat shading flattens the color alone, so a host does not set it for a triangle with fog (D50) |

## 8. Textures

### 8.1 Texture descriptor (8 words)

| Word | Field |
|---|---|
| 0 | base address of level 0 (64-aligned) |
| 1 | `[3:0]` log2 width, `[7:4]` log2 height (0…11), `[11:8]` number of levels − 1, `[15:12]` format (§8.3), `[17:16]` wrap s, `[19:18]` wrap t (0 REPEAT, 1 CLAMP_TO_EDGE, 2 MIRRORED_REPEAT), `[22:20]` min filter (0 NEAREST, 1 LINEAR, 2 NEAREST_MIPMAP_NEAREST, 3 LINEAR_MIPMAP_NEAREST, 4 NEAREST_MIPMAP_LINEAR, 5 LINEAR_MIPMAP_LINEAR), `[23]` mag filter (0 NEAREST, 1 LINEAR), `[26:24]` base class (0 RGBA, 1 RGB, 2 LUMINANCE, 3 LUMINANCE_ALPHA, 4 ALPHA; §9.9.1) |
| 2 | palette address (P8 only; 256 × RGBA8888 words), else 0 |
| 3 | LOD bias, `S8.8` in `[15:0]` (0 = GL default) |
| 4–7 | reserved, 0 |

Level `l` has size `max(1, w >> l) × max(1, h >> l)`. Level `l` starts at
`base + Σ_{k<l} size_bytes(k)`, each level size rounded up to a multiple of
64 bytes.

### 8.2 Memory layout: 64-byte blocks

Texels are stored in **blocks of 64 bytes**. A block holds a rectangle of
`bw × bh` texels depending on bits per texel:

| bpp | block size (texels) |
|---|---|
| 32 | 4 × 4 |
| 16 | 8 × 4 |
| 8 | 8 × 8 |
| 32, in rows (format 8) | 16 × 1 |

Within a level of width `W` texels (`W ≥ bw`; levels narrower than a block
are padded to one block wide), blocks are stored row-major:
`block_index = (v / bh) · (W / bw) + (u / bw)`; within a block, texels are
row-major: `offset = (v mod bh) · bw + (u mod bw)` texels. Levels smaller
than one block occupy one block with the unused texels ignored.

**Rows (format 8, D25).** With blocks of 16 × 1 texels the same rule stores
a level row by row: texel `(u, v)` lies at `base + (v · W_p + u) · 4`, `W_p =
max(W, 16)`. That is a color framebuffer (§4.3) whose stride is `4 · W_p`
bytes: a surface a frame rendered into (`SET_FB` with that stride) can be
bound as a texture of this format by a later frame, without a copy. Its row
0 is the framebuffer's top row. The format has one level (the descriptor's
number of levels − 1 is 0). The host binds such a surface only in frames
submitted after the `FRAME_END` of the frame that rendered it: frames render
one after another (§4.3), and the texture cache starts every frame empty.

*Implementation note:* one block is one DRAM burst and one cache line; a
bilinear footprint touches at most four lines.

### 8.3 Formats and expansion to RGBA8

| Code | Format | Texel bits | Expansion |
|---|---|---|---|
| 0 | RGBA8888 | `[7:0]` r … `[31:24]` a | as is |
| 1 | RGB565 | `[4:0]` b, `[10:5]` g, `[15:11]` r | 5→8: `(v << 3) \| (v >> 2)`; 6→8: `(v << 2) \| (v >> 4)`; a = 255 |
| 2 | RGBA5551 | `[0]` a, `[5:1]` b, `[10:6]` g, `[15:11]` r | 5→8 as above; a = 0 or 255 |
| 3 | RGBA4444 | `[3:0]` a, `[7:4]` b, `[11:8]` g, `[15:12]` r | 4→8: `v · 17` |
| 4 | L8 | l | r = g = b = l, a = 255 |
| 5 | A8 | a | r = g = b = 0 |
| 6 | LA88 | `[7:0]` l, `[15:8]` a | r = g = b = l |
| 7 | P8 | index | palette[index] as RGBA8888 (the core does not load palettes yet; the drivers expand paletted textures, D35) |
| 8 | ARGB8888 in rows | `[7:0]` b, `[15:8]` g, `[23:16]` r, `[31:24]` a: a framebuffer's word `0xAARRGGBB` (§9.12) | as is; stored in rows (§8.2), one level |

## 9. Pipeline

### 9.1 Command processor

Consumes packets in order. `SET_REG`, `BIND_TEXTURE`, `SET_FB` update the
current state. `DRAW` fetches vertices, assembles triangles, runs setup
(§9.3) and binning (§9.4) for each, carrying a snapshot of the current state.
`CLEAR` bins a clear record. `FRAME_END` triggers tile rendering (§9.5–9.12)
and the processor goes on with the next packets while the frame renders
(§4.3). `FENCE` writes its value when all prior packets are complete,
including framebuffer writes.

### 9.2 Vertex fetch

Vertices are read from `vertex base + index · stride` with `stride` 32 or 40
bytes by format. Flat shading (`DRAW` flag 2) substitutes vertex 2's color
and fog word into vertices 0 and 1 before setup.

### 9.3 Triangle setup

All binary32 arithmetic below follows §2. Integer arithmetic is exact.

#### 9.3.1 Edge functions and area

With vertices `V0, V1, V2` at integer positions `(x_i, y_i)` (1/256 px):

```
A2 = (x1 − x0)·(y2 − y0) − (x2 − x0)·(y1 − y0)          (exact, |A2| < 2^45)
```

`A2` is twice the signed area in 1/65536 px². If `A2 == 0` the triangle is
discarded. If `A2 < 0`, swap `V1` and `V2` (and remember `swapped = 1`);
from here on `A2 > 0` and the triangle is counter-clockwise *in screen
space (y down)*.

#### 9.3.2 Culling

GL defines the front face by the winding of the projected polygon with y
pointing up. The picture does not change when we number pixels top-down,
but the sign of the cross product does: a triangle that is counter-clockwise
in GL's y-up window coordinates has `A2 < 0` in our y-down screen
coordinates. Therefore:

```
gl_ccw  = (A2_original < 0)
front   = gl_ccw XOR (CULL.front_face == CW)
```

Discard if (`CULL.mode == back` and not `front`) or (`CULL.mode == front`
and `front`) or `CULL.mode == both`.

#### 9.3.3 Bounding box and reference point

```
bb_x0 = max(floor(min(x_i) / 256), SCISSOR_MIN.x, 0)
bb_y0 = max(floor(min(y_i) / 256), SCISSOR_MIN.y, 0)
bb_x1 = min(ceil ((max(x_i) + 1) / 256), SCISSOR_MAX.x, FB.width)       (exclusive)
bb_y1 = min(ceil ((max(y_i) + 1) / 256), SCISSOR_MAX.y, FB.height)
```

Discard if `bb_x1 ≤ bb_x0` or `bb_y1 ≤ bb_y0`. The **reference point** is
`R = (bb_x0 · 256, bb_y0 · 256)` (the top-left corner of the first pixel of
the box). All sample positions in the box satisfy
`0 ≤ (x_s − R_x)/16 < 2^15` because `bb_x1 − bb_x0 ≤ 2048`.

#### 9.3.4 Edge coefficients

For each edge `e ∈ {0, 1, 2}` from `V_a = V_(e+1 mod 3)` to
`V_b = V_(e+2 mod 3)` (the edge opposite vertex `e`), with
`dx_e = x_b − x_a` and `dy_e = y_b − y_a`:

```
E_e(x, y) = dx_e · (y − y_a) − dy_e · (x − x_a)
```

Store `E_e(R)`, `dEdx_e = −dy_e` and `dEdy_e = dx_e` (exact integers). For
the orientation fixed in §9.3.1 (`A2 > 0`), `E_e > 0` strictly inside the
triangle, `E_e(V_e) = A2`, and `E_0 + E_1 + E_2 = A2` everywhere.

With `A2 > 0` in y-down screen coordinates the interior lies on the
right-hand side of every directed edge (the right-hand normal of direction
`(dx, dy)` is `(−dy, dx)`). An edge is a **left** edge when the interior is on
its +x side, i.e. `−dy_e > 0`; it is a **top** edge when it is horizontal
with the interior below it, i.e. `dy_e = 0` and `dx_e > 0`:

```
top_left_e = (dy_e < 0) or (dy_e == 0 and dx_e > 0)
```

Two triangles sharing an edge traverse it in opposite directions, so exactly
one of them has `top_left` set for that edge: this is what makes §9.5.2
watertight.

#### 9.3.5 Attribute planes (binary32)

Let `p_i = (x_i − R_x) / 16` and `q_i = (y_i − R_y) / 16` as binary32
(exact: the integers are < 2^22 after the subtraction, and the division by
16 is exact). Let `inv_area = 1 / float32(A2 / 256)` — i.e.
`a2f = float32(A2) · 2^-8` (exact scaling; `A2 < 2^45` so `float32(A2)`
rounds, and that rounding is part of the specification), then
`inv_area = 1.0f / a2f` (correctly rounded). `A2/256` is twice the area in
units of (1/16 px)².

For a per-vertex quantity `u_i` (binary32), the plane
`u(p, q) = c0 + c1·p + c2·q` has

```
c1 = ((u1 − u0)·(q2 − q0) − (u2 − u0)·(q1 − q0)) · inv_area
c2 = ((u2 − u0)·(p1 − p0) − (u1 − u0)·(p2 − p0)) · inv_area
c0 = u0 − (c1·p0 + c2·q0)
```

evaluated in exactly this order with one rounding per operator (the
subtractions first, then the two products, then their difference, then the
multiply by `inv_area`; `c0`: both products, their sum, the subtraction).

The per-vertex quantities are:

| Class | `u_i` | Fraction bits `F` | Result |
|---|---|---|---|
| Z | `float32(z_i) + offset` (§9.3.6) | 8 | `U24` |
| W | `rhw_i · 2^-E_w` where `E_w = exponent(max_i rhw_i)` so that the largest value is in `[0.5, 1)` | 31 | `U1.26` mantissa after §9.6 drops the low 5 bits |
| T (s0, t0, s1, t1) | `(s_i · rhw_i) · 2^-E_s` where `E_s = exponent(max_i |s_i · rhw_i|)` so that the largest magnitude is in `[0.5, 1)`; if all are zero, `E_s = 0` | 31 | `S1.26` mantissa after §9.6 |
| A (r, g, b, a) | `float32(v_i)` with `v_i` the UNORM8 integer: screen-linear (D28) | 17 | the UNORM8 value after §9.6, no division |
| C (fog) | `(float32(f_i) · rhw_i) · 2^-E_c` with `f_i` the UNORM8 fog factor, `E_c = exponent(max_i (f_i · rhw_i))`, or 0 if all are zero | 31 | `S1.26` mantissa after §9.6 (non-negative inside the triangle) |

Class C is the same construction as class T; the only difference is the final
conversion to UNORM8 after the division (§9.7.3). A triangle whose three
`rhw` are equal gets exactly screen-linear fog, as it should. Class A is the
color of Voodoo-class hardware: the plane of the vertex values themselves,
interpolated across the screen, not across the surface (D28). The fog factor
keeps class C: those cards, too, took fog per pixel from the depth.

Here `exponent(v)` for a positive binary32 `v = m · 2^e` with `m ∈ [1, 2)`
is `e + 1`, and scaling by `2^-E` is exact (binary32 exponent adjustment,
FTZ applies). `E_w` and `E_s` (signed 8-bit) travel with the triangle.
The products `s_i · rhw_i` are rounded binary32 products.

#### 9.3.6 Polygon offset

If `POLY_OFFSET_FACTOR` or `POLY_OFFSET_UNITS` is non-zero, compute the Z
plane once without offset, then

```
m      = max(|c1_z|, |c2_z|) · 16            (binary32; depth change per pixel)
offset = POLY_OFFSET_FACTOR · m + POLY_OFFSET_UNITS · 1.0
```

and add `offset` (binary32) to every `u_i` of class Z before recomputing the
Z plane. One unit of `POLY_OFFSET_UNITS` is one `U24` depth code (the
smallest resolvable depth difference, matching GL's definition of `r`).

#### 9.3.7 Quantization to integer planes

For each plane with fraction bits `F`:

```
C0 = SAT_48( RNE(c0 · 2^F) )
C1 = SAT_48( RNE(c1 · 2^F) )
C2 = SAT_48( RNE(c2 · 2^F) )
```

The conversion from binary32 to integer is exact before rounding (binary32
values are dyadic rationals); `RNE` applies to the final scaling.

Class A's slopes saturate at 26 bits, just under 256 codes per 1/16 px:

```
C1 = SAT_26( RNE(c1 · 2^17) )      -- likewise C2; C0 as above (SAT_48)
```

Only a triangle narrower than 1/16 px across its whole range of a color
reaches the bound. With it, `P` (§9.6) of a class A plane lies within
`±2^29` at every pixel whose color is used (inside the triangle `P` is the
value itself, `0 … 255 · 2^17`; a covered sample is at most 4/16 px in x and
in y from its pixel's center, §9.5.1), so an implementation may step class A
planes in 30-bit two's complement.

#### 9.3.8 Setup record

The setup record per triangle (what binning stores, §9.4) consists of: the
three `E_e(R)`, `dEdx_e`, `dEdy_e`; `top_left` bits; `R`; the bounding box;
`E_w`, `E_s` per texture stage, `E_c` of the fog; the integer planes for z,
r, g, b, a, fog, w, and `s, t` per enabled stage; and the state snapshot
reference.

### 9.4 Binning

The framebuffer is divided into **tiles of 32 × 32 pixels**. A primitive is
appended to the list of every tile that intersects its bounding box.
Primitives are rendered per tile in submission order; because each pixel
belongs to exactly one tile, per-pixel order equals submission order (F14).

**Bin overflow.** If the bin heap cannot hold another record, the GPU
renders all tiles up to that point (as if `FRAME_END`), *but* keeps each
tile's color, depth and stencil samples by writing them to a private
spill area and reloading them when the tile is rendered again. Results are
therefore identical to a frame without overflow (§4.5); only speed differs.

*Implementation note:* the spill area is `tiles × 16 KB` (for 2× MSAA with
24+8-bit depth/stencil); at 640 × 480 that is 4.7 MB, at 1280 × 720 14 MB.
A triangle's record is 256, 320 or 384 bytes (4 to 6 lines of 64: its
planes' coefficients one to a 64-bit word, doc/CORE.md §3.2), and each tile
it touches adds a 4-byte list entry; with frames in flight (§4.3) the heap
holds two frames, the one rendering and the one being binned. A half of
8 MB held about 22,000 textured triangles, which Jedi Academy's yavin1 and
the heavier demo programs exceed; a half of 64 MB holds about 170,000
of two textures and 250,000 untextured (D33). The bring-up core does not
spill: what does not fit is dropped and the overflow flag set (doc/CORE.md
§6).

### 9.5 Rasterization

#### 9.5.1 Sample positions

In 1/256 px units relative to the pixel's top-left corner:

| Mode | Samples |
|---|---|
| no multisample | `s0 = (128, 128)` |
| 2× multisample | `s0 = (64, 64)`, `s1 = (192, 192)` |

(The 2× pattern is the diagonal `(−4,−4), (4,4)` in 1/16 px around the
center, D29. Until 2026-11-17 the mode had four samples, the rotated grid
`(−2,−6), (6,−2), (−6,2), (2,6)`.)

#### 9.5.2 Coverage

For a sample at `(x, y)`, with `dx = (x − R_x)/16`, `dy = (y − R_y)/16`
(exact integers):

```
E_e = E_e(R) + dEdx_e · (x − R_x) + dEdy_e · (y − R_y)      -- (x − R_x) = 16·dx
inside_e = (E_e > 0) or (E_e == 0 and top_left_e)
covered   = inside_0 and inside_1 and inside_2
```

Additionally the sample's pixel must lie inside the scissor rectangle and the
bounding box (always true by construction of the box, the box is the clamp).

This rule guarantees F2: for two triangles sharing an edge with opposite
orientation, exactly one of them claims each sample on the edge.

#### 9.5.3 Traversal

Tiles are visited in list order; inside a tile, pixels are processed in 2 × 2
**quads** aligned to even coordinates. A quad is *live* if any sample of any
of its four pixels is covered. All four pixels of a live quad are evaluated
through interpolation and texturing (§9.6–9.8) so that derivatives exist;
pixels with no covered sample are **helper pixels** and write nothing.

*Implementation note:* hierarchical rejection (e.g. 8 × 8 blocks via corner
evaluation of the edge functions) is encouraged and does not change results.

### 9.6 Attribute interpolation

For pixel `(px, py)` the interpolation point is the pixel center
`(px·256 + 128, py·256 + 128)`; `dx = (px·256 + 128 − R_x)/16`,
`dy = (py·256 + 128 − R_y)/16` (integers, `0 ≤ dx, dy < 2^15`).

Each plane evaluates to a 64-bit intermediate

```
P = C0 + C1·dx + C2·dy             (exact; |P| < 2^63 by the saturations)
```

and the class result is

```
Z:  z  = SATU_24( (P + 2^7)  >> 8 )             (arithmetic shift)
W:  w' = SATU_27( P >> 5 )                       -- U1.26 mantissa, 27 bits (the plane keeps F = 31; the low 5 bits are dropped, D17)
T:  a' = SATS_28( P >> 5 )                       -- S1.26 mantissa, symmetric: magnitude ≤ 2^27 − 1 (27 bits), arithmetic shift
A:  v  = SATU_8( (P + 2^16) >> 17 )              -- the UNORM8 color itself, rounded half up (D28)
C:  c' = SATS_28( P >> 5 )                       -- as T (fog); negative values can occur at helper pixels
```

**Depth per sample.** `z` is evaluated at each sample position, not the
pixel center: for sample `k` at offset `(ox_k, oy_k)` (1/256 px) from the
pixel corner, use `dx_k = (px·256 + ox_k − R_x)/16`, `dy_k` likewise. (The
offsets are multiples of 16, so `dx_k` is an integer.) W, T, A and C are
evaluated once per pixel at the center.

### 9.7 Perspective division

Per pixel, once for each T plane of every enabled texture stage and once for
the C plane, the fog (the reciprocal `r` of §9.7.1 is computed once per pixel
and shared; class A needs no division, D28):

```
w'   : U1.26 mantissa of 1/w (relative to 2^E_w), value W = w' · 2^(E_w − 26)
a'   : S1.26 mantissa of s/w (relative to 2^E_s), value S = a' · 2^(E_s − 26)
s    = S / W = (a' / w') · 2^(E_s − E_w)
```

If `w' == 0` (possible far from the triangle at helper pixels or by
saturation), the result is `s = 0`.

#### 9.7.1 Reciprocal unit

`w'` is normalized: let `k` be the number of leading zeros of the 27-bit
`w'`, `m = w' << k` so that bit 26 of `m` is set (`m` is `U1.26` in
`[1, 2)`). The reciprocal `r ≈ 2^52 / m` (so that `r` is `U1.26` in
`(0.5, 1]`) is computed as:

```
idx = (m >> 18) & 0xFF                              -- 8 fraction bits after the leading one
r0  = RECIP_TABLE[idx]                              -- U1.16: RNE(2^16 / (1 + (idx + 0.5)/256)), 17 bits
e   = (m · r0) >> 16                                -- U2.26 approx of m·r0 ≈ 1
r1  = (r0 · ((2^27) − e)) >> 16                     -- first Newton step, U1.26
e2  = (m · r1) >> 26                                -- U2.26
r   = (r1 · ((2^27) − e2)) >> 26                    -- second Newton step, U1.26, then min(r, 2^27 − 1)
```

All intermediate products are exact integers of at most 27 × 27 bits (one
DSP block each, D17); `>>` truncates. The table has 256 entries and is part
of this specification (generated by `model/pinedra/recip.py`; appendix C).

#### 9.7.2 Quotient

```
prod = |a'| · r                                -- U2.52, exact (54 bits): an unsigned 27 × 27 product
sh   = k − 36 + (E_s − E_w)
q    = floor( prod · 2^sh )                    -- left shift if sh ≥ 0, right shift if sh < 0
s16  = SAT_32( sign(a') · q )                  -- sign applied after truncation (toward zero)
```

Derivation: `s = (a'·2^(E_s−26)) / (m·2^−k·2^(E_w−26)) = a'·(2^52/m)·2^(k−52+E_s−E_w)`
and `s16 = s·2^16`. The result is the texture coordinate in `S16.16`.

*Implementation note:* `r` is within 1 unit of `2^-26` of the exact
reciprocal for all `m` tested (structured samples, 20 000 random mantissas
and a stride over the whole range, `tests/test_numerics.py` and
`model/pinedra/recip.py`), i.e. ≥ 25 correct bits, which exceeds the 24-bit
significand the planes were computed from (§9.3). `s16` is within one LSB
of the exactly rounded value whenever `|s| < 2^9`; beyond that the error
grows with `|s|` but stays far below the 1/256-texel resolution of the
filter weights (§9.8) for any texture size.

#### 9.7.3 Fog quotient

For the C plane (the fog factor) with mantissa `c'` and exponent `E_c`:

```
prod = c' · r                                  -- S2.62
sh   = k − 52 + (E_c − E_w)                    -- value in units of 1 (UNORM8 codes)
v    = SATU_8( floor( prod · 2^sh + 1/2 ) )    -- i.e. ( floor(prod · 2^(sh+1)) + 1 ) >> 1
```

with `prod = c' · r` (U2.52). If `w' == 0` or `c' ≤ 0` the result is 0.

### 9.8 Texture unit

Per enabled stage, with descriptor `D`, texture coordinate `(s16, t16)` in
`S16.16` for the pixel and its three quad neighbours.

#### 9.8.1 Level of detail

With `wl = log2 width`, `hl = log2 height` of level 0:

```
u = s16 << wl, v = t16 << hl                        -- S16.16 texel coordinates of level 0 (64-bit intermediate; saturate to S32.16)
dudx = u(right) − u(left) in the quad's row; dudy = u(bottom) − u(top) in the quad's column   (per quad: the same values for all 4 pixels, taken from pixel 0's row and column)
dvdx, dvdy likewise
rho_x = max(|dudx|, |dvdx|) + (min(|dudx|, |dvdx|) >> 1)
rho_y = max(|dudy|, |dvdy|) + (min(|dudy|, |dvdy|) >> 1)
rho   = max(rho_x, rho_y)                           -- U32.16 texels per pixel
```

`lambda` in `S8.8`:

```
if rho == 0: lambda = −128·256 (−∞)
else: n = position of the highest set bit of rho (0-based), relative to the binary point: lambda_int = n − 16
      frac = the 8 bits below the leading one (zero-filled if fewer)
      lambda = (lambda_int << 8) | frac
lambda = lambda + D.lod_bias                        -- S8.8 add, saturate to [−128·256, 127·256]
```

(The fraction is the linear approximation `log2(1+f) ≈ f`, maximum error
0.086 levels; `rho` approximates the GL `ρ` within −0% / +11.8%.)

Filter selection per GL ES 1.1 §3.7.7: magnification (`D.mag_filter`) when
`lambda ≤ 0` (we use `c = 0`, the GL default when mag/min are both linear or
both nearest; otherwise GL's `c = 0.5` — **decision: c = 0 always**, within
the specification's freedom), else minification (`D.min_filter`).

Level selection for minification:

```
max_level = D.levels − 1
NEAREST_MIPMAP_*: l = clamp( (lambda + 128) >> 8, 0, max_level )          -- round half up
LINEAR_MIPMAP_*:  l0 = clamp( lambda >> 8, 0, max_level ), l1 = min(l0 + 1, max_level),
                  f = (l0 == max_level) ? 0 : (lambda & 0xFF)            -- U0.8 level fraction
```

#### 9.8.2 Texel address and wrap

For level `l` with size `W × H` (texels) and texel coordinate `u` (`S16.16`
of level 0): `u_l = u >> l` (arithmetic shift, keeps 16 fraction bits).
Nearest: `i = floor(u_l)` i.e. `u_l >> 16`. Linear: `i0 = floor(u_l − 0.5)`
= `(u_l − 2^15) >> 16`, `i1 = i0 + 1`, weight `fu = ((u_l − 2^15) >> 8) & 0xFF`
(U0.8 fraction).

Wrap of an integer texel index `i` to `[0, W)`:

```
REPEAT:          i mod W                         (i & (W − 1))
CLAMP_TO_EDGE:   clamp(i, 0, W − 1)
MIRRORED_REPEAT: j = i & (2W − 1); j < W ? j : 2W − 1 − j
```

The same applies to `v`. The texel is fetched from the block layout of §8.2
and expanded per §8.3.

#### 9.8.3 Filtering

Nearest: the single texel. Linear (bilinear) with texels `T00, T10, T01, T11`
and weights `fu, fv` (U0.8), per channel:

```
top    = T00 + (((T10 − T00) · fu + 128) >> 8)
bottom = T01 + (((T11 − T01) · fu + 128) >> 8)
result = top + (((bottom − top) · fv + 128) >> 8)
```

(All intermediates signed; results stay in `[0, 255]`.) Mipmap LINEAR between
levels `l0, l1` with fraction `f`: `result = r0 + (((r1 − r0) · f + 128) >> 8)`
per channel, where `r0, r1` are the per-level results.

### 9.9 Texture environment, fog, alpha test

Input: primary color `Cf` (interpolated UNORM8 RGBA), per-stage texel color
`Ct` and stage constant `Cc` (`TEXENVn_COLOR`). Stages apply in order 0, 1;
the output of stage 0 is the "previous" color of stage 1. Disabled stages
pass through.

#### 9.9.1 `TEXENVn` register

`[2:0]` mode: 0 REPLACE, 1 MODULATE, 2 DECAL, 3 BLEND, 4 ADD, 5 COMBINE.

The fixed modes depend on the texture's GL *base internal format*, which is
not derivable from the storage format (an RGB texture may well be stored as
RGBA8888). The descriptor therefore carries a **base class** field (§8.1,
word 1 `[26:24]`): 0 RGBA, 1 RGB, 2 LUMINANCE, 3 LUMINANCE_ALPHA, 4 ALPHA.
The driver sets it from `glTexImage2D`'s internal format.

Fixed-mode arithmetic (`Cp` = previous color, `Ap` its alpha; `Ct`, `At`
texel; `Cc`, `Ac` constant), per GL ES 1.1 table 3.17, in UNORM8 with
`mul8`:

| Mode | RGBA, LUMINANCE_ALPHA | RGB, LUMINANCE | ALPHA |
|---|---|---|---|
| REPLACE | `C = Ct, A = At` | `C = Ct, A = Ap` | `C = Cp, A = At` |
| MODULATE | `C = Cp·Ct, A = Ap·At` | `C = Cp·Ct, A = Ap` | `C = Cp, A = Ap·At` |
| DECAL | RGBA: `C = Cp·(1−At) + Ct·At, A = Ap`; LA: undefined → pass-through | RGB: `C = Ct, A = Ap`; L: undefined → pass-through | undefined → `C = Cp, A = Ap` |
| BLEND | `C = Cp·(1−Ct) + Cc·Ct, A = Ap·At` | `C = Cp·(1−Ct) + Cc·Ct, A = Ap` | `C = Cp, A = Ap·At` |
| ADD | `C = Cp + Ct (sat), A = Ap·At` | `C = Cp + Ct (sat), A = Ap` | `C = Cp, A = Ap·At` |

Where `x·(1−y) + z·y` is computed as `lerp8(x, z, y) = x + RND((z − x)·y / 255)`
with `RND` rounding to nearest (ties cannot occur: the product is an integer
and 255 is odd) — **not** two `mul8` — so that `y = 0` and `y = 255` are exact
endpoints.

#### 9.9.2 COMBINE

`TEXENVn_COMBINE_RGB`: `[2:0]` function, `[5:4]` scale (0 → ×1, 1 → ×2, 2 → ×4),
`[9:8]` src0, `[11:10]` src1, `[13:12]` src2 (0 TEXTURE, 1 CONSTANT, 2
PRIMARY_COLOR, 3 PREVIOUS), `[17:16]` op0, `[19:18]` op1, `[21:20]` op2
(0 SRC_COLOR, 1 ONE_MINUS_SRC_COLOR, 2 SRC_ALPHA, 3 ONE_MINUS_SRC_ALPHA).
`TEXENVn_COMBINE_A` is the same with operand codes 2/3 only (alpha), and
function codes without DOT3.

Function codes: 0 REPLACE `a0`, 1 MODULATE `a0·a1`, 2 ADD `a0 + a1`,
3 ADD_SIGNED `a0 + a1 − 0.5`, 4 INTERPOLATE `a0·a2 + a1·(1 − a2)`,
5 SUBTRACT `a0 − a1`, 6 DOT3_RGB, 7 DOT3_RGBA.

UNORM8 arithmetic: products use `mul8`; ADD_SIGNED is `a0 + a1 − 128`;
INTERPOLATE is `lerp8(a1, a0, a2)`; DOT3 is
`4 · ((a0r − 128)·(a1r − 128) + (a0g − 128)·(a1g − 128) + (a0b − 128)·(a1b − 128))`
computed exactly, then `RNE(x / 255)` ... precisely:
`d = Σ (a0c − 128)·(a1c − 128)`; `result = SATU_8( RNE(4·d / 255) )`,
written to RGB (DOT3_RGB) or RGBA (DOT3_RGBA; the alpha combiner output is
ignored). Scale: multiply the (unclamped, exact) function result by 1, 2 or
4, then `SATU_8`. Results are clamped once, after scaling.

#### 9.9.3 Fog

If `FOG.enable`: with interpolated factor `f` (UNORM8):
`C_rgb = lerp8(FOG_COLOR_rgb, C_rgb, f)`; alpha unchanged.

#### 9.9.4 Alpha test

If `ALPHA_TEST.enable`: compare the fragment alpha with `ref` using the
function code (§9.10.4 table); a failing fragment is discarded (all its
samples). An alpha-test failure happens before stencil and depth, so it
has no side effects.

### 9.10 Per-sample operations (tile buffer)

For a pixel with coverage mask `cov` (2 bits in 2× mode, 1 bit otherwise)
and shaded color `C`:

#### 9.10.1 Multisample coverage modifiers

```
if MULTISAMPLE.alpha_to_coverage: cov &= A2C_MASK[ (A + 64) >> 7 ]   -- A UNORM8 → 0..2 samples (appendix D)
if MULTISAMPLE.sample_coverage:   m = SC_MASK[ (value + 64) >> 7 ]; if invert: m = ~m; cov &= m
```

In non-multisample mode the masks are 1 bit: `A2C` keeps the sample iff
`A ≥ 128`; sample coverage keeps it iff `value ≥ 128` (xor invert).

#### 9.10.2 Scissor

Samples whose pixel is outside `[SCISSOR_MIN, SCISSOR_MAX)` are removed from
`cov`. (Already guaranteed by the bounding-box clamp; restated for `CLEAR`.)

#### 9.10.3 Stencil test

If `STENCIL_FUNC.enable`, per sample with stencil value `S`:
`pass = compare( S & cmask, ref & cmask )`. GL compares the other way round,
`ref OP S` (`GL_LESS` passes where `ref < S`), so the driver gives the order
functions swapped: `LESS` ↔ `GREATER`, `LEQUAL` ↔ `GEQUAL` (D22). On failure apply `sfail` to the
sample's stencil, mask the write with `wmask`, and remove the sample from
`cov`. Operation codes: 0 KEEP, 1 ZERO, 2 REPLACE (ref), 3 INCR (sat), 4
DECR (sat), 5 INVERT, 6 INCR_WRAP, 7 DECR_WRAP. Stencil writes use
`new = (old & ~wmask) | (op_result & wmask)`.

#### 9.10.4 Depth test

Compare function codes (shared by depth, stencil and alpha test):
0 NEVER, 1 LESS, 2 EQUAL, 3 LEQUAL, 4 GREATER, 5 NOTEQUAL, 6 GEQUAL, 7 ALWAYS.

If `DEPTH.test_enable`, per sample with the sample's own interpolated `z_k`
against the stored `Z`: on failure apply `dpfail` to stencil (if stencil is
enabled) and remove the sample; on pass apply `dppass` and, if
`DEPTH.write_mask`, store `z_k`. If the depth test is disabled, every
remaining sample passes, `dppass` applies, and depth is **not** written.

#### 9.10.5 Blending

If `BLEND.enable`, per remaining sample with destination color `D` (RGBA8
from the tile):

Factor codes: 0 ZERO, 1 ONE, 2 SRC_COLOR, 3 ONE_MINUS_SRC_COLOR, 4 DST_COLOR,
5 ONE_MINUS_DST_COLOR, 6 SRC_ALPHA, 7 ONE_MINUS_SRC_ALPHA, 8 DST_ALPHA, 9
ONE_MINUS_DST_ALPHA, 10 SRC_ALPHA_SATURATE (RGB: `min(As, 255 − Ad)`, A: 1),
11 CONSTANT_COLOR, 12 ONE_MINUS_CONSTANT_COLOR, 13 CONSTANT_ALPHA, 14
ONE_MINUS_CONSTANT_ALPHA. Equation codes: 0 ADD, 1 SUBTRACT (`S·fs − D·fd`),
2 REVERSE_SUBTRACT (`D·fd − S·fs`).

Per channel: `t = S·fs ± D·fd` computed exactly in integers with the
factors as `U0.8` (`ONE` = 255), then `result = SATU_8( RNE(t / 255) )`.
(Note: a single rounding of the combined expression, not two `mul8`.)

#### 9.10.6 Logic op

If `LOGIC_OP.enable` (blending is then ignored, as in GL): op codes 0 CLEAR,
1 AND, 2 AND_REVERSE, 3 COPY, 4 AND_INVERTED, 5 NOOP, 6 XOR, 7 OR, 8 NOR, 9
EQUIV, 10 INVERT, 11 OR_REVERSE, 12 COPY_INVERTED, 13 OR_INVERTED, 14 NAND,
15 SET, applied bitwise to the 32-bit RGBA8 words (`s` = source, `d` =
destination; `AND_REVERSE = s & ~d`, `AND_INVERTED = ~s & d`, `OR_REVERSE =
s | ~d`, `OR_INVERTED = ~s | d`, `EQUIV = ~(s ^ d)`).

#### 9.10.7 Color write

Per remaining sample, channels enabled in `COLOR_MASK` take the result; the
others keep the stored value.

#### 9.10.8 Early depth rejection (implementation note)

The per-sample depth test of §9.10.4 does not depend on the shaded color,
and the coverage modifiers of §9.10.1 and the alpha test can only *remove*
samples from `cov`. When the stencil test is disabled, or both its
`sfail` and `dpfail` operations are KEEP (a sample that fails the depth
test may fail the stencil test first, and then `sfail` applies), a pixel
whose covered samples all fail the depth test has no effect at all, so an
implementation may evaluate the depth test before texturing and discard
such pixels; if no pixel of a quad survives,
the quad is dropped before the texture unit. Depth and stencil *writes*,
and the stencil operations, still happen after shading with the final
coverage, so results are identical to the in-order definition. The gain is
performance only (P4); the model counts the pixels and quads this would
save (`zkill_pixels`, `zkill_quads` in its statistics) without changing
what it renders.

### 9.11 Clear

A `CLEAR` record behaves like a primitive covering every sample of every
pixel inside the scissor rectangle, bypassing §9.5–9.10 except: color is
written where `CLEAR.mask[0]` and `COLOR_MASK` allow, depth where
`CLEAR.mask[1]` and `DEPTH.write_mask` allow, stencil where `CLEAR.mask[2]`
with `STENCIL_FUNC.write_mask` as the bit mask. Values from `CLEAR_COLOR`,
`CLEAR_DEPTH`, `CLEAR_STENCIL`. A tile is touched in a frame when a clear
or primitive is binned to it (§9.4), whether or not it covers a sample
there; untouched tiles are not written to the framebuffer at `FRAME_END`,
touched ones are resolved and written whole. A touched tile's color
samples start as the framebuffer's pixels (§4.3), or as 0 when the
frame's `FRAME_END` carries `DISCARD`; depth samples start at `0xFFFFFF`
and stencil at 0.

### 9.12 Resolve

At `FRAME_END`, for every touched tile, each pixel's framebuffer word is:

- no multisample: the single sample's RGBA8;
- 2×: per channel `(s0 + s1 + 1) >> 1`.

written as `0xAARRGGBB` at `color_base + py · stride + px · 4`.

### 9.13 Fences

`FENCE` writes its 32-bit value to its address after every preceding
packet's effects are visible in memory, including the framebuffer writes of
a preceding `FRAME_END`. A fence does not itself render, and the command
processor does not wait at it: a fence behind a frame that is still
rendering is written when that frame is done, while the packets after the
fence are already being binned. Fences are written in submission order.

## 10. Performance model and budgets (informative)

| Stage | Target rate | Note |
|---|---|---|
**The design clock is 100 MHz** (D16, 2026-10-25): every rate below is
stated at 100 MHz, and the micro-architecture is designed for timing
closure at that clock on the Cyclone V SE (`doc/TIMING.md` holds the
design rules, the stage plan and the closure workflow). 62.5 MHz, the
predecessor's clock, is kept in the tables only as the fallback that
would still have to work functionally.

| Stage | Target rate | Note |
|---|---|---|
| Setup | 1 triangle per ≤ 120 clocks (≥ 830 k/s at 100 MHz) | ≈ 70 binary32 ops per triangle for Z, W, 5 C and 4 T planes; one shared FP mul/add/div unit. Overlapped with the rendering of the frame before (§4.3, D19) |
| Raster/depth | 1 quad (4 pixels, 16 samples) per 2 clocks | 200 M pixels/s = 800 M samples/s at 100 MHz |
| Early Z | per-sample depth test ahead of the texture unit (§9.10.8) | quads with no surviving pixel leave the pipeline here |
| Texture | 1 quad per 2 clocks with one bilinear stage; 1 quad per 4 clocks with two stages or trilinear (D13) | two filter pipes, each one bilinear pixel per clock, 8 texel reads per clock from an 8-bank cache; 200 M / 100 M pixels/s at 100 MHz |
| Resolve and load | 2 pixels/clock streaming (P5, D15), overlapped with rendering of the next tile | 512 clocks per 32 × 32 tile each way. A 60 Hz frame is 1.67 M clocks at 100 MHz; resolving the 2,040 tiles of 1080p takes 1.04 M clocks, a cleared 1024 × 768 frame 0.39 M. Write-out must hide behind the rendering of the next tile (double-buffered tile buffer). |

Tile buffer: 32 × 32 × 2 samples × (4 B color + 4 B Z/stencil) = 16 KB,
double-buffered 32 KB (≈ 26 M10K on Cyclone V; four samples until D29). Texture cache: 64 KB in
8 banks (≈ 52 M10K) so a quad's eight bilinear footprints are served in two
clocks.

**Resolution and clock.** Fill work scales with pixels, geometry does not,
so the resolution a game runs at is set by the texture row above and the
measured shading overdraw (doc/WORKLOADS.md: Quake II ≈ 2.5 shaded pixels
per screen pixel through two stages, Descent ≈ 3.2 through one, both means
over five frames). Shaded pixels per second at 60 Hz, against the rates of
the texture row:

| Workload | 640 × 480 | 800 × 600 | 1024 × 768 | 1280 × 720 | 1280 × 1024 | 1920 × 1080 | rate at 100 MHz (design) | rate at 62.5 MHz (fallback) |
|---|---|---|---|---|---|---|---|---|
| Quake II, two stages | 46 M | 72 M | 118 M | 138 M | 197 M | 311 M | 100 M | 62 M |
| Descent, one stage | 59 M | 92 M | 150 M | 177 M | 252 M | 398 M | 200 M | 125 M |

At 100 MHz, Descent runs 1024 × 768 at 60 fps with 25 % margin, and
Quake II reaches it with early Z (its measured depth-test failures remove
14 to 42 % of the quads, which brings 118 M down to 70 to 100 M), while
Descent gains nothing from early Z because it draws back to front. This
is why 100 MHz is the design clock and not a stretch goal: at the 62.5 MHz
fallback, 1024 × 768 at 60 fps is out of reach for both games (Descent
near 50 fps, Quake II near 30 fps before early Z), and only 800 × 600
fits. 1280 × 1024 is
the 4:3 ceiling for games: Descent reaches about 48 fps there at 100 MHz,
Quake II 30 to 45 fps. At 1080p both games are fill-bound near 20 to 30 fps even at
100 MHz; 1080p at 60 Hz is for light scenes (most savers, 2D, menus), where
the write-out rate (P5) and memory traffic set the floor: resolve 500 MB/s,
scanout 500 MB/s, plus 500 MB/s if tiles have to be loaded, out of the
DE10-Nano's 3.2 GB/s theoretical DDR3 bandwidth shared with the host.
The core reaches that memory through the framework's single 64-bit port,
measured on the device at ≈ 785 MB/s in each direction at once
(`doc/TIMING_LOG.md`, 2026-10-25); `doc/TIMING.md` §4 sums the streams
against it: 1024 × 768 uses under half of either direction, 1080p60
fits when tiles are not loaded. The bin record format of §9.4 stays.
The first draft's texture budget (one bilinear tap per stage per pixel per
two clocks) would have held both games near 10 fps at 1024 × 768 and 25 to
30 fps at 640 × 480 while the rasterizer idled; that is why D13 raised it.

## 11. Verification

- `model/` is the specification. Every algorithm above has a function of
  the same name; the module docstrings cite the section.
- `tests/` prove the properties this document claims: watertight fill rule
  (shared-edge checkerboards, fans, slivers, all orientations, with and
  without MSAA), exactness of `mul8`/blend rounding, reciprocal precision,
  texture wrap/filter identities, TexEnv tables, determinism.
- `tests/scenes/` render small scenes to PNG with recorded hashes; a change
  in any hash must be explained in the commit message.
- RTL bring-up compares, stage by stage, against traces dumped by the model
  (`--trace`).
- Game traces (Quake II, DXX-Rebirth) recorded through the driver are
  replayed through the model to measure the real primitive, texel and bin
  rates before RTL sizing is frozen.

## 12. Decisions log

| # | Decision | Why |
|---|---|---|
| D1 | Setup in binary32 with FTZ, no FMA | An IEEE-defined arithmetic is the cheapest way to make a model and RTL agree bit for bit; FTZ and no-FMA keep the FPGA unit small. |
| D2 | 1/256 px vertex precision, 1/16 px sample grid, ±8192 px guard band | Exact integer edge functions ≤ 46 bits; no host clipping in x/y. |
| D3 | Reference point at the clamped bounding box corner | Bounds Δ to 2^15 so plane evaluation fits 64-bit integers without per-triangle exponents for Z/color. |
| D4 | Integer plane stepping, direct evaluation in the model | Integer stepping is exact, so model (direct) and RTL (incremental) agree without drift. |
| D5 | Block-floating mantissas for 1/w and s/w | Full binary32 range on a fixed-width datapath; the common power of two cancels in the division. |
| D6 | Reciprocal by 256-entry table + 2 Newton steps, fully specified | Per-pixel exact division is too expensive; an exactly specified approximation is as deterministic. |
| D7 | Color and fog perspective-correct (revised 2026-10-24, same day) | The first draft made them screen-linear, as Voodoo-class hardware did and as GL ES 1.1 permits. Large vertex-lit polygons at steep angles (savers, Descent) show the warped gradient; the cost is five more multiplies per pixel against a reciprocal that is computed anyway. |
| D8 | Tile-based deferred rendering, 32 × 32, 4× MSAA | Depth/stencil never touch DRAM; MSAA and 24-bit Z become cheap; framebuffer traffic is one streaming write per tile. |
| D9 | Bin overflow spills tiles, never changes results | Determinism (§4.5) is worth a slow path. |
| D10 | Two texture stages, time-multiplexed in hardware | Lightmaps in one pass; the rate cost only applies when used. |
| D11 | No host-side plane math, no retained vertex buffers | Streaming arrays fit games; the host cost is bytes, not arithmetic. |
| D12 | `c = 0` for the mag/min switch | Simplest; within GL's latitude. |
| D13 | Texture unit at the rasterizer's rate: one quad per two clocks single-stage, per four clocks two-stage or trilinear (revised 2026-10-24, same day) | The first draft budgeted one bilinear tap per stage per pixel per two clocks, a quarter of the raster rate, and the first resolution estimate mistook the raster rate for the shading rate. Rendering real frames through the model showed 2.0 to 3.1 (Quake II, two stages) and 2.6 to 3.9 (Descent, one stage) shaded pixels per screen pixel, so at 1024 × 768 the draft's texture unit would have capped both games near 10 fps. Matching the rasterizer costs a second filter pipe and an 8-bank cache, both affordable once the predecessor core's block RAM is freed. |
| D14 | Early depth rejection specified as an implementation note with no behavioural effect (§9.10.8, P4) | The depth test is independent of the shaded color and later stages only shrink coverage, so testing first is safe; Quake II's roughly front-to-back world makes it pay, and the model's `zkill` counters measure by how much. |
| D15 | Every display mode from 480p to 1080p, including 1280 × 1024, is a required render size; 240p is not; write-out at two pixels per clock (2026-10-25) | The target platform outputs all of these modes and native rendering needs a framebuffer of the mode's size; 240p is left to the scaler. The tile machinery is size-agnostic (partial edge tiles, tested at 1920 × 1080 and at a 240-row frame), but write-out at one pixel per clock would by itself consume a whole 62.5 MHz frame at 1080p60. Two pixels per clock plus the full-clear load skip make 1080p60 reachable for light scenes; games at 1080p stay fill-bound near 20 to 30 fps (§10). |
| D16 | 100 MHz is the design clock, not a stretch goal (2026-10-25) | The measured fill (D13, doc/WORKLOADS.md) makes 1024 × 768 at 60 fps for both games depend on it. The predecessor closed 62.5 MHz only through register retiming and seed sweeps; this core is designed for 100 MHz from the first RTL line, with the rules and the per-stage timing probes of `doc/TIMING.md`, so that closure is a property of the design and not of a seed. |
| D17 | Perspective division at 27 bits: U1.26 / S1.26 mantissas (symmetric saturation, magnitude in 27 bits), 27-bit reciprocal, sign-magnitude quotient (2026-10-25; replaces the S1.31 / U1.31 of v0.1) | The Fmax probes (doc/TIMING_LOG.md) showed a 32 × 32 product to be three DSP blocks and two stages, which put the interpolators and reciprocals at 78 of the 80 DSP blocks the framework leaves, while a 27 × 27 product is one block at 226 MHz. The planes are computed from binary32 with a 24-bit significand, so bits beyond 26 carried no information; the reciprocal still reaches 25 correct bits. Effect on results: texture coordinates and colors change by one last bit in a small fraction of pixels (re-recorded golden scenes; the game frames compare to the real GPU as before). The plane evaluation itself keeps its 31 fraction bits so that stepping over a 2048-pixel bounding box stays exact. |
| D18 | `DISCARD` on `FRAME_END`; the driver sets it after every buffer swap by default (2026-10-25) | Yamagi Quake II clears only depth (`gl_clear` 0: 2,623 of 2,623 frames of the trace), so the load skip for full color clears never applied to it and every touched tile read its 4 KB back first (1,036 clocks of 32 × 32). GL leaves the back buffer undefined after a swap, as EXT_discard_framebuffer and tiled GPUs use; the start value 0 keeps the result deterministic (§4.5) and costs nothing when a whole-tile clear comes first. An application that relies on the back buffer surviving a swap, against GL, sees black where it does not draw; the driver keeps the back buffer when asked (D39: the load alone is no help when the frames go round several framebuffers). "Touched" now means binned to (§9.11), as the hardware always did: without `DISCARD` a binned tile that nothing covers is written back unchanged, under it the tile shows its start value. |
| D19 | Frames in flight: the command processor bins the next frame while one renders; fences behind a rendering frame wait in a queue, the bin heap holds two frames (2026-10-28) | Binning ran before the renderer, not beside it: the setup unit's binary32 program, about 150 clocks per triangle, cost a heavy Quake II frame 0.37 to 0.90 M of its clocks with the renderer idle (doc/BUDGET.md, change D). Overlapping it with the frame before hides it whenever the frame before renders longer than the next one bins, at the cost of a second bin heap half and the DDR traffic of binning during rendering. The host already keeps a frame's data until its fence (§4.4); only the copy-on-write rule had to name the frame before the current one. A second program unit would only have halved the front half, for many ALMs. Measured: heavy Quake II frames 11.9 to 21.2 % shorter, Descent 2.5 to 4.5 % (doc/BUDGET.md, D). |
| D20 | Early depth rejection needs both `sfail` and `dpfail` KEEP under the stencil test (2026-10-29; corrects §9.10.8 and the model's `zkill` statistics, which asked for `dpfail` alone) | The stencil test runs before the depth test (§9.10.3, §9.10.4): a sample whose depth test fails against the tile may still fail the stencil test, and its `sfail` operation then writes the stencil, so discarding the pixel early is only invisible when that operation keeps the stencil too. The RTL rejects whole quads in the walker (doc/CORE.md, doc/TIMING.md §3.4) under the corrected condition. |
| D21 | User clip planes on the host, six of them (2026-10-30) | Quake III draws a teleporter's destination as a portal view through `GL_CLIP_PLANE0` (doc/WORKLOADS.md), and neither driver had it. The host already clips every triangle against six planes (near, far and the guard band), so the user planes go in front of them, in eye coordinates and with the plane transformed by the inverse modelview when it is given, as GL defines it; the GPU is unchanged. GL ES 1.1 asks for one plane; six, desktop GL's number, cost nothing more on the host. The C driver's fast path leaves draws with a user plane enabled to the exact path. |
| D22 | The stencil test's operands: the GPU compares `S OP ref`, the driver swaps the order functions (2026-10-30) | GL defines the stencil test as `ref OP S`; §9.10.3 has always said `S OP ref`, and the drivers wrote GL's function into `STENCIL_FUNC` unchanged, so `LESS`, `LEQUAL`, `GREATER` and `GEQUAL` came out inverted (`EQUAL`, `NOTEQUAL`, `ALWAYS` and `NEVER`, all the earlier games used, are symmetric). Warzone 2100 darkens its stencil shadows where `0 < S` (`GL_LESS`, ref 0), which never passed: no shadows. Found comparing the model's render of a Warzone frame with the NVIDIA GPU's. The driver now maps GL's functions to the swapped codes (`LESS` → 4, `LEQUAL` → 6, `GREATER` → 1, `GEQUAL` → 3); the register and the GPU stay as they are. |
| D23 | Texture coordinate generation on the host (2026-11-05) | GLExcess generates texture coordinates with `glTexGen` in six of its twelve scenes, most of them sphere-mapped reflections (doc/WORKLOADS.md), and neither driver had it. The host already makes each vertex's eye coordinates, and for lighting its eye-space normal, so the generated coordinates take the place of the current ones there, before the texture matrix, in the same order of operations in the model and the C driver; the GPU is unchanged. Eye planes are transformed by the inverse modelview when given, as clip planes are (D21). The C driver's fast path leaves draws with generation enabled to the exact path. A colour or fog factor that comes out NaN (GLExcess draws particles from uninitialised positions) becomes 0 in both drivers, as the C driver's conversion already gave on both machines. |
| D24 | A quad is split along its 1st and 3rd vertices (2026-11-05) | GL leaves the split of a `GL_QUADS` quad into two triangles to the implementation. Both drivers split it (0, 1, 3), (1, 2, 3), which kept the 4th vertex, GL's provoking vertex, third in both triangles; NVIDIA splits it as a polygon fan from the 1st vertex, (0, 1, 2), (0, 2, 3), as both drivers already split a quad strip's quads. With a different color at each corner the diagonal shows: GLExcess's scene 10 had 1 % of its pixels up to 112 codes off NVIDIA's, and all within 4 after the change. Both drivers now split as NVIDIA does, the first triangle carrying the 4th vertex as its provoking vertex; the C driver's fast path, whose flat shading is the GPU's vertex-2 flag (§7.4), gives a flat-shaded quad's first triangle a fresh copy of its third corner with the 4th vertex's color and fog. |
| D25 | Texture format 8: a framebuffer's pixels (ARGB8888) stored in rows, so that a framebuffer can be bound as a texture (2026-11-11) | Render targets (SDL2's `SDL_SetRenderTarget`, GL's framebuffer objects) need a frame's picture as a texture. A frame can already render into any surface (`SET_FB`) and end at any point, but a framebuffer is rows of pixels and a texture 4 × 4 blocks, so the driver would read the surface back and upload it again at every change (640 × 480: a megabyte each way, and the read-back alone took 72 ms). The texel address already goes by a block shape per format; rows are one more shape, 16 × 1, with the level's width a power of two as before. The texture cache keeps a line's texels in four banks by texel parity so that a footprint's four taps read four different banks; a row has one parity in `v`, so for rows the bank is `(u + 2 · (v & 1)) mod 4`: neighbours in a row lie in neighbouring banks, the rows `v` and `v + 1` two banks apart. A frame that renders into such a surface must not appear on the screen, and neither must the first part of a picture that is ended for it and continued afterwards: `FRAME_END` got `OFFSCREEN` (A bit 1), which the frame descriptor carries to where the finished frame's framebuffer is handed to the screens. Measured alone (probes 11 and 17, 7 ns constraint): the address unit 146.8 → 151.9 MHz and 2,114 → 2,100 ALMs (noise), the cache 140.8 → 141.7 MHz and 2,930 → 3,078 ALMs. The texel is the framebuffer's word `0xAARRGGBB` (red and blue the other way round than format 0), its alpha the resolved alpha: the model's tests sample the same texels both ways and get the same, the tile renderer's simulation matches the model on the golden scene `rows_cube`. |
| D26 | The scissor registers hold the scissor box cut to the viewport for draws; a clear goes by the box alone (2026-11-12) | GL clips a primitive to the view volume, whose sides are the viewport's edges, so nothing is drawn outside a viewport. The host does not clip in x and y (F3) and both drivers set the scissor registers to the application's scissor box only, the whole framebuffer without one: a triangle reaching past a viewport smaller than the window was drawn there. Descent 3 narrows its viewport to a letterbox in its cinematics and keeps a 3D view smaller than the screen when a pilot's stored view size is; the scene showed in the bars and around the view, where the engine no longer draws what it takes for outside, and walls and floors seemed to vanish too early (three frames of the opening against a real GPU: 68 to 86 % of the pixels within 4 before, 97.8 to 99.7 % after). The registers now hold the pixels whose centers both the scissor box and the viewport contain; `CLEAR`, which GL limits by the scissor alone, gets the box's values written before it and the draws' values after it. No packet changes while the viewport covers the window. Wide points and lines, which GL lets reach past the viewport by their width, are cut at it. |
| D27 | The secondary color stays out of the core, and is not drawn at all for now (2026-11-16) | OpenGL 1.4's color sum (`GL_COLOR_SUM` with `glSecondaryColor`, and lighting's separate specular color) adds a second color per vertex after the texture. A vertex has one color (§6.1); a second is three more attribute planes (r, g, b) through setup, the record, the plane stepper and the perspective division. What that costs was measured, not designed: the own framework's compile of core 0.12.0 at fitter seed 4 (36,507 ALMs, 62,358 registers, 91 DSP blocks, 485 M10K; a fresh compile of the tree gave the released core byte for byte) against the same tree with the fog plane, a plane of the same kind, not interpolated (`persp_divide` with four color planes, the fog stage fed alpha): 35,724 ALMs, 60,947 registers, 89 DSP, 483 M10K. One such plane is 783 ALMs, one DSP block and one M10K in each lane's divider; by synthesis most of it is the plane stepper (406 ALUTs, 732 registers) and the two dividers (196 ALUTs, 149 registers each). Three planes: about 2,350 ALMs, 6 DSP blocks and 6 M10K, with the three adders after the texture stage and setup's side about 2,450 ALMs (estimated, not measured), 87 % of the device becoming 93 %: nearly half of the 5,403 ALMs that are free. Per triangle, from the setup microcode generator run with three more color planes (not in the tree): the binary32 program is 165 instructions for 130 untextured, 187 for 156 with one texture stage, 203 for 177 with two, and the record nine words longer, so it could only be a mode, whose further program variants no longer fit the microcode memory's 2,048 words. The remaining space on the FPGA is better used for what speeds up busy scenes. The other way, a second pass in the driver (the primitive drawn again with the secondary color and added in the framebuffer), needs no change of the core and is not exact for blended and alpha-tested surfaces; it is not built either. No game ported so far asks for the color sum, and a program that knows it looks for `GL_EXT_secondary_color` or `GL_EXT_separate_specular_color`, which the drivers do not announce. |
| D28 | Colors screen-linear, fog still perspective-correct (2026-11-17; reverses D7 for color) | The second texture stage in the same clock as the first (two passes of the texture cache a clock, its RAMs at twice the core's clock) needs room in the chip that only giving things up makes: its own texture path is about 4,800 ALMs, and the chip is 89 % full (doc/BUDGET.md, "What each area saver frees"). Without the division the colors take no product and their planes are narrow: 1,727 ALMs and 8 DSP blocks, measured in whole compiles. Chosen after comparison pictures from the model: Duke Nukem 3D unchanged (white vertex colors; its shading is fog), Descent's vertex-lit walls at steep angles up to 34 of 255 levels different, the reason D7 gave. Fog stays perspective-correct ("fog must stay perspective correct"): screen-linear fog bent Duke Nukem 3D's distance shading into a wedge along a floor polygon's diagonal, and Voodoo-class cards took fog from the depth, too. Class A (§9.3.5) at 17 fraction bits, its slopes saturated at 26 bits (§9.3.7), so a 30-bit stepper is exact. |
| D29 | Two samples a pixel instead of four (2026-11-17; D8's 4×) | Room for the second texture stage, with D28: the samples' tests, banks and resolve are 2,692 ALMs less than with four, 83 RAM blocks fewer without multisampling at all (4,567 ALMs). Multisampling stays (3dfx-style colours, but 2x MSAA). Diagonal pattern `(−4,−4), (4,4)` in 1/16 px (§9.5.1), alpha to coverage over 0, 1 or 2 samples (appendix D), resolve the rounded mean. With D28 and the second stage the chip measured 85 % full, against 89 % before. |
| D30 | Display lists hold array draws as array records; OpenGL 1.0's evaluators, 1D textures and selection on the host (2026-11-18) | GL dereferences the arrays when a `glDrawArrays` or `glDrawElements` is compiled into a display list (OpenGL 1.5, section 5.4). Both drivers left such draws out of the list, and the C driver drew nothing of them while compiling: the demo programs' spheres, tubes and models are compiled so, and a dozen of them stayed black. A list now keeps the draw as an array record: a copy of the elements it reads from each enabled array, in their own types, and for `glDrawElements` its indices less the smallest, drawn when the list runs through the arrays' path (the C driver's fast one where it applies), so a list's draw costs what the same draw from the program costs (600 lit spheres a frame: 259 ms against 283 ms directly and 594 ms as immediate calls on the MiSTer). When an enabled array cannot give every element the draw reads, or the indices are spread far wider than they are many, the draw is taken apart into immediate calls (`glBegin`, each element's values, `glEnd`). The C driver also records every color call into a list now (only `glColor4d` and the float forms that call it did) and packs a list's calls (binary32 values where each is one exactly). On the host, from the driver's own calls: evaluators (`glMap1`/`glMap2`, `glMapGrid`, `glEvalCoord`, `glEvalPoint`, `glEvalMesh`; a map counts as enabled once defined, `GL_AUTO_NORMAL` as on when there is no normal map); a 1D texture is a 2D texture one texel high, `GL_TEXTURE_1D` the 2D switch and binding of the unit (with `GL_REPEAT` or `GL_CLAMP_TO_EDGE` as the t wrap any t reads the one row; a unit cannot hold a 1D and a 2D texture at once); selection and feedback draw nothing and answer no hits, no primitive is transformed for a hit record. The GPU is unchanged. |
| D31 | Lines and points are never culled, and a clipped line keeps its whole visible part (2026-11-18) | The host draws a line as a quad around the segment and a point as a square (§7.4), and the GPU culls every triangle by its winding (§9.3.2); GL culls polygons only. A line's quad (the corners `a + n, b + n, b − n, a − n`, `n` the segment's normal) is always counter-clockwise as GL sees it and a point's square always clockwise, so with `GL_CULL_FACE` on, every point vanished under the default state (back faces culled, `GL_CCW`) and every line under `glFrontFace(GL_CW)` (two demo programs lost their floors). Both drivers now mirror the quad when the CULL register would discard it (`n` negated; the square's corners the other way round), for back and front culling; with both faces culled no winding gets through, and the drivers leave it so. Both drivers also took a clipped line's ends as the clipped polygon's first vertex and the next one different from it; when the segment crosses a plane, those can be the two points where it does, a rounding apart, and the line shrank to nothing. The ends are now the polygon's two vertices farthest apart along the segment. The GPU is unchanged. |
| D32 | `glPolygonMode` on the host; two-sided lighting's face from the packed positions (2026-11-18) | Polygons drawn as their edges (`GL_LINE`) or their vertices (`GL_POINT`), each face by its own mode: a demo program draws its strip as a grid so, and wireframe settings of a dozen demo programs ask for it. Both drivers take a primitive apart into its polygons (a quad strip's quads in their boundary order), find each one's face from the clip coordinates (the sum of the determinants of (x, y, w) over its fan: positive is counter-clockwise as GL sees it), cull it themselves when it is drawn as lines or points (GL culls before it applies the mode, and the GPU culls no line's or point's quad, D31), and draw it filled as before, as lines or as points, polygon after polygon; a back face's lines and points take the back color under two-sided lighting. Edge flags are not kept: every edge of a polygon is drawn, a quad's diagonal is none. The C driver's fast path leaves such draws to the exact path. Two-sided lighting's face of a filled triangle now comes from its positions as packed (1/256 px; the GPU's A2 of §9.3.1) in both drivers: from the projected doubles, a triangle seen nearly edge on could take the other face's color in one driver and not the other (moebius, frame 2: 12 of 4,974 vertices). The GPU is unchanged. |
| D33 | The bin heap below the core's window, 128 MB by default; records placed from a half's end down (2026-11-18) | The binner placed records and list chunks with one 18-bit line pointer, so a half ended at 16 MB and the heap at 32 (larger halves wrapped and hung the core); the driver gave 16 MB, and a frame of more than about 22,000 textured triangles lost what did not fit (§9.4 spills; the core drops): Jedi Academy's yavin1 overflowed, and so did two demo programs. Widening the pointer where it is kept, in the tile state table (head and tail of 2,048 tiles' lists), needs two more RAM blocks, and core 1.0.0 uses all 553. So the chunks keep their 18-bit offsets and grow from 0x104000 up (at most to 16 MB: 260,000 chunks, 3.9 million list entries a frame), and the records, which no table holds, are placed by a 22-bit offset from the half's end down (identity level 14, core 1.0.1); the free lines between the two are one register, and a record's fit is its 4-bit length against it. A half may now have 256 MB. The window the driver maps (0x3000_0000, 256 MB) has no room for that beside 168 MB of textures, but the 192 MB below it, from 0x2400_0000, are used by nothing (Linux ends at 511 MB; MiSTer's main maps 24.9 MB at 0x2200_0000), and only the core touches the bin heap: from level 14 the driver puts it there, 128 MB by default (`PND_BIN_MB` 16 to 192), ending at 0x3000_0000; older cores keep 16 to 32 MB at 0x3400_0000. MiSTer gives cores no claim to that memory (cores get 0x3000_0000 and up), so its being free is observed, not granted: the driver reads the other programs' mappings at every session's start and keeps the heap in the window when one covers it. 128 MB: two halves of 64 MB hold more triangles than the ARM hands the core in a frame at 4 to 5 frames a second (about a million a second on the fastest path). The heaviest frames of the ten recorded game streams: Jedi Academy 37,021 triangles to the core (about 14 MB of records with two textures, near twice an 8 MB half), its multiplayer 20,940, all others below 9,000; a demo program with its own settings 157,800 (about 40 MB untextured). The spill of §9.4 stays unbuilt (each tile's depth and stencil stored and loaded, a spill area of 33 MB at 1920 × 1080, the renderer started from the binner). The overflow flag (doc/CORE.md §6, 0x18 [32]) now clears when the core takes a new session, so a program reads its own: it stayed set until the core's reset, and a program whose first frame overflowed, or that came after one that had, could not tell (a demo program, 158,000 triangles a frame, overflowed 16 MB halves unreported). When another program maps it, the driver keeps the heap in the window, 32 MB, and warns on the screen. The texture heap takes the 16 MB the bin heap left in the window (184 MB from 0x3400_0000 on level 14); emulation keeps the old layout, so the canonical packets are unchanged. The model has no bin heap and is unchanged. |
| D34 | A frame's vertex data may fill all three vertex buffers; a batch ends at 4 MB (2026-11-19) | The C driver keeps three vertex buffers of 8 MB, one per frame in flight (doc/CORE.md §5), and dropped every draw past its frame's 8 MB: a demo program (330,000 triangles a frame to the core, 15 MB of vertex data on the fast path) lost half of every frame. When a frame's data outgrows its buffer, the driver now waits until the frames before it are done and goes on in the other two (above its own to the area's end, then from the area's start up to its own); the frame after it waits for it before it writes anything. Only such frames give up their overlap with the core; the ten recorded game streams stay under 2 MB a frame (Jedi Academy's heaviest 1.4) and never get there. Draws beyond 24 MB are still dropped (winduprobot with its own 25 robots wants more). Bigger buffers would take the room from the texture heap for every program, for the sake of savers that run at one frame a second or less. The exact path's batch grew for as long as the state stayed the same, so a single draw could outgrow all three buffers at once (a frame of 54 MB was one draw in `tools/vbtest.c`; covid19 is 71 MB a frame on the exact path, where the GPU culls the back faces): both drivers now end a batch at 4 MB, before the primitive that would follow. The model's vertex ring (24 MB, from its start every frame) holds what the three buffers hold. The GPU is unchanged, and so are the packets of every frame whose batches stay below 4 MB (the ten game streams', byte for byte). |
| D35 | Paletted textures on the host; the drivers make no P8 (2026-11-19) | A player porting Naomi games asked for 8-bit indexed textures with a 256-entry RGBA palette chosen per draw. P8 is in §8.3, but the core does not load palettes (`tex_unit.sv` ties the palette memory's write port off): a P8 texture on the device decoded through an empty palette, and both drivers made P8 of OES_compressed_paletted_texture's formats, so such a texture came out black on the device (none of the ports uses them). Loading palettes in the core needs a copy of the palette for every two of the 16 texels the texture path reads a clock, and core 1.0.1 uses all 553 RAM blocks; the tiles would reload a palette at every state change that switches it. So both drivers take the palettes: EXT_paletted_texture (`glColorTableEXT`, `glColorSubTableEXT`, levels of `GL_COLOR_INDEX1/2/4/8_EXT` from `GL_COLOR_INDEX` pixels, palettes of 1 to 256 entries in any of the color formats the drivers take), EXT_shared_texture_palette and the OES formats. A paletted texture keeps its levels' indices and its own palette; at every draw its levels are what the indices give through the palette in effect (the shared one while `GL_SHARED_TEXTURE_PALETTE_EXT` is on, else its own; an index masked to its bits and to the palette's width; a palette never set is the extension's initial one, one RGBA entry of 1.0, the shared one too, whose state table says "empty" while its text says "All palettes are initially..."), stored in the storage format of the palette's internal format (RGB565, RGBA4444 and RGBA5551 for the OES formats: nothing lost), mipmap levels the application's as indices or made from level 0's colors. The C driver keeps the images made with up to eight other palettes per texture and binds one again when its palette comes back (a palette chosen per draw costs a `BIND_TEXTURE`, not an expansion and an upload); the model expands every time, and the packets are the same (the canonical log names an image by its bytes). Indices of 12 and 16 bits and palettes of more than 256 entries are not taken. P8 stays defined for a core that loads palettes. No PC driver offers these extensions any more (NVIDIA's and Mesa's on the build PC do not), so no PC picture checks them: the semantics are the extension specifications', read where the two drivers share them (the initial palette, index masking, `GL_COLOR_INDEX` only into an index texture, no copy into one); that the palette's internal format gives the texture's components is the reading of a specification that does not say it. As with `glTexImage2D`, the C driver carries out `glColorTableEXT` at once while a display list is compiled; GL lists it. No port changes its path: Quake II's gl1 takes the shared palette only with `r_palettedtextures 1`, PrBoom+ only with its paletted option. The GPU is unchanged. |
| D36 | `GL_BGRA` with the packed 16-bit types (2026-11-19) | Both drivers decoded `GL_UNSIGNED_SHORT_4_4_4_4(_REV)`, `5_5_5_1` and `1_5_5_5_REV` as if the format were always `GL_RGBA`, so ARGB4444 (`GL_BGRA`, `4_4_4_4_REV`) and ARGB1555 (`GL_BGRA`, `1_5_5_5_REV`) came out with red and blue exchanged. A packing names the format's components in its order: with `GL_BGRA` blue stands where red does with `GL_RGBA`. Found for a Naomi port, whose palette RAM is ARGB4444; none of the ten recorded game streams uploads these formats (their packets are unchanged). |
| D37 | The core reports its own version (2026-11-20) | The core's version (SemVer, doc/DISTRIBUTION.md "Versions") was in its OSD only (the `V` line of `fpga/confstr/pinedra.txt`, a string Main reads and the core never sees); the driver and Pinedra Config showed the number of the package's list (`pinedra/VERSIONS`), which says what was installed, not what is loaded (a trial core, a core copied by hand). A program needs the version of the core actually loaded. After its reset the core writes its version into the control block's 0x58 right after the identity (doc/CORE.md §6: PATCH, MINOR, MAJOR in 16 bits each), from parameters of `core_top.sv` (`VER_MAJOR`, `VER_MINOR`, `VER_PATCH`); `fpga/mkconfstr.py` refuses to make the configuration string when its `V` line says another number, and `tests/test_core_version.py` compares the two. Identity level 15, core 1.1.0 (a new ability, MINOR). A program takes the word only from level 15: the memory keeps what an earlier core wrote through a core load, so an older core would show a newer one's number. The number is part of the compiled design: it is set before a seed sweep, and a new one is a new compile, never a swap of the configuration string alone (`build.sh cores` changes the name only). Nothing else changes; the model has no control block and is unchanged. |
| D38 | Projective texture coordinates through `rhw` (2026-11-20) | In Doom on the device the sky's texture is broken up where two sky walls meet. PrBoom+'s sky (its "standard" sky, the one without mouse look; dsda-doom's for Heretic and Hexen the same) generates s, t and q from eye planes (q = eye z) and scales and translates them by the texture matrix: a texture fixed to the screen, whatever wall it is drawn on. GL divides by q at every pixel, after interpolating s, t and q. Both drivers divided by q at the corners and handed the GPU the quotients, which it interpolates perspective-correctly: right only where q is the same at the three corners, so each wall seen at an angle bent the sky by its own perspective, and neighbouring walls' skies did not meet (several texels apart in `tests/test_gl.py`'s two walls). The GPU's texture coordinate is the interpolated `s·rhw` over the interpolated `rhw` (class T over class W, §9.3.5 and §9.7), and `rhw` serves nothing else but the fog (class C): with `rhw·|q|` for `rhw` and `s/q` for s the quotient is `Σλ s/w / Σλ q/w`, GL's division, exactly, for any q of one sign across the triangle (the sky's `|q|/w` is 1 at every corner: screen-linear, as it should be). So the GPU is unchanged and both drivers send that (§6.3): where the units the draw textures with share the vertex's q (one unit, or two with the same q) and the product is a positive normal binary32; q of 1 or 0 leaves `rhw` as it was, so every draw that is not projective keeps its packets to the byte (the ten recorded game streams on both of the C driver's paths; the Doom stream's 32 sky draws in 600 frames changed, the model's and the C driver's the same). Vertices keep s, t and q undivided until the packing, and clipping interpolates them, so a clipped corner's coordinate is GL's too. Limits: two units with different q at a vertex keep the division at the corners (the GPU has one `rhw`); on a projective triangle the fog is weighted by `|q|/w` instead of `1/w` (the sky has no fog). The C driver's fast path leaves draws that may be projective to the exact path (q generated, a texture matrix whose q row is not (0, 0, 0, w), four coordinates in an array or a q other than 1 in immediate mode): the sky is a few polygons a frame. Driver 0.5.37. |
| D39 | The back buffer kept across a swap: the frame before drawn into the new one as a texture, in the driver (2026-11-21) | Programs that draw over their last frame and never all of it rely on the back buffer surviving a swap, which GL leaves undefined: programs drawn through Xlib over GL draw only what changes, and one dims its last frame instead of clearing (the census's frame of it a fifth as bright as the PC's). The frames go round four framebuffers (doc/CORE.md §5), so a frame without `DISCARD` would load the one from four frames before. Asked (`pnd_gl_preserve`, `PND_PRESERVE`), the driver gives the window's framebuffers rows a power of two wide, which format 8 needs (D25), where four of them still fit their 8 MB (up to 1280 × 720 and 1024 × 768; not 1920 × 1080), and at every swap draws the framebuffer just finished into the next one: one rectangle over the window, nearest texels, nothing tested or blended, the program's state put back. The frame still carries `DISCARD`; the rectangle covers the window, and an area's borders stay black. Measured on the device (driver 0.5.38, core 1.3.0): a picture drawn once and then 60 frames with nothing or a small rectangle each read back byte for byte, color and alpha, at 320 × 240 to 1280 × 720, in an area, at 240p, with and without multisampling; that program's frame 90 within 8 levels of the PC's everywhere (none before); a program through Xlib over GL 6.3 ms a frame at 640 × 480 where its own window texture took 10.0 (1280 × 720: 14.3 against 31.6). The cost is the window's pixels once more a frame and a draw. A core whose tiles load from another framebuffer than they store to would keep it without the texture and without the power-of-two rows; not built. Not in the model's driver (it has no framebuffer objects either); off, the packets are the same as before. |
| D40 | Lines without multisampling by GL's single-sampled rule, the same pixels both ways (2026-11-21) | The host drew every line as a rectangle around the segment (D31), GL's rule for multisampled lines, also where nothing is multisampled: a slanted line of width 1 lit up to two pixels a column, and its first and last pixels went by the direction of the rectangle's edges. a program's lines in XOR mode (X11 over GL: X draws without anti-aliasing, so the port runs without multisampling) draws each line out and back; on a PC's GL only the turning points stay lit; here about as many pixels stayed lit, but others (2,348 pixels different after 300 frames, of about 1,190 lit). Without multisampling (`FB_CONFIG` off, or `GL_MULTISAMPLE` off), both drivers now draw a line whose ends have the same w as a parallelogram whose short sides run along the minor axis (the width's pixels in each column, or row, of the major axis), built from its ends in the order of the major axis whichever way it runs, cut at the pixel boundaries after its first column and before its last; it draws its first column and the middle, never its last column: GL's first pixel in, last out, and a line and its reverse draw the same pixels in between, to the pixel, also within a 256th of a pixel of a tie (a shift of the ends alone moved the line sideways by its slope over 256, a different way each direction). Every corner lies a 256th of a pixel down the framebuffer's minor axis, so that an exact tie goes to one pixel whatever the edges' direction (the other way matched the PC less: qix's lines 113 pixels off at frame 30 instead of 11). Attributes are interpolated in screen space, which the same w makes GL's; with flat shading every corner takes the second vertex's color. A line whose ends differ in w keeps the parallelogram with its ends a 256th back along the major axis. Multisampled lines are as before, and so are all games' packets. Checked: the model against GL's rule in eight directions at widths 1 and 3, both ways on random lines and qix's, XOR out and back; the model and the C driver's exact path the same packets (`linetest.sh`); on the device qix's lines, XOR lines and Complex polygons (cut into triangles by the port's layer) against a PC's GL over 300 frames: the same pixels lit but 2 of 1,197 (XOR), 0 (polygons). |
| D41 | Reads of the frame being drawn, the raster position and `glCopyPixels`; copies by the GPU (2026-11-22) | The C driver read the last finished frame for every framebuffer read, one frame late against §4.4. programs drawn through Xlib over GL copy parts of their window onto itself (XCopyArea: one turns its window with about 690 copies of some 22 x 22 pixels a frame, each from what the ones before it left), and its GL savers copy their frame into a texture (noof, every frame). Both drivers now end the part drawn into the window at a read (`FRAME_END` with `OFFSCREEN`, and `DISCARD` as the frame's first part would have it), and the frame's end then carries no `DISCARD`, so its tiles load what the parts before left; a read by the CPU waits at a fence word of its own (`PND_RFENCE`, 0x3100_1010; the swap's fence counts frames). The GPU keeps no depth or stencil across such an end (§4.3), so while the part holds values a later draw could test against (a draw with the depth test and its mask on, or the stencil test; a clear other than of the whole buffer to the start values; for the batch not yet sent, by its registers) a read of the window takes the frame before, as all reads did: Jedi Outcast copies the background of its distortion effects between its world and the effects drawn against its depth. So does a read of the front buffer (`glReadBuffer`) and one before anything of the frame was drawn (a screenshot after the swap). A render target is read as it is. The C driver alone (it has the framebuffer objects and the back buffer kept, D39, which the model has not; `PND_COPY_CORE=0` gives the model's packets): `glRasterPos` (a vertex transformed and lit as any, valid inside the view volume and the user clip planes), `glWindowPos`, `glPixelZoom`, `glCopyPixels` of color, and copies by the GPU. A copy reads the surface's rows as a texture of format 8 (D25), which needs rows a power of two wide: a render target's are, the window's are with the back buffer kept and, from 0.5.40, from the frame after a program's first copy from it (up to 1280 x 720 and 1024 x 768). `glCopyTexImage2D` and `glCopyTexSubImage2D` into a texture of level 0 alone, sampled without mipmaps, RGB or RGBA (a render target's texels are the framebuffer's, where GL takes red alone for luminance) and wrapped as its rows allow: the texture becomes a render target with its level written into it, and a pass draws the rectangle into it; the CPU reads it back before it changes the texture or needs its level. That pass ends the part being drawn, so the GPU copies so only while the part holds no depth or stencil values (Jedi Academy's multiplayer copies the background of its distortion effects from the frame before, between its world and the effects tested against its depth; at 1024 x 768 the window's rows are a power of two wide anyway, and a first build lost that depth). `glCopyPixels` from another surface draws straight from its rows; onto the surface drawn into it cannot (the GPU renders a pass tile after tile and stores each before the next, so a pass that sampled what it draws would find tiles before changed), so it draws from a picture of the surface in a texture of the driver's, taken in a pass of its own, and kept: the rectangles copies drew since are noted with where their pixels are in the picture when the copy was a plain one (no logic op, blending, tests, scissor, masks or zoom, on whole pixels, in a window not scaled), else as unknown; a copy's source is cut by them, the latest first, and each piece drawn from where its pixels are in the picture. Only a source over an unknown rectangle, anything else drawn or cleared since, a new frame or surface take the picture again. Pixel rectangles follow GL's rule: the fragments whose centres lie in the zoomed rectangle, nearest texels, through the program's tests, blending, logic op and masks; their texturing and fog are not applied. Measured on the device (core 1.3.0): `tools/rdcheck.c` (rectangles on whole pixels against the same operations on the CPU: reads in the frame, 200 overlapping copies with XOR and zoom, texture copies with a sub-image by the CPU between, render targets) every byte the same at 320 x 240 to 1920 x 1080, with and without multisampling and the back buffer kept; that program against a PC's GL with its lines off 0 pixels different at frames 30, 100 and 300 (158,854 lit), 33.5 frames a second (7.3 with a pass for each copy and its picture; the PC 64); noof 59.7 frames a second, the display's rate (45.2 with 0.5.39's late copy by the CPU, 39 with an exact one). The ten recorded game streams' packets are unchanged. |
| D42 | `glDrawPixels`, `glBitmap` and dashed lines (`glLineStipple`) (2026-11-22) | The last of OpenGL 1.0's ways to draw through the raster position (D41), and dashed lines, which old GL programs and demos use for text, images and outlines. `glDrawPixels` (C driver): the pixels by the unpack state, in every format and type the textures take, in a texture of the driver's and drawn as a pixel rectangle at the raster position, zoomed, by D41's rule (fragments whose centres lie in the zoomed rectangle, nearest texels, the program's tests, blending, logic op and masks; not textured or fogged), in pieces of at most 2048 x 2048; depth, stencil and color index pixels are not taken. `glBitmap` (C driver): the set bits as rectangles on whole pixels (a row's runs, merged with the same runs of the rows above), the lower left corner at the raster position less the origin rounded down, in the raster color, through the program's per-fragment state; then the raster position moves by the bitmap's move, also for a bitmap without bits (`GL_UNPACK_LSB_FIRST`, row length and alignment taken). A display list keeps both calls' pixels as unpacked when it was compiled. Dashed lines (both drivers, the model to the bit): with `GL_LINE_STIPPLE` on, a segment's fragments are its columns (rows) of the major axis as a line without multisampling has them (D40: from its first end's column to the one before its last end's), counted from its first end from a counter that starts at 0 at each primitive and at each segment of `GL_LINES` and goes on along strips, loops and a polygon's edges; fragment k is drawn where bit ((counter + k) / factor) mod 16 of the pattern is set. Runs of drawn fragments are pieces of the line on the columns' edges (without multisampling, the ends at the same w), else parts of the segment between the runs' edges along the major axis, drawn as segments of their own between vertices interpolated perspective-correctly. The fast path leaves dashed lines to the exact path. `GL_LINE_STIPPLE` is a switch of its own beside the 32 of the enable word. Measured on the device against a PC's GL (NVIDIA), without multisampling (`tools/pixshots.c`): `glDrawPixels` in seven formats, zoomed, mirrored, blended and from a list, and `glCopyPixels` zoomed and mirrored, every pixel within one level; dashed lines in every direction, strips, loops and a polygon's edges 2 pixels different (ties, D43); `glBitmap` the same but where the PC's raster position, computed in single precision, lands a hair below a whole pixel that the driver's, in double precision, hits (294 pixels: six glyphs one pixel to the left there). The ten recorded game streams' packets are unchanged. |
| D43 | Ties of single-sampled lines go toward GL's lower window coordinates (2026-11-22) | D40 moved every line's corners a 256th of a pixel down the framebuffer's minor axis, so that a line running exactly between two pixels takes the same one in both directions; along a flat line's minor axis (y) that is GL's lower window y, along a steep line's (x) the higher x. Comparing dashed lines with a PC's GL showed its steep lines' ties on the lower x (26 of 27 tie pairs). The steep lines' corners now go a 256th of a pixel left: toward GL's lower window coordinates on both axes, still the same way in both directions (XOR drawing undoes itself). Both drivers, both C paths and the model. a program's lines through Xlib over GL against the PC: lines 60 pixels lit on one side only at frame 300 instead of 725 (6 instead of 9 at frame 30), XOR lines 0 as before; `tools/pixshots.c`'s dashed lines 2 pixels instead of 54. Multisampled lines and every game's packets unchanged. |
| D44 | The polygon stipple and the accumulation buffer, in the C driver (2026-11-22) | OpenGL 1.0's last two drawing features the driver lacked. `glPolygonStipple`: the core has no fragment mask, so a texture stage the draw leaves free takes the 32 x 32 pattern: an alpha texture repeated across the window (255 where the bit is set, nearest texels), each corner's texture coordinates its window position over 32, the stage modulating the alpha (the color as it is, the alpha times 0 or 1), the alpha test dropping alpha 0 (the program's own test where it drops 0 too: greater than anything, greater or equal or equal to more than 0, not equal to 0; else greater than 0 where the program has none). An untextured draw takes stage 0 with an rhw of 1, so the coordinates interpolate on the screen as window positions do: exact (the fog, the only other thing rhw weighs, linear too); a draw with one texture takes stage 1, the coordinates divided at the corners: exact in 2D, bent a little across a polygon in perspective (the stages share one rhw, D38). With two textures, or another alpha test, the polygon is drawn whole and the call counted as unsupported. Only filled polygons; the fast path leaves them to the exact path. A fragment of alpha 0 where the pattern lets it through is not drawn (GL draws it). `glAccum`: the window's accumulation buffer on the CPU, four signed 16-bit values a pixel (-1 to 1; the core's render targets keep 8 bits, too few for passes of an eighth), operations in 16.16 fixed point, vectorized: `GL_ACCUM` and `GL_LOAD` read the color buffer drawn so far (D41's read, also with depth in the part, which an accumulation pass clears anyway), `GL_ADD` and `GL_MULT` on the buffer alone, `GL_RETURN` value times the buffer drawn as a pixel rectangle through the color mask and scissor only; every operation and the buffer's clear keep to the scissor box; `glClearAccum`, `GL_ACCUM_BUFFER_BIT`, 16 bits a component reported. Over 640 x 480 on the device `GL_ACCUM` takes 20 ms, `GL_LOAD` 18, `GL_MULT` 7, `GL_RETURN` 30 (each with a triangle drawn before it). Measured against a PC's GL (NVIDIA) with `tools/pixshots.c`, without multisampling: stippled polygons (flat, smooth, textured, blended, two whose patterns meet) the same pixels but 17 along the line where a triangle's alpha crosses an alpha test's reference of one half (GL rounds the reference to the color's precision, the PC compares it unrounded: the alpha test's, not the stipple's); the accumulation buffer (four passes moved by quarter pixels at a quarter each, a load, multiply, add and return in a scissor box, a clear value) every pixel within one level. Not in the model (it has no framebuffer and no render targets); the ten recorded game streams' packets are unchanged. |
| D45 | Ordered translucency by the host and window-space vertices (2026-11-22; implemented in driver 0.5.44, a trial in a program pending) | A port of a game written for hardware that orders translucent polygons itself (an arcade board of 1999 with a deferred tile renderer) orders them on the CPU: per triangle by the middle of its 1/w range, translucent triangles deep in depth cut at the depths of the flat ones in front of them so that each part sorts right. In its busiest scene that took about 5 of its thread's 16.7 ms at the MiSTer's 800 MHz, the reason the scene could not hold 60 frames a second, while the driver's thread on the other core had about 8 ms a frame to spare. Moving the sort onto a thread of the port's own did not help (it waited for the result at once, and the other core was busy with the driver's work on the frame before at that moment); the driver's thread orders the set in its own pipeline stage, while the program goes on. §4.6 defines the order as an opt-in capability with optional keys of the program's own, to the bit, so that the model and the C driver agree; it follows that port's rule (the thresholds 1.25 and 1.05, the groups of shallow triangles, the cut limits), written from its behaviour: the port is AGPL-licensed and no code of it may enter the driver. Chosen the same day: the names as drafted, 1/w as the default key, and the program's vertex conversion taken over too, by window-space vertices (§4.7, with BGRA color arrays and a minimum area): the port computed clip coordinates from its screen values for the driver to divide back (about 4 ms of its thread at 800 MHz for its triangle conversion, the batching included). The cuts are defined in window space, so that from window-space vertices with 1/w keys they are the program's own arithmetic. Built from this text by a session that has not read the port's source; then a trial in the port (pictures, and the time on the device). Implemented so in driver 0.5.44, the model (`order.py`, `driver.py`) and the C driver (`gl_order.c`, `gl_draw.c`) to the bit. Where the text was silent, the simplest reading, now written into §4.6 and §4.7: the set's triangles are those after the clipping of clip-space vertices, a triangle not drawn at all is none; the order's window values are what the driver packs, as binary32, and the set is drawn from them; the current key holds for immediate mode and for array draws without the key array, and until it is set the key is 1/w; a vertex made by clipping takes its ends' keys as a value linear on the screen; t and s are rounded to binary32 as the other results; the fog factor a vertex carries is interpolated, not a fog coordinate; the budget counts the triangles of the parts' fans (cut where parts + 2m + 1 ≤ n / 2 + 256); a triangle draws nothing when its area on the 1/256 grid is 0 (or a corner is not finite) or its CULL register culls it; the 2n − 1 limit cannot bind; window coordinates are mapped as the viewport is where the driver scales or places the window; the guard band is the ±8192 pixels around the surface's origin that the vertex format holds ("more than 8192 pixels outside the surface" would have let through positions that cannot be packed); the scissor is not cut to the viewport under window-space vertices; fog and point sizes take the distance 1/rhw; the minimum area applies to filled polygons, on the framebuffer's positions; `GL_WINDOW_VERTICES_PND` is in the enable group, the current key in the current group, the parameters and the origin in none; a key array of another type than `GL_FLOAT` is not taken. The enumerants are of a block no GL header uses (0x1D100 to 0x1D105); `GL_LOWER_LEFT` and `GL_UPPER_LEFT` are GL 2.0's. The C driver also draws the set before `glAccum`, `glCopyPixels` and `glBlitFramebufferEXT`, its own drawing goes at once, and `glFinish` is now queued with the driver thread. Its search for a deep triangle's cuts streams them in sorted order (the groups' kmin ascending, the kmax from a min-heap) and stops once the thinned ones are more than the limit or the budget takes: the same cuts, since thinning keeps no fewer cuts of a set than of any part of it. Window-space array draws in the usual forms skip the vertex record (`win_arrays`). Checked: `tests/test_order.py` (17 tests: the steps at their edges, flushes, keys, origins, BGRA, the minimum area), `tools/ordtest.sh` (the model's packets from both C paths, with and without the thread and multisampling, window-space arrays both ways; mutations of the budget, the group join and the thinning by one step are caught), six random sets of up to 2,500 triangles the same, the ten game streams' packets unchanged. The cost on the device (the DE10-Nano's ARM at 800 MHz, emulated, `tools/ordbench.c` replaying the port's recorded frames, geometry only): its busiest scene, 3,520 translucent triangles a frame in 4 to 5 states, about 30 of them deep (4,122 drawn after the cuts), took 20.1 ms a frame as first built (the set's end 13.5); after a round for the A9 9.9 ms (end 6.1: the drawing 2.6, the cut search and the cutting 1.4, the two sorts 1.2, the groups 0.7; the collecting 3.8), against 4.5 ms for the same triangles as window-space vertices drawn at once (9.8 before) and 4.9 ms through the fast path's clip coordinates. That is over the 7 ms the driver's thread can give (its 8 spare plus the port's clip-space work it no longer does, less a margin): the A9's memory is the limit (the set read in the sorted order, all over; the batch and its copy), with the packing and the cut search after it. The round changed no result: window-space array draws in binary32 and integers where no mapping is needed, vertices packed by single VFP conversions in the FPSCR's rounding (the same integers as the binary64 path), keys and boxes taken as the triangles come, coarse boxes as bytes of a word for the cut search and its compares on the values' bits, the set's triangles field by field so that a one-unit triangle's drawing reads three cache lines. A frame of 323 triangles in about 90 states takes 1.15 ms (first 1.73); synthetic frames of 4,000 triangles with some 2,500 state switches in the sorted order 33 ms (sprites in 40 layers, a tenth deep across them; first 50) and 21 ms (a random scene; first 36). The trial in the port (2026-11-22, the library of `ca64f56`): its pictures the same as its own sort (under 0.03 % of the pixels apart, by at most 3/255 in one channel), its thread from 93 to 65 % busy in the busiest scene, the driver's thread from 46 to 77 %. It draws its translucent list with glDrawElements of int indices into one interleaved array, both units' coordinate arrays enabled; drawn so (`ordbench ... game`) the busy scene takes 9.8 ms emulated. A second round that made it 8.3 ms in the emulated window (indexed draws read over the indices' range, batches packed in place through the write-combined mapping) was slower in the game on the device by about 1.4 ms a frame of its game thread (renderer and wait at the swap), the core's work unchanged; those two changes are out again and the game's figures are the first round's. |
| D46 | Window-filling rectangles drawn as clears (2026-11-23) | Cave Story through SDL2's renderer (NXEngine-evo) clears with `SDL_RenderFillRect(NULL)` in black, up to three times a frame, and then draws its opaque background over the whole screen. At 1280 x 720 those rectangles were 2.76 of the 3.93 million pixels the GPU drew a frame (28.3 ms in the whole-core simulation of a captured frame, 27 ms measured on the device, against the game's 20 ms), at 1920 x 1080 the game ran at 17 frames a second. A clear at the frame's start costs the GPU nothing. The host draws such a rectangle as a clear (§4.8), the same bytes in every sample by construction, for any GL program that clears by drawing. The alternative of a change in SDL's renderer would help SDL programs alone. |
| D47 | Window-space triangles past the guard band cut, not dropped (2026-11-23) | A port that computes its vertices' screen positions itself gave the driver models whose corners lay far past the screen (a backdrop with corners millions of pixels off, in a game's attract sequence), and §4.7 dropped every triangle with a corner outside the ±8192-pixel guard band, on the reasoning that window coordinates have no clip w to cut with. The rhw is that w's reciprocal, so the homogeneous point is there: the driver cuts such triangles as it cuts clip coordinates, with the same perspective-correct attributes. The port had worked around it by ordering every frame that has such a triangle on the CPU itself again. Under ordered translucency the cut comes after the order, so the order stays the program's own values' (§4.6). Implemented in driver 0.5.46, in the model (`driver.py` `_win_far_triangle`, `_band_cut`, `_band_lerp`; `order.py` `band_cut`) and the C driver (`gl_draw.c` `win_far_triangle`, `band_lerp`; `gl_order.c` `draw_band`, `draws_nothing`) to the bit. Where the text was silent, written into §4.7: the planes' order and Sutherland–Hodgman as clipping has them, every value of a new corner p × (1 − t) + q × t (an rhw may lie anywhere from 2^−126 to 10^30, so the w of one triangle's corners can differ by more than 2^53, and p + (q − p) × t then gave a w of 0 in a test); z clamped to [0, 1] at the corners and the new ones; the fog factor interpolated; a far corner cut only within 2^127 of the origin and with an rhw of at least 2^−126 (else its triangle is dropped, as before); the face of the fan's triangles each the GPU's own; in the ordered set the triangle's corners as given, its area for step 3 exact (the C driver takes the sign of the cross product from its six products, each exact in binary64, summed as an expansion: positions on the grid can need 136 bits, a binary64 sum gave a triangle on a line a positive area, and the integer path's `long` holds 32 bits on the ARM), its triangles and parts cut at the band from the set's binary32 values and bytes (bytes halves up, as §4.6's cuts), a part inside ±8000 drawn as it is. The C driver's short ways for window-space arrays (`win_arrays`) hand a draw with a corner outside the band to the exact path whole. The clip-coordinate path is unchanged. |
| D48 | Ordered translucency judged against per-pixel sorting; a parts' budget every set has (2026-11-23) | The port of D45 hands the driver its translucent sets with window-space corners far past the screen (D47), and in its attract sequence the driver's order missed: frame 1700 drew a sky over two characters (32,267 pixels more than 16 levels off the hardware's look, against 1 for the port's own GL order). The look to approximate is the hardware's: every pixel's translucent fragments blended far to near by 1/w, those at one depth in the order sent (the game's software renderer draws so; the port's GL order and the driver's are both approximations of it). A first round matched the port's own order instead (its split, its rounding, its integer budget over the whole list it orders, including triangles it never hands over); a general contract was chosen instead: no list size, no triangles that only take part in the order, nothing copied from one program's choices. The yardstick, for evaluation only: `model/pinedra/gl/truth.py` draws a set sorted per pixel and in a given order (each state class its own color pattern, every fragment blended at one half: stricter than the game's colors and alphas), applied to 80 frames of the port's handed sets and its renderer's own order (data of a commercial game, outside the repository; `tests/test_order_attract.py` skips without it). Pixels off by more than 16 levels against per-pixel sorting, out of 307,200 (0.5.46 / the port's order / 0.5.47): frames 1295 to 1304, sets of 38 to 41 with 30 deep triangles across the others, 198,388 to 212,492 / the same / 0; 1695 to 1704 (33 or 34, the sky), 72 to 79,409 / 0 to 31,530 / 0; 1795 to 1804, 0 to 1 / 0 / 0; a fight's sets of 907 to 943 (2600 to 2609), 0 to 1 / 0 to 1 / 0 to 1; a stage's 632 to 1,022 (8845 to 8854), 33,011 to 51,589 / 33,215 to 52,196 / 32,786 to 51,255 (each frame below the port's but 8853, 47,234 against 47,230); and frames whose errors no budget changes (2245 to 2254, 2295 to 2298, 4055 to 4064), 895 to 287,587, the same as the port's in every one. What changed: (1) the budget: n / 2 + 256 parts left sets of a few dozen triangles, whose deep ones want 350 to 990 parts, cut in part. The limit is now the larger of `GL_ORDER_PARTS_PND` (default 1024; a parameter of its own, 0 for the old budget) and n / 2 + 256: every small set is cut wholly (512 left 1301 to 1303 off by 18,006 to 107,387 pixels); above 1024 only the stage's frames gain (2048: 0 to 4 % fewer pixels off, 4096: up to 8 %), while a fight's frames then make 2,048 or 4,096 parts for nothing. Its cost was measured on the device (the ARM at 1 GHz): a part takes the driver thread about 1.3 us (0.3 to 1.7 by window) and the core 0.6 us; at 1024 a fight's sets of 600 to 1,800 triangles make 1,024 parts instead of about 720, 0.3 to 0.6 ms more of the driver thread a frame and 0.1 to 0.3 of the core, while the small sets' frames cost less than with 0.5.46 (see 4). A build with 2048 drew the stage's screenshots nearer the hardware (8850: 697 pixels off, 8950: 432) at 1.1 to 1.7 ms more of the driver thread in the fight, and the game thread's drawing on the other frames took 1.98 ms (0.5.46: 1.92 and 1.95 in two runs): the default stays 1024, a program may raise it. (2) t and s are not rounded to binary32 before they are used: never farther from per-pixel sorting (frame 1798 one pixel nearer), one rounding fewer. (3) The split stays 0.5.44's: the port's own (each part clipped from the polygon on its own, a corner on a cut coming twice) is never nearer (the stage's frames up to 1.6 % farther) and makes fan triangles without area that use the budget. (4) A triangle or part with every corner beyond one edge of the surface is not drawn, while it takes part in the order: exact (every sample lies a quarter pixel inside its pixel; positions are kept to 1/512 pixel), so no margin; it saves the drawing of cut parts far off the screen (the small sets' windows: the driver thread 0.2 to 0.4 ms and the core 0.1 to 1.8 ms a frame less than 0.5.46). Where the order still differs from per-pixel sorting (§4.6's contract): deep triangles that overlap each other in depth (frames 2250 and 2296: every pixel off is one), parts of two cut triangles still out of order (4060: 87 %, 8850: 93 %), triangles not deep with overlapping depths. Letting every triangle's key range bring cut values gained nothing (2250 the same, 2296 worse). On the device (`attract_run.sh`, 15 screenshots against the game's software renderer, pixels off by more than 16 levels; 0.5.47 / the port's GL order): 1250 0 / 18,690, 1350 0 / 216,627, 1440 0 / 200,790, 1700 0 / 1, 1800 1 / 1, 1900 0 / 0, 2250 107 / 134, 2300 149 / 171, 3420 4 / 4, 4060 268 / 209, 4120 152 / 152, 4180 444 / 444, 8750 163 / 163, 8850 906 / 1,247, 8950 510 / 574. Frame 4060's 59 pixels more lie in one patch whose 37 triangles the model orders exactly as the port does (the same corners, depths, coordinates and colors, in the same sequence): not the order, and the same in 0.5.46 (4 pixels apart); its cause is in the drawing and not found. The game thread's times the same as 0.5.46's within two runs' spread (0.01 to 0.03 ms), no frame late that was not. Implemented in driver 0.5.47 in the model (`order.py`, `driver.py`) and the C driver (`gl_order.c`) to the bit; the driver's statistics line names the ordered triangles and parts a frame. |
| D49 | `GL_MULTISAMPLE` switches the framebuffer's multisampling from the next frame (2026-11-25) | A port offers anti-aliasing On and Off in its graphics screen and wants the choice to take effect at once (Pinedra SDK issue 12): until then only `PND_MSAA` at the context's start counted, and `glDisable(GL_MULTISAMPLE)` changed lines and points alone. The core already takes `FB_CONFIG` for each frame (its command processor latches it at the frame's first record and hands it to the tile renderer with the frame), so no core change: both drivers write `FB_CONFIG` at each frame's start, on while the context is multisampled and `GL_MULTISAMPLE` on, which costs nothing while it stays the same (the register shadow). Taking a switch at once while nothing of the frame is drawn yet was left out: the two drivers record that differently (render targets, the parts of a read), and a frame later is what the port asked for. Checked: `driver/tools/mstest.sh` (the model's packets in the C driver, with and without the driver thread and multisampling, `FB_CONFIG` at the frames it names), `tests/test_gl.py` (an edge's shades), the device (`sizetest msaa`). |
| D50 | Fog at vertices made by clipping and under flat shading (2026-11-25) | A player sent a photograph of Doom II (PrBoom+ in its fog-based light mode, the port's default since 20261123b) with long dark wedges on the floor and the ceiling, from the player into the distance. PrBoom+ draws every triangle with `glShadeModel(GL_FLAT)` and darkens by black `GL_EXP` fog (`GL_FOG_HINT` `GL_NICEST`). Both drivers gave a flat-shaded triangle the provoking vertex's fog on every corner, as §7.4's flag does: a floor triangle whose last corner lay far away, or behind the eye (whose distance |z_e| is large there too), came out dark all over, up to the player's feet. GL flattens the color alone (desktop GL 1.x §2.14.7): the fog coordinate is a vertex's own and fog is computed at every fragment, as the PC's cards do. And a vertex made by clipping took the ends' factors interpolated, so a floor running from behind the eye into the distance was darkened in front of the eye with smooth shading too (in the model, 247 expected and 63 drawn at the bottom row of a floor through the eye at density 0.03). Both drivers now keep each corner's own fog under flat shading, and give a vertex made by clipping the fog of its own distance, the eye position or the fog coordinate interpolated along the edge (§6.3). The GPU is unchanged: its flat flag still gives vertex 2's fog, so the C driver's fast path, whose flat shading is that flag, leaves draws with fog and flat shading to the exact path (in Doom 0.5 ms of CPU time a frame at 640 x 480, the frame rate the same: the shareware's demo1 169.5, 139.3, 93.9 and 80.1 frames a second from 640 x 480 to 1280 x 720 against 0.5.49's 170.1, 139.5, 93.9 and 80.2); in its clipper a vertex keeps its eye z for this. Inside a triangle the factor stays interpolated (per-vertex fog, F11): on large polygons GL_EXP's curve is drawn as its chord, a little lighter than per-pixel fog between the corners. The band cut of window-space triangles (§4.7, D47) keeps the interpolated factor. Checked: `tools/fogtest.sh` (floor, ceiling, wall and a line through the near plane in `GL_EXP`, `GL_EXP2`, `GL_LINEAR`, by the fog coordinate, flat-shaded, from arrays: the model's packets from the exact path with and without the thread and multisampling, the fast path's pictures within one code of the exact path's, the floor in front of the eye lit); `pndreplay` replays `glFogCoordf` and `glFogCoordd`, which it skipped; the ten recorded game streams' packets unchanged on both paths; on the device Doom II's demos without the wedges (driver 0.5.50). |
| D51 | A window without alpha: destination alpha reads 1, in the driver (2026-11-28) | A port of Super Geometry Dust, a closed game for the OpenPandora handheld run through a shim of its author's, blends its particles by destination alpha (`GL_DST_ALPHA`) over a background with none: the Pandora's screen is RGB565, and GL takes a missing alpha as 1 there. The window here is ARGB8888 (§9.12) and keeps the alpha drawn into it, so the shim turned `GL_DST_ALPHA` into `GL_ONE` itself. Asked (`PND_ALPHA_BITS=0`; `pndreplay --no-alpha`, the model's `alpha_bits=0`), the driver gives the window no alpha as GL does: drawing into it, `GL_DST_ALPHA` blends as `GL_ONE`, `GL_ONE_MINUS_DST_ALPHA` as `GL_ZERO`, and `GL_SRC_ALPHA_SATURATE` (min(A_s, 1 − A_d) for the color) as `GL_ZERO`, in the `BLEND` register; the alpha it writes is no one's. `GL_ALPHA_BITS` is 0 and `glReadPixels` of the window gives alpha 255. A render target the program bound keeps its alpha (the factors as asked; the register is sent again when the window is bound or left), and so does a framebuffer object that stands for the window. The GPU is unchanged. Copies by the GPU from the window (`glCopyTexImage2D`, `glCopyPixels`, the back buffer kept, D39, D41) still take the alpha stored: their passes take their alpha from the texture and the program's current color, and a program for a screen without alpha does not copy its alpha; not changed. Off, the packets are the same as before: the ten recorded game streams' canonical logs on both paths, 300 frames each. Checked: `tools/alphatest.sh` (rectangles blended by every factor that reads destination alpha, straight, from a display list and with the state pushed and popped: the model's packets in the C driver with the window's alpha and without, with and without the driver thread; through a render target, the window and the render target again the register's factors as asked, then GL_ONE and GL_ZERO, then as asked); the model's `test_window_without_alpha` (white over alpha 0 by `GL_DST_ALPHA`, `GL_ONE_MINUS_DST_ALPHA` black with alpha and white without, `GL_SRC_ALPHA_SATURATE`, `GL_ONE` the other way round); on the device (driver 0.5.61, core 1.4.1, `pndreplay` live at 640 x 480) the stream's six pairs in both frames GL's colors to the code, with the window's alpha and without. |
| D52 | Point sprites and point size arrays, in the driver (2026-11-28) | A port of an OpenPandora game draws its particles as GL ES 1.1 point sprites with a point size array; the driver had neither, so the port's shim built two triangles a particle on the CPU (3,840 a frame), and the driver transformed and packed four corners for each. §4.9 defines both as ES 1.1 has them: a point stays the square it was, and a unit with `GL_COORD_REPLACE_OES` takes 1/2 ∓ q (q = r / size) at the corners, so that the GPU's affine interpolation (all corners share the vertex's rhw) gives GL's s = 1/2 + (x_f + 1/2 − x_w) / size at every pixel, t growing downward from the sprite's upper left. The array's sizes apply to draws from the arrays alone: ES has no immediate mode or display lists, desktop GL has no such array, and a list's array record would need a field the C driver's compacted records do not have. The switch is a field of the driver's own (the 32 capability bits are taken). Implemented in driver 0.5.62, the model (`driver.py`: `coord_replace`, the array `psize`, `_draw_points`, `_emit_screen_quad`) and the C driver (`gl_draw.c` `draw_points`, `emit_screen_quad`, `array_vertex`; `gl_fast.c` `points`, `sprite_corner`) to the bit; the fast path draws a sprite as its square, never as the single triangle of a point that holds one pixel. The GPU is unchanged. Checked: `driver/tools/spritetest.sh` (the model's packets on the exact path, with and without the thread and multisampling; the fast path's frames rendered the same to the code), `tests/test_gl.py` (`test_point_sprites_and_size_array`: the texels' places, the sizes, glArrayElement), the ten recorded game streams' packets unchanged; on the device four frames of the stream live the model's pictures to the pixel, and 3,840 particles a frame at 800 MHz 6.2 ms of the driver's CPU as sprites against 10.6 ms as quads (the frame 9.9 ms, the core's, against 12.3 ms, the CPU's). |
| D53 | Points wholly outside the viewport are not drawn (2026-11-28) | Both drivers packed and binned every point in front of the eye, also those far off the window's sides: Super Geometry Dust's 3,840 stars a frame, most of them off the sides, came to 15,482 triangles a frame through the driver's sprites (D52) against 5,573 through its shim's quads, which culled them. Driver 0.5.63 dropped a point whose vertex lay outside the view volume, GL's rule (ES 1.1 §2.12); but then a large point whose centre crossed the window's edge vanished at once where it had slid off (demo programs draw stars and explosions as points of several pixels), as most PC drivers do not. 0.5.64 drops only a point whose square lies wholly outside the viewport, which the viewport's cut (D26) would leave nothing of: the pictures are 0.5.62's, the off-window stars cost nothing. In the model (`_draw_points`) and both C paths (`draw_points`; `points`, with a pixel to spare); window-space points (§4.7) stay untested. The C driver's fast path lights, fogs and textures no vertex of a points draw whose centre lies further outside than the largest size there can be, and points with distance attenuation take its direct path and fast lighting with their eye distance in binary32 (0.5.63). The GPU is unchanged. Checked: `driver/tools/spritetest.sh` (points around and beyond the window's edges, lit attenuated points, full lighting past the sides: the model's packets on the exact path, the fast path the same pictures), its eight frames the same pixels as 0.5.62's on both paths, `tests/test_gl.py` (a point reaching in from outside drawn, one wholly outside not packed), the ten recorded game streams' packets unchanged but Quake II's (points wholly off the window not packed in 34 of 300 frames: the same pixels as 0.5.62); on the device the stream live on the fast path (NEON) the model's pictures to the pixel. |
| D54 | A second core at 125 MHz, the design still closed at 100 (2026-12-09) | The GL core at a faster clock, as a second core file a player chooses beside today's 100 MHz one, which stays the default. Trial compiles with the core PLL's first output raised, analysed as 100 MHz, ran the GPU-only bench frames on the device: 133.33 MHz drew all six with wrong pixels (2,600 to 44,000 words, small errors over every tile: the pixel colour arithmetic), 125 and 120 MHz all six bit-exact, the games 12 to 23 % faster at 1024 x 768 (CPU-bound ones 1 to 2 %). 125 MHz is five periods of the 25 MHz video clock, so the scanout keeps the analog timing exactly by counting 5 clocks a period (doc/FRAMEWORK_INTERFACE.md section 29); the core says its clock at 0x58 and the driver converts its clock counts with it. The design clock stays 100 MHz (D16): the 125 MHz core is the same design, closed at 100 by its seed sweep, run 25 % above its timing analysis; its margin is the device's bit-exact frames, not the analysis, which is why it is the player's choice and not the default. |

## Appendix A — Register index summary

See §7.3. Indices 0x1C–0x1F and 0x24–0x3F are reserved and read as zero.

## Appendix B — Packet summary

See §7.2.

## Appendix C — Reciprocal table

`RECIP_TABLE[i] = RNE(65536 / (1 + (i + 0.5)/256))` for `i = 0…255`;
17-bit entries (entry 0 is 65408, entry 1 is 65154, entry 255 is 32800),
generated and checked by `model/pinedra/recip.py`; `tests/test_numerics.py`
verifies the ≥ 25-bit accuracy claim of §9.7.1 (worst error 1 unit of
`2^-26` over the structured sample set, over 20 000 random mantissas and
over every 97th mantissa of the whole range).

## Appendix D — Coverage masks

Alpha-to-coverage, index `n = (A + 64) >> 7` ∈ 0…2 (number of samples kept):

| n | mask (s1 s0) |
|---|---|
| 0 | 00 |
| 1 | 01 |
| 2 | 11 |

(Four samples until 2026-11-17, D29: `n = (A + 32) >> 6` ∈ 0…4 with the
masks 0000, 0001, 0101, 0111, 1111.)

Sample coverage uses the same table. (A per-pixel dither of the pattern is a
possible later refinement; it would be a specification change.)

## Appendix E — Glossary

- **Quad**: a 2 × 2 pixel block aligned to even coordinates; the unit of
  shading and of derivative computation.
- **Tile**: a 32 × 32 pixel block; the unit of binning and of the on-chip
  color/depth/stencil buffer.
- **Helper pixel**: a pixel of a live quad with no covered sample; shaded
  for derivatives, never written.
- **Reference point R**: the top-left corner of a triangle's clamped
  bounding box; origin of all plane evaluations.
