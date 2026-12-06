# SDL2 on the Pinedra GPU

What a program written for SDL2 gets on the MiSTer with a Pinedra core loaded,
how it is put together, how fast it is, and what is missing. For someone who
wants to bring an SDL2 program over. The history of how each part got fast is
in `driver/README.md` ("SDL2's 2D renderer", "Render targets"); the runtime's
build and the input and audio paths in detail are in `ports/README.md`.

State: driver 0.5.3, core 0.10.0, the runtime's SDL2 2.30.9 (2026-11-11).

## What is there

The runtime (`ports/runtime`, on the card `/media/fat/pinedra/lib`) has SDL2
2.30.9 with three drivers of its own (`runtime/sdl2-2.30.9-pinedra.patch`),
SDL2_image 2.8.2 (stb_image: PNG, JPEG and the formats it reads without other
libraries) and SDL2_mixer 2.8.0 (WAV, Ogg Vorbis, MP3 since 2026-11-25, MIDI through its
Timidity with the instruments in `/media/fat/pinedra/timidity`).

| SDL2 | On the MiSTer |
|---|---|
| Video driver "pinedra" | chosen by itself when a Pinedra core is loaded; one display, one window at a time |
| `SDL_GL_*` (OpenGL 1.x, fixed function) | the Pinedra driver (`libGL.so.1`): what the 3D ports use |
| `SDL_CreateRenderer`, accelerated | SDL's "opengl" renderer on the Pinedra driver; every call of the render API works (31 of 31 tests of `sdl_2d_bench`) |
| `SDL_CreateRenderer`, software; `SDL_GetWindowSurface` | the CPU draws; the finished picture goes to the screen as one texture through the GPU |
| `SDL_SetRenderTarget` | `GL_EXT_framebuffer_object`, on a core of level 10 (0.10.0) and later |
| Keyboard, mouse, game controller | through the core's input bridge (MiSTer's main holds the devices); joystick 0 is "MiSTer gamepad", and the only one: the pads themselves are not listed (since 2026-11-12; they gave nothing but what they rested at, and a game's "move an axis" took a resting trigger for it: Descent 3) |
| Audio | driver "mraudio" on `/dev/MrAudio`, 48 kHz; ALSA with `SDL_AUDIODRIVER=alsa` |
| Timers, threads, files | Linux's, unchanged |

A program is built against the runtime's headers and libraries as on a desktop
(`-lSDL2`, and `-lGL` if it calls OpenGL itself) and started with
`LD_LIBRARY_PATH=/media/fat/pinedra/lib`. The ports' `run.sh` files show the
pattern.

## How the 2D renderer reaches the GPU

- **The accelerated renderer** is SDL's own "opengl" renderer (OpenGL 1.x:
  textures of any size, BGRA uploads, framebuffer objects). The runtime's SDL is built without the OpenGL ES renderers: the
  GPU has no shaders, so "opengles2" cannot work.
- **Lines** are GL lines (`SDL_HINT_RENDER_LINE_METHOD` 2 by default in the
  runtime): SDL's default, a point for every pixel of a line, overflowed a
  frame's vertex buffer.
- **Textures a program rewrites whole every frame** (an emulator's or a video
  player's picture, the software renderer's surface) lie in the core's memory
  in rows, as a framebuffer does (texture format 8); the application's thread
  stores the rows there itself. Any size, ARGB8888 or ABGR8888 is the fast
  case; RGB565 and YUV textures are converted by SDL first.
- **Render targets** are textures the GPU renders into directly; no read-back
  and no upload. Each change of target is a GPU frame of its own.
- **Multisampling** is 4× by default (`PND_MSAA=0`: none): slanted edges of
  lines and triangles are smoothed, which a pixel-exact comparison with the
  software renderer shows as a difference along them.

## Speed

`ports/tools/sdl_2d_bench` draws every call of the render API with SDL's
software renderer and with the GPU. Milliseconds a frame at 640 × 480 on the
DE10-Nano, no vertical sync. "Software, 0.4.0" is the software renderer on the
released driver 0.4.0, before this work (three tests did not exist then);
"software" and "GPU" are driver 0.5.2 (0.5.3 measures the same).

| Test | What a frame draws | Software, 0.4.0 | Software | GPU | Gain |
|---|---|---|---|---|---|
| `clear` | SDL_RenderClear | 35.7 | 5.9 | 5.5 | 1.1× |
| `fillrect` | 200 x SDL_RenderFillRect 48x48 | 37.2 | 9.5 | 5.5 | 1.7× |
| `fillrect_blend` | the same, alpha blended | 39.4 | 28.0 | 5.5 | 5.1× |
| `fillrects` | SDL_RenderFillRects, 1000 of 8x8 | 36.8 | 6.4 | 5.4 | 1.2× |
| `drawrect` | 300 x SDL_RenderDrawRect | 36.9 | 8.5 | 5.5 | 1.6× |
| `drawline` | 500 x SDL_RenderDrawLine | 40.2 | 14.7 | 11.1 | 1.3× |
| `drawlines` | SDL_RenderDrawLines, 1000 points | 36.7 | 5.5 | 5.5 | 1.0× |
| `drawpoints` | SDL_RenderDrawPoints, 5000 | 36.6 | 6.4 | 12.9 | 0.5× |
| `copy_tiles` | SDL_RenderCopy, 32x32 tiles over the screen | 37.1 | 7.5 | 5.5 | 1.4× |
| `copy_blend` | 200 x SDL_RenderCopy 64x64, alpha blended | 39.7 | 25.6 | 6.5 | 3.9× |
| `copy_scaled` | a 256x256 stretched over the screen, 40 x 160x160 | 98.0 | 94.4 | 8.4 | 11.2× |
| `scale_linear` | the same with SDL_ScaleModeLinear | 90.9 | 83.9 | 8.6 | 9.8× |
| `copy_ex` | 200 x SDL_RenderCopyEx, turned and flipped | 86.4 | 77.0 | 6.7 | 11.6× |
| `colormod` | 200 sprites with colour and alpha modulation | 116.6 | 111.8 | 6.6 | 17.0× |
| `blend_add` | 200 sprites, SDL_BLENDMODE_ADD | 60.1 | 53.0 | 6.5 | 8.1× |
| `blend_mod` | 200 sprites, SDL_BLENDMODE_MOD | 60.5 | 53.8 | 6.5 | 8.2× |
| `blend_mul` | 200 sprites, SDL_BLENDMODE_MUL | 81.7 | 76.2 | 6.5 | 11.6× |
| `geometry` | SDL_RenderGeometry, 600 triangles | 889.5 | 875.5 | 27.0 | 32.4× |
| `update_texture` | SDL_UpdateTexture 320x240, stretched | 36.6 | 12.2 | 5.7 | 2.1× |
| `lock_texture` | SDL_LockTexture 320x240, stretched | 37.0 | 11.0 | 5.4 | 2.0× |
| `update_640` | SDL_UpdateTexture 640x480 | 38.2 | 14.0 | 6.2 | 2.2× |
| `update_rect` | SDL_UpdateTexture, 64x64 of a 512x512 | 37.5 | 11.3 | 5.4 | 2.1× |
| `rgb565` | a 320x240 RGB565 texture updated | 56.0 | 53.4 | 5.4 | 9.8× |
| `yuv` | SDL_UpdateYUVTexture 320x240 (IYUV) | 37.0 | 14.5 | 5.5 | 2.7× |
| `target` | SDL_SetRenderTarget: 50 sprites into a texture | – | 16.4 | 5.5 | 3.0× |
| `quarters` | a 256x256 texture in the four quarters | – | 11.5 | 5.4 | 2.1× |
| `target_kept` | the same from a target drawn once | – | 11.4 | 5.5 | 2.1× |
| `cliprect` | SDL_RenderSetClipRect, 200 sprites | 36.7 | 7.6 | 5.4 | 1.4× |
| `viewport` | SDL_RenderSetViewport, four quarters | 39.5 | 24.2 | 6.5 | 3.7× |
| `logical` | SDL_RenderSetLogicalSize 320x240 | 37.9 | 17.6 | 5.5 | 3.2× |
| `readpixels` | SDL_RenderReadPixels, the whole frame | 37.5 | 13.1 | 18.5 | 0.7× |

How to read it:

- **5.5 ms a frame is the display's limit, not the drawing's.** The driver
  renders into four framebuffers in turn, one is on the screen, so three new
  frames fit into a refresh: 180 frames a second. Every test at 5.4 to 5.6 ms
  draws faster than that, and its gain is understated.
- **The software renderer got faster too.** Its finished picture is a texture
  written whole every frame; on driver 0.4.0 showing it took about 32 ms of
  every frame, now about 3.
- **Slower than software: points and read-back.** 5,000 points are 10,000
  triangles for the core's front end; `SDL_RenderReadPixels` reads the
  framebuffer through an uncached mapping. A program that draws its picture
  point by point, or reads the screen back every frame, is better off with
  its own buffer in a streaming texture.
- **600 triangles (`SDL_RenderGeometry`) take 27 ms**: large, overlapping,
  blended triangles; the core fills about one pixel a clock.

`sdl_2d_bench --show` runs the same for an audience: a card with the test's
name, the test by the software renderer, then by the GPU, a card with both
results, and the table at the end.

## The gamepad as keys and mouse

For a program that knows little of gamepads (PrBoom+: eight buttons, one
stick, nothing in its menus), SDL's "pinedra" input can press keys and move
the mouse for the MiSTer gamepad (`SDL_pinedrainput.c`, since 2026-11-12). The
program's start script sets it; the joystick device stays as it is, so the
variables are for programs that do not read it.

- `PND_PAD_KEYS="a=space+return,b=rshift+backspace,x=wheeldown,r=mouse1,start=escape,..."`:
  what each input presses while it is held. Inputs: `a b x y l r select start
  l2 r2 l3 r3`, the d-pad `up down left right`, the left stick's directions
  `lsup lsdown lsleft lsright` and the right one's `rsup rsdown rsleft
  rsright` (beyond half its way). Values: one key or two with `+` (SDL's
  scancode names without their spaces, any case: `space`, `return`, `escape`,
  `tab`, `backspace`, `lshift`, `rctrl`, `up`, `a`, `1`, `f1`, `comma`,
  `period` ...), a mouse button (`mouse1` left, `mouse2` right, `mouse3`
  middle) or a step of the wheel (`wheelup`, `wheeldown`). Two keys serve a
  program whose menus want another key than its game (A: use and Enter).
- `PND_PAD_MOUSE="X,Y"`: the right stick moves the mouse, X counts a second at
  full tilt across and Y up and down (0 or left out: none), beyond a dead
  zone of a fifth, the tilt squared.

The layer cannot know whether the program is in a menu, and it knows nothing
of the program's own key bindings: a start script that wants the buttons to
follow them reads the program's configuration (`ports/doom/run.sh`).

## Limits

- **OpenGL 1.x, fixed function.** No shaders: no "opengles2" renderer, no
  program that needs GLSL (`SDL_RenderGeometry` works; custom shaders do not).
- **One window**, one GL context at a time. A program may destroy and create
  renderers as often as it likes (until driver 0.5.3 each one lost 16 MB).
- **`SDL_RenderReadPixels` returns the last finished frame**, not the one
  being drawn; a program that reads back what it just drew presents first.
- **Reading a render target back** (`SDL_RenderReadPixels` with a target set)
  reads the window instead.
- **No vertical sync by default**; `SDL_RENDERER_PRESENTVSYNC` and
  `SDL_GL_SetSwapInterval(1)` wait for the screen's refresh.
- **Memory:** Linux has about 490 MB on the DE10-Nano, without swap. A
  program that runs out can stall the whole system (it answered nothing for
  minutes in one case here, for hours in another). Textures also take room in the core's heap (168 MB).
- **The CPU** is two Cortex-A9 cores at 800 MHz, and the driver's thread uses
  one of them. What a program computes itself is what a 2D game on this
  machine is usually bound by.
- **Screen sizes:** 640 × 480 is the default and the only size for a 15 kHz
  CRT; up to 1920 × 1080 on HDMI (`PND_MODE`, the ports' settings).

## Switches for comparisons

| Environment | Effect |
|---|---|
| `SDL_RENDER_DRIVER=software` | SDL's software renderer for a program that asks for any |
| `PND_MSAA=0` | no multisampling |
| `PND_ROWS=0` | no textures in rows (the padded image of before) |
| `PND_ROWS_DIRECT=0` | the picture through the driver thread's queue |
| `PND_CLEAR_DEFER=0` | the window's clear before a render target as a frame of its own |
| `PND_LINE_SPLIT=0` | long slanted lines whole |
| `PND_STATS=60` | the driver's times every 60 frames on stderr |
| `PND_RAW_PADS=1` | the pads MiSTer holds listed as joysticks 1 and up, as before 2026-11-12 |
| `PND_FBO_ALIAS=0` | every renderbuffer a surface of its own, none standing for the window (driver 0.5.7) |
| `PND_SAME=0` | every call recorded for the driver thread and every draw's record whole (driver 0.5.8) |
| `PND_VBO=0` | buffer objects not offered (`GL_ARB_vertex_buffer_object` left out of the extension string; driver 0.5.18): a program that knows them stays on the path it takes without |
| `PND_CLEAR_TAIL=0` | a clear of depth and stencil alone issued at once, also when nothing is drawn after it (driver 0.5.8) |
| `PND_ZLAYERS=0` | no depth layers: a clear of the whole depth in the middle of a frame is a clear (driver 0.5.9); `2`: two layers at most instead of four |
| `PND_TEX16=1` | mipmapped textures the program left at 32 bits stored in 16 where the alpha stays exact (RGB565, RGBA5551); `2`: the others as RGBA4444 too (driver 0.5.11; off by default) |

## Two programs writing sound (2026-11-13)

SDL's "mraudio" driver writes a period of 512 frames to `/dev/MrAudio` whenever the kernel reports
fewer than three periods queued (the core's read pointer, read back over SPI). The kernel has one
ring and one write pointer for every program, and ALSA's default device on the card ends in the
same `/dev/MrAudio` (`/etc/asound.conf`: plug, rate, a file plugin, paced by the dummy card). A
second program playing sound fills the queue, and this driver gets a period in now and then.

That is what two players had in Quake ("muffled or echoing", then a video of the sound hanging in
a short loop): another Quake for MiSTer, MiSTer_Quake, was installed on their cards, and its
section of MiSTer.ini applies to a core named "Quake", ours as well as its own (`doc/DISTRIBUTION.md`,
MiSTer.ini): its program was started beside our game and played its own sound. Confirmed on
2026-11-13; its makers changed their ini. How it was found:

- The video's sound track (two small scripts that look for a loop in a recording): a fixed loop of 2,048
  frames at 48 kHz, no size of ours at the 44.1 kHz the game ran at, with one period of 512 frames
  (ours) spliced in about twice a second; and the sound began while our start animation was still
  on. The game's console in the video showed the current package and this driver.
- On the dev card, an ALSA program beside ours: the queue grows from 6 KB to 168 KB in nine
  seconds and ours writes 4 to 8 % of what the core plays (93.7 writes a second alone).
- Not two copies of our own game: the daemon starts one program at a time and stops what runs
  first (`ports/launcher/pinedrad.sh`, `handle`); two programs with this driver share the device
  half and half (47 and 49 writes a second each); and our Quake with its main thread stopped
  (ptrace, five seconds) goes on writing at full rate a loop of 17,824 frames, 371.3 ms, the
  engine's own ring of 65,536 bytes at 44.1 kHz, not 2,048 frames.

What the driver has of it: one line on stderr at the start ("SDL mraudio: /dev/MrAudio, a period of
512 frames ..."), so a log shows that this driver and not ALSA plays, and one when the kernel's
write pointer has moved further than the driver's own writes for two half seconds in a row
("another program writes to /dev/MrAudio too"). Neither changes when anything is written.

**Tried and taken out the same night.** While a wrong reading of the queue was still suspected
(a reading stuck at "empty" lets the audio thread write as fast as the program mixes), the driver
got a rule to write by the clock when its readings could not be right. No player's card had that
fault. The rule cost a regression at once: while another core is loaded the reading is out of
range (700 to 900 KB), the rule wrote on by the clock, and the next core played the dying game's
sound for half a second (seen ending games through the OSD); the released driver sleeps on
such a reading until the game is gone. A second rule mended that, and then the question was whether
any of it was needed. It was not: the pacing is the released driver's again, to the line.

## The sound's queue (2026-11-28)

"mraudio" writes its next period when fewer than three are queued (32 ms): little delay, and enough
for Pinedra's own games. `PND_AUDIO_MS=N` takes another length, N ms rounded to whole periods of
10.7 ms, 2 to 24 of them (about 21 to 256 ms; another number is not taken, with a line on stderr),
and the start line says what is in force ("... whenever fewer than 4608 are queued (96 ms,
PND_AUDIO_MS)"). Every sound comes as much later; the core plays faster only from 64 KB (340 ms)
queued on. Pinedra's start scripts take it from a game's settings file, `audio_ms=N`
(`ports/launcher/settings.sh`), which a player or another's port's installer writes by hand.

Turbochop's port of Super Geometry Dust (an OpenPandora game, SDL 1.2 and SDL_mixer 1.2 through the
runtime) patched two instructions of a private copy of this library for nine periods, only for the
copy of release 20261127 (its SHA-256): with three, the queue fell to 1.6 KB (8 ms) in its gameplay
on the dev card, sampled about ten times a second; with nine it stayed at 13.6 to 20 KB. The variable
does the same without the patch, and outlives a new build of the library: the port on this library
with `audio_ms=96` in its settings file, 14.2 to 20.2 KB through the same run.

## Programs written for SDL 1.2 (2026-11-16)

A program of the years before SDL2 asks for `libSDL-1.2.so.0`. In the runtime that is
sdl12-compat 1.2.72, which hands every call to the SDL2 above, so the "pinedra" video and
joystick drivers and the "mraudio" sound driver serve it unchanged; Warzone 2100 has run that
way since its port, with a copy of its own. Since 2026-11-16 the runtime has it for every
port, and with it **SDL_mixer 1.2** (the SDL-1.2 branch, 1.2.13), the library such programs
play sound and music with: WAV, MIDI through its own Timidity, Ogg Vorbis through
libvorbisfile (the MiSTer has none: `libvorbisfile.so.3`, `libvorbis.so.0` and `libogg.so.0`
come along in `lib/`). No MOD, MP3 or FLAC.

- A port's build takes the headers and `sdl-config` from `WORKDIR/runtime/sdl12/`
  (`bin/sdl-config`, `lib/pkgconfig/sdl.pc`), as an SDL2 port takes `runtime/sdl2/`.
- MIDI needs instruments: both mixers' Timidity reads the list `TIMIDITY_CFG` names and then
  `/etc/timidity.cfg`, which the MiSTer has not. `settings.sh`, which every game's `run.sh`
  reads, names the runtime's (`/media/fat/pinedra/timidity/timidity.cfg`) unless the caller
  named another; a program started without it stays silent on MIDI and says only "not loaded".
- `tools/sdl12_mixer_test` (`ports/tools/sdl12_mixer_test.c`) opens the sound through both
  libraries, plays a tone from a WAV, four notes from a MIDI file it writes, and each file
  named, and prints the loudest sample that went to the sound device for each. On the dev
  card: 44,100 Hz stereo through "mraudio"; the tone 11,983 of 32,767, the notes 3,176,
  Quake's `track02.ogg` 24,249; without `TIMIDITY_CFG` the notes are not loaded.

Not there: SDL_image, SDL_ttf and SDL_net for SDL 1.2, and SDL2_ttf and SDL2_net for SDL2; no
port has asked for them yet. Not tried: a game's video through the runtime's copy of
sdl12-compat (Warzone 2100 still loads its own, the same version), SDL 1.2's CD-ROM calls.

## Tools

- `ports/tools/sdl_2d_bench.c`: every render call, software against GPU, time
  and picture; `--show` for a presentation.
- `ports/tools/sdl_2d_test.c`: three small cases (sprites, a streaming
  texture, a window surface) with their frame rates.
- `ports/tools/sdl_input_test.c`, `sdl_audio_test.c`: what a program gets
  from the input bridge and the audio driver.

## First candidates for real programs

Nothing but these tools has run on the 2D path yet. Two open-source engines
would exercise it as a real game does, each with the original game's data:

- **GemRB**, the Infinity Engine (Baldur's Gate, Icewind Dale, Planescape:
  Torment): large scrolling backgrounds, many blended sprites. It can draw
  through SDL2's renderer.
- **VCMI**, the engine of Heroes of Might and Magic III: 2D, SDL2.

Not checked for either: the versions that still build against SDL2 2.30
without shaders, their other libraries, and their memory against the 490 MB.
Another MiSTer developer reported VCMI working through an SDL layer of their
own and GemRB as too much for the machine's memory traffic (a reply on Reddit,
2026-11-06); that was without this GPU, and is a warning about memory, not a
measurement here.
