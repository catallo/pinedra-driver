/* wcpack.c - Vertex records (32 bytes) made about as the fast path's pack_at makes them, stored into
 * the window's first vertex buffer write-combined (dev_direct) either straight away or into cached
 * memory and copied after (memcpy), with stores of 32 bits or 128 bits. Runs on the MiSTer, the
 * Pinedra core loaded, no game running:
 *
 *     wcpack [WORK]    WORK: empty loop rounds after each record (more work between the stores) */
#include <arm_neon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../src/dev.h"

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

#define N 8192
#define ROUNDS 40
static float in[N * 8];

static inline uint32_t bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

/* about what pack_at computes: z from clip z and 1/w, fog, the color word, two texcoords */
__attribute__((always_inline)) static inline void make_words(const float *f, uint32_t *w, int work)
{
    float rw = 1.0f / f[3];
    float z = f[2] * rw * 0.5f + 0.5f;
    uint32_t zi = (uint32_t)(z * 16777215.0f);
    if (zi > 0xFFFFFF) zi = 0xFFFFFF;
    w[0] = (uint32_t)(int32_t)(f[0] * rw * 256.0f);
    w[1] = (uint32_t)(int32_t)(f[1] * rw * 256.0f);
    w[2] = zi | 255u << 24;
    w[3] = bits(rw);
    float32x4_t c = vmulq_n_f32(vld1q_f32(f + 4), 255.0f);
    uint32x4_t u = vcvtq_u32_f32(c);
    uint16x4_t h = vmovn_u32(u);
    uint8x8_t b = vmovn_u16(vcombine_u16(h, h));
    w[4] = vget_lane_u32(vreinterpret_u32_u8(b), 0);
    w[5] = bits(f[0] * 0.01f);
    w[6] = bits(f[1] * 0.01f);
    w[7] = 0;
    for (int i = 0; i < work; i++)
        __asm__ volatile("" ::: "memory");
}

__attribute__((noinline)) static void pack_str(uint8_t *dst, int work)
{
    for (int i = 0; i < N; i++) {
        uint32_t *w = (uint32_t *)(void *)(dst + i * 32);
        make_words(in + i * 8, w, work);
    }
}

__attribute__((noinline)) static void pack_q(uint8_t *dst, int work)
{
    for (int i = 0; i < N; i++) {
        uint32_t t[8] __attribute__((aligned(16)));
        make_words(in + i * 8, t, work);
        uint32_t *w = (uint32_t *)(void *)(dst + i * 32);
        vst1q_u32(w, vld1q_u32(t));
        vst1q_u32(w + 4, vld1q_u32(t + 4));
    }
}

int main(int argc, char **argv)
{
    int work = argc > 1 ? atoi(argv[1]) : 0;
    for (int i = 0; i < N * 8; i++)
        in[i] = (float)(i % 97) * 0.37f + 1.0f;
    pnd_dev *d = dev_open(0, 0);
    uint8_t *wc = dev_direct(d, PND_VTX);
    if (!wc) { printf("no write-combined mapping\n"); return 1; }
    uint8_t *buf = aligned_alloc(64, N * 32);
    memset(buf, 0, N * 32);
    const char *names[] = { "str to cached + memcpy", "str to the window", "2 x vst1q to cached + memcpy", "2 x vst1q to the window", "memcpy alone", "str to cached alone" };
    for (int pass = 0; pass < 2; pass++)
        for (int m = 0; m < 6; m++) {
            double t0 = now();
            for (int r = 0; r < ROUNDS; r++) {
                uint8_t *dst = wc + (size_t)(r % 8) * N * 32;
                switch (m) {
                case 0: pack_str(buf, work); memcpy(dst, buf, N * 32); break;
                case 1: pack_str(dst, work); break;
                case 2: pack_q(buf, work); memcpy(dst, buf, N * 32); break;
                case 3: pack_q(dst, work); break;
                case 4: memcpy(dst, buf, N * 32); break;
                case 5: pack_str(buf, work); break;
                }
            }
            double t = (now() - t0) / ROUNDS;
            if (pass)
                printf("work %3d  %-30s %7.1f ns a record, %6.1f MB/s\n", work, names[m], t / N * 1e9, N * 32 / t / 1e6);
        }
    dev_direct_done(d);
    dev_close(d);
    return 0;
}
