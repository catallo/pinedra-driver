/* scan.h - The analog output's refresh as a program asks for it (scan.c; doc/CORE.md section 7) */
#ifndef PND_SCAN_H
#define PND_SCAN_H
#include <stdint.h>

/* the scanout's modes in the core's table's order (CTRL + 0x70/0x78): 480p, 480i, 240p, 576i, 288p */
#define PND_SCAN_MODES 5

/* the table for HZ fields a second: E[m] the core's entry for mode m ([8:0] periods of 25 MHz added
 * to a line, [15:9] lines added to a field, both signed; 0 for a mode that keeps its timing), GOT[m]
 * the rate mode m then runs at. HALF: the 15 kHz modes' lines may be half a pixel longer (an odd
 * number of periods), which only cores from identity level 21 (1.6.3) show as they are; 0: whole
 * pixels there. Returns the modes that take the rate, bit m for mode m (0: none, every entry 0; a
 * mode whose own rate is the nearest takes it with entry 0) */
int pnd_scan_table(double hz, int half, uint16_t e[PND_SCAN_MODES], double got[PND_SCAN_MODES]);

/* mode m's own rate, the table's entry 0 */
double pnd_scan_default(int m);

#endif
