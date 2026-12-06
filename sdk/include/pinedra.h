/* pinedra.h - Pinedra GPU: the driver's own calls, for programs that open the GPU themselves.
 *
 * A program on SDL2 needs none of this: SDL_GL_CreateContext opens the GPU (the runtime's SDL2 has
 * a "pinedra" video driver), SDL_GL_SwapWindow ends a frame, and GL calls go to libGL.so.1 as on a
 * PC. These calls are for programs without SDL (emulators with a video layer of their own,
 * decompilations): link with -lGL, or load libGL.so.1 at run time (dlopen, then dlsym each name;
 * a port published outside Pinedra's package does so, so that it starts without Pinedra too).
 *
 * The library is the SDK's lib/libGL.so.1, which a port ships in its own lib/. Every call here is part of the
 * SDK's interface: its name, arguments and meaning stay (docs/05-driver-calls.md).
 */
#ifndef PINEDRA_H
#define PINEDRA_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opens the GPU and makes the GL context, WIDTH x HEIGHT pixels (at most 2048 wide). 1, or 0: no
 * Pinedra core loaded, or a size the core cannot show. The screen's mode follows the size
 * (MiSTer's main program sets it); the start animation plays at the first open after a core load
 * (PND_SPLASH). One context a process; opening again closes the one before. */
int pnd_gl_open(int width, int height);

/* A new framebuffer size, textures and state kept: 1, or 0 (no context, or a size the core cannot
 * show). The frame being drawn takes it if nothing is drawn into it yet, else the next one. */
int pnd_gl_resize(int width, int height);

/* Ends the frame: everything drawn since the last swap goes to the screen. The driver works on a
 * thread of its own on the ARM's second core (the default), so the program builds the next frame
 * while the driver and the GPU finish this one; the swap waits only when they are too far behind,
 * or for the vertical sync. */
void pnd_gl_swap(void);

/* Vertical sync: a swap returns once the screen has started INTERVAL refreshes since the swap
 * before. 0 (the default): at once. Negative: adaptive (1 while the frames keep up, 0 when one is
 * late). The player's settings can override it (PND_VSYNC, PND_HZ). */
void pnd_gl_swap_interval(int interval);

/* Ends the context and leaves the screen black. */
void pnd_gl_close(void);

/* An extension function's address by name, under its own name and its ARB or EXT names
 * (glActiveTextureARB, glColorTableEXT, glBlendFuncSeparateEXT, ...); NULL for any other name.
 * OpenGL's own functions (glClear, glBindTexture, ...) are the library's exported symbols: link
 * with -lGL, or take them with dlsym from the handle dlopen gave. SDL_GL_GetProcAddress and
 * glXGetProcAddressARB try both. */
void *pnd_gl_get_proc(const char *name);

/* The driver's counters. Only the first word is part of this interface: the frames the driver has
 * swapped so far (with the driver thread: the ones it has finished, which the program's swaps can
 * be ahead of). */
typedef struct {
    uint32_t frame;
} pnd_gl_counters;
const pnd_gl_counters *pnd_gl_get_stats(void);

/* The core's own version, "MAJOR.MINOR.PATCH" into BUF (N bytes), "" from a core before 1.1.0.
 * Returns the core's identity level, 0 without a Pinedra core or before pnd_gl_open. */
int pnd_gl_core_version(char *buf, int n);

/* 1 once the core has gone away (the player loaded another core from MiSTer's OSD). The driver
 * then takes the core's memory away from the program (what it still draws goes nowhere, waits for
 * the core return at once) and asks it to end with SIGTERM, which SDL turns into SDL_QUIT: save
 * what the player changed and leave. A program without a SIGTERM handler is ended at once, one
 * that has not ended after 3 seconds too; the status is 75 either way, and the daemon then
 * leaves the screen to the core that was loaded. A thread of the program's own (sound) checks this
 * and stops writing. */
int pnd_gl_core_gone(void);

/* The ARM's clock now, MHz (800 as the board starts; 0 unknown). Any thread, any time. */
int pnd_gl_cpu_mhz(void);

/* Sets the ARM's clock (800, 1000 or 1200 MHz) until another call, a program with PND_CPU_MHZ or a
 * restart; returns the clock afterwards. 1000 and 1200 are overclocks that not every board takes,
 * 1200 fewer than 1000: a board that doesn't take a clock freezes in the call. Leave the choice to
 * the player. Prefer PND_CPU_MHZ in the start script (the clock found comes back when the program
 * ends). Pinedra Collection's own games run at the clock the player chose there (driver 0.5.59);
 * your program keeps its own. */
int pnd_gl_cpu_set(int mhz);

/* The FreeSync range of the TV on HDMI as it is connected now: 1 and *MIN_HZ, *MAX_HZ; 0 a TV
 * without one; -1 no TV on HDMI. */
int pnd_gl_tv_range(int *min_hz, int *max_hz);

/* The analog output's refresh for this program, HZ fields a second (core 1.4.0, driver 0.5.48): for
 * an emulator, its system's own rate (59.94 for a Naomi or an NTSC console, 59.185 for a Neo Geo,
 * 50 for PAL). The analog modes near the rate run at it from their next field (the 60 Hz modes for
 * 53 to 63, the 50 Hz modes for 47 to 53, so the player's 50 or 60 Hz choice holds), lines a little
 * longer or shorter and a few lines more or fewer, within what CRTs take; HDMI follows where
 * MiSTer.ini has vsync_adjust=1 or 2. Rates come within 0.01 at 15 kHz, 0.02 at 31 kHz.
 * pnd_gl_swap_interval(1) then paces the program to it. 0 sets the modes' own timing again; the
 * program's rate also goes when its context closes. Returns the rate now in force, or 0: the modes'
 * own (no mode takes the rate, a core before 1.4.0, or no context yet, when it is kept for the
 * context). PND_SCAN_HZ=N in the start script asks the same without code. */
double pnd_gl_set_refresh(double hz);

/* The back buffer kept across a swap (1) or not (0, the default). OpenGL leaves it undefined after
 * a swap and Pinedra's frames start black; kept, every frame starts as the frame before it ended,
 * for a program that draws over its last frame instead of all of it (a 2D program that draws only
 * what changed, trails that fade). Before or after pnd_gl_open; it applies from the next frame
 * with nothing drawn yet. Returns 1 when it is kept at the window's size (or turned off), 0 when it
 * is not although asked: at 1920 x 1080, or with PND_PRESERVE=0 (driver 0.5.40 on), the frames
 * start black as before. The core draws the window's pixels once
 * more a frame for it (about 1 ms at 640 x 480): ask only where the program needs it. Color and
 * alpha are kept, depth and stencil are not. PND_PRESERVE=1 keeps it for a program that does not
 * ask, PND_PRESERVE=0 not even for one that does. An SDL2 program takes it by dlsym:
 * dlsym(RTLD_DEFAULT, "pnd_gl_preserve") once its GL context exists (NULL without Pinedra). */
int pnd_gl_preserve(int on);

/* The driver's overlay from now on (driver 0.5.51): MODE 0 to 7 as PND_HUD's (1 the frame rate, the
 * frame's time and the CPU's, the driver thread's and the GPU's time with a graph, 2 notices of what
 * the start runs with, 3 both; 4 added: the statistics in detail, with each core's load, the clock,
 * the memory free, the game thread's time waiting for its core and the busiest other programs,
 * driver 0.5.56), or -1 for the statistics' next step (off, compact, detailed) with the notices as
 * they are. Returns the mode afterwards. Any thread, with or without a context, for the program's
 * run. Alt + Print Screen does the same: the driver reads it itself (0.5.54), and the runtime's SDL2
 * keeps that key from the program. */
int pnd_gl_hud(int mode);

/* HDR on HDMI from now on (driver 0.5.52), as hybrid log-gamma (HLG), which a TV shows without a
 * brightness calibration: MODE 1 HLG with the picture's BT.709 colours converted into BT.2020 (it
 * looks as in SDR), 2 the colours sent as BT.2020 unconverted (stronger, "vivid"), 3 HLG with
 * BT.709 colours, 0 back to SDR. Returns the mode afterwards: 0 when no TV is on at HDMI or its EDID
 * names no HLG. The context's end puts the TV back to SDR. Any thread. PND_HDR=N in the start script
 * asks the same without code. */
int pnd_gl_hdr(int mode);

/* ---- The driver's own GL extensions (driver 0.5.44 to 0.5.47; named in GL_EXTENSIONS), for hardware
 * of the late 1990s that ordered translucent polygons by itself and took vertices in screen coordinates.
 * The functions are the library's symbols and pnd_gl_get_proc's (with -lGL: declared here; loading
 * libGL.so.1 at run time: by these names, the types below). docs/09-emulators.md and
 * docs/11-ordered-translucency.md. */

/* GL_PND_ordered_translucency: the filled triangles drawn while it is on are drawn when it goes off
 * (or at a read of the frame, glFinish, the swap, a change of the framebuffer object), back to
 * front by their keys (1/w unless given), each with its state; translucent triangles deep in depth
 * are cut at the depths of the flat ones in front of them. */
#define GL_ORDERED_TRANSLUCENCY_PND 0x1D100     /* glEnable, glDisable, glIsEnabled */
#define GL_ORDER_KEY_ARRAY_PND 0x1D101          /* glEnableClientState: the keys' array */
#define GL_ORDER_SHALLOW_PND 0x1D102            /* glOrderParameterfPND, glGetFloatv: 1.25 */
#define GL_ORDER_DEEP_PND 0x1D103               /* 1.05 */
#define GL_ORDER_CUTS_PND 0x1D104               /* the most cuts of a triangle: 32, 0 none */
#define GL_ORDER_PARTS_PND 0x1D106              /* the parts a set's cuts may make at least: 1024 (driver
                                                 * 0.5.47; the limit is the larger of it and n/2 + 256) */
/* GL_PND_window_vertices: a vertex's (x, y, z, w) is window x and y in pixels, depth (0 to 1) and
 * rhw (1/w); no matrices, viewport, lighting or clipping */
#define GL_WINDOW_VERTICES_PND 0x1D105          /* glEnable, glDisable, glIsEnabled */
#ifndef GL_LOWER_LEFT
#define GL_LOWER_LEFT 0x8CA1                    /* glWindowOriginPND: y up from the bottom row (GL's) */
#define GL_UPPER_LEFT 0x8CA2                    /* y down from the top row */
#endif
#ifndef GL_BGRA
#define GL_BGRA 0x80E1                          /* glColorPointer's size: bytes B, G, R, A (0xAARRGGBB) */
#endif

#if defined(GL_FLOAT) || defined(__gl_h_) || defined(__GL_H__) || defined(PINEDRA_GL_H)
void glOrderKeyPointerPND(GLenum type, GLsizei stride, const GLvoid *pointer);   /* type GL_FLOAT */
void glOrderKeyfPND(GLfloat key);               /* the current key, for immediate mode */
void glOrderParameterfPND(GLenum pname, GLfloat value);
void glWindowOriginPND(GLenum origin);
void glCullMinAreaPND(GLfloat area);            /* a filled triangle whose window cross product is
                                                 * less than area is not drawn; 0 none (the default) */
#endif
typedef void (*PFNGLORDERKEYPOINTERPNDPROC)(unsigned type, int stride, const void *pointer);
typedef void (*PFNGLORDERKEYFPNDPROC)(float key);
typedef void (*PFNGLORDERPARAMETERFPNDPROC)(unsigned pname, float value);
typedef void (*PFNGLWINDOWORIGINPNDPROC)(unsigned origin);
typedef void (*PFNGLCULLMINAREAPNDPROC)(float area);

#ifdef __cplusplus
}
#endif

#endif
