/* membw.c - Bandwidth of the ARM's stores and loads into the FPGA's half of the
 * SDRAM through /dev/mem (0x2000_0000 and up is outside Linux's RAM, so the
 * mapping is strongly ordered). Runs on the MiSTer:
 *
 *     membw [ADDR] [MB] [fb]  default 0x32000000 (the host texture heap), 4 MB
 *
 * fb: the window through MiSTer's framebuffer device (/dev/fb0, MiSTer_fb, whose memory lies in the
 * FPGA's half too) instead of /dev/mem: fbdev maps it write-combined, /dev/mem strongly ordered (the
 * FPGA's half is outside Linux's RAM). ADDR must lie in the device's memory; after the stores a
 * dsb, then the data are read back through /dev/mem as the FPGA would see them.
 *
 * Every test writes a pattern and the last one reads it back and checks it.
 */
#include <arm_neon.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

static void report(const char *what, size_t bytes, double t)
{
    printf("%-34s %7.1f MB/s  (%.2f ms for %zu KB)\n", what, bytes / t / 1e6, t * 1e3, bytes >> 10);
}

int main(int argc, char **argv)
{
    uint32_t addr = argc > 1 ? strtoul(argv[1], 0, 0) : 0x32000000u;
    size_t n = (argc > 2 ? strtoul(argv[2], 0, 0) : 4) << 20;
    int fb = argc > 3 && !strcmp(argv[3], "fb");
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) { perror("/dev/mem"); return 1; }
    volatile uint8_t *m;
    if (fb) {
        int ffd = open("/dev/fb0", O_RDWR);
        struct fb_fix_screeninfo fix;
        if (ffd < 0 || ioctl(ffd, FBIOGET_FSCREENINFO, &fix) != 0) { perror("/dev/fb0"); return 1; }
        printf("%s: smem_start 0x%08lx, smem_len %u (%.1f MB)\n", fix.id, fix.smem_start, fix.smem_len,
               fix.smem_len / 1048576.0);
        if (addr < fix.smem_start || addr + n > fix.smem_start + fix.smem_len) {
            printf("0x%08x + %zu MB is not in the device's memory\n", addr, n >> 20);
            return 1;
        }
        m = mmap(0, n, PROT_READ | PROT_WRITE, MAP_SHARED, ffd, addr - fix.smem_start);
    } else
        m = mmap(0, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, addr);
    if (m == MAP_FAILED) { perror("mmap"); return 1; }
    uint8_t *src = aligned_alloc(64, n);
    for (size_t i = 0; i < n; i++) src[i] = (uint8_t)(i * 7 + (i >> 9));
    double t;

    t = now();
    for (size_t i = 0; i < n / 4; i++) ((volatile uint32_t *)m)[i] = ((uint32_t *)src)[i];
    report("32-bit stores", n, now() - t);

    t = now();
    for (size_t i = 0; i < n / 8; i++) ((volatile uint64_t *)m)[i] = ((uint64_t *)src)[i];
    report("64-bit stores (strd)", n, now() - t);

    t = now();
    for (size_t i = 0; i < n; i += 16) vst1q_u8((uint8_t *)m + i, vld1q_u8(src + i));
    report("NEON 16-byte stores", n, now() - t);

    t = now();
    for (size_t i = 0; i < n; i += 64)
        __asm__ volatile("vldmia %1, {d0-d7}\n\tvstmia %0, {d0-d7}"
                         :: "r"(m + i), "r"(src + i) : "memory", "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7");
    report("NEON 64-byte stores (vstm d0-d7)", n, now() - t);

    t = now();
    memcpy((void *)m, src, n);
    report("memcpy", n, now() - t);

    uint32_t sum = 0;
    t = now();
    for (size_t i = 0; i < n / 4; i++) sum += ((volatile uint32_t *)m)[i];
    report("32-bit loads", n, now() - t);

    t = now();
    for (size_t i = 0; i < n; i += 64)
        __asm__ volatile("vldmia %0, {d0-d7}" :: "r"(m + i) : "memory", "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7");
    report("NEON 64-byte loads (vldm d0-d7)", n, now() - t);

    __asm__ volatile("dsb sy" ::: "memory");
    volatile uint8_t *v = fb ? mmap(0, n, PROT_READ, MAP_SHARED, fd, addr) : m;     /* as the FPGA sees it */
    if (v == MAP_FAILED) { perror("mmap /dev/mem"); return 1; }
    size_t bad = 0;
    for (size_t i = 0; i < n; i++) bad += v[i] != src[i];
    printf("read back: %zu bytes differ (sum %08x)\n", bad, sum);
    return bad != 0;
}
