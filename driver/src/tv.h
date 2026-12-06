/* tv.h - what the TV is told about a game's frames: two packets of the DE10-Nano's HDMI
 * transmitter, written over I2C beside MiSTer's main program (tv.c). One says the source is a
 * FreeSync one (a TV takes frame rates other than the standard ones, and frames of varying length,
 * from no other), one asks for the TV's game mode. Nothing here touches the picture or its timing;
 * that is main's (the mode), the core's and the output stage's (dev_frame_wait, doc/CORE.md §6,
 * "Waiting for a frame"). */
#ifndef PND_TV_H
#define PND_TV_H

/* the frame rates the TV follows by its own account (its EDID as the transmitter read it, the
 * FreeSync block): 1 and the range, 0 without one, with no TV, or off the MiSTer */
int tv_range(int *min_hz, int *max_hz);
/* the screen on HDMI lists 1920 x 1080 progressive among its modes (its EDID, read once; a monitor's
 * without an extension block too): 1, else 0, also with no EDID to read or off the MiSTer. A fixed
 * rate's mode is a 1080p one (glue.c's PND_HZ): a screen without it keeps the player's mode (0.5.71) */
int tv_1080p(void);
/* the same asked of the TV as it is connected now (the EDID read anew, 30 ms; any thread): 1 and
 * the range, 0 a TV without one, -1 no TV on HDMI (or off the MiSTer). For Pinedra Collection, which
 * stays open while TVs and their settings change (pnd_gl_tv_range) */
int tv_range_now(int *min_hz, int *max_hz);
/* the TV's game mode wanted: PND_TV_GAME, else Pinedra Collection's Settings, Display, TV game mode
 * (all.cfg's tv_game=0: off), for every program; 1 without either (0.5.72) */
int tv_game_wanted(void);
/* the TV names "auto low latency mode" in its EDID (the HDMI Forum's block): it changes to its game
 * mode when asked */
int tv_game_ok(void);
/* tells the TV that the source is a FreeSync one with frames between min and max a second, and
 * with game set asks it for its game mode if it has one to ask for (it shows frames of varying length
 * in no other; a fixed rate near 50 or 60 goes without: driver 0.5.65); 0 if the transmitter could
 * not be written */
int tv_follow(int min_hz, int max_hz, int game);
/* asks the TV for its game mode and nothing else (the standard modes: a FreeSync packet with them
 * made a TV, an LG C1, go black now and then); 0 if the TV has none to ask for or the transmitter
 * could not be written */
int tv_game(void);
/* puts back what tv_follow, tv_game and tv_hdr changed (nothing without them) */
void tv_restore(void);

/* HDR on the HDMI output (0.5.52): the TV's EDID names the HLG transfer */
int tv_hdr_ok(void);
/* HLG from now on, in one of the ways below, or 0: as it was before (tv.c, "HDR"); 0 if the TV does
 * not take HLG or the transmitter could not be written */
enum { TV_HDR_OFF, TV_HDR_HLG, TV_HDR_VIVID, TV_HDR_709 };
int tv_hdr(int mode);

#endif
