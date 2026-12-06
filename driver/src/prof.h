/* prof.h - the sampling profiler (prof.c): PND_PROF=FILE */
#ifndef PND_PROF_H
#define PND_PROF_H
void prof_start(void);                  /* at the context's start (glue.c) */
void prof_swap(void);                   /* at each of the game's swaps */
void prof_end(void);                    /* the samples so far into the file */
extern int prof_on;                     /* PND_PROF is set */
/* a wait of the game's thread (thread.c): how long, for whom (the caller's address) */
void prof_wait(const void *who, double us);
#endif
