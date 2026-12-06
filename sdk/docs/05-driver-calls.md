# The driver's own calls (`include/pinedra.h`)

For programs that open the GPU themselves, without SDL: emulators with a video layer of their
own, decompilations, tools. A program on SDL2 needs none of these.

```c
#include "pinedra.h"

if (!pnd_gl_open(640, 480))          /* no Pinedra core loaded */
    return use_another_renderer();
pnd_gl_swap_interval(1);
while (running) {
    draw_with_opengl();
    pnd_gl_swap();
}
pnd_gl_close();
```

Link with `-lGL`, or load the library at run time so your program also starts without Pinedra
(`examples/rawgl` does it this way):

```c
void *gl = dlopen("libGL.so.1", RTLD_NOW | RTLD_LOCAL);
int (*open)(int, int) = dlsym(gl, "pnd_gl_open");
void (*clear)(GLbitfield) = dlsym(gl, "glClear");            /* OpenGL's own: dlsym */
void *(*proc)(const char *) = dlsym(gl, "pnd_gl_get_proc");
void *color_table = proc("glColorTableEXT");                  /* extensions: pnd_gl_get_proc */
```

## The calls

| Call | What |
|---|---|
| `int pnd_gl_open(int w, int h)` | Opens the GPU, makes the context. 1, or 0 (no Pinedra core, or a size it can't show: at most 2048 wide). The HDMI mode follows the size |
| `int pnd_gl_resize(int w, int h)` | A new framebuffer size, textures and state kept |
| `void pnd_gl_swap(void)` | Ends the frame |
| `void pnd_gl_swap_interval(int n)` | Vertical sync: 0 none (the default), 1 every refresh, negative adaptive |
| `void pnd_gl_close(void)` | Ends the context, the screen goes black |
| `void *pnd_gl_get_proc(const char *name)` | An extension function by name (ARB and EXT names too), NULL otherwise |
| `const pnd_gl_counters *pnd_gl_get_stats(void)` | `->frame`: frames the driver has swapped so far |
| `int pnd_gl_core_version(char *buf, int n)` | The core's version ("1.1.0"), returns its identity level |
| `int pnd_gl_core_gone(void)` | 1 once the player loaded another core: save and leave |
| `int pnd_gl_cpu_mhz(void)` | The ARM's clock now |
| `int pnd_gl_cpu_set(int mhz)` | Sets the ARM's clock (800, 1000, 1200). Prefer `PND_CPU_MHZ` |
| `int pnd_gl_tv_range(int *min, int *max)` | The HDMI TV's FreeSync range: 1 and the range, 0 none, -1 no TV |
| `int pnd_gl_hud(int mode)` | The driver's overlay: 0 to 3 as `PND_HUD`, -1 turns its statistics on or off. The runtime's SDL2 does that on Alt + Print Screen |
| `int pnd_gl_hdr(int mode)` | HDR on HDMI (HLG): 1 HLG, 2 stronger colours, 3 HLG with BT.709 colours, 0 SDR. 0 when no TV that takes HLG is on |
| `int pnd_gl_preserve(int on)` | Keeps the back buffer across a swap: each frame starts as the one before ended, for a program that draws only what changed. 1 when kept, 0 when not although asked (1920 x 1080, or `PND_PRESERVE=0`) |

`pinedra.h` has each one's details. These names, arguments and meanings are the SDK's interface
and stay. The library exports more `pnd_gl_*` names: those are Pinedra's own programs' and may
change.

## When the player leaves

MiSTer has no "quit" for a core: the player opens the OSD and loads another core. Pinedra's driver
notices, takes the core's memory away from your program (what it still draws goes nowhere, so
nothing can disturb the next core), and asks the program to end with SIGTERM.

- With SDL, SIGTERM arrives as `SDL_QUIT`: save what the player changed and leave normally.
- Without SDL, install a SIGTERM handler that sets a flag your loop checks, or poll
  `pnd_gl_core_gone()`.
- A program without a SIGTERM handler is ended at once, one that hasn't ended after 3 seconds too.
  The exit status is 75 either way, and your daemon leaves the screen to the new core.
- A sound thread of your own should check `pnd_gl_core_gone()` and stop writing.

A program that ends by itself with status 0 gets MiSTer's menu back (your daemon loads it). What
happens on any other status is up to the daemon: the SDK's launcher writes it into its log and
loads the menu too (`08-shipping.md`, "Starting your program").

## Threads

The driver runs a thread of its own on the ARM's second core and records your GL calls into a
queue for it. Make all GL calls from one thread (the one that opened the context). Your program
may use the second core too, but the driver thread competes with it: on a two-core ARM a program
with two busy threads of its own and the driver is short of a core (`PND_THREAD=0` runs the driver
in your thread instead, `06-environment.md`).
