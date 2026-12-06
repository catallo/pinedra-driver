/* cpu.c - the ARM's clock for a program: 800, 1000 or 1200 MHz (cpu_clock.h has the rule and the
 * order of the kernel's files; this file reads and writes them).
 *
 *   - Who decides (0.5.57: the player's choice wins over the program's): PND_CPU_FORCE=N first (tests, benchmarks, a game's own cfg line through
 *     settings.sh; 0: no clock of the player's, the program's own or none: Pinedra Collection, which
 *     sets its clock itself), then the player's choice in Pinedra Collection (settings/all.cfg's
 *     cpu_mhz=, which its first start asks for and tests), for Collection's own games only (0.5.59,
 *     pnd_collection_title: the core loaded under a name of pinedra/cores.txt; others' programs keep
 *     their own), then the program's own PND_CPU_MHZ (gibletto's ports ask for 1000 MHz), else none.
 *
 *   - The kernel's side is MiSTer's own module socfpga-cpufreq (kernel 6.18 on), which nothing
 *     loads by itself: modprobe, when a clock is asked for and the files are not there. A kernel
 *     without it, or one that does not have the step, leaves the clock as it is, with a line in the
 *     log.
 *   - The clock is the program's: set once, at its first context, and put back when it ends
 *     (atexit: a return from main, exit(), the library's unloading; and cpu_clock_end, which the
 *     driver calls when it leaves because its core is gone, dev.c: no exit handler runs then). While it runs, a note in
 *     /tmp/pinedra-cpu says which clock it found and who it is (its process number and the time it
 *     was started, as /proc has it). A program ended by a signal puts nothing back; the next
 *     program that opens a context reads the note, finds its writer gone, and does it, whether it
 *     asks for a clock itself or not. /tmp is in memory: a restart, which resets the clock, takes
 *     the note with it.
 *   - Without a clock asked for and without a note nothing is opened but the note's name (and
 *     all.cfg's): no module is
 *     loaded, no file of the kernel's written.
 *   - A program can also set the clock by a call and leave it (cpu_clock_set, the library's
 *     pnd_gl_cpu_set): for Pinedra Collection and tools. Nothing is put back then.
 *   - The clock as it is can be asked for at any time, by any program (cpu_clock_mhz, the
 *     library's pnd_gl_cpu_mhz): the kernel's figure when the frequency driver is loaded, which it
 *     takes from the hardware at each reading, else the hardware's own, worked out from the clock
 *     manager's registers. Asking changes nothing and loads nothing.
 * The time base is not the CPU's clock (the kernel's timer runs from another, which stays): a
 * program's own count of its frames a second holds at every step. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/wait.h>

#include "cpu.h"
#include "cpu_clock.h"

#define POLICY "/sys/devices/system/cpu/cpu0/cpufreq/"
#define NOTE "/tmp/pinedra-cpu"

static const char *const FILES[PND_CPU_FILES] = {
    [PND_CPU_GOVERNOR] = POLICY "scaling_governor",
    [PND_CPU_BOOST] = "/sys/devices/system/cpu/cpufreq/boost",
    [PND_CPU_MAX] = POLICY "scaling_max_freq",
    [PND_CPU_SPEED] = POLICY "scaling_setspeed",
    [PND_CPU_NOW] = POLICY "cpuinfo_cur_freq",
    [PND_CPU_STEPS] = POLICY "scaling_available_frequencies",
    [PND_CPU_BOOSTS] = POLICY "scaling_boost_frequencies",
};

static int sys_get(void *ctx, int file, char *text, int size)
{
    (void)ctx;
    int fd = open(FILES[file], O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    ssize_t n = read(fd, text, (size_t)size - 1);
    close(fd);
    if (n <= 0)
        return 0;
    text[n] = 0;
    return 1;
}

static int sys_put(void *ctx, int file, const char *text)
{
    (void)ctx;
    int fd = open(FILES[file], O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    size_t len = strlen(text);
    int ok = write(fd, text, len) == (ssize_t)len;
    close(fd);
    return ok;
}

static void sys_flush(void *ctx)
{
    (void)ctx;
    sync();
}

static void sys_wait(void *ctx)
{
    (void)ctx;
    nanosleep(&(struct timespec){ 0, 10000000 }, NULL);
}

static const pnd_cpu_io sys_io = { sys_get, sys_put, sys_flush, sys_wait };

/* the frequency driver, if it is not there yet. modprobe gets an environment of its own: a game's
 * has LD_PRELOAD and LD_LIBRARY_PATH for the game */
static void load_driver(void)
{
    static const char *const at[] = { "/sbin/modprobe", "/usr/sbin/modprobe" };
    static char *const argv[] = { "modprobe", "-q", "socfpga-cpufreq", NULL };
    static char *const envp[] = { "PATH=/sbin:/usr/sbin:/bin:/usr/bin", NULL };
    for (size_t i = 0; i < sizeof at / sizeof at[0]; i++) {
        pid_t pid;
        if (access(at[i], X_OK) || posix_spawn(&pid, at[i], NULL, NULL, argv, envp))
            continue;
        int status;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
            ;
        break;
    }
    /* the files come with the module's start; half a second for them all the same (and for a
     * program that has its children reaped for it: no waiting above then) */
    for (int i = 0; i < 50 && access(FILES[PND_CPU_GOVERNOR], F_OK); i++)
        nanosleep(&(struct timespec){ 0, 10000000 }, NULL);
}

/* when a process was started, in the kernel's ticks since its own start (/proc/PID/stat's 22nd
 * field; the name before it may hold anything, so the fields are counted from its last bracket);
 * 0: no such process */
static unsigned long long started(int pid)
{
    char p[64], t[1024];
    snprintf(p, sizeof p, "/proc/%d/stat", pid);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    ssize_t n = read(fd, t, sizeof t - 1);
    close(fd);
    if (n <= 0)
        return 0;
    t[n] = 0;
    char *s = strrchr(t, ')');
    for (int field = 2; s && field < 22; field++)
        s = strchr(s + 1, ' ');
    return s ? strtoull(s + 1, NULL, 10) : 0;
}

static int note_get(int *base, int *pid, unsigned long long *start)
{
    FILE *f = fopen(NOTE, "re");
    if (!f)
        return 0;
    int ok = fscanf(f, "%d %d %llu", base, pid, start) == 3 && *base > 0 && *pid > 0;
    fclose(f);
    return ok;
}

/* written whole beside its name, then put in place */
static int note_put(int base)
{
    char tmp[64];
    snprintf(tmp, sizeof tmp, NOTE ".%d", (int)getpid());
    FILE *f = fopen(tmp, "we");
    if (!f)
        return 0;
    fprintf(f, "%d %d %llu\n", base, (int)getpid(), started((int)getpid()));
    if (fclose(f) || rename(tmp, NOTE)) {
        unlink(tmp);
        return 0;
    }
    return 1;
}

/* The clock right now, MHz (0: unknown, e.g. off the MiSTer). The kernel's file is there with the
 * frequency driver; without it the Cyclone V's clock manager says it (Intel's HPS manual, "Clock
 * Manager": the main PLL's VCO from the 25 MHz crystal by its numerator and denominator, then the
 * MPU clock's two dividers), read through /dev/mem, nothing written. */
int cpu_clock_mhz(void)
{
    int khz = pnd_cpu_num(&sys_io, NULL, PND_CPU_NOW);
    if (khz > 0)
        return (khz + 500) / 1000;
    int fd = open("/dev/mem", O_RDONLY | O_SYNC | O_CLOEXEC);
    if (fd < 0)
        return 0;
    volatile uint32_t *c = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0xFFD04000);
    int mhz = 0;
    if (c != MAP_FAILED) {
        uint32_t vco = c[0x40 / 4], mpu = c[0x48 / 4] & 0x1FF, alt = c[0xE0 / 4] & 0x1FF;
        double hz = 25e6 * (((vco >> 3) & 0x1FFF) + 1) / (((vco >> 16) & 0x3F) + 1) / (mpu + 1) / (alt + 1);
        if (hz > 100e6 && hz < 3000e6)
            mhz = (int)(hz / 1e6 + 0.5);
        munmap((void *)c, 4096);
    }
    close(fd);
    return mhz;
}

/* The clock from now on, MHz: set and left, until another call, a program that asks for its own
 * (which puts this one back when it ends) or a restart. Returns the clock afterwards, MHz. While
 * another running program holds the clock (its note) nothing is changed. */
int cpu_clock_set(int mhz)
{
    int base, pid;
    unsigned long long start;
    if (note_get(&base, &pid, &start) && pid != (int)getpid()) {
        if (start && started(pid) == start) {
            fprintf(stderr, "pinedra: the CPU's clock stays as it is: it is a running program's (process %d)\n", pid);
            return cpu_clock_mhz();
        }
        unlink(NOTE);                   /* a gone program's: what it found no longer counts */
    }
    if (access(FILES[PND_CPU_GOVERNOR], F_OK))
        load_driver();
    if (access(FILES[PND_CPU_GOVERNOR], F_OK)) {
        fprintf(stderr, "pinedra: the CPU's clock stays as it is: this kernel has no frequency driver (the module "
                "socfpga-cpufreq, MiSTer's kernel 6.18 on)\n");
        return cpu_clock_mhz();
    }
    const char *why;
    int got = pnd_cpu_go(&sys_io, NULL, mhz * 1000, &why);
    if (why)
        fprintf(stderr, "pinedra: the CPU is at %d MHz, not at %d: %s\n", got / 1000, mhz, why);
    return (got + 500) / 1000;
}

static pid_t mine;                      /* this program changed the clock: its process number */
static int mine_back;                   /* and the clock that comes back at its end, kHz */

void cpu_clock_end(void)
{
    /* not in a child that came by fork() and ends by exit(); not twice */
    if (!mine || getpid() != mine)
        return;
    mine = 0;
    int base, pid;
    unsigned long long start;
    /* the note gone or another's: someone else has put the clock back, or taken it */
    if (!note_get(&base, &pid, &start) || pid != (int)getpid())
        return;
    const char *why;
    int now = pnd_cpu_go(&sys_io, NULL, mine_back, &why);
    unlink(NOTE);
    if (why)
        fprintf(stderr, "pinedra: the CPU is left at %d MHz, not back at %d: %s\n", now / 1000, mine_back / 1000, why);
    else
        fprintf(stderr, "pinedra: the CPU back at %d MHz\n", now / 1000);
}

#define ALL_CFG "/media/fat/pinedra/settings/all.cfg"

/* a clock in MHz as text: kHz, 0 for none or one that is not a step (said in the log, by WHO) */
static int clock_of(const char *e, const char *who)
{
    int n = atoi(e);
    if (n == 800 || n == 1000 || n == 1200)
        return n * 1000;
    if (n)
        fprintf(stderr, "pinedra: %s=%s: not a clock of the CPU's (800, 1000 or 1200)\n", who, e);
    return 0;
}

int pnd_collection_title(void);         /* hud.c: the program is one of Pinedra Collection's games */

/* the clock asked for, kHz (0: none), and who asks (above) */
static int clock_wanted(const char **who)
{
    const char *e = getenv("PND_CPU_FORCE");
    *who = "PND_CPU_FORCE";
    if (e && e[0] && strcmp(e, "0"))
        return clock_of(e, *who);
    if (!e && pnd_collection_title()) {
        FILE *f = fopen(ALL_CFG, "r");
        char line[96];
        int want = 0, found = 0;
        while (f && fgets(line, sizeof line, f))
            if (!strncmp(line, "cpu_mhz=", 8))
                want = clock_of(line + 8, "all.cfg's cpu_mhz"), found = 1;
        if (f)
            fclose(f);
        if (found) {
            *who = "the player's choice in Pinedra Collection";
            return want;
        }
    }
    e = getenv("PND_CPU_MHZ");
    *who = "PND_CPU_MHZ";
    return e && e[0] ? clock_of(e, *who) : 0;
}

void cpu_clock_start(void)
{
    static int done;
    if (done)
        return;
    done = 1;
    const char *who;
    int want = clock_wanted(&who);
    int base = 0, pid = 0;
    unsigned long long start = 0;
    int note = note_get(&base, &pid, &start);
    if (!want && !note)
        return;
    int alive = note && pid != (int)getpid() && start && started(pid) == start;
    if (!note)
        base = 0;
    if (access(FILES[PND_CPU_GOVERNOR], F_OK)) {
        /* no frequency driver loaded: the board runs at the clock it started with; 800 asked for
         * (a player's choice of the stock clock) loads nothing when it is that */
        int stock = want == 800000 && cpu_clock_mhz() == 800;
        if (want && !stock)
            load_driver();
        if (access(FILES[PND_CPU_GOVERNOR], F_OK)) {
            if (want && !stock)
                fprintf(stderr, "pinedra: %s: the CPU's clock stays as it is: this kernel has no frequency driver "
                        "(the module socfpga-cpufreq, MiSTer's kernel 6.18 on)\n", who);
            if (note && !alive)
                unlink(NOTE);
            return;
        }
    }
    int now = pnd_cpu_num(&sys_io, NULL, PND_CPU_NOW), to, back, got;
    const char *why;
    switch (pnd_cpu_rule(want, now, base, alive, &to, &back)) {
    case PND_CPU_LEAVE:
        if (note && alive) {
            if (want && want != now)
                fprintf(stderr, "pinedra: %s: the CPU stays at %d MHz: that is another running program's clock "
                        "(process %d)\n", who, now / 1000, pid);
        } else if (note)
            unlink(NOTE);
        return;
    case PND_CPU_BACK:
        got = pnd_cpu_go(&sys_io, NULL, to, &why);
        unlink(NOTE);
        if (why)
            fprintf(stderr, "pinedra: the CPU is left at %d MHz, not back at %d: %s\n", got / 1000, to / 1000, why);
        else
            fprintf(stderr, "pinedra: the CPU back at %d MHz (a program that did not end by itself had left it at %d)\n",
                    got / 1000, now / 1000);
        return;
    default:
        /* the note before the clock: a program ended between the two still has its clock put back */
        if (back == to)
            unlink(NOTE);
        else if (!note_put(back)) {
            fprintf(stderr, "pinedra: %s: the CPU's clock stays as it is: " NOTE " cannot be written\n", who);
            return;
        } else {
            mine = getpid(), mine_back = back;
            atexit(cpu_clock_end);
        }
        got = pnd_cpu_go(&sys_io, NULL, to, &why);
        if (why) {
            fprintf(stderr, "pinedra: %s: the CPU is at %d MHz, not at %d: %s\n", who, got / 1000, to / 1000, why);
            if (mine && got == back) {  /* nothing moved: nothing to put back */
                unlink(NOTE);
                mine = 0;
            }
        } else if (mine)
            fprintf(stderr, "pinedra: the CPU at %d MHz (%s; it was at %d, and is again when the program ends)\n",
                    got / 1000, who, back / 1000);
        else
            fprintf(stderr, "pinedra: the CPU at %d MHz (%s)\n", got / 1000, who);
    }
}
