/* thread.c - The driver thread (doc/DRIVER_THREAD.md): the queue the game's thread records its GL
 * calls in (src/gl_entry.c), the thread that executes them with the driver on core 1, and the entry
 * points written by hand: what has no fixed size, what returns something, what keeps state on the
 * game's side.
 *
 * The queue is a ring of records (a header: the call's id and the record's size; the payload),
 * one writer (the game's thread) and one reader (the driver thread). Each side publishes its
 * position in batches (BATCH bytes; the writer also at a swap, before a sync and before it waits
 * for room; the reader always when it has caught up): a store with barriers and a check of the
 * other side per call cost the game's thread more than the call (Half-Life records 6,300 calls a
 * frame), and the reader, woken for every record it had caught up with, more than that. The reader
 * publishes after it has executed the records, so the positions being equal means every call has
 * been executed (pnd_thread_sync). A record larger than a quarter of the ring keeps its payload in
 * memory of its own, freed by the reader. A side with nothing to do spins a little and then waits
 * on a futex; the other side wakes it only when it is waiting. */
#define _GNU_SOURCE
#include <dirent.h>
#include <linux/futex.h>
#include <stdio.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "gl_int.h"
#include "prof.h"
#include "thread.h"

int pnd_threaded;
double thread_cpu_us;                   /* the driver thread's CPU time, as of its last swap */
_Atomic uint32_t thread_wait_us;        /* the game's thread's time waiting for the driver thread, us (mod 2^32) */

#define QBYTES Q_BYTES                  /* 16 MB (thread.h) */
#define QBIG (QBYTES / 4)
#define ID_PAD 0xFFFFFFFFu
#define ID_QUIT 0xFFFFFFFEu
#define F_BIG 0x80000000u               /* the payload is at the pointer after the header */
#define SPINS 2000
#define BATCH Q_BATCH

typedef struct {
    uint32_t id, size;                  /* size: the record's bytes in the ring, the header's too */
} rec;
_Static_assert(sizeof(rec) == 8, "thread.h's q_alloc writes the header as two words");

/* the writer's side, in thread.h for the inline q_alloc and q_commit: the ring (buf), the bytes
 * recorded (head) and of them published (pub, q_head), the record being filled (put), the reader's
 * position as last read (qw.tail_seen) */
qwriter qw;
static _Atomic uint32_t q_head;         /* bytes recorded (the writer's), mod 2^32 */
static _Atomic uint32_t q_tail;         /* bytes executed (the reader's) */
static _Atomic int reader_waits, writer_waits;


/* PND_WAKE_KB=N (0.5.32): a reader that sleeps (it caught up and waits on the futex) is woken only
 * every N KB of calls, not at every batch. Each wake is a system call in the game's thread, some
 * 15 us of the A9: a game with work of its own between its draws (an emulator) finds the reader
 * asleep at every batch, and the wakes were a sixth of what its draws cost it (tools/naobench.c, a
 * draw with 30 us of the game's work around it: 6.3 us of the game's thread, 5.5 with 16 KB, 5.3
 * with 32). The batches are still published, so a reader that still spins takes them as before;
 * a swap, a sync and a wait for room wake it at once. The price: a sleeping reader sees up to N KB
 * of calls late, at the swap, so the frame reaches the core that much later. The games gained
 * nothing from it (their reader seldom sleeps), so it is a port's choice; without it (or N <= 4)
 * the queue is as before. */
static uint32_t wake_bytes = BATCH;
static uint32_t w_woke;                 /* where the reader was last woken, or seen awake */
static _Atomic uint32_t frames_done;    /* swaps the driver thread has executed */
static uint32_t frames_queued;          /* swaps recorded */
/* how far the game's side may get ahead of the driver thread, in frames: as the driver thread sets it
 * (gl_draw.c, queue_depth), or fixed by PND_FRAMES_AHEAD=0..2 */
static _Atomic uint32_t frames_ahead = FRAMES_AHEAD;
static int frames_ahead_fixed;

void thread_frames_ahead(uint32_t n)
{
    if (!frames_ahead_fixed && n <= FRAMES_AHEAD)
        atomic_store(&frames_ahead, n);
}
static pthread_t th;
static int driver_tid;

static void futex_wait(_Atomic uint32_t *a, uint32_t seen)
{
    syscall(SYS_futex, (uint32_t *)a, FUTEX_WAIT_PRIVATE, seen, NULL, NULL, 0);
}

static void futex_wake(_Atomic uint32_t *a)
{
    syscall(SYS_futex, (uint32_t *)a, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
}

static void publish(void)
{
    if (qw.head == qw.pub)
        return;
    qw.pub = w_woke = qw.head;
    atomic_store(&q_head, qw.head);
    if (atomic_load(&reader_waits))
        futex_wake(&q_head);
}

/* a batch (PND_WAKE_KB): published; a sleeping reader woken only wake_bytes since the last time */
static void publish_batch(void)
{
    qw.pub = qw.head;
    atomic_store(&q_head, qw.head);
    if (!atomic_load(&reader_waits))
        w_woke = qw.head;
    else if (qw.head - w_woke >= wake_bytes) {
        w_woke = qw.head;
        futex_wake(&q_head);
    }
}

static double wait_now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec * 1e-3;
}

/* qw.qw.tail_seen: the reader's position as last read (a lower bound: it only grows). The room for a
 * record is judged by it, the reader's word read again only when that is short: read at every
 * call, the word the other core writes moved between the cores' caches (wait_tail was 2 % of
 * Warzone's game thread, its fast way out; 0.5.33) */

/* the writer: until the reader has executed so much that room is free (n bytes), or all (n = 0);
 * WHO: whom it waits for (PND_PROF, prof_wait) */
static void wait_tail(uint32_t n, const void *who)
{
    uint32_t head = qw.head;
    if (n && QBYTES - (head - qw.tail_seen) >= n)
        return;
    uint32_t tail = atomic_load_explicit(&q_tail, memory_order_acquire);
    qw.tail_seen = tail;
    if (n ? QBYTES - (head - tail) >= n : tail == head)
        return;
    double t0 = wait_now_us();
    publish();
    for (int i = 0;; i++) {
        uint32_t tail = atomic_load(&q_tail);
        if (n ? QBYTES - (head - tail) >= n : tail == head) {
            qw.tail_seen = tail;
            double dt = wait_now_us() - t0;
            atomic_fetch_add_explicit(&thread_wait_us, (uint32_t)dt, memory_order_relaxed);
            if (prof_on)
                prof_wait(who, dt);
            return;
        }
        if (i < SPINS)
            continue;
        atomic_store(&writer_waits, 1);
        tail = atomic_load(&q_tail);
        if (!(n ? QBYTES - (head - tail) >= n : tail == head))
            futex_wait(&q_tail, tail);
        atomic_store(&writer_waits, 0);
    }
}

/* The big payloads' blocks (a texture's image, written whole every frame by a video player or an
 * emulator: 640 x 480 is 1.2 MB) go round instead of back to the C library: a 32-bit glibc maps
 * every block above 512 KB anew and unmaps it when freed, 300 page faults and as many pages
 * zeroed for a frame's image. The reader hands a block it is through with to one of a few slots,
 * the writer takes one that is large enough. Blocks above BIG_KEEP are not kept (a level's
 * loading: its memory goes back). The block's capacity lies in the 16 bytes before the payload. */
#define BIG_SLOTS 3
#define BIG_KEEP (4u << 20)
static _Atomic(void *) big_slot[BIG_SLOTS];

static void *big_get(size_t n)
{
    for (int i = 0; n <= BIG_KEEP && i < BIG_SLOTS; i++) {
        void *b = atomic_exchange(&big_slot[i], NULL);
        if (!b)
            continue;
        size_t cap;
        memcpy(&cap, (uint8_t *)b - 16, sizeof cap);
        if (cap >= n)
            return b;
        free((uint8_t *)b - 16);        /* too small for what goes through now */
    }
    size_t cap = n <= BIG_KEEP ? (n + 4095) & ~(size_t)4095 : n;
    uint8_t *m = malloc(cap + 16);
    if (!m)
        return NULL;
    memcpy(m, &cap, sizeof cap);
    return m + 16;
}

static void big_put(void *b)
{
    if (!b)
        return;
    size_t cap;
    memcpy(&cap, (uint8_t *)b - 16, sizeof cap);
    for (int i = 0; cap <= BIG_KEEP && i < BIG_SLOTS; i++) {
        void *none = NULL;
        if (atomic_compare_exchange_strong(&big_slot[i], &none, b))
            return;
    }
    free((uint8_t *)b - 16);
}

/* q_alloc's other cases (thread.h): no room known, the ring's end, a big payload */
void *q_alloc_slow(uint32_t id, size_t n)
{
    uint32_t need = (uint32_t)((sizeof(rec) + n + 7) & ~(size_t)7);
    void *big = NULL;
    if (need > QBIG) {
        big = big_get(n);
        need = sizeof(rec) + 8;
        id |= F_BIG;
    }
    uint32_t pos = qw.head % QBYTES, pad = pos + need > QBYTES ? QBYTES - pos : 0;
    wait_tail(pad + need, __builtin_return_address(0));
    if (pad) {
        rec *r = (rec *)(qw.buf + pos);
        r->id = ID_PAD, r->size = pad;
        pos = 0;
    }
    rec *r = (rec *)(qw.buf + pos);
    r->id = id, r->size = need;
    qw.put = pad + need;
    if (big) {
        memcpy(r + 1, &big, sizeof big);
        return big;
    }
    return r + 1;
}

/* a batch recorded (q_commit, thread.h) */
void q_publish_batch(void)
{
    if (wake_bytes > BATCH)
        publish_batch();
    else
        publish();
}

void pnd_thread_sync(void)
{
    if (pnd_threaded)
        wait_tail(0, __builtin_return_address(0));
}

static void *reader(void *arg)
{
    (void)arg;
    driver_tid = (int)syscall(SYS_gettid);
    setpriority(PRIO_PROCESS, (id_t)driver_tid, dev_thread_nice());
    uint32_t tail = atomic_load(&q_tail);
    for (;;) {
        uint32_t head = atomic_load(&q_head);
        for (int i = 0; head == tail; i++) {
            if (i >= SPINS) {
                atomic_store(&reader_waits, 1);
                if (atomic_load(&q_head) == tail)
                    futex_wait(&q_head, tail);
                atomic_store(&reader_waits, 0);
            }
            head = atomic_load(&q_head);
        }
        uint32_t told = tail;
        while (tail != head) {
            rec *r = (rec *)(qw.buf + tail % QBYTES);
            uint32_t id = r->id, size = r->size;
            if (id == ID_QUIT) {
                atomic_store(&q_tail, tail + size);
                if (atomic_load(&writer_waits))
                    futex_wake(&q_tail);
                return NULL;
            }
            if (id != ID_PAD) {
                const void *p = r + 1;
                void *big = NULL;
                if (id & F_BIG) {
                    memcpy(&big, r + 1, sizeof big);
                    p = big, id &= ~F_BIG;
                }
                if (id >= ID_MANUAL)
                    entry_dispatch_manual(id, p);
                else
                    entry_dispatch(id, p);
                big_put(big);
            }
            tail += size;
            if (tail - told >= BATCH) {
                told = tail;
                atomic_store(&q_tail, tail);
                if (atomic_load(&writer_waits))
                    futex_wake(&q_tail);
            }
        }
        atomic_store(&q_tail, tail);    /* caught up with what was published */
        if (atomic_load(&writer_waits))
            futex_wake(&q_tail);
    }
}

int pnd_thread_start(int core)
{
    if (pnd_threaded)
        return 1;
    if (!qw.buf && !(qw.buf = aligned_alloc(64, QBYTES)))
        return 0;
    atomic_store(&q_head, 0);
    atomic_store(&q_tail, 0);
    /* the reader's position as last read too: kept from a thread before (a program that closes its
     * GL context and makes another, 0.5.33), the room computed from it was the wrapped difference
     * to the new head, the writer free to overrun the reader by as much (0.5.34) */
    qw.head = qw.pub = w_woke = qw.tail_seen = 0;
    const char *wk = getenv("PND_WAKE_KB");
    long kb = wk ? atol(wk) : 0, most = (long)(QBIG / 1024);    /* a quarter of the ring at most */
    wake_bytes = kb > 4 ? (uint32_t)(kb > most ? most : kb) * 1024u : BATCH;
    atomic_store(&frames_done, 0);
    frames_queued = 0;
    const char *fa = getenv("PND_FRAMES_AHEAD");
    frames_ahead_fixed = fa && fa[0] >= '0' && fa[0] <= '0' + FRAMES_AHEAD && !fa[1];
    atomic_store(&frames_ahead, frames_ahead_fixed ? (uint32_t)(fa[0] - '0') : FRAMES_AHEAD);
    if (pthread_create(&th, NULL, reader, NULL))
        return 0;
    if (core >= 0) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(core, &set);
        pthread_setaffinity_np(th, sizeof set, &set);
    }
    entry_thread_start();
    pnd_threaded = 1;
    return 1;
}

void pnd_thread_stop(void)
{
    if (!pnd_threaded)
        return;
    q_alloc(ID_QUIT, 0);
    q_commit();
    publish();
    pthread_join(th, NULL);
    entry_thread_stop();
    pnd_threaded = 0;
    /* the queue's memory back: SDL loads this library anew for every window with a GL context
     * (SDL_GL_LoadLibrary, and unloads it with the window), so what a static pointer held was lost
     * with each: 16 MB for every SDL_CreateRenderer, until the kernel ended sdl_2d_bench --show
     * after 41 of them */
    free(qw.buf);
    qw.buf = NULL;
    for (int i = 0; i < BIG_SLOTS; i++) {
        void *b = atomic_exchange(&big_slot[i], NULL);
        if (b)
            free((uint8_t *)b - 16);
    }
}

/* The threads' placement. Core 0 has the game's thread, core 1 the driver thread and MiSTer's main
 * process, whose polling loop yields to the driver's threads at nice -10 but keeps about a tenth of
 * the core (MAIN_SHARE; the cores' idle time cannot tell what is left: the loop fills core 1). The
 * threads that can run on either go where there is more room: the copy thread, unless
 * PND_COPY_CORE sets it, and SDL's audio and timer threads, which SDL starts on core 1
 * (PND_AUDIO_CORE=N puts them on core N and leaves them there). Every PLACE_US (at a swap) the
 * driver thread adds up the CPU time of the process's threads on each core since the last time
 * (/proc/self/task/N/schedstat; a thread allowed on both cores counts for neither) and moves a
 * thread when the other core, with it, would still be less busy than its own core is now by more
 * than a tenth: the larger threads first. SDL's audio and timer threads go by core 0's idle time
 * instead (/proc/stat; MiSTer's main program never runs there, so it is what core 0 has left): to
 * core 0 while it has room for them and a tenth of it stays idle, back to core 1 only when core 0
 * is full (under a twentieth idle) and core 1 has the room by the rule above. Core 1's own room
 * cannot be measured (main's loop takes what is left), and a racing game's race (Pinedra SDK issue
 * 10, 2026-11-24) missed frames for 20 to 30 seconds with them there: 51.9 to 58.6 frames a
 * second, 60 with them on core 0. The thread that draws is core 0's (dev.c pins it there):
 * a game that sets its process's cores after the start (OpenJK: com_affinity, all cores) has it
 * pinned again; counted for neither core, it let Jedi Outcast's audio thread onto its core (39 fps
 * with its game thread at 88 % of core 0, 2026-11-10). Measured on the MiSTer at 640 x 480 (the
 * quick benchmark, 2026-10-31): Quake III and Serious Sam are fastest with the copy thread on
 * core 1 (their game thread is the busier), Quake II, Half-Life and Warzone with it on core 0. */
#define PLACE_US 500000.0               /* by time: Warzone's 8 frames a second waited 15 s for 120 frames */
#define MAX_TASKS 64
#define MAIN_SHARE 0.1

enum { T_OTHER, T_COPY, T_AUDIO, T_TIMER };

static int audio_core = -2;             /* PND_AUDIO_CORE, -1 without; -2 not read yet */
static int audio_now = -1;              /* the core of SDL's audio thread, for the statistics */

static uint64_t task_ns(int tid)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/self/task/%d/schedstat", tid);
    FILE *f = fopen(path, "r");
    unsigned long long ns = 0;
    if (f) {
        if (fscanf(f, "%llu", &ns) != 1)
            ns = 0;
        fclose(f);
    }
    return ns;
}

/* SDL names its threads when they start: a thread seen unnamed is asked again */
static int task_kind(int tid, int copy)
{
    if (tid == copy)
        return T_COPY;
    char path[64], name[20] = "";
    snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
    FILE *f = fopen(path, "r");
    if (f) {
        if (!fgets(name, sizeof name, f))
            name[0] = 0;
        fclose(f);
    }
    return !strncmp(name, "SDLAudio", 8) ? T_AUDIO : !strncmp(name, "SDLTimer", 8) ? T_TIMER : T_OTHER;
}

/* the one core a thread may run on, or -1 */
static int task_core(int tid)
{
    cpu_set_t set;
    if (sched_getaffinity(tid, sizeof set, &set))
        return -1;
    int c0 = CPU_ISSET(0, &set), c1 = CPU_ISSET(1, &set);
    return c0 != c1 ? c1 : -1;
}

static void task_to_core(int tid, int core)
{
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(core, &set);
    sched_setaffinity(tid, sizeof set, &set);
}

int thread_audio_core(void)
{
    return audio_now;
}

/* core 0's idle time since the last call, in ns (/proc/stat's cpu0: idle and iowait in clock
 * ticks); -1 the first time or without the file */
static double core0_idle_ns(void)
{
    static unsigned long long last;
    static int have;
    char line[256];
    unsigned long long u, n, s, idle, io;
    int got = 0;
    FILE *f = fopen("/proc/stat", "r");
    while (f && fgets(line, sizeof line, f))
        if (!strncmp(line, "cpu0 ", 5)) {
            got = sscanf(line + 5, "%llu %llu %llu %llu %llu", &u, &n, &s, &idle, &io) == 5;
            break;
        }
    if (f)
        fclose(f);
    if (!got)
        return -1;
    double d = have ? (double)(idle + io - last) * 1e9 / (double)sysconf(_SC_CLK_TCK) : -1;
    last = idle + io, have = 1;
    return d;
}

static void place_threads(void)
{
    typedef struct { int tid, kind; uint64_t ns; } task;
    static task last[MAX_TASKS];
    static int nlast;
    static double t_last;
    double t = dev_now_us();
    if (t - t_last < PLACE_US)
        return;
    double period_ns = (t - t_last) * 1e3;
    t_last = t;
    if (audio_core == -2) {
        const char *e = getenv("PND_AUDIO_CORE");
        audio_core = e && (e[0] == '0' || e[0] == '1') && !e[1] ? e[0] - '0' : -1;
    }
    int game, copy;
    dev_thread_ids(g->dev, &game, &copy);
    int copy_moves = dev_copy_core(g->dev, -1) >= 0;
    DIR *dir = opendir("/proc/self/task");
    if (!dir)
        return;
    task now[MAX_TASKS];
    struct { int tid, kind, core; double ns; } mov[MAX_TASKS];
    double load[2] = { 0, 0 };
    int n = 0, nm = 0;
    struct dirent *e;
    while ((e = readdir(dir)) && n < MAX_TASKS) {
        int tid = atoi(e->d_name);
        if (tid <= 0)
            continue;
        uint64_t ns = task_ns(tid), prev = ns;
        int kind = T_OTHER;
        for (int i = 0; i < nlast; i++)
            if (last[i].tid == tid)
                prev = last[i].ns, kind = last[i].kind;
        if (kind == T_OTHER && tid != game && tid != driver_tid)
            kind = task_kind(tid, copy);
        now[n].tid = tid, now[n].kind = kind, now[n].ns = ns, n++;
        int core = task_core(tid);
        if (tid == game && core != 0)
            task_to_core(tid, core = 0);
        if ((kind == T_AUDIO || kind == T_TIMER) && audio_core >= 0 && core != audio_core)
            task_to_core(tid, core = audio_core);
        if (kind == T_AUDIO)
            audio_now = core;
        if (core < 0)
            continue;
        double d = (double)(ns - prev);
        load[core] += d;
        if ((kind == T_COPY && copy_moves) || ((kind == T_AUDIO || kind == T_TIMER) && audio_core < 0)) {
            int i = nm++;
            for (; i > 0 && mov[i - 1].ns < d; i--)
                mov[i] = mov[i - 1];
            mov[i].tid = tid, mov[i].kind = kind, mov[i].core = core, mov[i].ns = d;
        }
    }
    closedir(dir);
    int first = nlast == 0;
    memcpy(last, now, (size_t)n * sizeof now[0]);
    nlast = n;
    if (first)
        return;                         /* the first period only starts the count */
    load[1] += MAIN_SHARE * period_ns;
    double idle0 = core0_idle_ns();
    for (int i = 0; i < nm; i++) {
        int c = mov[i].core, o = 1 - c;
        if (mov[i].kind == T_COPY) {
            if (load[o] + mov[i].ns >= 0.9 * load[c])
                continue;
        } else if (c == 1) {            /* SDL's: to core 0 while it has room, a tenth left idle */
            if (idle0 < 0 || idle0 - mov[i].ns < 0.1 * period_ns)
                continue;
            idle0 -= mov[i].ns;
        } else {                        /* back to core 1: core 0 full, core 1 with the room */
            if (idle0 < 0 || idle0 >= 0.05 * period_ns || load[1] + mov[i].ns >= 0.9 * load[0])
                continue;
            idle0 += mov[i].ns;
        }
        load[c] -= mov[i].ns, load[o] += mov[i].ns;
        if (mov[i].kind == T_COPY)
            dev_copy_core(g->dev, o);
        else
            task_to_core(mov[i].tid, o);
        if (mov[i].kind == T_AUDIO)
            audio_now = o;
    }
}

/* the ids of the records written here */
enum { ID_SWAP = ID_MANUAL, ID_CALL };

/* a function the driver thread calls in its turn, with the driver's state */
typedef struct {
    void (*fn)(int, int);
    int a, b;
} call_rec;

void thread_call(void (*fn)(int, int), int a, int b)
{
    call_rec c = { fn, a, b };
    memcpy(q_alloc(ID_CALL, sizeof c), &c, sizeof c);
    q_commit();
    publish();
}


void thread_swap(void)
{
    frames_queued++;
    q_alloc(ID_SWAP, 0);
    q_commit();
    publish();                          /* the frame is complete: the driver thread may finish it */
    /* no further ahead than frames_ahead frames */
    double t0 = 0;
    for (int i = 0;; i++) {
        uint32_t done = atomic_load(&frames_done);
        if (frames_queued - done <= atomic_load(&frames_ahead)) {
            if (i) {
                double dt = wait_now_us() - t0;
                atomic_fetch_add_explicit(&thread_wait_us, (uint32_t)dt, memory_order_relaxed);
                if (prof_on)
                    prof_wait((const void *)thread_swap, dt);
            }
            return;
        }
        if (!i)
            t0 = wait_now_us();
        if (i < SPINS)
            continue;
        atomic_store(&writer_waits, 1);
        if (frames_queued - atomic_load(&frames_done) > atomic_load(&frames_ahead))
            futex_wait(&frames_done, done);
        atomic_store(&writer_waits, 0);
    }
}


void entry_dispatch_manual(uint32_t id, const void *p)
{
    switch (id) {
    case ID_SWAP: {
        struct timespec ts;
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
        thread_cpu_us = ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
        pnd_gl_swap_now();
        place_threads();
        atomic_fetch_add(&frames_done, 1);
        if (atomic_load(&writer_waits))
            futex_wake(&frames_done);
        break;
    }
    case ID_CALL: {
        call_rec c;
        memcpy(&c, p, sizeof c);
        c.fn(c.a, c.b);
        break;
    }
    default:
        entry_dispatch_hand(id, p);
    }
}
