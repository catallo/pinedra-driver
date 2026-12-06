/* thread.h - The driver thread (doc/DRIVER_THREAD.md): the queue of the GL calls the game's
 * thread records (src/gl_entry.c) and the thread that executes them with the driver. */
#ifndef THREAD_H
#define THREAD_H

#include <stddef.h>
#include <stdint.h>

#include "../include/pinedra_gl.h"

/* the GL calls go through the queue (pnd_thread_start .. pnd_thread_stop) */
extern int pnd_threaded;
/* the driver thread's CPU time (µs), as of the swap it is executing */
extern double thread_cpu_us;
/* the game's thread's time waiting for the driver thread (room in the queue, a sync, the frames
 * ahead), µs mod 2^32: the overlay's late frames that waited for neither (hud.c, 0.5.56) */
extern _Atomic uint32_t thread_wait_us;

/* a record of n payload bytes for call id; its payload, filled by the caller, is handed to the
 * driver thread by q_commit() */
/* The writer's side of the queue (thread.c). q_alloc and q_commit are inline in their common case
 * (0.5.33): the room known by the reader's position as last read, no wrap at the ring's end, no
 * payload of its own memory. Warzone 2100 records tens of thousands of calls a frame, and the two
 * calls and the room's check were 6 % of its game thread. */
typedef struct {
    uint8_t *buf;
    uint32_t head, pub, put, tail_seen;
} qwriter;
extern qwriter qw;
#define Q_BYTES (16u << 20)             /* thread.c's QBYTES */
#define Q_BATCH 4096u                   /* thread.c's BATCH */
void *q_alloc_slow(uint32_t id, size_t n);
void q_publish_batch(void);

static inline void *q_alloc(uint32_t id, size_t n)
{
    uint32_t need = (uint32_t)((8 + n + 7) & ~(size_t)7);   /* the header (id, size) and the payload */
    uint32_t pos = qw.head & (Q_BYTES - 1);
    if (need <= Q_BYTES / 4 && pos + need <= Q_BYTES && Q_BYTES - (qw.head - qw.tail_seen) >= need) {
        uint32_t *r = (uint32_t *)(void *)(qw.buf + pos);
        r[0] = id, r[1] = need;
        qw.put = need;
        return r + 2;
    }
    return q_alloc_slow(id, n);
}

static inline void q_commit(void)
{
    qw.head += qw.put;
    if (qw.head - qw.pub >= Q_BATCH)
        q_publish_batch();
}

/* the driver thread executes a record: the generated calls (gl_entry.c), the others (thread.c);
 * the ids of thread.c's records start at ID_MANUAL */
#define ID_MANUAL 1000
void entry_dispatch(uint32_t id, const void *p);
void entry_dispatch_manual(uint32_t id, const void *p);

/* the context calls recorded with the GL calls: the swap (the game's side may be up to
 * FRAMES_AHEAD frames ahead of the driver thread) and the replayer's array lengths */
#define FRAMES_AHEAD 2
void thread_swap(void);
void thread_frames_ahead(uint32_t n);   /* the driver thread's choice (gl_draw.c, queue_depth) */
void pnd_gl_swap_now(void);

/* entry.c: the extent for the call that takes it (kept on the game's side), the game's side's state
 * taken from the driver's when the thread starts, the records of entry.c (ids from ID_HAND) */
#define ID_HAND (ID_MANUAL + 100)
void thread_extent(size_t bytes);
void entry_thread_start(void);
void entry_thread_stop(void);
void entry_dispatch_hand(uint32_t id, const void *p);

/* shadow.c: the game's side's shadow of the state the queries read (doc/DRIVER_THREAD.md) */
void shadow_start(void);
void entry_name_bound(GLuint id);
int shadow_query(GLenum pname, double *v);
int shadow_is_on(GLenum cap);
void shadow_safe(int on);
int shadow_light_position(GLenum lt, GLenum pname, GLfloat *params);
int shadow_env_mode(GLenum pname, GLenum *mode);
void shadow_delete_textures(GLsizei n, const GLuint *ids);
void shadow_glCallList(GLuint id);
void shadow_glListBase(GLuint base);
void shadow_call_offset(GLuint off);   /* one name of glCallLists (gl_list.c, list_call_offset) */

/* Calls that change nothing (shadow.c, "calls that change nothing"): what the checks read, kept
 * together in three cache lines of its own. The shadow proper is 33 KB (four matrix stacks), and
 * a check that read the mode, the list being compiled, a stack's version and its top matrix out
 * of it took as long as recording the call. ok: bit 0 the mode, bit 1 the viewport, bits 4 to 7
 * the matrix loaded last into the modelview, the projection and the two texture stacks' tops is
 * still what is there. Kept by shadow.c; off: PND_SAME=0. */
typedef struct {
    GLenum mode;
    int ok, compiling, unit, off;
    GLint vp[4];
    GLfloat m[4][16];
} shadow_hot_t;
extern shadow_hot_t shadow_hot;

static inline int shadow_same_glMatrixMode(GLenum mode)
{
    const shadow_hot_t *h = &shadow_hot;
    return (h->ok & 1) && h->mode == mode && !h->compiling && !h->off;
}

static inline int shadow_same_glViewport(GLint x, GLint y, GLsizei w, GLsizei hh)
{
    const shadow_hot_t *h = &shadow_hot;
    return (h->ok & 2) && h->vp[0] == x && h->vp[1] == y && h->vp[2] == w && h->vp[3] == hh && !h->compiling && !h->off;
}

static inline int shadow_same_glLoadMatrixf(const GLfloat *m)
{
    const shadow_hot_t *h = &shadow_hot;
    if (!(h->ok & 1) || h->compiling || h->off)
        return 0;
    int i = h->mode == GL_TEXTURE ? 2 + h->unit : h->mode == GL_PROJECTION ? 1 : 0;
    if (!(h->ok >> (4 + i) & 1))
        return 0;
    const uint32_t *a = (const uint32_t *)h->m[i];
    uint32_t d = 0;
    for (int k = 0; k < 16; k++) {
        uint32_t b;
        __builtin_memcpy(&b, (const uint8_t *)m + 4 * k, 4);
        d |= a[k] ^ b;
    }
    return d == 0;
}

/* fn(a, b) in the driver thread's turn, after every call recorded before (the start animation,
 * the swap interval) */
void thread_call(void (*fn)(int, int), int a, int b);

/* returns when the driver thread has executed every call recorded before */
void pnd_thread_sync(void);
/* the core of SDL's audio thread (the driver thread places it), or -1 */
int thread_audio_core(void);
/* the driver thread on the core (pinned, nice dev_thread_nice()); 0 if it could not start */
int pnd_thread_start(int core);
/* every recorded call executed, the thread gone: the calls go to the driver directly again */
void pnd_thread_stop(void);

#endif
