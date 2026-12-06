# The driver thread

The driver takes 32 to 53 % of the game's thread on the MiSTer (`PROFILE.md`), and in the ablation
of 2026-10-31 the work of the draws alone, after their setup, was 7 to 15 ms of a frame in Quake
II, Quake III, Half-Life and Serious Sam (25 ms in Warzone). Core 1 has room: besides MiSTer's
polling loop, which yields most of the core to our threads (nice -20; -10 since 2026-11-01), it
runs only the copy thread and SDL's audio. So the whole driver moves to a thread of its own on
core 1, as Mesa's glthread does:
the game's thread records its GL calls in a queue and goes on; the driver thread executes them
with the driver as it is.

## The threads

- **The game's thread (core 0):** each `gl*` entry point records the call (an id, its arguments,
  copies of the memory it points to) in a queue and returns. Queries are answered from a shadow of
  the state they read, or by a sync.
- **The driver thread (core 1, nice -10, `PND_NICE`):** takes the calls off the queue in order and
  calls the driver's functions: the state machine, the fast path, the packing, the ring,
  unchanged. The same calls in the same order give the same packets: the canonical logs of the six
  game traces stay identical, through the queue too.
- **The copy thread** (it stores the driver's data and ring words into the FPGA's memory): core 0
  or core 1, decided by measurement (core 0 has room beside the game, core 1 beside the driver).
  Since 2026-11-02 only where the stores are strongly ordered (`PND_WC=0`): write-combined
  (`driver/README.md`, Memory) the driver thread makes them itself, in less time than the
  hand-over took.

## The calls

- **Values** are copied as they are.
- **Memory a call points to** is copied when the call is made, since the game may change it as
  soon as the call returns:
  - fixed sizes (matrices, `glColor4fv`, `glLightfv` by its parameter, `glCallLists`' names ...);
  - the vertex arrays (`gl*Pointer`) at the draw that reads them: `glDrawArrays` its range,
    `glDrawElements` its indices and, of each enabled array, the range of elements they span;
    `glArrayElement` its element;
  - pixels (`glTexImage2D`, `glTexSubImage2D`, `glCompressedTexImage2D`): their size from the unpack
    state, which the game's side keeps.
- **Names** (`glGenTextures`, `glGenLists`) are handed out on the game's side.
- **The swap** is queued: the game's thread may be one frame ahead of the driver thread, no more
  (it waits at the next swap). The vertical sync waits in the driver thread.
- **The context calls** (`pnd_gl_open`, `pnd_gl_close`, `pnd_gl_resize`, the statistics) wait for
  the driver thread.

Not every call is recorded (driver 0.5.8, `driver/README.md`): `glMatrixMode`,
`glLoadMatrixf` and `glViewport` with the values the shadow holds already
change nothing and are dropped on the game's side (`shadow_same_gl*` in
`src/thread.h`, what they read in `shadow_hot`), and a `glDrawArrays` whose
arrays are the ones of the draw recorded before is a short record that
leaves the driver's side's arrays as they are (`record_draw`,
`exec_draw_short`). `PND_SAME=0` records everything; `tools/sametest.c` is
the check.

## Queries

A query the game's side cannot answer waits until the driver thread has done every call before it
(a sync) and is answered from the driver's state: correct, but the game's thread then waits for
all the queued work. The games' queries, counted in their apitrace recordings (the call streams
leave them out), a frame:

| Game | Queries |
|---|---|
| Quake II | `glGetFloatv(GL_MODELVIEW_MATRIX)` 1 |
| Quake III, Half-Life | none (a few at the start) |
| Descent | `glGetTexLevelParameteriv` (level 0's size) 0.2 |
| Serious Sam | `glReadPixels` of the depth buffer 0.9, `glFinish` 1 |
| Warzone 2100 | `glGetFloatv(GL_MODELVIEW_MATRIX)` 51, `glGetLightfv(GL_LIGHT0, GL_POSITION)` 40, and 14 each of `GL_TEXTURE_BINDING_2D`, `GL_MATRIX_MODE`, `GL_LIST_INDEX`, `GL_BLEND_SRC`, `GL_BLEND_DST`, `GL_TEXTURE_ENV_MODE` |

So the game's side keeps a **shadow** of: the matrix stacks and the matrix mode (with the driver's
own matrix code, made pure functions over a stack, so the values are the same bits), light 0's
position (transformed by the modelview matrix of its `glLightfv`), the texture binding of each
unit and the active unit, the blend factors, the texture environment's mode, the display list
being compiled, the viewport, the unpack state, and each texture's level-0 size. Display lists
can change these (Warzone calls 138 a frame): the game's side records the calls of a list that
touch the shadow and replays them at `glCallList`. Any other query syncs, and the statistics count
the syncs.

Two calls behave differently from the driver alone: `glFinish` is queued and returns at once (it
returns nothing; only its timing differs), and `glReadPixels` of the depth buffer returns at once,
as the driver already leaves its buffer untouched (the depth stays on the chip).

## Steps

1. The matrix operations as pure functions over a stack (the driver's results unchanged).
2. Generated entry points: `tools/gen_entry.py` writes from `include/pinedra_gl.h` the recording
   stub of each function and the driver thread's dispatch; the driver's own functions are renamed
   (`pndi_gl*`). A direct mode (no thread: a stub calls the function) keeps today's behavior.
3. The queue (one writer, one reader, records of any size, waits on futexes) and the thread.
4. The copies of vertex arrays and pixels, the names on the game's side.
5. The shadow and the syncs.
6. The replayer (`pndreplay --thread`) runs the calls through the queue: the canonical logs of the
   six traces against the direct mode. On the A9 the replayer stands in for a game.
7. The games: the quick benchmark, then the threads' placement (the copy thread, SDL's audio and
   timer threads; done 2026-11-10, below).

## Status (2026-10-31)

Steps 1 to 6 are done, 7 in part:

- **The queue publishes in batches** (4 KB, and at a swap, before a sync and before a wait): a
  store with barriers and a wakeup of the driver thread per call cost Half-Life (6,300 calls a
  frame) more than the driver work it moved: 18.3 ms a frame at 640 x 480 with the thread
  before, 13.2 after.
- **The shadow** (`src/shadow.c`) answers Warzone's queries; `PND_SHADOW_CHECK=1` asks the driver
  too and prints any difference: none in a Warzone run. Warzone at 640 x 480: 132 to 139 ms a
  frame with the thread before the shadow, 116 after (118.5 without the thread).
- **The copy thread's core:** where the process has less to do (`src/thread.c`): every half
  second the driver thread adds up its threads' CPU time, the game's thread for core 0, the
  driver thread and the others (SDL's audio) for core 1. Fixed placements, measured: core 1 is
  better for Quake III and Serious Sam (their game thread is the busier), core 0 for Quake II,
  Half-Life and Warzone, by up to 14 %; the automatic one comes within 0.7 % of the better fixed
  one in every game. `PND_COPY_CORE=N` fixes it. With write-combined stores there is no copy
  thread (unless `PND_COPY_THREAD=1`).
- **Checked:** the canonical logs of the six traces through the queue, on the PC and for the ARM
  build under QEMU; in each game the packets a frame with and without the thread (the quick runs
  with `PND_CANON`): within the runs' own scatter, Quake II's timedemo the same exactly.

The quick benchmark against the driver without the thread (`BENCHMARKS.md`, 2026-10-31 22:53):

| Game | 640 x 480 | 1024 x 768 |
|---|---|---|
| Quake II | 17.02 -> 12.98 ms (-23.7 %) | -3.8 % |
| Quake III | 22.12 -> 16.64 ms (-24.8 %) | -2.3 % |
| Half-Life | 14.15 -> 12.38 ms (-12.5 %) | -3.0 % |
| Descent 2 | 7.89 -> 7.65 ms (-3.0 %) | -0.9 % |
| Serious Sam | 28.46 -> 19.03 ms (-33.1 %) | -15.4 % |
| Warzone 2100 | 118.47 -> 115.95 ms (-2.1 %) | +-0 |

At 1024 x 768 the core's time is now the frame time in most games: the GPU is the limit there.

## The threads' priority (2026-11-01)

The driver thread and the copy thread run at nice -10 (`PND_NICE`; -20 before). MiSTer's main
process shares core 1 with them at nice 0 and reads the input devices for the core: Quake II at
640 x 480 without vertical sync (about 110 fps) kept core 1 full at -20, main ran 2 % of the time
and waited for a CPU the other 98 %, and the game's input came late and in bursts. At -10 (set by
hand in the running game) main ran 9 %, and the input was right again.

What -10 costs, two quick runs back to back with the same build (`PND_NICE=-20` for the old
priority), the frame time:

| Game | 640 x 480 | 1024 x 768 |
|---|---|---|
| Quake II | +3.3 % | +0.6 % |
| Quake III | -0.1 % | -0.2 % |
| Half-Life | +6.0 % | +1.0 % |
| Descent 2 | -0.3 % | 0 |
| Serious Sam | +1.0 % | -0.1 % |
| Warzone 2100 | +6.1 % | +0.6 % |

It costs where core 1 is full and the game is CPU-bound (Quake II, Half-Life and Warzone at
640 x 480, the games where the copy thread goes to core 0): the same condition that starves main.
With vertical sync a game that keeps to the refresh rate leaves core 1 room and loses nothing.
The benchmark records main's share of a CPU over each run (`MAIN` in `mister_bench.sh`), but over
the whole run, loading and menus included, it moves by 1 to 5 points only (36 to 58 %); main's
share while a game keeps core 1 full is the number that matters for the input.

## The threads' placement (2026-11-10)

SDL's audio thread started on core 1 (`ports/runtime`'s SDL, `SDL_mraudio.c`), beside the driver
thread and MiSTer's main, so that core 0 would be the game's. In OpenLara (Tomb Raider) that made
core 1 the limit: the game mixes its sound with reverb in SDL's callback, 24 % of a core, while
its game thread left core 0 half idle. The driver thread now places the threads that can run on
either core (`src/thread.c`, `place_threads`): the copy thread as before, SDL's audio threads
(`SDLAudio*`) and its timer thread (`SDLTimer`, where Serious Sam mixes). Every half second, at a
swap, it adds up the CPU time each core's threads of the process took since the last time (a
thread allowed on both cores counts for neither), counts a tenth of core 1 for main (its polling
loop yields to the driver's threads at nice -10 but keeps about that: 7.5 to 10 % measured), and
moves a thread, the largest first, when the other core with it would still be less busy than its
own core is now by more than a tenth. The cores' idle time cannot tell this: main's loop fills
core 1 whenever nothing else runs. `PND_AUDIO_CORE=N` puts SDL's threads on core N and leaves
them there; the statistics (`PND_STATS`) name the audio thread's core.

OpenLara live (Vilcabamba's start, 960 × 540, no vertical sync, 40 s each, two rounds):

| SDL's audio | Frame time | Game thread | Driver thread | Audio | Main |
|---|---:|---:|---:|---:|---:|
| core 1 (`PND_AUDIO_CORE=1`, as before) | 17.74, 17.62 ms | 46 % | 69 % | 24 % | 7.5 % |
| core 0 (`PND_AUDIO_CORE=0`) | 14.16, 13.93 ms | 52 % | 94 % | 30 % | 10 % |
| placed by the driver | 13.93, 14.05 ms | 52 % | 95 % | 30 % | 10 % |

56.5 → 71.5 fps, and the driver finds core 0 by itself. The audio thread takes more time on
core 0 (30 % of it against 24 % on core 1), and core 1 is still the limit, now the driver thread
alone. The quick benchmark against the build before, at 640 × 480 and 1024 × 768:
every game within its runs' scatter (-1.0 to +1.7 %; Warzone at 1024 × 768 -3.0 %, one run of
two off, its audio on core 1 all along). Where the driver put the audio thread: Quake II,
Half-Life and Quake III at 1024 × 768 on core 0; Serious Sam, Warzone and Elite Force at
640 × 480 on core 1 (their game threads the busier); Descent 2 and Quake III at 640 × 480 on
either, in turn (their cores near even, the thread small).

**The thread that draws stays on core 0.** OpenJK (Jedi Outcast, Jedi Academy) sets its process's
cores after the start (`com_affinity`, all cores by default), which undid the driver's pin: the
placement counted the game's thread for neither core and moved the audio thread onto core 0, beside
a game thread at 88 % of it. The driver thread now pins it to core 0 again whenever it finds it
elsewhere. Jedi Outcast from a save (outside Kejim's outpost, `pinedrabench`, 640 x 480): 25.6 ->
23.5 ms a frame (39.1 -> 42.6 fps), the game thread from 88 to 99 % of core 0, the audio on core 1.

## Open: the waits for the core cost CPU (2026-11-01)

Found in the full pass of 2026-11-01 (`BENCHMARKS.md`), not worked on yet. The driver thread waits
for the core by polling: `usleep(20)` between reads of the fence (`dev_fence_wait`), `usleep(50)`
between reads of the ring's head (`ring_wait`), `src/dev.c`. The core cannot interrupt the
ARM without a kernel module, so the polling stays; what it costs:

- **About 0.33 ms of CPU for every ms of waiting**, in all five games with timedemos or demos
  (the driver thread's own CPU time from its statistics, 640 x 480 against 1920 x 1080: Quake III
  10.3 -> 27.1 ms a frame while its wait grew 0.5 -> 56.3 ms; Quake II 0.34, Half-Life 0.35,
  Descent 2 0.35, Serious Sam 0.33). The pass without the thread shows the same ratio in the
  game's thread; the thread made the waits longer (the driver thread, ahead of the core, waits
  where the game's thread used to work).
- **perf does not see it.** Quake III at 640 x 480: perf 9.1 ms a frame for the driver thread,
  its statistics 8.9; at 1920 x 1080 perf 14.6, the statistics about 25. perf's samples come from
  a timer interrupt and miss the short runs that start right after one, which the polling is made
  of. The thread's CPU clock has steps of 10 us or less: not an artifact.
- **What it costs besides CPU time:** core 1's time (MiSTer's main, SDL's audio and at times the
  copy thread run there), and the copy thread's placement, which reads the threads' CPU time:
  at 1920 x 1080 the polling makes core 1 look the busier and the copy thread goes to core 0.

The idea: short sleeps at the start of a wait (a short wait stays quick), longer ones once it has
lasted (or sleeps from the core's progress: the frame's remaining tiles, the ring's head speed).
The risk is noticing the end late and leaving the core idle; the quick benchmark shows both. The
gain in frames is uncertain and likely small: where the games wait long the GPU is the limit;
the candidates are the sizes where the frame is 1 to 1.5 ms longer than the core's (Serious Sam,
Half-Life and Quake II at 1024 x 768 and 1280 x 720).
