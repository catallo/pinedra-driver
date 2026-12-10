/* dev.c - The Pinedra core through /dev/mem (dev.h).
 *
 * The stores go through a second mapping of the window, a write-combined one (map_wc): /dev/mem
 * maps the FPGA's half strongly ordered, and a store there stalls its core until the bus has
 * taken it (93 MB/s); write-combined, memcpy reaches 658 MB/s (driver/tools/membw.c). The loads
 * (fences, the core's status, read-backs) stay on the strongly ordered mapping.
 *
 * With the copy thread every store into the FPGA's memory (data, ring words, the tail) goes
 * through one queue in cached memory, executed in order by a thread on core 1 at nice -10
 * (dev_thread_nice): a store to the strongly ordered mapping stalls its core until the bus has
 * taken it, and core 1, which MiSTer's main process keeps busy with a polling loop, is otherwise
 * idle time (driver/tools/corebench.c: 107 MB/s there, main keeps the rest of the core).
 *
 * The thread that opens the device, the one that draws, is pinned to core 0: on core 1 it would
 * share the core with main's loop at the same priority and lose half its time there (Warzone 2100:
 * runnable but waiting for a CPU 24 % of the time, 11.4 -> 13.7 fps pinned). Threads it starts
 * later inherit core 0; SDL's MiSTer audio driver starts its thread on core 1, and the driver
 * thread moves it and SDL's timer thread to the core with more room (thread.c, place_threads). */
#define _GNU_SOURCE
#include "dev.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

const uint8_t pnd_packet_words[8] = { 1, 2, 4, 1, 1, 3, 9, 4 };

double dev_wait_us;
double dev_screen_us;

/* queue items: a header, then the bytes (data) or words (ring), padded to 16 */
enum { Q_PAD, Q_DATA, Q_RING };
typedef struct { uint32_t type, addr, n, pad; } qhdr;
#define QSIZE (256u << 10)      /* small enough to stay in the L2 cache the cores share */
#define QCHUNK (32u << 10)      /* larger writes go as several items */
#define QPUBLISH (64u << 10)

struct pnd_dev {
    int emulate;
    int fd;
    uint8_t *mem;               /* PND_WINDOW, strongly ordered (the loads) */
    uint8_t *wc;                /* PND_WINDOW write-combined (the stores), or mem (map_wc) */
    volatile uint32_t *l2c;     /* the L2 cache controller's registers, with wc */
    int wc_dirty;               /* write-combined stores since the last wc_flush */
    uint32_t epoch;
    uint32_t tail;              /* ring word index */
    uint32_t head;              /* last CMD_HEAD read */
    uint32_t fence;             /* emulation: the last fence passed */
    uint32_t rfence;            /* ... and the reads' one (PND_RFENCE) */
    uint32_t version;           /* the core's (control block 0x14) */
    uint32_t release[3];        /* the core's own version, MAJOR, MINOR, PATCH (0x58, level 15 on) */
    int release_ok;
    unsigned clk_mhz;           /* the core's clock (0x58 [63:48], 0 there: 100 MHz; dev_core_mhz) */
    uint32_t owner;             /* this program's claim at PND_OWNER */
    volatile int lost;          /* the core is gone or another program's: nothing reaches it any more (core_lost) */
    uint32_t lost_fence;        /* ... and the fence reads as the latest one waited for */
    /* the core's count of its screen's refreshes as last read (beat_check) */
    int beat_have;
    uint32_t beat_count;
    uint32_t beat_screen;               /* the display word's bit 16 as last read: HDMI 1, the scanout 0 */
    double beat_changed, beat_read;     /* when it last changed, when it was last read */
    /* the copy thread */
    int threaded;
    pthread_t th;
    pthread_mutex_t mu;
    pthread_cond_t work, space;
    uint8_t *q;
    uint64_t qhead, qtail;      /* bytes taken / handed over, ever (under mu) */
    uint64_t qput, qhead_seen;  /* the producer's: bytes written, qhead as it last saw it */
    int quit;
    double ring_wait_us;        /* the thread's waits for ring space */
    uint64_t stored, items;     /* bytes the thread stored, items it took */
    double put_us;              /* the caller's time in q_put */
    /* the copy thread's core: PND_COPY_CORE, or chosen by the driver thread (dev_copy_core) */
    int copy_auto, copy_core;
    _Atomic int copy_tid, open_tid;
};

static void q_put(pnd_dev *d, uint32_t type, uint32_t addr, const void *src, uint32_t n);
static void q_publish(pnd_dev *d);
static void start_thread(pnd_dev *d);
static void pin_to_core(pthread_t th, int core);

double dev_now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec * 1e-3;
}

static void barrier(void)
{
    __sync_synchronize();
}

/* A wait in which the core has not moved for this long means the core is gone: MiSTer's main
 * program loaded another one (or this one again, which ends the session). */
#define CORE_LOST_US 3e6
/* the heartbeat's stillness that means no core counts there any more (beat_check) */
#define BEAT_US 300e3
/* its status: the daemon (ports/launcher/pinedrad.sh) tells it from a game's failure by it */
#define EXIT_CORE_LOST 75
/* how long the program has to end by itself once its core is gone, ms (PND_LEAVE_MS; 0: none) */
#define LEAVE_MS 3000

/* what the program has to put right outside the core when it loses it (glue.c: the CPU's clock,
 * cpu.c); nothing that touches the core's memory */
void (*dev_on_leave)(void);

static void leave(void)
{
    if (dev_on_leave)
        dev_on_leave();
    _exit(EXIT_CORE_LOST);
}

/* The core is gone, or another program has opened it. Until 0.5.18 the program was ended on the
 * spot (_exit: a teardown would write into the memory of the core that runs now), and an engine
 * that saves its settings only when it is quit lost what the player had changed whenever they left
 * through MiSTer's menu, as one leaves every core (a player's report, 2026-11-16: Quake kept no
 * key bindings; Doom's, Duke Nukem 3D's and Hexen's engines save the same way).
 *
 * Now the core is taken away from the program instead, and the program asked to end by itself:
 *   - both windows of the core's memory become plain memory of the process, in place (mmap over
 *     them): whatever the program still draws, stores or tears down goes nowhere;
 *   - every wait for the core returns at once (ring_wait, dev_fence_wait), the fence reads as
 *     passed, the PND_OWNER check is silent;
 *   - the request is SIGTERM, which SDL turns into its quit event and an engine with a handler of
 *     its own takes as its end. It is sent to the thread that opened the core, the program's own:
 *     an engine that leaves from inside its handler (PrBoom+ calls exit there) would otherwise
 *     run its teardown on whichever thread the kernel picked, the driver's or the one that
 *     watches the time, and wait there for that very thread. A program with no handler would die
 *     of the signal with nothing saved either, so it is ended here as before; so is one that has
 *     not ended after LEAVE_MS (the thread that watches the time takes no signals);
 *   - the status is 75 whichever way it ends (leave_status below, at a regular exit), and the
 *     daemon's note says so too for an end that runs no destructor (note_core_gone, 0.5.23).
 * PND_LEAVE_MS=0 ends the program on the spot as before. */
static _Atomic int core_gone;

static void *leave_watch(void *arg)
{
    usleep((useconds_t)(intptr_t)arg * 1000);
    fprintf(stderr, "pinedra: the program did not end by itself: ended\n");
    _exit(EXIT_CORE_LOST);
    return NULL;
}

/* a regular exit after the core was lost: every exit handler of the program has run (the
 * library's destructors come after them); what it wrote with stdio goes out, then the status */
__attribute__((destructor)) static void leave_status(void)
{
    if (atomic_load(&core_gone)) {
        fflush(NULL);
        _exit(EXIT_CORE_LOST);
    }
}

/* The daemon's note (ports/launcher/pinedrad.sh starts every game with PND_GONE_NOTE=FILE, a file
 * of that start's own): written before the program is asked to end, so that the daemon knows the
 * core went away whatever status the program then ends with. A regular exit ends with 75
 * (leave_status), but an engine that ends from a handler of its own with _exit runs no destructor:
 * Descent 3's ends on SIGTERM with _exit(0), and with its own core loaded again (the same name)
 * the daemon took that for the player's quit and loaded the menu over the new start (2026-11-18).
 * The library cannot reach that _exit (Descent 3 does not link it: SDL opens it). */
static void note_core_gone(const char *what)
{
    const char *f = getenv("PND_GONE_NOTE");
    if (!f || !*f)
        return;
    int fd = open(f, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return;
    char b[200];
    int n = snprintf(b, sizeof b, "%d %s\n", (int)getpid(), what);
    if (n > 0 && write(fd, b, (size_t)n < sizeof b ? (size_t)n : sizeof b - 1) < 0)
        fprintf(stderr, "pinedra: the daemon's note %s not written\n", f);
    close(fd);
}

static void core_gone_now(pnd_dev *d, const char *what)
{
    if (atomic_exchange(&core_gone, 1)) {
        d->lost = 1;                    /* another thread is at it: this one's wait just returns */
        return;
    }
    if (!d->emulate)
        note_core_gone(what);
    const char *e = getenv("PND_LEAVE_MS");
    long ms = e ? atol(e) : LEAVE_MS;
    struct sigaction sa;
    int handled = sigaction(SIGTERM, NULL, &sa) == 0 && sa.sa_handler != SIG_DFL && sa.sa_handler != SIG_IGN;
    if (d->emulate || ms <= 0 || !handled) {
        fprintf(stderr, "pinedra: %s, leaving\n", what);
        leave();
    }
    fprintf(stderr, "pinedra: %s: the program is asked to end (it has %ld ms)\n", what, ms);
    d->lost_fence = *(volatile uint32_t *)(d->mem + (PND_FENCE - PND_WINDOW));
    int flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE;
    if ((d->wc != d->mem && mmap(d->wc, PND_WINDOW_SIZE, PROT_READ | PROT_WRITE, flags, -1, 0) == MAP_FAILED)
        || mmap(d->mem, PND_WINDOW_SIZE, PROT_READ | PROT_WRITE, flags, -1, 0) == MAP_FAILED)
        leave();                        /* still the core's memory: nothing more may be done */
    d->lost = 1;
    if (dev_on_leave)
        dev_on_leave();
    pthread_t t;
    pthread_attr_t at;
    sigset_t all, old;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &old);     /* the new thread's mask: none of the program's signals */
    int made = pthread_create(&t, &at, leave_watch, (void *)(intptr_t)ms) == 0;
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    if (!made)
        _exit(EXIT_CORE_LOST);
    int tid = atomic_load(&d->open_tid);
    if (!tid || syscall(SYS_tgkill, getpid(), tid, SIGTERM) != 0)
        kill(getpid(), SIGTERM);
}

static void core_lost(pnd_dev *d)
{
    core_gone_now(d, "the core stopped answering (another core loaded?)");
}

/* With a heartbeat that still counts (beat_check), the core is there: a frame that takes long (a
 * program's heavy scene, seconds) is no lost core, so the wait gives up after CORE_STALL_US only, a
 * renderer that does not move at all (0.5.25: a program with a 40 MB bin heap was
 * taken for a lost core after 3 s). Without one, CORE_LOST_US as before. */
#define CORE_STALL_US 30e6
static double lost_after(pnd_dev *d, double now)
{
    return d->version >= 4 && d->beat_have && now - d->beat_changed < 2 * BEAT_US ? CORE_STALL_US : CORE_LOST_US;
}

volatile void *dev_ptr(pnd_dev *d, uint32_t addr)
{
    if (addr < PND_WINDOW || addr - PND_WINDOW >= PND_WINDOW_SIZE) {
        fprintf(stderr, "pinedra: address %08x outside the window\n", addr);
        abort();
    }
    return d->mem + (addr - PND_WINDOW);
}

static volatile uint32_t *reg32(pnd_dev *d, uint32_t addr)
{
    return (volatile uint32_t *)dev_ptr(d, addr);
}

/* One program drives the core, the last that opened it: it writes its claim at PND_OWNER. One
 * that finds another's claim leaves (status 75, as when its core went away) while it waits, before
 * it hands packets to the core and before it stores texture data: a program left over when its
 * core was loaded again, or one beside which another opened the same core, would otherwise write
 * into the new one's ring and texture heap. One load of the strongly ordered window each, a few
 * a frame (packets go every SUBMIT_WORDS); vertex data, stored at every draw, is not checked. */
static void owner_check(pnd_dev *d)
{
    if (d->lost)
        return;
    if (*reg32(d, PND_OWNER) != d->owner)
        core_gone_now(d, "another program opened the core");
}

/* The core's heartbeat (0.5.19). A core counts its screen's refreshes at PND_CTRL + 0x2008
 * (version 4 on), whatever it draws; the word is memory, so when MiSTer's main program loads
 * another core nobody writes it any more, and when it loads this core again the count starts
 * at 0. Until now the driver knew a lost core only by CORE_LOST_US, three seconds in which
 * nothing it waited for moved: three seconds in which the program lived on, and its sound with
 * it. The kernel's sound ring is everybody's (ports/runtime, SDL_mraudio.c), so the new core
 * played the old game's sound for as long as it took: after the silence of the core's loading,
 * a second or two of the game just left (measured 2026-11-16: a game
 * left for the menu's core wrote its sound for 2.4 s into the ring the menu's core played).
 *   - the count jumps (BEAT_JUMP refreshes and more between two readings less than a second
 *     apart: no screen counts that fast): this core was loaded again;
 *   - in a wait: the count has stood still for BEAT_US and so has what is waited for: no core
 *     counts there any more.
 * Measured on the device (the own framework, core 0.12.0): through changes of the HDMI mode the
 * count never stood for 45 ms; the same core loaded again: still for 0.34 s, then 786 -> 1;
 * the menu's core loaded: still from then on.
 *   - the word names the screen it counts (bit 16: HDMI 1, the scanout 0), and cores before 1.4.0
 *     count the two apart: when the OSD's "VSync follows" changes (or HDMI's blanks stop), the
 *     count jumps from one screen's to the other's. A change of the bit starts the count anew
 *     instead (0.5.48; until then such a jump ended the program as a core loaded again, and its
 *     frames stopped at once when "VSync follows" was set to Analog in a game). One thread at a time (whoever comes second skips
 * its turn): a reading compared with another thread's later one would look like a jump. */
#define BEAT_JUMP 1000
/* a count under this, a core's first second: the start of a core loaded again on either screen */
#define BEAT_FRESH 64
static atomic_flag beat_busy = ATOMIC_FLAG_INIT;

/* now: dev_now_us(); moved: when what the caller waits for last moved, < 0 when it waits for
 * nothing (only the jump is looked for then) */
static void beat_check(pnd_dev *d, double now, double moved)
{
    if (d->emulate || d->lost || d->version < 4 || atomic_flag_test_and_set(&beat_busy))
        return;
    const char *gone = NULL;
    uint32_t w = reg32(d, PND_CTRL + 0x2008)[0], c = w & 0xFFFF, screen = w >> 16 & 1;
    double since = now - d->beat_read;
    d->beat_read = now;
    if (!d->beat_have)
        d->beat_have = 1, d->beat_count = c, d->beat_changed = now, d->beat_screen = screen;
    else if (screen != d->beat_screen) {
        /* A core loaded again counts from 0 again, and its first refresh can come on the other
         * screen: the core of 1.4.0, read every 5 ms while Quit to Pinedra Collection loaded it
         * again (2026-11-26), stood still at 2353 on HDMI for 0.33 s, then read 1 on the scanout
         * and 2 on HDMI 13 ms later. A wait reads it every 20 to 100 us and saw both changes of the
         * bit, each of which started the count anew, so the reload went unseen and the game played
         * on the new core, sound and all, until the daemon stopped it 5 s later (Duke Nukem 3D's
         * sound stopped for a moment, came back, then stopped, 0.5.53). A count that
         * starts that low after one far higher is a new start: whichever screen counts, a core
         * that has run for a second reads higher (the next pass round 65536 aside, 18 minutes on) */
        uint32_t step = (c - d->beat_count) & 0xFFFF;
        if (c < BEAT_FRESH && step >= BEAT_JUMP && since < 1e6)
            gone = "the core was loaded again";
        d->beat_count = c, d->beat_changed = now, d->beat_screen = screen;
    } else if (c != d->beat_count) {
        uint32_t step = (c - d->beat_count) & 0xFFFF;
        d->beat_count = c, d->beat_changed = now;
        if (step >= BEAT_JUMP && since < 1e6)
            gone = "the core was loaded again";
    } else if (moved >= 0 && now - d->beat_changed > BEAT_US && now - moved > BEAT_US)
        gone = "the core's screen stopped counting (another core loaded?)";
    atomic_flag_clear(&beat_busy);
    if (gone)
        core_gone_now(d, gone);
}

/* the core is gone or another program's, and this program is on its way out (pnd_gl_core_gone:
 * the runtime's sound driver writes nothing from then on) */
int dev_core_gone(void)
{
    return atomic_load(&core_gone);
}

/* where a store to addr goes: the write-combined mapping where there is one */
static void *store_ptr(pnd_dev *d, uint32_t addr)
{
    return d->wc + ((uint8_t *)dev_ptr(d, addr) - d->mem);
}

/* n bytes of the window from addr, as they are in the FPGA's memory (a framebuffer the core
 * wrote, a texture's image): through the write-combined mapping where there is one. That mapping
 * is ordinary memory without a cache to the CPU, which reads it in whole bursts (memcpy's 16
 * bytes and more at a time); the strongly ordered one takes every load as one access of its own,
 * 0.24 microseconds each: 640 x 480 pixels, a word at a time, took 73 ms. */
void dev_read(pnd_dev *d, uint32_t addr, void *dst, size_t n)
{
    if (!n)
        return;
    (void)dev_ptr(d, addr + (uint32_t)n - 1);          /* inside the window to its end */
    if (d->emulate || d->wc != d->mem) {
        memcpy(dst, store_ptr(d, addr), n);
        return;
    }
    volatile const uint8_t *s = (volatile const uint8_t *)dev_ptr(d, addr);
    uint8_t *o = dst;
    size_t i = 0;
    for (; i < n && ((uintptr_t)(s + i) & 7); i++)
        o[i] = s[i];
    for (; i + 8 <= n; i += 8) {
        uint64_t w = *(volatile const uint64_t *)(s + i);
        memcpy(o + i, &w, 8);
    }
    for (; i < n; i++)
        o[i] = s[i];
}

/* The write-combined stores so far in the FPGA's memory. A dsb is not enough: the L2 cache
 * controller (L2C-310) answers buffered stores early, and they may still wait in its store buffer
 * where the core does not see them; a store to its Cache Sync register drains it (the kernel's
 * wmb() does the same, outer_sync). */
static void wc_flush(pnd_dev *d)
{
    if (!d->wc_dirty)
        return;
#ifdef __arm__
    __asm__ volatile("dsb st" ::: "memory");
#endif
    d->l2c[0x730 / 4] = 0;
    barrier();
    d->wc_dirty = 0;
}

static void store_data(pnd_dev *d, uint32_t addr, const void *src, size_t n)
{
    if (!d->emulate && addr >= PND_BIN)    /* the texture heap: from 0x3400_0000 on level 14 (pnd_tex_start) */
        owner_check(d);
    if (d->emulate || d->wc != d->mem) {
        memcpy(store_ptr(d, addr), src, n);
        d->wc_dirty = 1;
        return;
    }
    /* one 64-bit store per word: the fastest form on the strongly ordered mapping */
    volatile uint64_t *dst = (volatile uint64_t *)dev_ptr(d, addr);
    const uint64_t *s = src;
    for (size_t i = 0; i < n / 8; i++)
        dst[i] = s[i];
}

void dev_zero(pnd_dev *d, uint32_t addr, size_t n)
{
    if (!d->emulate)
        owner_check(d);
    if (d->emulate || d->wc != d->mem) {
        memset(store_ptr(d, addr), 0, n);
        d->wc_dirty = 1;
        if (!d->emulate)
            wc_flush(d);
        return;
    }
    volatile uint64_t *dst = (volatile uint64_t *)dev_ptr(d, addr);
    for (size_t i = 0; i < n / 8; i++)
        dst[i] = 0;
}

int dev_emulated(const pnd_dev *d)
{
    return d->emulate;
}

uint32_t dev_core_version(const pnd_dev *d)
{
    return d->emulate ? 0xFFFFu : d->version;
}

/* the CRT visible area a program's OSD chose (core 1.5.0, identity level 19: the Video page's option
 * bits 24:20 at the control block's 0x2010, 100 % less their value, doc/CORE.md §7): the percent, 80
 * to 99, or 0 for the whole screen, an older core, emulation or a value past 80 % */
int dev_osd_area(pnd_dev *d)
{
    if (d->emulate || d->version < 19)
        return 0;
    uint32_t v = reg32(d, PND_CTRL + 0x2010)[0] >> 20 & 31;
    return v >= 1 && v <= 20 ? 100 - (int)v : 0;
}

/* the core's own version (doc/CORE.md §6, 0x58: written after its reset with the identity, from
 * level 15; core 1.1.0): 1 and MAJOR, MINOR, PATCH in v; 0 for an older core or emulation (the
 * word holds what an earlier core left in memory then: only the level tells) */
int dev_core_release(const pnd_dev *d, unsigned v[3])
{
    if (d->emulate || !d->release_ok)
        return 0;
    v[0] = d->release[0], v[1] = d->release[1], v[2] = d->release[2];
    return 1;
}

/* the core's clock in MHz: 125 in the 125 MHz core (0x58 [63:48], written with the version from level 15),
 * else 100. Its clock counts (the status word's cycles, CTRL + 0x50's limit) are of this clock */
unsigned dev_core_mhz(const pnd_dev *d)
{
    return d->clk_mhz ? d->clk_mhz : 100;
}

/* Start a ring session (doc/CORE.md §6): bases, then epoch and tail in one store. */
static void bin_choose(uint32_t level);
static void bin_window(long mb);
static int phys_mapped_by_other(uint32_t lo, uint32_t hi, char *who, size_t n);
static uint32_t bin_base_v, bin_size_v;
static int bin_fallback;                /* the heap stayed in the window: another program maps the memory below */

static int start_session(pnd_dev *d)
{
    volatile uint32_t *c = reg32(d, PND_CTRL);
    if (c[0x10 / 4] != 0x52444E50) {
        fprintf(stderr, "pinedra: no Pinedra core (identity %08x)\n", c[0x10 / 4]);
        return -1;
    }
    /* the claim first; a program that drove the core so far sees it at its next submit (a few a
     * frame) or in its wait, and leaves before this session starts */
    d->owner = (((uint32_t)getpid() << 12) ^ (uint32_t)dev_now_us()) | 1;
    *reg32(d, PND_OWNER) = d->owner;
    barrier();
    usleep(20000);
    *reg32(d, PND_FENCE) = 0;
    *reg32(d, PND_RFENCE) = 0;
    /* the bin heap by the core's identity level: a core writes it at its reset, long before a
     * program starts; the level the session then confirms must be on the same side of 14 */
    uint32_t level = c[0x14 / 4];
    bin_choose(level);
    /* below the window only where no other program maps that memory (phys_mapped_by_other) */
    char who[96];
    if (bin_base_v < PND_WINDOW && phys_mapped_by_other(bin_base_v, bin_base_v + bin_size_v, who, sizeof who)) {
        uint32_t want = bin_size_v;
        bin_window(32);
        bin_fallback = 1;
        fprintf(stderr, "pinedra: %s maps memory where the bin heap would lie (%u MB at 0x%08x): it stays in "
                "the window, %u MB (frames of more triangles lose what does not fit)\n", who, want >> 20,
                PND_BIN_LOW_END - want, bin_size_v >> 20);
    }
    c[0x20 / 4] = PND_RING;
    c[0x24 / 4] = PND_RING_WORDS;
    c[0x28 / 4] = pnd_bin_base();
    c[0x2C / 4] = pnd_bin_size();
    uint32_t old = c[0x30 / 4];
    d->epoch = (((old >> 20) & 0xFFF) % 0xFFF) + 1;
    d->tail = 0;
    d->head = 0;
    barrier();
    c[0x30 / 4] = d->epoch << 20;
    double t0 = dev_now_us();
    while (c[0x3C / 4] != d->epoch) {
        if (dev_now_us() - t0 > 1e6) {
            fprintf(stderr, "pinedra: the core did not take epoch %u\n", d->epoch);
            return -1;
        }
        usleep(100);
    }
    d->version = c[0x14 / 4];
    if ((d->version >= 14) != (level >= 14)) {
        fprintf(stderr, "pinedra: the core's identity level went from %u to %u while the session started\n",
                level, d->version);
        return -1;
    }
    d->release_ok = d->version >= 15;
    if (d->release_ok) {
        uint32_t lo = c[0x58 / 4], hi = c[0x5C / 4];
        d->release[0] = hi & 0xFFFF, d->release[1] = lo >> 16, d->release[2] = lo & 0xFFFF;
        /* the 125 MHz core says its clock in the top half (doc/CORE.md §6); every other core leaves 0 */
        unsigned mhz = hi >> 16;
        d->clk_mhz = mhz >= 50 && mhz <= 400 ? mhz : 100;
    }
    if (getenv("PND_STATS")) {
        char rv[56] = "";
        if (d->release_ok)
            snprintf(rv, sizeof rv, ", core %u.%u.%u at %u MHz", d->release[0], d->release[1], d->release[2],
                     dev_core_mhz(d));
        fprintf(stderr, "pinedra: bin heap %u MB at 0x%08x (identity level %u%s)\n", pnd_bin_size() >> 20,
                pnd_bin_base(), d->version, rv);
    }
    return 0;
}

/* The window write-combined, through MiSTer's framebuffer device (MiSTer_fb, the Linux console's
 * frame buffer at 0x2200_1000): fbdev maps its memory write-combined. Its mapping reaches from
 * there as far as its mode's stride times height, which MiSTer_fb does not hold to its 8 MB: for
 * the mmap the mode is one line that reaches to the window's end, then the mode goes back (the
 * mapping stays). Meanwhile the console is in graphics mode: fbcon would draw that line's rows
 * beyond its memory. The core's memory is not the console's, so fbcon's drawing does not reach
 * it. NULL where it fails, or PND_WC=0; the stores then go through the strongly ordered mapping. */
#define FB_MODE "/sys/module/MiSTer_fb/parameters/mode"

static int read_text(const char *path, char *buf, size_t n)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    size_t k = fread(buf, 1, n - 1, f);
    fclose(f);
    buf[k] = 0;
    return 0;
}

static int write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return -1;
    int bad = fputs(text, f) < 0;
    return fclose(f) || bad ? -1 : 0;
}

static uint8_t *map_wc(void)
{
    const char *e = getenv("PND_WC");
    if (e && !atoi(e))
        return NULL;
    int fb = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fb < 0)
        return NULL;
    uint8_t *m = MAP_FAILED;
    struct fb_fix_screeninfo fix;
    if (ioctl(fb, FBIOGET_FSCREENINFO, &fix) || fix.smem_start > PND_WINDOW || (fix.smem_start & 4095)) {
        close(fb);
        return NULL;
    }
    uint32_t start = (uint32_t)fix.smem_start, need = PND_WINDOW + PND_WINDOW_SIZE - start;
    if (fix.smem_len < need) {
        char old[96], ours[96], now[96];
        long kd = KD_TEXT;
        int tty = open("/dev/tty0", O_RDWR | O_CLOEXEC);
        if (tty < 0 || ioctl(tty, KDGETMODE, &kd) || (kd != KD_GRAPHICS && ioctl(tty, KDSETMODE, KD_GRAPHICS)) ||
            read_text(FB_MODE, old, sizeof old)) {
            if (tty >= 0)
                close(tty);
            close(fb);
            return NULL;
        }
        snprintf(ours, sizeof ours, "8888 1 640 1 %u", need);
        if (!write_text(FB_MODE, ours) && !ioctl(fb, FBIOGET_FSCREENINFO, &fix) && fix.smem_len >= need)
            m = mmap(0, PND_WINDOW_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fb, PND_WINDOW - start);
        /* back, unless MiSTer's main has set a mode meanwhile */
        if (!read_text(FB_MODE, now, sizeof now) && !strncmp(now, ours, strlen(ours)))
            write_text(FB_MODE, old);
        if (kd != KD_GRAPHICS)
            ioctl(tty, KDSETMODE, KD_TEXT);
        close(tty);
    } else
        m = mmap(0, PND_WINDOW_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fb, PND_WINDOW - start);
    close(fb);
    return m == MAP_FAILED ? NULL : m;
}

pnd_dev *dev_open(int emulate, int copy_thread)
{
    pnd_dev *d = calloc(1, sizeof *d);
    d->emulate = emulate;
    if (emulate) {
        d->mem = calloc(1, PND_WINDOW_SIZE);
        if (!d->mem) {
            fprintf(stderr, "pinedra: no memory for the emulated window\n");
            exit(1);
        }
        d->wc = d->mem;
        return d;
    }
    d->fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
    if (d->fd < 0) {
        perror("pinedra: /dev/mem");
        exit(1);
    }
    d->mem = mmap(0, PND_WINDOW_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, d->fd, PND_WINDOW);
    if (d->mem == MAP_FAILED) {
        perror("pinedra: mmap");
        exit(1);
    }
    /* the L2C-310's registers (the Cyclone V's HPS), for wc_flush */
    d->wc = d->mem;
    uint8_t *wc = map_wc();
    if (wc) {
        void *l2c = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, d->fd, 0xFFFEF000);
        if (l2c != MAP_FAILED && ((volatile uint32_t *)l2c)[0] >> 24 == 0x41)    /* ARM's */
            d->wc = wc, d->l2c = l2c;
        else {
            if (l2c != MAP_FAILED)
                munmap(l2c, 4096);
            munmap(wc, PND_WINDOW_SIZE);
        }
    }
    if (getenv("PND_WC"))
        fprintf(stderr, "pinedra: stores %s\n", d->wc != d->mem ? "write-combined" : "strongly ordered");
    if (start_session(d))
        exit(1);
    pin_to_core(pthread_self(), 0);
    d->open_tid = (int)syscall(SYS_gettid);
    if (copy_thread == 1 || (copy_thread == 2 && d->wc == d->mem))
        start_thread(d);
    return d;
}

void dev_close(pnd_dev *d)
{
    if (d->threaded) {
        q_publish(d);
        pthread_mutex_lock(&d->mu);
        d->quit = 1;
        pthread_cond_signal(&d->work);
        pthread_mutex_unlock(&d->mu);
        pthread_join(d->th, NULL);
        free(d->q);
    }
    if (d->emulate)
        free(d->mem);
    else {
        if (d->wc != d->mem) {
            munmap(d->wc, PND_WINDOW_SIZE);
            munmap((void *)d->l2c, 4096);
        }
        munmap(d->mem, PND_WINDOW_SIZE);
        close(d->fd);
    }
    free(d);
}


uint8_t *dev_direct(pnd_dev *d, uint32_t addr)
{
    if (d->threaded || (!d->emulate && d->wc == d->mem))
        return NULL;
    return store_ptr(d, addr);
}

void dev_direct_done(pnd_dev *d)
{
    d->wc_dirty = 1;
}

/* the same from another thread than the driver's (the application's: gl_tex.c, the staged rows):
 * the write-combining buffers are that CPU's, so it drains them itself, as wc_flush does */
void dev_direct_sync(pnd_dev *d)
{
#ifdef __arm__
    __asm__ volatile("dsb st" ::: "memory");
#endif
    d->l2c[0x730 / 4] = 0;
    barrier();
}

void dev_write(pnd_dev *d, uint32_t addr, const void *src, size_t n)
{
    if (!d->threaded) {
        store_data(d, addr, src, n);
        return;
    }
    const uint8_t *s = src;
    for (size_t o = 0; o < n; o += QCHUNK) {
        uint32_t k = n - o < QCHUNK ? (uint32_t)(n - o) : QCHUNK;
        q_put(d, Q_DATA, addr + (uint32_t)o, s + o, k);
    }
}

static uint32_t ring_free(pnd_dev *d)
{
    return (d->head - d->tail - 1) & (PND_RING_WORDS - 1);
}

/* wait until n words are free; the core reports CMD_HEAD when it has caught up */
static void ring_wait(pnd_dev *d, uint32_t n)
{
    if (d->emulate || d->lost) {
        d->head = d->tail;
        return;
    }
    volatile uint32_t *c = reg32(d, PND_CTRL);
    if (ring_free(d) >= n)
        return;
    double t0 = dev_now_us(), moved = t0;
    for (;;) {
        if (d->lost) {                  /* the ring is plain memory now: all of it is free */
            d->head = d->tail;
            return;
        }
        uint32_t head = c[0x38 / 4] & (PND_RING_WORDS - 1);
        if (head != d->head)
            d->head = head, moved = dev_now_us();
        if (ring_free(d) >= n)
            break;
        double now = dev_now_us();
        if (now - moved > lost_after(d, now))
            core_lost(d);
        beat_check(d, now, moved);
        owner_check(d);
        usleep(50);
    }
    if (d->threaded)
        d->ring_wait_us += dev_now_us() - t0;
    else
        dev_wait_us += dev_now_us() - t0;
}

static void ring_put(pnd_dev *d, const uint32_t *w, uint32_t n)
{
    if (d->wc != d->mem) {
        memcpy((uint32_t *)store_ptr(d, PND_RING) + d->tail, w, n * 4);
        d->wc_dirty = 1;
    } else {
        volatile uint32_t *r = reg32(d, PND_RING);
        for (uint32_t i = 0; i < n; i++)
            r[d->tail + i] = w[i];
    }
    d->tail = (d->tail + n) & (PND_RING_WORDS - 1);
}

static void submit_words(pnd_dev *d, const uint32_t *words, unsigned n)
{
    unsigned i = 0;
    if (!d->emulate) {
        owner_check(d);
        beat_check(d, dev_now_us(), -1);
    }
    while (i < n) {
        /* as many whole packets as fit before the end of the ring */
        unsigned j = i;
        uint32_t room = PND_RING_WORDS - d->tail;
        while (j < n) {
            unsigned len = pnd_packet_words[(words[j] >> 24) & 7];
            if (j - i + len > room || j - i + len > PND_RING_WORDS / 4)
                break;
            j += len;
        }
        if (j == i) {
            /* the next packet does not fit before the end: NOPs to the end (SPEC §7.1) */
            static const uint32_t nop[16];
            ring_wait(d, room);
            while (room) {
                uint32_t k = room < 16 ? room : 16;
                ring_put(d, nop, k);
                room -= k;
            }
            continue;
        }
        ring_wait(d, j - i);
        ring_put(d, words + i, j - i);
        i = j;
    }
    if (!d->emulate) {
        wc_flush(d);
        barrier();
        reg32(d, PND_CTRL)[0x30 / 4] = (d->epoch << 20) | d->tail;
    }
}

void dev_submit(pnd_dev *d, const uint32_t *words, unsigned n)
{
    if (!d->threaded) {
        submit_words(d, words, n);
        return;
    }
    /* whole packets per item */
    unsigned i = 0;
    while (i < n) {
        unsigned j = i;
        while (j < n && (j - i) * 4 < QCHUNK - 64)
            j += pnd_packet_words[(words[j] >> 24) & 7];
        if (j > n)
            j = n;
        q_put(d, Q_RING, 0, words + i, (j - i) * 4);
        i = j;
    }
    q_publish(d);
}

/* ---------------------------------------------------------- copy thread */

/* The producer writes items at qput, its own until it hands them over (qtail): at packets, at
 * QPUBLISH bytes and before it waits for room. Each hand-over may wake the thread, which on
 * core 1 costs a switch with MiSTer's main process, so they come in bunches. */
static void q_publish(pnd_dev *d)
{
    if (d->qput == d->qtail)
        return;
    pthread_mutex_lock(&d->mu);
    d->qtail = d->qput;
    pthread_cond_signal(&d->work);
    pthread_mutex_unlock(&d->mu);
}

static void q_put(pnd_dev *d, uint32_t type, uint32_t addr, const void *src, uint32_t n)
{
    double tp = dev_now_us();
    uint32_t need = (uint32_t)sizeof(qhdr) + ((n + 15) & ~15u);
    uint32_t pos = (uint32_t)(d->qput % QSIZE);
    uint32_t pad = pos + need > QSIZE ? QSIZE - pos : 0;
    if (QSIZE - (d->qput - d->qhead_seen) < pad + need) {
        q_publish(d);
        pthread_mutex_lock(&d->mu);
        if (QSIZE - (d->qput - d->qhead) < pad + need) {
            double t0 = dev_now_us();
            while (QSIZE - (d->qput - d->qhead) < pad + need)
                pthread_cond_wait(&d->space, &d->mu);
            dev_wait_us += dev_now_us() - t0;
        }
        d->qhead_seen = d->qhead;
        pthread_mutex_unlock(&d->mu);
    }
    if (pad) {
        qhdr *h = (qhdr *)(d->q + pos);
        h->type = Q_PAD, h->n = pad;
        pos = 0;
    }
    qhdr *h = (qhdr *)(d->q + pos);
    h->type = type, h->addr = addr, h->n = n;
    memcpy(h + 1, src, n);
    d->qput += pad + need;
    if (d->qput - d->qtail >= QPUBLISH)
        q_publish(d);
    d->put_us += dev_now_us() - tp;
}

/* the nice level of the driver's threads on core 1, the driver thread and the copy thread:
 * PND_NICE, -10 by default. MiSTer's main process, at 0 there, reads the input devices and passes
 * them to the core: at -20 a game that keeps core 1 busy left it 2 % of the core (Quake II at
 * 640 x 480 without vertical sync), and the input came late; at -10 it gets about 9 %. */
int dev_thread_nice(void)
{
    const char *e = getenv("PND_NICE");
    return e ? atoi(e) : -10;
}

static void *copy_thread(void *arg)
{
    pnd_dev *d = arg;
    d->copy_tid = (int)syscall(SYS_gettid);
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), dev_thread_nice());
    for (;;) {
        pthread_mutex_lock(&d->mu);
        while (d->qhead == d->qtail && !d->quit)
            pthread_cond_wait(&d->work, &d->mu);
        if (d->qhead == d->qtail) {
            pthread_mutex_unlock(&d->mu);
            return NULL;
        }
        uint64_t at = d->qhead, end = d->qtail, released = at;
        pthread_mutex_unlock(&d->mu);
        while (at != end) {
            const qhdr *h = (const qhdr *)(d->q + at % QSIZE);
            uint32_t size = h->type == Q_PAD ? h->n : (uint32_t)sizeof(qhdr) + ((h->n + 15) & ~15u);
            if (h->type == Q_DATA)
                store_data(d, h->addr, h + 1, h->n);
            else if (h->type == Q_RING)
                submit_words(d, (const uint32_t *)(h + 1), h->n / 4);
            if (h->type != Q_PAD)
                d->stored += h->n, d->items++;
            at += size;
            if (at == end && !d->emulate)
                wc_flush(d);            /* dev_drain's caller reads what was stored */
            if (at - released >= QPUBLISH || at == end) {
                pthread_mutex_lock(&d->mu);
                d->qhead = released = at;
                pthread_cond_signal(&d->space);
                pthread_mutex_unlock(&d->mu);
            }
        }
    }
}

static void start_thread(pnd_dev *d)
{
    d->q = aligned_alloc(64, QSIZE);
    pthread_mutex_init(&d->mu, NULL);
    pthread_cond_init(&d->work, NULL);
    pthread_cond_init(&d->space, NULL);
    d->threaded = 1;
    pthread_create(&d->th, NULL, copy_thread, d);
    const char *c = getenv("PND_COPY_CORE");
    d->copy_auto = !c;
    d->copy_core = c ? atoi(c) : 1;
    pin_to_core(d->th, d->copy_core);
}

/* the copy thread to another core (the driver thread's choice, thread.c); -1 where it is set by
 * PND_COPY_CORE or there is no copy thread */
int dev_copy_core(pnd_dev *d, int core)
{
    if (!d->threaded || !d->copy_auto)
        return -1;
    if (core >= 0 && core != d->copy_core) {
        d->copy_core = core;
        pin_to_core(d->th, core);
    }
    return d->copy_core;
}

void dev_thread_ids(pnd_dev *d, int *game, int *copy)
{
    *game = d->open_tid, *copy = d->threaded ? d->copy_tid : 0;
}

/* core -1: not pinned, the kernel puts the thread where there is room */
static void pin_to_core(pthread_t th, int core)
{
    if (core < 0)
        return;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(core, &set);
    pthread_setaffinity_np(th, sizeof set, &set);
}

/* everything queued has reached the FPGA's memory */
void dev_drain(pnd_dev *d)
{
    if (!d->threaded) {
        if (!d->emulate)
            wc_flush(d);
        return;
    }
    q_publish(d);
    pthread_mutex_lock(&d->mu);
    while (d->qhead != d->qtail)
        pthread_cond_wait(&d->space, &d->mu);
    pthread_mutex_unlock(&d->mu);
}

void dev_copy_stats(pnd_dev *d, uint64_t *stored, uint64_t *items, double *put_us, double *ring_wait_us)
{
    *stored = d->stored, *items = d->items, *put_us = d->put_us, *ring_wait_us = d->ring_wait_us;
}

double dev_copy_cpu_us(pnd_dev *d)
{
    if (!d->threaded)
        return 0.0;
    clockid_t c;
    struct timespec t;
    if (pthread_getcpuclockid(d->th, &c) || clock_gettime(c, &t))
        return 0.0;
    return t.tv_sec * 1e6 + t.tv_nsec * 1e-3;
}

/* the frames' fence (PND_FENCE), or the reads' (PND_RFENCE: a read of the frame being drawn waits
 * for the part drawn so far, SPEC D41) */
static uint32_t word_read(pnd_dev *d, int reads)
{
    if (d->emulate)
        return reads ? d->rfence : d->fence;
    if (d->lost)
        return reads ? d->rfence : d->lost_fence;
    return *reg32(d, reads ? PND_RFENCE : PND_FENCE);
}

static void word_wait(pnd_dev *d, int reads, uint32_t value)
{
    if ((int32_t)(word_read(d, reads) - value) >= 0)
        return;
    double t0 = dev_now_us(), moved = t0;
    uint32_t last = word_read(d, reads);
    while ((int32_t)(word_read(d, reads) - value) < 0) {
        if (d->lost) {                  /* no core to pass it: it counts as passed */
            if (reads)
                d->rfence = value;
            else
                d->lost_fence = value;
            return;
        }
        if (d->emulate) {
            fprintf(stderr, "pinedra: emulated fence %u never passes\n", value);
            abort();
        }
        uint32_t f = word_read(d, reads);
        double now = dev_now_us();
        if (f != last)
            last = f, moved = now;
        else if (now - moved > lost_after(d, now))
            core_lost(d);
        beat_check(d, now, moved);
        owner_check(d);
        /* every 20 us at first; once the wait has lasted 2 ms (the core is the limit: Cave Story at
         * 1280 x 720 waited 26 ms a frame here, and 20-us sleeps cost the driver's thread 7.8 ms of
         * CPU a frame, on the core it shares with sound and MiSTer's main), every 100 us */
        usleep(now - t0 < 2000 ? 20 : 100);
    }
    dev_wait_us += dev_now_us() - t0;
}

uint32_t dev_fence_read(pnd_dev *d)
{
    return word_read(d, 0);
}

void dev_fence_wait(pnd_dev *d, uint32_t value)
{
    word_wait(d, 0, value);
}

void dev_rfence_wait(pnd_dev *d, uint32_t value)
{
    word_wait(d, 1, value);
}

void dev_rfence_emulate(pnd_dev *d, uint32_t value)
{
    d->rfence = value;
}

void dev_fence_emulate(pnd_dev *d, uint32_t value)
{
    d->fence = value;
}

int dev_display(pnd_dev *d, uint32_t *refresh)
{
    if (d->emulate || d->version < 4)
        return 0;
    *refresh = reg32(d, PND_CTRL + 0x2008)[0] & 0xFFFF;
    return 1;
}

void dev_in_order(pnd_dev *d, int on)
{
    if (d->emulate || d->version < 6)
        return;
    reg32(d, PND_CTRL)[0x34 / 4] = on ? 1u : 0u;
    barrier();
}

int dev_frame_wait_ok(pnd_dev *d)
{
    if (d->emulate || d->version < 11)
        return 0;
    return (reg32(d, PND_CTRL + 0x2008)[0] >> 16 & 3) == 3;
}

/* The bin heap (doc/CORE.md §5, §6). A half holds a frame's records (4 to 6 lines of 64 bytes a
 * triangle) and its tiles' lists; a frame with more loses what does not fit (dev_bin_overflow).
 *
 * Identity level 14 on (core 1.0.1, 0.5.26): the binner places records by 22-bit line offsets
 * from a half's end down, so a half may have 256 MB, and the heap lies below the window, in the
 * 192 MB from 0x2400_0000 that nothing else uses (Linux ends at 511 MB, mem=511M on MiSTer's
 * kernel line; main maps its framebuffers at 0x2200_0000, 24.9 MB; no other program maps it, and
 * the driver needs no mapping of it: only the core writes and reads it). PND_BIN_MB, 16 to 192,
 * 128 by default (two halves of 64 MB: about 170,000 triangles of two textures a frame, 250,000
 * untextured), ending at 0x3000_0000. Jedi Academy's yavin1 overflowed the 8 MB half of the old
 * default. The texture heap stays where it was (pnd_tex_start).
 *
 * Before level 14 (0.5.25): 16 (the default) to 32 MB at 0x3400_0000: the binner addressed a
 * half's records and chunks by 18-bit line offsets (16 MB), and with halves beyond that the core
 * hung on the first heavy frame (40 and 48 tried); the texture heap behind it (168 MB with 16, 152
 * with 32). */
/* Another program's mapping of the physical memory [lo, hi) (0.5.26): a /dev/mem map's offset is
 * its physical address, a MiSTer_fb one's (/dev/fb0) an offset from that device's memory. Its name
 * and pid into who; 0 when there is none. Below the window lies memory that MiSTer gives cores no
 * claim to (they get 0x3000_0000 up), and that no program maps today (main maps its three
 * framebuffers at 0x2200_0000, 24.9 MB): a main that maps more, or another program, is seen here,
 * and the bin heap then stays in the window. A program that maps such memory only for a moment
 * is not. */
static int phys_mapped_by_other(uint32_t lo, uint32_t hi, char *who, size_t n)
{
    uint64_t fb_start = 0;
    int fb = open("/dev/fb0", O_RDONLY | O_CLOEXEC);
    if (fb >= 0) {
        struct fb_fix_screeninfo fix;
        if (!ioctl(fb, FBIOGET_FSCREENINFO, &fix))
            fb_start = fix.smem_start;
        close(fb);
    }
    DIR *dir = opendir("/proc");
    if (!dir)
        return 0;
    int found = 0;
    long self = (long)getpid();
    for (struct dirent *e; !found && (e = readdir(dir));) {
        char *end, path[64], line[512];
        long pid = strtol(e->d_name, &end, 10);
        if (*end || pid <= 0 || pid == self)
            continue;
        snprintf(path, sizeof path, "/proc/%ld/maps", pid);
        FILE *f = fopen(path, "r");
        if (!f)
            continue;
        while (fgets(line, sizeof line, f)) {
            unsigned long a, b, off, ino;
            char perms[8], dev[16], name[256] = "";
            if (sscanf(line, "%lx-%lx %7s %lx %15s %lu %255s", &a, &b, perms, &off, dev, &ino, name) < 7)
                continue;
            uint64_t p;
            if (!strcmp(name, "/dev/mem"))
                p = off;
            else if (!strcmp(name, "/dev/fb0") && fb_start)
                p = fb_start + off;
            else
                continue;
            if (p < hi && p + (b - a) > lo) {
                char comm[32] = "?";
                snprintf(path, sizeof path, "/proc/%ld/comm", pid);
                FILE *c = fopen(path, "r");
                if (c) {
                    if (fgets(comm, sizeof comm, c))
                        comm[strcspn(comm, "\n")] = 0;
                    fclose(c);
                }
                snprintf(who, n, "%s (pid %ld)", comm, pid);
                found = 1;
                break;
            }
        }
        fclose(f);
    }
    closedir(dir);
    return found;
}

static void bin_choose(uint32_t level)
{
    const char *e = getenv("PND_BIN_MB");
    if (level < 14) {
        bin_window(e ? atol(e) : 16);
        return;
    }
    long mb = e ? atol(e) : 128, top = (long)(PND_BIN_LOW_MAX >> 20);
    mb = mb < 16 ? 16 : mb > top ? top : mb;
    bin_size_v = (uint32_t)mb << 20;
    bin_base_v = PND_BIN_LOW_END - bin_size_v;
}

/* the bin heap in the window at 0x3400_0000, 16 to 32 MB (PND_BIN_MB asks for less), the texture
 * heap behind it: cores before level 14, emulation, and a level 14 core whose memory below the window
 * another program maps (then 32 unless PND_BIN_MB asks for less) */
static void bin_window(long mb)
{
    const char *e = getenv("PND_BIN_MB");
    if (e && atol(e) < mb)
        mb = atol(e);
    mb = mb < 16 ? 16 : mb > 32 ? 32 : mb;
    bin_size_v = (uint32_t)mb << 20;
    bin_base_v = PND_BIN;
}

int pnd_bin_fallback(void)
{
    return bin_fallback;
}

uint32_t pnd_bin_size(void)
{
    if (!bin_size_v)
        bin_choose(0);
    return bin_size_v;
}

uint32_t pnd_bin_base(void)
{
    if (!bin_size_v)
        bin_choose(0);
    return bin_base_v;
}

/* the texture heap's start: behind a bin heap in the window; with the bin heap below the window
 * (level 14) at 0x3400_0000, the window's 16 MB the bin heap had taken (184 MB to framebuffer 3) */
uint32_t pnd_tex_start(void)
{
    return pnd_bin_base() == PND_BIN ? PND_BIN + pnd_bin_size() : PND_BIN;
}

int dev_bin_overflow(pnd_dev *d)
{
    if (d->emulate)
        return 0;
    return reg32(d, PND_CTRL + 0x1C)[0] & 1;
}

unsigned dev_display_flags(pnd_dev *d)
{
    if (d->emulate || d->version < 4)
        return 0;
    return reg32(d, PND_CTRL + 0x2008)[0] >> 16 & 7;
}

void dev_frame_wait(pnd_dev *d, uint32_t max_us)
{
    if (d->emulate || d->version < 11)
        return;
    uint64_t n = (uint64_t)max_us * dev_core_mhz(d);
    uint32_t clocks = n > 16000000 ? 16000000 : (uint32_t)n;      /* the core's clocks, 24 bits */
    /* the low word first: the core takes the word while its tag is there */
    reg32(d, PND_CTRL)[0x50 / 4] = clocks;
    barrier();
    reg32(d, PND_CTRL)[0x54 / 4] = 0x54494157;      /* "WAIT" */
    barrier();
}

int dev_scan(pnd_dev *d, const uint16_t e[5])
{
    if (d->emulate || d->version < 18)
        return 0;
    volatile uint32_t *c = reg32(d, PND_CTRL);
    /* the tag off first: the core takes no table half written (a poll meanwhile: the modes' own
     * timing for a field), then the words, then the tag where there is something to take */
    c[0x7C / 4] = 0;
    barrier();
    c[0x70 / 4] = e[0] | (uint32_t)e[1] << 16;
    c[0x74 / 4] = e[2] | (uint32_t)e[3] << 16;
    c[0x78 / 4] = e[4];
    barrier();
    if (e[0] | e[1] | e[2] | e[3] | e[4])
        c[0x7C / 4] = 0x4E414353;       /* "SCAN" */
    barrier();
    return 1;
}

/* CTRL + 0x48, the analog picture's word: its low half as it stands (the daemon wrote it at the
 * core's load, or a program since; nothing without its tag), and a new one */
static uint32_t apos_get(pnd_dev *d)
{
    return reg32(d, PND_CTRL)[0x4C / 4] == 0x534F5041 ? reg32(d, PND_CTRL)[0x48 / 4] : 0;
}

static void apos_put(pnd_dev *d, uint32_t low)
{
    /* the low word first: the core takes the word while its tag is there */
    reg32(d, PND_CTRL)[0x48 / 4] = low;
    barrier();
    reg32(d, PND_CTRL)[0x4C / 4] = 0x534F5041;      /* "APOS" */
    barrier();
}

void dev_position(pnd_dev *d, int x, int y)
{
    if (d->emulate || d->version < 9)
        return;
    x = x < -32 ? -32 : x > 30 ? 30 : x;
    y = y < -16 ? -16 : y > 15 ? 15 : y;
    /* the word's other bits (the lines' mixing) stay */
    apos_put(d, (apos_get(d) & ~0x1F1Fu) | ((uint32_t)y & 31) << 8 | ((uint32_t)(x >> 1) & 31));
}

int dev_analog_mix(pnd_dev *d, int strength)
{
    if (d->emulate || d->version < 12)
        return 0;
    strength = strength < 0 ? 0 : strength > 2 ? 2 : strength;
    apos_put(d, (apos_get(d) & ~0x30000u) | (uint32_t)strength << 16);
    return 1;
}

/* whether a key, a mouse button or a controller button went down in the input ring (doc/CORE.md
 * §6) since *pos; *pos = UINT32_MAX starts at the ring's count. The ring is only read: the
 * program's own reader (SDL) keeps its position and gets every event as well. */
int dev_input_pressed(pnd_dev *d, uint32_t *pos)
{
    if (d->emulate || d->version < 3)
        return 0;
    uint32_t n = reg32(d, PND_CTRL + 0x2000)[0];
    if (*pos == UINT32_MAX || n - *pos > 256)
        *pos = n;
    int pressed = 0;
    for (; *pos != n; (*pos)++) {
        volatile uint32_t *e = reg32(d, PND_CTRL + 0x2800 + 8u * (*pos % 256));
        uint32_t payload = e[0], hi = e[1];
        if ((hi >> 16) != (*pos & 0xFFFF))
            break;                      /* not in memory yet: next time */
        unsigned type = (hi >> 12) & 0xF;
        if ((type == 1 && (payload & 0x200)) || (type == 2 && (payload & 7))
            || (type >= 3 && type <= 13 && (type & 1) && (payload & 0xFF0)))   /* 5 to 13: pads 1 to 5 (core 1.6.0) */
            pressed = 1;
    }
    return pressed;
}

/* the key events in the input ring since *pos (*pos = UINT32_MAX: from the ring's count on), at most
 * MAX into KEYS; their number. Only read, as dev_input_pressed: the program's own reader gets them
 * too (0.5.54: the overlay's Alt + Print Screen in every program, hud.c) */
int dev_input_keys(pnd_dev *d, uint32_t *pos, uint32_t *keys, int max)
{
    if (d->emulate || d->lost || d->version < 3)
        return 0;
    uint32_t n = reg32(d, PND_CTRL + 0x2000)[0];
    if (*pos == UINT32_MAX || n - *pos > 256)
        *pos = n;
    int k = 0;
    for (; *pos != n && k < max; (*pos)++) {
        volatile uint32_t *e = reg32(d, PND_CTRL + 0x2800 + 8u * (*pos % 256));
        uint32_t payload = e[0], hi = e[1];
        if ((hi >> 16) != (*pos & 0xFFFF))
            break;                      /* not in memory yet: next time */
        if (((hi >> 12) & 0xF) == 1)
            keys[k++] = payload & 0x3FF;
    }
    return k;
}

uint32_t dev_screen_wait(pnd_dev *d, uint32_t since, unsigned n)
{
    uint32_t r;
    if (!dev_display(d, &r))
        return since;
    double t0 = dev_now_us(), moved = t0;
    uint32_t last = r;
    while (((r - since) & 0xFFFF) < n) {
        usleep(100);
        owner_check(d);
        dev_display(d, &r);
        if (r != last)
            last = r, moved = dev_now_us();
        else if (dev_now_us() - moved > 50e3)
            break;
    }
    dev_screen_us += dev_now_us() - t0;
    return r;
}

void dev_status(pnd_dev *d, uint32_t *frames, uint32_t *cycles)
{
    if (d->emulate) {
        *frames = *cycles = 0;
        return;
    }
    volatile uint32_t *c = reg32(d, PND_CTRL);
    *frames = c[0x08 / 4];
    *cycles = c[0x0C / 4];
}
