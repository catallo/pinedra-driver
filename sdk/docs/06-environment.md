# Environment variables

The driver and the runtime's SDL read these from the program's environment: set them in your
start script (`run.sh`). Many of them are player settings that Pinedra Collection sets for Pinedra's
own games: for your program, offer what makes sense in your own menu or config file, and
otherwise leave them unset.

## Screen and frames

| Variable | What |
|---|---|
| `PND_MODE=WxH` | SDL's desktop mode (1024x768 without). A fullscreen window takes its own size anyway |
| `PND_VSYNC=N` | The swap interval whatever the program asks for. `0`: no vertical sync |
| `PND_HZ=N` | A fixed HDMI refresh rate, 25 to 100 Hz, decimals allowed (`59.7927`, driver 0.5.65). Rates other than 25, 30, 50 and 60 go with FreeSync to a TV whose FreeSync range takes them (`pnd_gl_tv_range`), except within 2 Hz of 50 and 60, where an LG C1 blacked out with FreeSync: those go as a fixed signal, as 60 does. Other TVs get rates within 2 Hz of 60 (58 to 62, driver 0.5.65) the same way: within half a percent (59.7 to 60.3) every TV must take it, farther off most do, some stutter, a few show no picture. The rate comes as a 1080p mode, so only a screen whose EDID lists 1920 x 1080 gets it (driver 0.5.71): any other keeps the player's mode and its own refresh |
| `PND_SCAN_HZ=N` | The analog output's refresh, e.g. `59.94` for an emulated NTSC system (`pnd_gl_set_refresh`, core 1.4.0): the 60 Hz modes take 53 to 63, the 50 Hz ones 47 to 53. HDMI follows with `vsync_adjust=1` or `2` in MiSTer.ini |
| `PND_TV_GAME=0` | The TV isn't asked for its game mode (ALLM, HDMI). By default the driver asks a TV that names one, so that it shows the picture with its shortest delay; without the variable, Pinedra Collection's Settings, Display, TV game mode decides (driver 0.5.72) |
| `PND_HDR=1` / `2` / `3` | HDR on HDMI (HLG) for the program's run, when the TV takes it (`pnd_gl_hdr`): 1 the colours converted into BT.2020, 2 unconverted, stronger, 3 with BT.709 colours |
| `PND_VRR=1` | Frames shown as soon as they're finished (variable refresh, FreeSync TVs) |
| `PND_240P=1` | 15 kHz CRTs: a 640 x 480 window is drawn as 640 x 240 progressive (no flicker, half the lines) |
| `PND_PORTRAIT=0` | A window taller than it is wide keeps a framebuffer of its own size. Without it (driver 0.5.76 on), such a window up to 480 lines is drawn unscaled in the middle of a 4:3 frame of its height, black at the sides, so that analog screens show it in shape. The program sees its own window either way |
| `PND_SAFE=N` | A CRT's visible area, 50 to 99 percent: a 640 x 480 window is drawn reduced in the middle. Without it, the one the player chose on the OSD's Video page (core 1.5.0 and newer) |
| `PND_MSAA=0` | No multisampling (two samples a pixel by default). Lines then follow GL's single-sampled rule: exact pixels, the same both ways (XOR drawing undoes itself) |
| `PND_COPY_CORE=0` | Copies from a framebuffer (`glCopyPixels`, `glCopyTexImage2D`, `glCopyTexSubImage2D`) by the CPU, as before driver 0.5.40, instead of the GPU: for comparisons |
| `PND_ALPHA_BITS=0` | The window has no alpha, as a program made for a 16-bit screen (RGB565) expects: blending by destination alpha takes 1 (`GL_DST_ALPHA` as `GL_ONE`, `GL_ONE_MINUS_DST_ALPHA` and `GL_SRC_ALPHA_SATURATE` as `GL_ZERO`), `GL_ALPHA_BITS` is 0, `glReadPixels` gives alpha 255. Render targets keep theirs. Copies by the GPU from the window (`glCopyTexImage2D`) still take the alpha stored |
| `PND_PRESERVE=1` / `0` | Keep the back buffer across a swap for a program that draws over its last frame without asking (`pnd_gl_preserve`). `0`: not even for one that asks |
| `PND_SPLASH=0` / `1` | Never / always play Pinedra's start animation (default: at the first context after a core load) |
| `PND_FRAMES_AHEAD=0..2` | Frames your thread may be ahead of the driver thread (less: lower input delay, fewer frames a second). Without it the driver chooses: the fewest while the GPU is the limit or the frames wait for the screen, two otherwise |
| `PND_CORE_AHEAD=1..2` | Frames the core may still be drawing while the next is built. Without it the driver chooses as for `PND_FRAMES_AHEAD` |

## Textures

| Variable | What |
|---|---|
| `PND_TEX16=1` / `2` | Mipmapped textures stored in 16 bits (1: alpha kept exact, 2: all). Faster on busy scenes, coarser colours |
| `PND_MIPMAPS=1` / `2` | Mipmaps for textures the program draws without (1 fast, 2 smooth) |
| `PND_KEEP_TEXTURES=1` | Keep every texture's levels on the CPU too (they're freed after upload otherwise) |
| `PND_VBO=0` | Don't offer `GL_ARB_vertex_buffer_object` |

## CPU and threads

| Variable | What |
|---|---|
| `PND_CPU_MHZ=1000` / `1200` | The ARM's clock while the program runs (800 default, the old clock comes back at the end). Both are overclocks that not every board takes, 1200 fewer than 1000, and a board that doesn't take one freezes: let the player choose it, with 800 to fall back to. Pinedra Collection's own games run at the clock the player chose there, your program at its own |
| `PND_THREAD=0` | No driver thread: the driver works in your thread |
| `PND_FAST=0` | The exact path for every draw (slow, for comparisons) |
| `PND_SOA_SCISSOR=count` / `cull` | Count eligible indexed triangles outside the hardware scissor, or reject them on the fast path. The default is off. Results are printed when the GL context closes |
| `PND_WAKE_KB=N` | Wake the sleeping driver thread only every N KB of calls (16 or 32 for emulators, `09-emulators.md`) |
| `PND_DRIVER_CORE=N`, `PND_AUDIO_CORE=N` | Which ARM core the driver thread, or SDL's audio and timer threads, run on |
| `PND_NICE=N` | The driver threads' nice level (-10 default) |

## Sound

| Variable | What |
|---|---|
| `PND_AUDIO_MS=N` | How much sound SDL keeps queued for the core: N ms in whole periods of 10.7 ms, about 21 to 256 (32 without). Longer for a program heard with gaps (a mixer that makes a large buffer at once, a main thread that holds the audio thread up), at as much delay for every sound |

## Measuring and debugging (`07-debugging.md`)

| Variable | What |
|---|---|
| `PND_HUD=1` / `2` / `3` | The driver's overlay: 1 FPS, frame time, CPU and GPU time with a graph, 2 notices of what the start runs with, 3 both. Alt + Print Screen turns the statistics on and off while the program runs (`pnd_gl_hud`) |
| `PND_STATS=1` | At the end: where the frames' time went, draws, uploads, unsupported calls. `PND_STATS=N`: the same every N frames |
| `PND_LOG_THREAD=0` | The driver's lines during play (`PND_STATS=N`'s, what it says about the screen in the first frames) written at once in the thread that says them, as before 0.5.79. Without it a thread of their own writes them, so a stderr on the SD card holds no frame (`07-debugging.md`, Logs) |
| `PND_TEXDUMP=PREFIX` | With `PND_STATS=N`: every texture with its size and memory, written to `PREFIX.N` at each statistics line, for finding textures that pile up (0.5.69) |
| `PND_FRAMELOG=FILE` | A CSV line a frame: wall time, wait for the core, CPU times |
| `PND_PROF=FILE` | Sample every thread's CPU time into FILE (`tools/profsym.py` reads it), `PND_PROF_US=N` every N us (1000) |

## Input (SDL)

| Variable | What |
|---|---|
| `PND_STICK_DPAD=1` | Keep MiSTer's d-pad presses from the left stick (for programs that read only the d-pad) |
| `PND_PAD_KEYS=...` | The pad presses keys: `a=space+return,b=escape,start=escape,up=up,...`. Inputs: `a b x y l r select start l2 r2 l3 r3 up down left right`, the sticks' directions `lsup lsdown lsleft lsright rsup rsdown rsleft rsright`. Values: one key or two with `+` (SDL scancode names without spaces: `space`, `return`, `lshift`, `f1`, `comma` ...), `mouse1` to `mouse3`, `wheelup`, `wheeldown` |
| `PND_PAD_MOUSE="X,Y"` | The right stick moves the mouse, X and Y counts a second at full tilt |

## Set by the daemon, not by your program

`PND_GONE_NOTE=FILE`: where the driver notes that the core went away. The SDK's launcher sets it,
a daemon of your own should too (`08-shipping.md`, "Rules for your own daemon").
