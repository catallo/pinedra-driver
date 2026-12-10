/* dev.h - The Pinedra core as the ARM sees it (doc/CORE.md §5, §6): the FPGA's
 * half of the SDRAM through /dev/mem, the command ring, fences and the memory
 * the driver allocates. With `emulate` the same calls work on plain memory and
 * no packet runs (the driver's output is checked against the Python driver).
 *
 * Every address is a GPU (physical) byte address. On the device the loads go
 * through a strongly ordered mapping, the stores through a write-combined one
 * where MiSTer's framebuffer device gives it (dev.c, map_wc; strongly ordered
 * otherwise, 64-bit stores at about 95 MB/s, driver/tools/membw.c), so data
 * goes through dev_write. */
#ifndef PND_DEV_H
#define PND_DEV_H

#include <stddef.h>
#include <stdint.h>

/* the driver's memory map (doc/CORE.md §5) */
#define PND_WINDOW      0x30000000u     /* mapped: 0x3000_0000 .. 0x3FFF_FFFF */
#define PND_WINDOW_SIZE 0x10000000u
#define PND_FB0         0x30000000u     /* framebuffers, 8 MB each */
#define PND_FB1         0x30800000u
#define PND_FB2         0x33800000u     /* the third, behind the vertex buffers */
#define PND_FB3         0x3F800000u     /* the fourth, at the end of the window */
#define PND_CTRL        0x31000000u     /* control block */
#define PND_FENCE       0x31001000u     /* the driver's fence word */
#define PND_OWNER       0x31001008u     /* the claim of the program that drives the core */
#define PND_RFENCE      0x31001010u     /* the reads' fence word (a read of the frame being drawn) */
#define PND_RING        0x31800000u     /* command ring */
#define PND_RING_WORDS  (1u << 18)      /* 1 MB */
#define PND_VTX         0x32000000u     /* vertex buffers, one per frame in flight */
#define PND_VTX_BUFS    3
#define PND_VTX_SIZE    (8u << 20)
#define PND_BIN         0x34000000u     /* bin heap (the core's) up to identity level 13 */
#define PND_BIN_SIZE    (16u << 20)     /* its default there; the driver's choice: pnd_bin_size() */
#define PND_BIN_LOW_END 0x30000000u     /* level 14 on: the bin heap ends where the window starts */
#define PND_BIN_LOW_MAX (192u << 20)    /* ... and starts no lower than 0x2400_0000 */
#define PND_SNAPSHOTS   4096u           /* state snapshots a frame's half of the bin heap holds */
#define PND_TEX         0x35000000u     /* texture heap */
#define PND_TEX_SIZE    0x0A800000u     /* up to the fourth framebuffer: 168 MB */

/* framebuffer n of the ones taken in turn */
static inline uint32_t pnd_fb(unsigned n)
{
    return n == 0 ? PND_FB0 : n == 1 ? PND_FB1 : n == 2 ? PND_FB2 : PND_FB3;
}

/* opcodes (SPEC §7.2) and their lengths */
enum { OP_NOP, OP_SET_REG, OP_DRAW, OP_CLEAR, OP_FRAME_END, OP_FENCE, OP_BIND_TEXTURE, OP_SET_FB };
extern const uint8_t pnd_packet_words[8];

typedef struct pnd_dev pnd_dev;

/* copy_thread: every store into the FPGA's memory goes through a thread on core 1 (1), or only
 * where they go to the strongly ordered mapping (2: written write-combined, the stores cost less
 * than handing them over, dev.c) */
pnd_dev *dev_open(int emulate, int copy_thread);
void dev_close(pnd_dev *d);
int dev_emulated(const pnd_dev *d);
/* the core's identity level (doc/CORE.md §6, 0x10): 10 and up know texture format 8 and frames
 * that are not shown (render targets); emulated: the newest */
uint32_t dev_core_version(const pnd_dev *d);
int dev_osd_area(pnd_dev *d);
int dev_core_release(const pnd_dev *d, unsigned v[3]);
unsigned dev_core_mhz(const pnd_dev *d);

/* CPU pointer to a GPU address (uncached on the device) */
volatile void *dev_ptr(pnd_dev *d, uint32_t addr);
void dev_read(pnd_dev *d, uint32_t addr, void *dst, size_t n);   /* n bytes of the window, as fast as its mapping reads */
/* copy n bytes from cached memory to a GPU address (8-byte aligned, n a multiple of 8) */
void dev_write(pnd_dev *d, uint32_t addr, const void *src, size_t n);
/* zero n bytes (8-byte aligned) */
void dev_zero(pnd_dev *d, uint32_t addr, size_t n);
/* where the caller may store data for a GPU address itself, through the write-combined mapping
 * (or the emulated window), without dev_write's copy; NULL where the stores are strongly ordered or
 * go through the copy thread. dev_direct_done after the stores, before the packets that read them. */
uint8_t *dev_direct(pnd_dev *d, uint32_t addr);
void dev_direct_done(pnd_dev *d);
void dev_direct_sync(pnd_dev *d);       /* after stores by another thread than the driver's */

/* Append whole packets to the ring and make them visible to the core. */
void dev_submit(pnd_dev *d, const uint32_t *words, unsigned n);

/* Fences: the core writes values in order at PND_FENCE. */
uint32_t dev_fence_read(pnd_dev *d);
void dev_fence_wait(pnd_dev *d, uint32_t value);     /* until the fence is at least value */
void dev_fence_emulate(pnd_dev *d, uint32_t value);  /* emulation: the fence passed */
/* the reads' fence at PND_RFENCE: a read of the frame being drawn waits there for the part drawn
 * so far (gl_draw.c read_surface) */
void dev_rfence_wait(pnd_dev *d, uint32_t value);
void dev_rfence_emulate(pnd_dev *d, uint32_t value);

/* Status written by the core after each frame (control block 0x08). */
void dev_status(pnd_dev *d, uint32_t *frames, uint32_t *cycles);
/* the vertical sync (CTRL + 0x2008, doc/CORE.md §6): the refreshes of the screen it follows
 * (mod 65536); 0 when emulated (no screen) or the core has no display word (version 3 and
 * before) */
int dev_display(pnd_dev *d, uint32_t *refresh);
/* the screen shows every frame in order (CTRL + 0x30 [32], doc/CORE.md §5): with the vertical
 * sync, a frame that finishes before the screen has taken the one before waits a refresh instead
 * of taking its place; nothing when emulated or the core has no such flag (version 5 and before) */
void dev_in_order(pnd_dev *d, int on);
/* waiting for frames (variable refresh; doc/CORE.md §6, "Waiting for a frame"; core version 11): whether the core's
 * output stage can lengthen a frame until the next one is finished and the vertical sync follows
 * HDMI (the display word's bits 17 and 16; 0 before the screen's first refresh, when emulated,
 * or with an older core) */
int dev_frame_wait_ok(pnd_dev *d);
/* The core's bin heap overflowed since it was reset: records that did not fit were dropped, and
 * what they drew is missing (control block 0x18 [32]; doc/CORE.md §2; SPEC 9.4's spill is not
 * in the core). 0 emulated. */
int dev_bin_overflow(pnd_dev *d);
/* The bin heap (doc/CORE.md §5): its base and size in bytes, chosen by the core's identity level
 * when a session starts (PND_BIN_MB): from level 14 below the window (16 to 192 MB, 128 by
 * default), before it at PND_BIN (16 to 32), the texture heap behind it (pnd_tex_start). Without a
 * session (emulation) the layout of level 13 and before. */
uint32_t pnd_bin_size(void);
uint32_t pnd_bin_base(void);
uint32_t pnd_tex_start(void);
int pnd_bin_fallback(void);             /* 1: on level 14, another program maps the memory below the window */
/* the display word's bits 18 to 16 (0 when emulated or with a core before version 4): bit 0 the
 * vertical sync follows HDMI, bit 1 the output stage waits for frames when asked, bit 2 it is asked */
unsigned dev_display_flags(pnd_dev *d);
/* the longest time from one refresh to the next while it waits, in microseconds (CTRL + 0x50);
 * 0: no waiting, every refresh at the mode's own time. Nothing when emulated or with an older core */
void dev_frame_wait(pnd_dev *d, uint32_t max_us);
/* the analog output's refresh table (CTRL + 0x70/0x78, doc/CORE.md §6 and §7, scan.c): the five
 * modes' entries, all 0 for the modes' own timing. 1 when the core takes it (identity level 18, core
 * 1.4.0), 0 before or emulated */
int dev_scan(pnd_dev *d, const uint16_t e[5]);
/* the analog picture's position (CTRL + 0x48, doc/CORE.md §6 and §7): x pixels right (even, -32
 * to 30), y lines down (-16 to 15), for every program until the next (Pinedra Collection's setting);
 * nothing when emulated or the core takes no position (version 8 and before) */
void dev_position(pnd_dev *d, int x, int y);
/* the interlaced analog modes' lines mixed against their flicker (CTRL + 0x48 [17:16], doc/CORE.md
 * §7, "Lines mixed against flicker"): 0 not, 1 three parts of a line to one of the line under it,
 * 2 half and half. The position in the same word stays. 0 with a core that cannot (before version
 * 12) or emulated */
int dev_analog_mix(pnd_dev *d, int strength);
/* a key, mouse button or controller button pressed since *pos (UINT32_MAX: from now) */
int dev_input_pressed(pnd_dev *d, uint32_t *pos);
/* the key events (hps_io's ps2_key: [9] pressed, [8] E0, [7:0] the set 2 code) in the input ring since
 * *pos, at most MAX into KEYS; their number (0.5.54, the overlay's Alt + Print Screen) */
int dev_input_keys(pnd_dev *d, uint32_t *pos, uint32_t *keys, int max);
/* the copy thread to another core, chosen by the driver thread (src/thread.c): its core after, -1 if
 * PND_COPY_CORE sets it or there is none; the thread ids of the game's thread (dev_open's caller)
 * and of the copy thread */
int dev_copy_core(pnd_dev *d, int core);
void dev_thread_ids(pnd_dev *d, int *game, int *copy);
/* waits until the screen has started n refreshes after refresh 'since' (stops after 50 ms
 * without one: no screen to follow); the refresh count it saw last */
uint32_t dev_screen_wait(pnd_dev *d, uint32_t since, unsigned n);

/* everything queued for the copy thread has been stored */
void dev_drain(pnd_dev *d);
/* the copy thread's CPU time in microseconds (0 without it) */
double dev_copy_cpu_us(pnd_dev *d);
/* bytes and items the copy thread stored, the caller's time queuing, the thread's ring waits */
void dev_copy_stats(pnd_dev *d, uint64_t *stored, uint64_t *items, double *put_us, double *ring_wait_us);

/* the nice level of the driver thread and the copy thread (PND_NICE, -10 by default) */
int dev_thread_nice(void);

/* microseconds the caller spent waiting: ring full, fences, the copy thread's queue full */
extern double dev_wait_us;
/* microseconds the caller spent waiting for the screen (vertical sync) */
extern double dev_screen_us;
double dev_now_us(void);

/* called before the program leaves because its core is gone or another program's (_exit, status
 * 75: no exit handler runs): for what lies outside the core and has to be put right all the same.
 * NULL: nothing */
extern void (*dev_on_leave)(void);

/* 1 once the core is gone or another program's and the program has been asked to end (dev.c,
 * core_gone_now): what it still does reaches no core */
int dev_core_gone(void);

#endif
