/* say.h - the driver's lines on stderr while a game plays, written by a thread of their own so
 * that the swap never waits for the log (say.c; driver 0.5.79). For what is said at a swap: the
 * statistics line of PND_STATS=N and what the first frames say about the screen. A line at the
 * open, at the close or before a deliberate end stays an fprintf: nothing waits for a frame there,
 * and it is written before the program can go on to fail. */
#ifndef PND_SAY_H
#define PND_SAY_H

/* a whole line (its text ends with \n) for stderr, at most 1535 bytes of it: queued, the caller
 * never waits for the write. Any thread. Written at once, as an fprintf, when there is no writer
 * (PND_LOG_THREAD=0, a thread that could not be made, after the library's end) */
void pnd_say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* returns when every line queued so far is written, or after two seconds (a stderr nobody reads
 * must not hold a program's end): before lines written with fprintf that belong after them */
void pnd_say_flush(void);

#endif
