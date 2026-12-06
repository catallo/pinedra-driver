/* rambw.c - Bandwidth and latency of the ARM's own memory (Linux's RAM, cached), as a game's code
 * sees it: for measuring what the core's DDR traffic costs the CPU (doc/BUDGET.md, "The DDR3 the
 * ARM and the core share"). Runs on the MiSTer:
 *
 *     rambw [SECONDS] [CPU]        each test for about SECONDS (default 1), pinned to CPU (default 0)
 *     rambw hog SECONDS [CPU]      memcpy without pause for SECONDS, as load for the core's side
 *
 * The buffer is 64 MB, far beyond the 512 KB L2. Loads are NEON 64-byte loads (vldm), stores
 * memset, copies memcpy (MB/s of bytes copied); latency is a chase through a random cycle of
 * 64-byte steps over the whole buffer (TLB misses included, as a game's scattered loads see them).
 */
#define _GNU_SOURCE
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SIZE (64u << 20)

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

static void loads(const uint8_t *m, size_t n)
{
    for (size_t i = 0; i < n; i += 64)
        __asm__ volatile("vldmia %0, {d0-d7}" :: "r"(m + i) : "memory", "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7");
}

int main(int argc, char **argv)
{
    int hog = argc > 1 && !strcmp(argv[1], "hog");
    double secs = argc > 1 + hog ? atof(argv[1 + hog]) : 1.0;
    int cpu = argc > 2 + hog ? atoi(argv[2 + hog]) : 0;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (sched_setaffinity(0, sizeof set, &set) != 0) { perror("sched_setaffinity"); return 1; }
    uint8_t *m = aligned_alloc(64, SIZE);
    if (!m) { perror("aligned_alloc"); return 1; }
    memset(m, 1, SIZE);
    double t0, t;
    size_t n;

    if (hog) {
        for (t0 = now(), n = 0; now() - t0 < secs; n += SIZE / 2)
            memcpy(m, m + SIZE / 2, SIZE / 2);
        printf("hog on CPU %d: memcpy %.1f MB/s for %.1f s\n", cpu, n / (now() - t0) / 1e6, now() - t0);
        return 0;
    }
    for (t0 = now(), n = 0; (t = now() - t0) < secs; n += SIZE)
        loads(m, SIZE);
    printf("loads   %7.1f MB/s\n", n / t / 1e6);
    for (t0 = now(), n = 0; (t = now() - t0) < secs; n += SIZE)
        memset(m, (int)n, SIZE);
    printf("stores  %7.1f MB/s\n", n / t / 1e6);
    for (t0 = now(), n = 0; (t = now() - t0) < secs; n += SIZE / 2)
        memcpy(m, m + SIZE / 2, SIZE / 2);
    printf("memcpy  %7.1f MB/s\n", n / t / 1e6);

    /* a random cycle through every 64-byte step (Sattolo's shuffle), each step holding the next's index */
    uint32_t steps = SIZE / 64, *next = (uint32_t *)m;
    uint32_t *perm = malloc(steps * sizeof *perm);
    if (!perm) { perror("malloc"); return 1; }
    for (uint32_t i = 0; i < steps; i++) perm[i] = i;
    srand(1);
    for (uint32_t i = steps - 1; i > 0; i--) {
        uint32_t j = (((uint32_t)rand() << 16) ^ (uint32_t)rand()) % i, s = perm[i];
        perm[i] = perm[j];
        perm[j] = s;
    }
    for (uint32_t i = 0; i < steps; i++) next[perm[i] * 16] = perm[(i + 1) % steps] * 16;
    free(perm);
    uint32_t p = 0;
    for (t0 = now(), n = 0; (t = now() - t0) < secs; n += 1 << 20)
        for (int k = 0; k < 1 << 20; k++) p = next[p];
    printf("latency %7.1f ns (random loads in 64 MB, end %u)\n", t / n * 1e9, p);
    return 0;
}
