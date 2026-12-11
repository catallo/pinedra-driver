# Debugging and measuring

## Logs

- With the SDK's launcher, `/tmp/pnd-launcher-*.log` (one a port; a daemon of your own logs where
  you like it to): which name loaded, which program the launcher started,
  how it ended (`ended with 75 (its core went away)` is normal when the player loads another
  core), and your program's stdout and stderr with the driver's messages (`pinedra: ...`).
  It's in RAM: gone at the next boot. Have your program write a log of its own on the card if
  players should send you one.
- **A log on the card is slow to write.** MiSTer mounts the SD card `sync`: every write waits for
  the card, 13 ms for one line when measured (4 to 29 ms), against 0.1 ms into `/tmp`. A line
  written in the game's thread while it plays can cost a frame. Keep a log that is written during
  play in `/tmp` and copy it to the card at the end, or write it from a thread of its own. The
  driver does the second for its own lines during play (0.5.79, the `PND_STATS=N` line among them),
  so those never hold a frame wherever your stderr goes. `PND_LOG_THREAD=0` writes them at once
  again.

## Crashes

The MiSTer's kernel writes no core dumps. `lib/segv_report.so` (the examples' `run.sh` preloads
it: `LD_PRELOAD="$PWD/lib/segv_report.so"`) makes a program that dies of a fault write its PC and
LR into the log, with the libraries that hold them and the offsets. Look them up against the same
build:

```sh
arm-linux-gnueabihf-addr2line -f -e mygame 0x1a2b4
```

Keep unstripped copies of what you put on the card. A program with signal handlers of its own
replaces the report.

`gdbserver` isn't on the MiSTer by default: bring a static ARM build if you need it, and attach
from `gdb-multiarch` on the PC.

## The overlay

`PND_HUD=1` in the start script shows the driver's overlay in the upper right: frames a second,
the frame's time, the CPU and GPU time a frame (whichever limits is yellow) and a graph of both.
`PND_HUD=2` shows notices of what the start runs with (mode, texture settings, CPU clock), `3`
both.

## Where the time goes

- `PND_STATS=1`: when the program ends, the driver prints where the frames' time went (wall time,
  waiting for the core, the threads' CPU time, the core's clocks), draws, triangles, uploads,
  calls it doesn't support. `PND_STATS=60` prints the same every 60 frames (for programs that
  never end cleanly).
- `PND_FRAMELOG=/tmp/frames.csv`: a line a frame, to find the slow ones.
- `PND_PROF=/tmp/game.prof`: samples every thread's CPU time (1,000 a second of CPU time). Copy
  `game.prof` and `game.prof.maps` to the PC and run

  ```sh
  python3 tools/profsym.py game.prof -d unstripped/ --last 15
  ```

  where `unstripped/` holds unstripped copies of your program and its libraries as they ran
  (`lib/` of this SDK for Pinedra's). It prints each thread's time by library and function, and
  how long your thread waited for the driver thread, by the call that made it wait.

## Watching the screen from the side

`tools/arm/` has static programs and a script for the MiSTer (copy them anywhere, run them over
ssh while your program runs):

- `framepace [SECONDS]`: what the screen showed of your frames: every refresh, every frame the
  core finished. A refresh that shows a frame again, or a frame never shown, is stutter your own
  frame counter doesn't see.
- `inputlag [SAMPLES] [DX] [key CODE]`: from an input (a virtual mouse or key) to the first
  frame on the screen that shows it. Stand still in a scene that turns visibly.
  `inputlag [SAMPLES] 0 pad CODE` presses a pad's button (Linux code), `pad hat` its d-pad right
  and left in turn, for programs that read pads only.
- `pndreplay CALLS.pndc`: replays a call stream on the GPU (below).
- `threads.sh [PROGRAM] [SECONDS]`: every thread's share of a CPU, busiest first, with the core it
  ran on, and how long PROGRAM's main thread waited for its core while ready to run. When your
  frame time grows but your thread's CPU time doesn't, something else is running on its core.
- `cpuclock now`, `cpuclock set MHZ`: the ARM's clock, read or set by hand (800, 1000, 1200; set
  stays until the next restart). Your program's own clock comes from `PND_CPU_MHZ`.
- `sdl_input_test [SECONDS]`: prints the keyboard, text, mouse and controller events SDL gets.
- `sdl_audio_test [RATE [SECONDS]]`: plays a 440 Hz tone through SDL's audio.
- `sdl_2d_bench`, `sdl_2d_test MODE`: 2D speed (`10-2d.md`).

The SDL ones need `LD_LIBRARY_PATH` set to a copy of the SDK's `lib/`.

**A tool that watches can change what it watches.** `framepace` polls every 2 ms. MiSTer's main
program keeps the second core busy all the time (below), so Linux puts framepace on your program's
core, where it pushes your main thread aside hundreds of times a second: we measured over a
millisecond a frame lost that way, and frames shown twice that weren't there without it. Start it
on the core your program needs less (`taskset 2 ./framepace 20` puts it on the second core, `1` on
the first) and check with `threads.sh`. When both cores are full, count the late frames from your
own frame log instead (`PND_FRAMELOG`, or your program's: a frame over 25 ms at 60 Hz was shown
twice).

## Threads and cores

The MiSTer's ARM has two cores, and the driver arranges itself on them:

- The thread that opens the GL context (your main thread) runs on core 0, and so do threads it
  starts afterwards, unless you move them.
- The driver's own thread runs on core 1, at nice -10 (`PND_NICE`), so that it wins against
  MiSTer's main program, which keeps core 1 busy with a polling loop all the time. Main takes
  only what core 1 has left, but it is always there: core 1 is never really idle.
- SDL's audio and timer threads start on core 1, and the driver puts them on core 0 when core 0
  has room for them (driver 0.5.49: a tenth of it still idle with them there) and back on core 1
  when core 0 is full. `PND_AUDIO_CORE=0` or `1` fixes them on one core.

So your main thread has core 0 to itself, and the driver thread, sound and main share core 1.
When `PND_STATS` shows your thread as the limit, move work off it (a thread of your own on core 1
helps only if core 1 has room left, see `threads.sh`). When the driver thread is the limit, fewer
draw calls and state changes help more than a faster main thread.

## Capturing a frame on the PC

When something draws wrong on Pinedra but right on a PC, a capture of the PC's calls lets you
(and us) replay exactly those calls on the MiSTer:

1. On the PC, record with apitrace: `apitrace trace --api gl ./mygame` (or `--api egl`).
2. Convert it: `python3 tools/trace_to_calls.py mygame.trace mygame.pndc --frames 300`
   (`tools/pndc_head.py` cuts a stream to its first frames, the MiSTer's `/tmp` is RAM).
3. On the MiSTer, with a Pinedra core loaded and no program running:
   `pndreplay --size 640x480 --trace-size 1280x720 mygame.pndc` replays it, `--dump F:FILE` writes
   frame F's framebuffer to a file, `--stats` prints a line a frame.

Send us the `.pndc` (or the trace) with a report: it's the fastest way to a driver fix.

## Reporting

Open an issue at github.com/catallo/pinedra-driver (a bug, a missing function, or a question).
What we need: the SDK's `VERSIONS` (or its release tag),
what you did, what you expected, the program's log, and if
it's about drawing, a capture or a minimal
program. A missing GL function or behaviour belongs in the driver: report it rather than working
around it in your port.
