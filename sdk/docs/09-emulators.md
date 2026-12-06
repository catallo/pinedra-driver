# Emulators and decompilations

Pinedra suits emulated 3D hardware of the late 90s and decompiled games of that time:
fixed-function triangles, palettes, lots of small textures. This chapter is what such programs
need beyond a game port. Several of its features were made for Sega's Dreamcast and Naomi, whose
PowerVR GPU takes vertices already in screen coordinates, sorts translucent polygons by itself and
reads paletted textures, but they suit any hardware that works that way.

## Opening the GPU

Use the driver's own calls (`05-driver-calls.md`): `pnd_gl_open`, `pnd_gl_swap`,
`pnd_gl_close`, loaded with `dlopen` so the program still runs without Pinedra.
`examples/rawgl` does exactly that.

## Vertices in screen coordinates

Emulated GPUs usually take vertices already transformed (the Dreamcast's and Naomi's PowerVR
takes x and y in pixels and 1/w). From driver 0.5.44 hand them over as they are: `glEnable(GL_WINDOW_VERTICES_PND)` (`pinedra.h`), and each vertex's (x, y, z, w) is window
x and y in pixels, the depth from 0 to 1 and 1/w; `glWindowOriginPND(GL_UPPER_LEFT)` counts y down
from the top row. No matrices, viewport, lighting or clipping apply (the texture matrix does); a
triangle with a 1/w not above 0 is not drawn, and one with a corner far past the screen is cut at
the driver's guard band (driver 0.5.46; up to 0.5.45 it was not drawn). From arrays of
float positions, byte or float colours and two float texture coordinates this is the cheapest way
through the driver; cheapest of all with four floats a position, byte colours and texture
coordinates from arrays (one interleaved array best) and `GL_UPPER_LEFT`. `glColorPointer(GL_BGRA, GL_UNSIGNED_BYTE, stride, colours)` reads colours
packed as 0xAARRGGBB words, and `glCullMinAreaPND(a)` drops triangles whose window cross product
(twice the area in square pixels) is below a, as some hardware did.

Without the extension (other drivers, or before 0.5.44): set an orthographic projection once
(`glOrtho(0, w, h, 0, -1, 1)`, depth to taste) and an identity modelview, and draw: no matrix
calls between draws. For perspective-correct texturing of such vertices, give each its w as on a
PC (`glVertex4f(x*w, y*w, z*w, w)`).

## Translucent polygons the hardware sorted

Some hardware of the time ordered translucent polygons by itself, so the games submit them in any
order: the Dreamcast's and Naomi's PowerVR sorted them per pixel. Leave the order to the driver:
`glEnable(GL_ORDERED_TRANSLUCENCY_PND)` before the translucent list, `glDisable` after it, and the
driver draws it back to front, cutting triangles that are deep in depth, on its own thread on the
other core. What it's for, what it does and doesn't do, how to use it, its parameters and costs:
[Translucent polygons in the hardware's order](11-ordered-translucency.md).

## Paletted textures

The driver has `GL_EXT_paletted_texture`, `GL_EXT_shared_texture_palette` and the GL ES
`GL_OES_compressed_paletted_texture` formats. The core itself loads no palettes: the driver looks
each index up on the ARM and writes the texels straight into the GPU's memory.

- Indices: `glTexImage2D(GL_TEXTURE_2D, level, GL_COLOR_INDEX8_EXT, w, h, 0, GL_COLOR_INDEX,
  GL_UNSIGNED_BYTE, indices)`, also `GL_COLOR_INDEX4_EXT` (one index a byte), 2 and 1 bit.
  `glTexSubImage2D` with `GL_COLOR_INDEX` updates part of them.
- A texture's palette: `glColorTableEXT(GL_TEXTURE_2D, GL_RGBA, 256, GL_RGBA, GL_UNSIGNED_BYTE,
  entries)` on the bound texture, 1 to 256 entries (a power of two). `GL_RGB565`, `GL_RGBA4` or
  `GL_RGB5_A1` as the internal format keeps the texture at 16 bits a texel.
  `glColorSubTableEXT` changes entries.
- One palette for all: `glColorTableEXT(GL_SHARED_TEXTURE_PALETTE_EXT, ...)` and
  `glEnable(GL_SHARED_TEXTURE_PALETTE_EXT)`.
- **A palette bank** (16 ARGB4444 entries of an emulated palette RAM, as the Dreamcast's and
  Naomi's PowerVR has them) for a 4-bit texture:
  `glColorTableEXT(GL_TEXTURE_2D, GL_RGBA4, 16, GL_BGRA, GL_UNSIGNED_SHORT_4_4_4_4_REV, palram + 16 * bank)`,
  set before the draw, and the texture as `GL_COLOR_INDEX4_EXT`.

**Costs:** the driver keeps up to eight images per texture (one per palette it was drawn with),
so going back to one of a texture's last eight palettes costs a bind. A palette that changes
(palette animation) costs a new image of every texture drawn with it. On the MiSTer a 64 x 64
4-bit tile defined anew and drawn with its bank costs the driver about 68 us, your thread about
3 us. `PND_STATS=1` counts the expansions and reuses.

**Limits:** at most 256 entries, no 12- or 16-bit indices. A palette never set is one white
entry. `glColorTableEXT` inside a display list being compiled runs at once.

**On a PC** no driver has these extensions any more (NVIDIA, AMD and Mesa dropped them). Check
`GL_EXT_paletted_texture` in the extension string and expand to RGBA yourself where it's missing.

## Textures defined every frame

Uploads are among the driver's most expensive calls (the ARM's memory bandwidth). The short way:
a texture whose image goes straight from your pixels into the GPU's memory in one pass, at
`glTexImage2D`, when

- its size is a power of two and the image is its level 0 alone,
- its minification filter takes no mipmaps (`GL_NEAREST` or `GL_LINEAR`), set **before** the
  `glTexImage2D` (GL's default filter takes mipmaps),
- its internal format is stored at 32 or 8 bits (`GL_RGBA`, `GL_RGB`, luminance, alpha,
  intensity), not a 16-bit one,
- it wasn't changed by `glTexSubImage2D` before.

`GL_RGBA` and `GL_BGRA` bytes go as they are. A 64 x 64 RGBA texture defined anew and drawn
costs about 48 us, 128 x 128 about 170. Anything else takes the long way (the levels kept on the
ARM until the first draw). `PND_STATS=1` counts the uploads that went the short way.

## Draws

- About 10 us of driver time a draw (4 in your thread). Each further vertex of a strip under 1 us.
- A draw that keeps its texture and states joins the one before in the GPU's batch. Sort by
  texture where the emulated hardware allows.
- `glDrawArrays` from the same arrays (pointers, formats, strides unchanged) with the same first
  and count as a recent draw is cheapest: set the pointers once for a buffer you refill.
- **`PND_WAKE_KB=16`** (or 32): an emulator does work of its own between draws, so the driver
  thread falls asleep and every wake costs a system call (about 15 us). Waking it only every 16 KB
  of calls saves 0.6 to 0.8 us of your thread a draw.

## Frames, sound, threads

- The 60 Hz modes run at about 59.97 Hz. `pnd_gl_swap_interval(1)` paces to the screen.
- Your system's own rate: `pnd_gl_set_refresh(59.94)` (or `PND_SCAN_HZ=59.94` in the start
  script; core 1.4.0) sets the analog output to it, 59.185 for a Neo Geo, 54.7 for an arcade board
  that ran at that. The scanout's lines get a little longer or shorter and its fields a few lines
  more or fewer, within what CRTs take, and the rate comes within 0.01 a second (0.02 at 31 kHz).
  The 60 Hz modes take 53 to 63, the 50 Hz modes 47 to 53, so a player who set a 50 Hz TV mode
  keeps it. HDMI follows where MiSTer.ini has `vsync_adjust=1` or `2` (most setups); with
  `vsync_adjust=0` HDMI runs at its `video_mode`'s rate, which you can name in your core's ini
  section (1080p at 59.94: `video_mode=1920,88,44,148,1080,4,5,36,148352`).
- A fixed HDMI rate instead: `PND_HZ=50` in the start script for a PAL game (25, 30, 50 and 60 work
  on every HDMI TV, the rest from 25 to 100 Hz on FreeSync TVs, `pnd_gl_tv_range` tells).
- Sound: SDL's audio, or write 16-bit stereo at 48 kHz to `/dev/MrAudio` yourself (one program at
  a time). Stop when `pnd_gl_core_gone()` says so.
- The ARM has two cores and the driver thread takes much of the second. An emulator with a
  second busy thread of its own competes with it. Try both: the default, and `PND_THREAD=0`.

## Things to keep out of

Don't read or write the core's registers through `/dev/mem`: they're internal and change between
cores. If you need something the driver doesn't offer (the vblank count, which frame is on screen,
timing), ask for it and it goes into the driver.
