/* cpu.h - the ARM's clock for the program that draws with the driver (cpu.c; the rule and the
 * files' order: cpu_clock.h). */
#ifndef PND_CPU_H
#define PND_CPU_H

/* Once a program, at its first context (glue.c, pnd_gl_open): PND_CPU_MHZ=800, 1000 or 1200 sets
 * the ARM's clock for as long as the program runs, and the clock it found comes back when the
 * program ends. Without the variable nothing is touched, unless a program that was ended by a
 * signal left its clock behind: then that is put back. */
void cpu_clock_start(void);

/* The clock put back now, if this program changed it (what its end does by itself): for an end
 * that runs no exit handler. Any thread; touches nothing of the core's. */
void cpu_clock_end(void);

/* The clock from now on, MHz (a step the kernel has: 800, 1000, 1200; 400): set and left as it is,
 * until another call, a program with PND_CPU_MHZ or a restart. Returns the clock afterwards; nothing
 * is changed while another running program holds the clock. */
int cpu_clock_set(int mhz);

/* The ARM's clock right now, MHz (0: unknown): the kernel's figure, or without its frequency driver
 * the clock manager's registers. Any thread, any time, with or without a context; changes nothing. */
int cpu_clock_mhz(void);

#endif
