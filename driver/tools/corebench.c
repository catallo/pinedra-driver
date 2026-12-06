/* corebench.c - Stores into the FPGA's memory from core 1, which MiSTer's main
 * process holds with a polling loop: how fast they go at a priority, and how
 * much of the core main keeps meanwhile. Runs on the MiSTer:
 *
 *     corebench MODE [MB] [CHUNK_KB] [PAUSE_US]
 *       MODE  normal | nice (-20) | fifo (SCHED_FIFO 10)
 *       a pause after each chunk lets main run (fifo needs one: main is SCHED_OTHER)
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

/* utime + stime of the process named comm, in clock ticks; its pid in *pid */
static long cpu_of(const char *comm, int *pid)
{
    DIR *d = opendir("/proc");
    struct dirent *e;
    long t = -1;
    while ((e = readdir(d))) {
        char path[64], name[64] = "";
        int p = atoi(e->d_name);
        if (p <= 0)
            continue;
        snprintf(path, sizeof path, "/proc/%d/comm", p);
        FILE *f = fopen(path, "r");
        if (!f)
            continue;
        if (fgets(name, sizeof name, f))
            name[strcspn(name, "\n")] = 0;
        fclose(f);
        if (strcmp(name, comm))
            continue;
        snprintf(path, sizeof path, "/proc/%d/stat", p);
        f = fopen(path, "r");
        char buf[1024];
        if (f && fgets(buf, sizeof buf, f)) {
            char *s = strrchr(buf, ')') + 2;
            long ut = 0, st = 0;
            /* fields after the name: state is 3; utime 14, stime 15 */
            for (int k = 3; k <= 15; k++) {
                if (k == 14)
                    ut = atol(s);
                if (k == 15)
                    st = atol(s);
                s = strchr(s, ' ') + 1;
            }
            t = ut + st;
            *pid = p;
        }
        if (f)
            fclose(f);
        break;
    }
    closedir(d);
    return t;
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "normal";
    size_t total = (size_t)(argc > 2 ? atoi(argv[2]) : 32) << 20;
    size_t chunk = (size_t)(argc > 3 ? atoi(argv[3]) : 64) << 10;
    int pause_us = argc > 4 ? atoi(argv[4]) : 0;

    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(1, &set);
    if (sched_setaffinity(0, sizeof set, &set))
        perror("affinity");
    if (!strcmp(mode, "nice") && setpriority(PRIO_PROCESS, 0, -20))
        perror("nice");
    if (!strcmp(mode, "fifo")) {
        struct sched_param sp = { .sched_priority = 10 };
        if (sched_setscheduler(0, SCHED_FIFO, &sp))
            perror("fifo");
    }

    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    size_t win = 8u << 20;
    volatile uint64_t *m = mmap(0, win, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0x32000000);
    if (m == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
    uint64_t *src = aligned_alloc(64, chunk);
    for (size_t i = 0; i < chunk / 8; i++)
        src[i] = i * 0x9E3779B97F4A7C15ull;

    int pid = 0;
    long tk = sysconf(_SC_CLK_TCK);
    long c0 = cpu_of("MiSTer", &pid);
    double t0 = now(), busy = 0;
    size_t off = 0;
    for (size_t done = 0; done < total; done += chunk) {
        double a = now();
        volatile uint64_t *d = m + off / 8;
        for (size_t i = 0; i < chunk / 8; i++)
            d[i] = src[i];
        busy += now() - a;
        off = (off + chunk) % win;
        if (pause_us) {
            struct timespec ts = { 0, pause_us * 1000L };
            nanosleep(&ts, NULL);
        }
    }
    double wall = now() - t0;
    long c1 = cpu_of("MiSTer", &pid);
    printf("%-6s chunk %4zu KB pause %4d us: %5.1f MB/s over the run, %5.1f MB/s while copying; "
           "MiSTer main (pid %d) got %3.0f %% of core 1\n",
           mode, chunk >> 10, pause_us, total / wall / 1e6, total / busy / 1e6, pid,
           100.0 * (c1 - c0) / tk / wall);
    return 0;
}
