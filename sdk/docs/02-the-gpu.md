# The GPU and what it costs

## What it is

- **Fixed function, no shaders.** Transform and lighting run on the ARM (in the driver), the core
  rasterises: textured, Gouraud-shaded, depth-tested, blended triangles, lines and points.
  OpenGL 1.x's model: `GL_COMBINE` texture environments, two texture units, fog, alpha test,
  stencil, user clip planes, 8 lights (`03-opengl.md` has the details).
- **A tiler.** The driver sends triangles and states to the core, which sorts them into screen
  tiles and draws tile by tile. A frame's first clear is free (tiles start cleared), later clears
  aren't.
- **125 MHz, about one pixel a clock**, two textures a clock, two samples a pixel (multisampling,
  on by default). 24-bit depth, 8-bit stencil, 8 bits a colour channel. The same core also comes
  for 100 MHz, the clock it was designed for ("The core's clock", below).
- **Memory:** the core has its own region of the MiSTer's DDR3: up to 4 framebuffers, the tiles'
  lists (128 MB by default) and textures (about 168 MB). Textures up to 2048 x 2048, any size
  (non-power-of-two sizes are padded or resampled by the driver).
- **Output:** HDMI from 640 x 480 up to 1920 x 1080 (any size up to 2048 wide, MiSTer's main
  program sets the mode), and the analog output with 15 kHz modes for CRTs (480i, and 240p for
  640 x 480 windows with `PND_240P=1`). Fixed refresh rates from 25 to 100 Hz on a FreeSync TV
  (`PND_HZ`).

## The core's clock

The SDK has the core for two clocks: `core/Pinedra SDK.rbf` runs the GPU at 125 MHz, as Pinedra
Collection does by default since its release 20261213c, and `core/Pinedra SDK 100 MHz.rbf` at
100 MHz, the clock the GPU was designed for. Both draw the same pixels. At 125 MHz a frame the GPU
is busy with takes about 20 % less time: Quake III Arena's timedemo at 1024 x 768 runs at 59 frames
a second instead of 49, Doom's at 117 instead of 94. At 640 x 480 the processor sets the pace more
often, and the gain is about 10 %.

Ship the 125 MHz core. Every board is a little different, so give players whose MiSTer shows wrong
pixels or freezes at 125 MHz the 100 MHz one as well, as Pinedra Collection does (Settings,
General, GPU clock copies the chosen core into the file its shortcuts load).

The core says its clock in its control block (`0x58`, bits 63:48: 125, or 0 for 100 MHz) and the
driver reads it at the start: the frame queue's limits, the core's times in `PND_STATS` and in the
overlay, and the start animation's clock line follow it by themselves. Nothing in a program needs to
know it.

## The CPU is usually the limit

The MiSTer's ARM is a dual Cortex-A9 at 800 MHz (Pinedra can raise it to 1000 or 1200 MHz on
boards that take it, `PND_CPU_MHZ`; not all do). It does your program's work and the driver's: vertex transform,
lighting, clipping, texture conversion. The driver runs on a thread of its own on the second
core, so your program's thread and the driver work at the same time.

Most ports are CPU-bound, not GPU-bound. Rough numbers on the MiSTer:

- A draw call costs the driver about 10 us, of which your thread pays about 4 (the rest runs on
  the driver thread). 200 draws a frame: 2 ms of driver thread.
- Each further vertex of a strip: under 1 us.
- A 64 x 64 RGBA texture defined anew and drawn: about 50 us.
- A query the driver can't answer on your side (`glGetString`, `glReadPixels`, `glFinish`,
  `glIsTexture` and friends) waits until the driver thread has caught up. Fine while loading,
  expensive every frame.

## What the GPU side costs

- **Fill:** about a pixel a clock. A full-screen layer is about 3 ms at 640 x 480, 9 ms at
  1280 x 720, 20 ms at 1920 x 1080. 1080p frames take about 20 ms even when nearly empty (the
  tiles alone), so plan for 640 x 480 to 1280 x 720 at 60 fps.
- **Long thin diagonal triangles are expensive:** the core walks each triangle's bounding box in
  every tile it touches. Thin horizontal or vertical quads are fine. Build shapes from compact
  pieces (a rounded rectangle as a rectangle plus corner fans, not a fan from the middle).
- **A clear after drawing** passes over every touched tile (about 2 ms at 640 x 480). Clear once
  at the frame's start.
- **Per frame:** up to 8 MB of vertex data and about 4,000 state changes the core keeps track of.
  `PND_STATS=1` prints both when the program ends (`07-debugging.md`).

## Resolutions and players

640 x 480 is the safe default: every TV and every 15 kHz CRT shows it. Many MiSTer players use
CRTs, so let the window size be configurable, and start at 640 x 480. The player's visible-area
setting for CRTs (`PND_SAFE`) shrinks a 640 x 480 window into the middle of the screen: your
program still sees 640 x 480.

On HDMI the MiSTer scales your window to its one output mode, the `video_mode` line in
`MiSTer.ini` (720p unless the player changed it), fitting the height, with black bars where the
shapes differ. A window whose height divides the mode's exactly stays sharp without a filter:

| Output | 16:9 | 4:3 |
|---|---|---|
| 1080p | 640 x 360, 960 x 540, 1920 x 1080 | 480 x 360, 720 x 540, 1440 x 1080 |
| 720p | 640 x 360, 1280 x 720 | 480 x 360, 960 x 720 |

640 x 480 is 2.25 times on 1080p and 1.5 times on 720p, so it looks a little soft there. Pinedra's
collection offers all of these sizes in each game's settings (release 20261123 on).

For a sense of scale, Pinedra's own ports at 640 x 480: Quake II's timedemo about 120 fps, Elite
Force's demo about 50, Serious Sam's Karnak fight about 37 (that one is CPU-bound).
