# Pinedra core: internal data formats and the MiSTer integration

Informative. SPEC.md defines behaviour; this document fixes what SPEC
leaves to the implementation (SPEC §4.2: "the MiSTer integration fixes [the
memory map] in core/"): the binary layout of the bin heap, the records and
the state snapshots the GPU writes and reads in DDR, the frame descriptor
that starts a frame, and the memory map on the DE10-Nano. None of it is
visible to an application. `model/pinedra/hwimage.py` writes and reads
these formats from the reference model's binned frame, so every format
here has an executable definition and a round-trip test.

All structures live in DDR, are little-endian, and are read as 64-bit
words (the MiSTer DDRAM port's beat). "Word" below means a 64-bit word.

## 1. Frame descriptor

What the tile renderer needs to render one binned frame. 8 words, 64-byte
aligned.

| Word | Bits | Field |
|---|---|---|
| 0 | [31:0] | magic `0x46524D50` ("PMRF") |
| 0 | [63:32] | frame number |
| 1 | [31:0] | color framebuffer base (byte address, 64-aligned) |
| 1 | [47:32] | framebuffer width in pixels |
| 1 | [63:48] | framebuffer height in pixels |
| 2 | [31:0] | framebuffer stride in bytes (multiple of 64) |
| 2 | [32] | multisample: 1 = two samples per pixel (four until SPEC D29) |
| 2 | [33] | discard: tiles start with color 0, no load (SPEC §4.3, `FRAME_END` A bit 0) |
| 2 | [34] | off-screen: the finished frame is not handed to the screens (SPEC §4.3, `FRAME_END` A bit 1; `core_top.sv`) |
| 3 | [31:0] | tile table base (byte address, 64-aligned) |
| 3 | [47:32] | tiles in x |
| 3 | [63:48] | tiles in y |
| 4 | [31:0] | state table base (byte address, 64-aligned) |
| 5 | [31:0] | fence address (byte address, 4-aligned); 0 = none |
| 5 | [63:32] | fence value, written when the frame is complete |
| 6–7 | | reserved, 0 |

## 2. Tile table and tile lists

The tile table has `tiles_x × tiles_y` 32-bit entries, row-major
(`index = ty · tiles_x + tx`). Entry = byte address of the tile's first
list chunk, or 0 for a tile with no records (the tile is not touched: not
loaded, not written, SPEC §4.3).

A list chunk is 64 bytes, 16 × 32-bit entries: entries 0 to 14 are the
records in submission order, each the record's byte address (64-aligned)
with its length in 64-byte lines in bits [3:0] (as in its header, §3.1), so
the renderer reads a record in one burst; 0 ends the list. Entry 15 is the
address of the next chunk (0 = none). The binner allocates chunks from the
bin heap; a tile's list is the chain.

## 3. Records

Records are 64-byte aligned and a whole number of 64-byte lines long. A
record is written once to the bin heap and referenced from every tile it
touches. (A core built with the binner's tile test, `BINNER_TILE_TEST`, lists a
triangle record only in the tiles of its box that its edges do not all leave: a
tile wholly outside one edge gets no entry; `rtl/core/binner.sv`.) Word 0 is the header; its `kind` selects the layout.

### 3.1 Header (word 0)

| Bits | Field |
|---|---|
| [3:0] | kind: 0 triangle, 1 clear |
| [7:4] | length in 64-byte lines |
| [15:8] | triangle: [8] stage 0 textured, [9] stage 1 textured, [12:10] top_left bits of edges 0..2; clear: [10:8] buffer mask (color, depth, stencil) |
| [31:16] | state snapshot index (§4) |
| [43:32] | triangle: bounding box x0 (pixels; R_x = x0 · 256) |
| [55:44] | triangle: bounding box y0 (R_y = y0 · 256) |
| [63:56] | reserved |

### 3.2 Triangle record

| Word | Content |
|---|---|
| 0 | header |
| 1 | [11:0] bounding box x1, [23:12] y1 (exclusive); [31:24] E_w; [63:32] 0 (until SPEC D28 the colors' exponents E_r, E_g, E_b, E_a; class A has none) (signed 8-bit exponents, SPEC §9.3.5) |
| 2 | [7:0] E_fog; [15:8] E_s0, [23:16] E_t0, [31:24] E_s1, [39:32] E_t1 |
| 3, 4, 5 | E_0(R), E_1(R), E_2(R): 64-bit two's complement (|E| < 2^47) |
| 6, 7, 8 | edge e: [31:0] dEdx_e, [63:32] dEdy_e, 32-bit two's complement (24 significant bits) |
| 9 + 3p .. 11 + 3p | plane p: C0, C1, C2, each 64-bit two's complement (48 significant bits) |

Planes in order: p = 0 z, 1 w, 2 r, 3 g, 4 b, 5 a, 6 fog, then s0, t0 if
stage 0 is textured, then s1, t1 if stage 1 is. An untextured triangle
is 30 words (4 lines), one textured stage 36 (5 lines), two stages 42
(6 lines); the rest of the last line is 0. The renderer reads a record in
whole lines and drops the rest of the last one as it arrives (the header
gives the length); it keeps the words in groups of three, a plane a group,
and takes one group a clock.

One 48-bit coefficient per 64-bit word costs about 30 % more bin traffic
than a packed layout; the measured DDR port (TIMING.md §4) has the room,
and the unpacked layout needs no gearbox in the record reader. Packing
is the first lever if bin traffic ever matters.

### 3.3 Clear record

One line: the header (kind 1, buffer mask, state snapshot index); the
scissor rectangle, clear values and write masks come from the snapshot.

## 4. State snapshots

The state table holds one 256-byte entry per snapshot (SPEC §7.3: the
register file as it was when the draw or clear was issued, plus the bound
texture descriptors):

| Words | Content |
|---|---|
| 0–15 | registers 0x00–0x1F, two 32-bit registers per word (register 2i in [31:0], 2i+1 in [63:32]) |
| 16–19 | texture descriptor of stage 0 (8 × 32-bit, SPEC §8.1), or 0 |
| 20–23 | texture descriptor of stage 1, or 0 |
| 24–31 | reserved, 0 |

A new snapshot is written whenever a draw or clear follows a register or
texture change; consecutive draws with unchanged state share one.

The renderer keeps four snapshots in flight (state slots, taken in
turn). Every pixel carries its record's slot, and the tables that hold
state per pixel (fog and alpha test, the tile lanes, the texture unit's
descriptors, environments and level bases) have an entry per slot. The
record reader reads a snapshot ahead, as soon as the header of a record
whose snapshot index differs from the record's before it has arrived (in
the stream order, so exactly for the records at which the sequencer changes
state), into a FIFO of its own. The sequencer takes it into its copy beside
the record's words (nothing in flight reads that copy) and waits only until
the next slot, the oldest, is free, that is until the stepper holds none of
that slot's records and the lanes have retired its last pixel; then the
snapshot goes into that slot's tables while the pipeline goes on with the
others, and the texture level bases follow, one level a clock, up to the
last level either stage's descriptor allows (the texture unit never reads
beyond it). A clear still drains the pipeline (it works on the
tile buffer directly), unless it merges into the tile's start value (see
below).

The tile buffer holds two tiles, and tiles with records take the two
buffers in turn; every pixel carries its buffer too. A tile's end waits for
nothing: the next tile's records follow at once. A tile starts once the
tile before the last one has left the buffer it takes. It starts without
writing the buffer: each entry keeps the generation of the tile that last
wrote it, and an entry of an older generation reads as the tile's start
value (the fresh tile, or that merged with a clear of the whole tile).
While no triangle of the tile has been loaded and no clear has swept it,
every entry reads as that start value, so a further clear of the whole
tile merges into it as well and writes nothing: Descent's color clear and
depth clear (two packets) cost the tile no sweep. Once a finished tile's
last pixel is written, the resolve reads its
entries between the lanes' pixels and hands them to the write engine. At
a frame's start every entry of both buffers is marked unwritten, so a
frame may take up to 1,023 tiles per buffer (2,046 in all; 1080p has
2,040). A tile that loads the framebuffer drains the pipeline first, as a
clear does.

Quads are rejected by depth before the stepper (SPEC §9.10.8): a copy of
the tile buffer's depth, each pixel's deepest sample with its generation,
follows every write of the lanes, and the walker drops a quad whose four
pixels all fail the depth test against it, as it drops a quad outside an
edge (one clock, no pixel, no texture pass). The record's depth is bounded
below by one value, the depth plane's minimum over its box in the tile. The
copy lags the pixels in flight, so this is only done where those pixels
can only lower the depth: for LESS and LEQUAL, with the stencil test off or
keeping the stencil on both of its failures, and not for the rest of a
tile once one of its records has a depth function that could raise the
depth. The first quad of each row and record is never rejected this way
(the walker reads the copy for the next quad of the row while it holds the
current one).

## 5. Memory map on the DE10-Nano (MiSTer)

The core owns the top of the HPS SDRAM window that MiSTer leaves to cores
(byte addresses as the ARM sees them in /dev/mem):

| Range | Size | Use |
|---|---|---|
| 0x3000_0000 – 0x307F_FFFF | 8 MB | framebuffer 0 (up to 1920 × 1080 × 4) |
| 0x3080_0000 – 0x30FF_FFFF | 8 MB | framebuffer 1 |
| 0x3100_0000 – 0x3100_FFFF | 64 KB | control: frame descriptors, fences (the driver's at 0x3100_1000, its reads' at 0x3100_1010, SPEC D41), input ring (0x3100_2000), probe results |
| 0x3101_0000 – 0x317F_FFFF | ~8 MB | vertex data of the game-frame tests (`sim/core_ring/gen_trace_ring.py`) |
| 0x3180_0000 – 0x318F_FFFF | 1 MB | command ring (the driver's, 256 K words) |
| 0x3200_0000 – 0x337F_FFFF | 24 MB | vertex buffers: three of 8 MB, one per frame in flight (host); a frame whose vertex data outgrows its buffer takes the other two once the frames before it are done (driver 0.5.27, SPEC D34) |
| 0x3380_0000 – 0x33FF_FFFF | 8 MB | framebuffer 2 |
| 0x3400_0000 – 0x34FF_FFFF | 16 MB | bin heap up to identity level 13: tile table, chunks, records, state table (GPU), two halves of 8 MB (the driver's default; with `PND_BIN_MB` up to 32 MB, to 0x35FF_FFFF, the texture heap starting behind it). From level 14 the bin heap lies below the window (next table) and these 16 MB are the texture heap's (184 MB from 0x3400_0000); when another program maps the memory below, the bin heap stays here, 32 MB, the texture heap behind it |
| 0x3500_0000 – 0x3F7F_FFFF | 168 MB | texture heap (host) |
| 0x3F80_0000 – 0x3FFF_FFFF | 8 MB | framebuffer 3 |

From identity level 14 (core 1.0.1) the bin heap lies below the window, in
memory that nothing else on the MiSTer uses: Linux ends at 511 MB (MiSTer's
kernel line has `mem=511M` and reserves the rest), MiSTer's main maps its
framebuffers at 0x2200_0000 (24.9 MB, three of 1920 × 1080 × 4), and no
other program maps anything there (every process's mappings read on the
device, 2026-11-18). MiSTer gives cores no claim to it (they get
0x3000_0000 and up; the 256 MB below are main's and the framework's by
MiSTer's convention), so that it is free is an observation: the driver
looks at every program's mappings when it starts a session and keeps the
bin heap in the window when another program maps any of it (driver 0.5.26).
Only the core writes and reads the bin heap, so the driver needs no
mapping of it:

| Range | Size | Use |
|---|---|---|
| 0x2400_0000 – 0x2FFF_FFFF | up to 192 MB | bin heap from level 14: `PND_BIN_MB`, 16 to 192, 128 by default, ending at 0x3000_0000 (128 MB: 0x2800_0000 – 0x2FFF_FFFF) |

The command ring and the vertex data may live anywhere in the FPGA's half
of the SDRAM; the bin heap layout is in §6. The ARM driver (`driver/`,
`driver/src/dev.h`) uses the map above. For the bring-up doorbell the host
fills a heap itself from a model-generated image (`tools/core/`).

## 6. Control block

`rtl/core/cmd_proc.sv` is the host interface. MiSTer gives Linux no other
path into the core than DDR, so the host talks to it through a control
block at `0x3100_0000` that the core polls; all words are 64-bit and
little-endian.

| Offset | Written by | Content |
|---|---|---|
| 0x00 | host | doorbell for host-binned frames: [31:0] frame descriptor address, [63:32] frame number |
| 0x08 | core | status after each frame: [31:0] frames rendered, [63:32] cycles of the last frame |
| 0x10 | core | identity after reset: [31:0] `0x52444E50` ("PNDR"), [63:32] version (3: with the input ring; 4: with the display word at 0x2008; 5: with the status word at 0x2010; 6: frames shown in order, 0x30 [32], and the framebuffer shown in 0x2008 [63:32]; 7: the daemon's hello, 0x30 [63:33], and main's info box when no program is there (the box gone in 0.7.2); 8: the analog picture's position from the OSD, a test build only; 9: the analog picture's position at 0x48, §7; 10: texture format 8, a framebuffer bound as a texture, SPEC §8.2 and D25; 11: waiting for a frame, 0x50 and 0x2008 [18:17], below; 12: the interlaced modes' lines mixed, 0x48 [17:16], §7; 13: core 1.0.0, two samples a pixel, colors screen-linear and two texture stages a clock, SPEC D28 and D29, nothing new for a driver to do; 14: core 1.0.1, the bin heap's records by 22-bit line offsets, a half up to 256 MB, 0x28 and the layout below, SPEC D33; 15: core 1.1.0, the core's own version at 0x58, SPEC D37; 16: core 1.2.0, the OSD's lines hidden and options held by the ARM, 0x60 and 0x68; 17: core 1.3.0, the OSD's pulsed lines kept at 0x2018; 18: core 1.4.0, the refresh a program asks for at 0x70 and 0x78; core 1.4.1 too, the texture cache faster, nothing new for a driver to do; 19: core 1.5.0, the OSD's Video page: 0x48 written 0 after reset, the position and the flicker filter from the option word while 0x48 has no tag (§7), the aspect's "Full screen" (option bit 7); 20: core 1.6.0, MiSTer's pads 1 to 5 as players 2 to 6; 21: core 1.6.3, the framework takes the 15 kHz pixels where the scanout names them, so a line half a pixel longer (an odd ld, §7) keeps its length on the analog pins: a driver gives odd ld at 15 kHz from this level only) |
| 0x18 | core | [31:0] packets executed, [32] bin heap overflow, [33] unknown opcode seen. Up to identity level 13 the overflow flag stays set until the core is reset; from level 14 it is cleared when the core takes a new session, so a session's status words (the first written before its epoch is acknowledged) carry only its own overflows |
| 0x20 | host | [31:0] `CMD_BASE` (bytes, 64-aligned), [63:32] `CMD_SIZE` (words, power of two, at least 16) |
| 0x28 | host | [31:0] `BIN_BASE` (bytes, 64-aligned), [63:32] `BIN_SIZE` (bytes; two halves, one per frame in flight; each half more than 0x104000 + the records' and chunks' room, the driver gives at least 16 MB). From identity level 14 up to 512 MB (a half of 256 MB: records are placed by 22-bit line offsets; a larger size counts as 512 MB); before it at most 32 MB (the binner addressed a half's records and chunks by 18-bit line offsets, 16 MB, and larger halves wrapped). The driver: from level 14 128 MB below the window by default, `PND_BIN_MB` 16 to 192; before, 16 MB at 0x3400_0000, up to 32 (§5) |
| 0x30 | host | [19:0] `CMD_TAIL` (word index), [31:20] epoch; [32] frames shown in order (§5), set by the driver while its vertical sync is on, taken at every poll; [63:33] the daemon's hello (`ports/launcher/pinedrad.sh`): a new value at every load of one of Pinedra's cores, bit 32 kept. A change of these bits since the core's first poll, a ring session or a host-binned frame tells the core a program is there; until 0.7.2 the core then asked main for its info box after 5 s, every 5 s (`fpga/Pinedra_MiSTer.sv`); since 0.7.3 it asks for nothing (`alive` stays, unused) |
| 0x38 | core | [31:0] `CMD_HEAD` (word index), [63:32] epoch acknowledged |
| 0x40 | core | written with 0x18: [31:0] clocks the core's DDR port made a request wait since reset (how busy the memory it shares with the HDMI scaler and the ARM is; two readings a known time apart give the share), [47:32] scanout underruns since reset (saturating), [63:48] frames that waited for their framebuffer to leave the screen (§5; saturating) |
| 0x48 | host | the analog picture's position (§7, "Position"): [4:0] H, 2 pixels right a step, [12:8] V, a line down a step, two's complement; taken at every poll, the first after reset too, while [63:32] is `0x534F5041` ("APOS"), else no move (another core's memory, or none written since power-on); from identity level 19 (core 1.5.0) written 0 after reset as 0x60, and without the tag the position and [17:16] come from the option word (§7, "The OSD's Video page"). Written by the daemon at every load of one of Pinedra's cores from Pinedra Collection's setting, and by Config as it changes (the driver's `pnd_gl_position`); low word first. [17:16], under the same tag: the interlaced modes' lines mixed against their flicker (§7, "Lines mixed against flicker"): 0 not, 1 three parts to one, 2 half and half |
| 0x50 | host | waiting for a frame (below, "Waiting for a frame"): [23:0] the longest time from one refresh of HDMI to the next, in clocks of the core (10 ns), while [63:32] is `0x54494157` ("WAIT") and it is not 0; anything else: no waiting. Taken at every poll, the first after reset too. Written by the driver (`dev_frame_wait`); low word first |
| 0x58 | core | the core's own version, written after reset right after 0x10 (identity level 15 on, core 1.1.0): [15:0] PATCH, [31:16] MINOR, [47:32] MAJOR, [63:48] the core clock in MHz in the 125 MHz core (125; `doc/FRAMEWORK_INTERFACE.md` section 29), 0 in every 100 MHz core, as in all before (`core_top.sv`'s `VER_*` and `CLK_MHZ`, the same as its OSD's V line: `fpga/mkconfstr.py` refuses a compile where they differ). A program reads it only from level 15: an older core does not write it, and the memory keeps what the core loaded before left there. SPEC D37 |
| 0x60 | host | the OSD's lines hidden (identity level 16, core 1.2.0): [15:0] the mask main asks the framework for (command 0x2E; the lines' `H` and `h` flags in `fpga/confstr/*.txt`), while [63:32] is `0x45444948` ("HIDE"); anything else: none hidden. Taken at every poll. The core writes 0 here after reset, with 0x10: the memory outlives a core, and a mask one program left must not hide the lines of the next core loaded. Pinedra's daemon sets bit 0 for Pinedra Collection and the collection's games (`ports/launcher/pinedrad.sh`): their analog video lines are Pinedra Collection's (Settings, Display); and bit 1 for Pinedra Collection itself (core 1.3.0's string): its OSD has no "Quit to Pinedra Collection" (0x2018) |
| 0x68 | host | options the ARM holds (level 16): [15:0] values, [31:16] which of the option word's bits 15:0 are held, while [63:32] is `0x444C4F48` ("HOLD"); anything else: none. While a held bit differs from its value, the core asks the framework to take its option word with that bit set (`doc/FRAMEWORK_INTERFACE.md` section 23; main then reads the word back, command 0x29), once and then not again for 41 us. Taken at every poll, written 0 after reset as 0x60. The daemon holds bits 6:1, Pinedra Collection's analog video settings, for the collection |
| 0x70 | host | the refresh a program asks for (identity level 18, core 1.4.0; §7, "Refresh set by a program"): the table's entries for 480p [15:0], 480i [31:16], 240p [47:32] and 576i [63:48], each [8:0] periods of the 25 MHz video clock added to every line and [15:9] lines added to every field, two's complement |
| 0x78 | host | ... 288p's entry [15:0], and [63:32] `0x4E414353` ("SCAN") for both words; anything else: every mode's own timing. Taken at every poll, from the next field on. The core writes 0 to both after reset, as to 0x60: a program's rate leaves with its core. A program writes the tag last (and clears it first), so no table half written is taken |
| 0x100 | host | frame descriptor used by `tools/core/run_frame.py` |
| 0x140 | core | fence word of that descriptor |
| 0x180 | core | frame descriptor of the last `FRAME_END` (§1), written once the frame before it has finished rendering |
| 0x1000 | host | the driver's fence page |
| 0x1008 | host | [31:0] the driver's owner claim: the program that opened the core last writes its own value; one that finds another's leaves (status 75) before its next submit or texture store, or in a wait (`driver/src/dev.c`) |
| 0x2000 | core | input: [31:0] events written (n) |
| 0x2008 | core | display (the vertical sync): [15:0] the screen's blanks or fields counted (mod 65536; one count whichever screen is followed since core 1.4.0, before it each screen's own, so the count jumped when the OSD's "VSync follows" changed), [16] 1: HDMI, 0: the scanout, [17] 1: the output stage waits for frames when asked (our own framework's; `hdmi_waits`), [18] 1: it is asked to (0x50 holds a time), [63:32] the framebuffer that screen took at it (what it shows until its next); written at every HDMI blank, or every field of the scanout when the OSD's "VSync follows" says so (HDMI's blanks go on with the TV off) |
| 0x2010 | core | the OSD's options: `hps_io`'s `status[63:0]` (`O[63:0]`), written after reset and whenever it changes; bits 24:7 are the Video page's from core 1.5.0 (§7, "The OSD's Video page"; bits 24:20, the visible area, read here by the driver), a game's own lines would use bits 25 and up |
| 0x2018 | core | the OSD's pulsed lines (identity level 17, core 1.3.0): bit i flips each time `status` bit i rises, written after reset (0) and whenever it changes, as 0x2010. Main's `R` and `T` lines set their bit and clear it within microseconds, which a program polling 0x2010 misses; here such a line leaves its mark until it is chosen again. Pinedra's games have "Quit to Pinedra Collection" at bit 63 (`fpga/confstr/pinedra.txt`), which Pinedra's daemon watches (`pinedrad.sh`, `quit_check`: bit 31 of the word at 0x201C) |
| 0x2800 | core | input ring: 256 entries, event i at 0x2800 + 8 × (i mod 256) |


The core polls 0x00 to 0x78 every 4,096 clocks (41 µs at 100 MHz) while it
has nothing to do. The values present after reset are recorded, not acted
on, so nothing left in DDR by an earlier session starts work; only the
position (0x48) is taken at once, so a core load shows the picture where
it was.

**Command ring (SPEC §7.1).** A new epoch starts a ring session: the core
reads `CMD_BASE`, `CMD_SIZE`, `BIN_BASE` and `BIN_SIZE`, sets every
register to its reset value (SPEC §7.3), sets `CMD_HEAD` to 0 and
acknowledges with 0x38. When the last session stopped in the middle of a
frame (its program was killed between two `FRAME_END`s), the core first
drops that frame: the binner's frame end clears the tile lists, nothing
renders. It then executes packets up to `CMD_TAIL` and
writes `CMD_HEAD` back (with 0x18) whenever it has caught up. The host
obligations:

- Epoch and tail share one 32-bit word, so one store of the ARM changes
  both; the host never writes them separately.
- `CMD_TAIL` always sits at a packet boundary; the core does not poll in
  the middle of a packet.
- Packets never cross the end of the ring: NOPs pad it (SPEC §7.1); ring
  words up to `CMD_HEAD` may be reused, one word stays free.
- A host-binned frame (doorbell) is only rung while no ring work is
  pending.

**Execution.** `DRAW` goes to the vertex fetch, one draw at a time, with
the draw context (scissor, cull, polygon offset, framebuffer size, state
snapshot index). `CLEAR` waits until setup has drained and gives the
binner a clear record. `FRAME_END` waits until the frame is binned, has
the binner write the tile table, waits until the frame before has finished
rendering, writes the descriptor at 0x180 and starts the tile renderer.
Then it goes on with the next packets (SPEC §4.3, D19): the next frame is
binned into the other half of the heap while this one renders, and its
`FRAME_END` waits for it. `FENCE` writes its value at once when no frame
is rendering; behind a rendering frame it goes into a queue of four, and
when the frame is done the processor writes the status word (0x08) and
then the queued fences, in order. While a frame renders the processor
still polls the control block (every 4,096 clocks), so the host can add
packets; a new epoch or a doorbell waits until no frame is rendering, and
meanwhile the core executes nothing (the tail in the new epoch's word is
the new session's). A
`DRAW` or `CLEAR` that follows a register or texture change first writes a
state snapshot; the indices restart every frame.

**Input (`rtl/core/input_bridge.sv`).** MiSTer's main program takes every
keyboard, mouse and gamepad for itself and passes them to the core through
`hps_io`; a Linux program beside it gets none of them. The core writes each
`hps_io` event into the ring at 0x2800, then the count at 0x2000; an entry
is [63:48] i mod 65536, [47:44] type, [31:0] payload:

| Type | Event | Payload |
|---|---|---|
| 1 | key | `ps2_key[9:0]`: [9] pressed, [8] E0 prefix, [7:0] PS/2 set 2 code |
| 2 | mouse packet | [7:0] PS/2 status (buttons, X and Y sign), [15:8] dx, [23:16] dy (up positive), [31:24] wheel (towards the user positive) |
| 3 | joystick 0 buttons | `joystick_0`: [0] right, [1] left, [2] down, [3] up, [4..11] A B X Y L R Select Start |
| 4 | joystick 0 sticks | [7:0] left x, [15:8] left y, [23:16] right x, [31:24] right y, −127 to 127 |
| 5, 7, 9, 11, 13 | joystick 1 to 5 buttons | MiSTer's pads 1 to 5, players 2 to 6 (identity level 20, core 1.6.0: main's commands 0x03, 0x10 to 0x13), type 3 + 2 p, as type 3 |
| 6, 8, 10, 12, 14 | joystick 1 to 5 stick | one stick of pad p (main's 0x1A, 0x3D), type 4 + 2 p: [7:0] x, [15:8] y, −127 to 127, [16] 1 the right stick (a pad's event per stick: the framework keeps no state per pad, `doc/FRAMEWORK_INTERFACE.md` section 27) |

A reader starts at the count it finds, reads the entries up to the
current count and checks each entry's sequence number (an entry not yet
in memory has the old one); a count more than 256 ahead means it lost
events. The bridge shares the scanout's DDR port: it writes only while the
scanout has no read waiting. The ports' SDL2 (`ports/runtime`) reads the
ring.

**Bin heap layout.** The heap is two halves of `BIN_SIZE` / 2 (rounded
down to 64 bytes), and frames take them in turn, the first frame of a
session the lower one. Offsets from the half's start:

| Offset | Content |
|---|---|
| 0x000000 | state snapshots, 256 bytes each (§4), up to 4,096 per frame |
| 0x100000 | tile table, 4 bytes per tile, up to 2,048 tiles (1920 × 1080 has 2,040) |
| 0x104000 | list chunks, upwards, at most to 16 MB (0x100_0000) |
| ... | free |
| `BIN_SIZE` / 2 downwards | records, from the half's end down |

The binner keeps each tile's list state on chip (first chunk, current
chunk, entries used: 40 bits per tile, the chunks as 18-bit 64-byte line
offsets from the half's start), so a record reference costs one write beat
and a new chunk eight. The records are placed by a 22-bit line offset that
never goes into that table: from the half's end down, while the chunks
grow from 0x104000 up, and the free lines between them are counted in one
register, so a record's fit is a 4-bit length against it. A record that
does not fit, or a chunk that does not (no free line, or past 16 MB), sets
the overflow flag in 0x18 and is dropped; the spill path of SPEC §9.4 is
not implemented. Identity levels up to 13 bump-allocated records and
chunks together from 0x104000 by one 18-bit pointer, which ended a half at
16 MB (and wrapped beyond it: a heap of 40 MB hung the core); the table's
width stayed the same for level 14, since all 553 RAM blocks of core 1.0.0
are in use. The list entries themselves are 32-bit byte addresses, as
before.

**Ordering.** The core relies on the HPS SDRAM controller returning, for
a read on the core's port, data written earlier on the same port: the
renderer reads records, chunks, the tile table and the descriptor that
the binner and the command processor wrote shortly before.

Every DDR address the core issues is forced into bytes `0x2000_0000` to
`0x3FFF_FFFF`, the half of the SDRAM MiSTer leaves to the FPGA, so no
command stream or descriptor, however corrupt, can make the core write
into Linux's memory.

The framebuffer shown on HDMI (and on the analog port, §7) is the one
named by the descriptor of the last finished frame (32 bits per pixel,
`FB_FORMAT = 5'b10110`: bytes B, G, R, x in memory, which is our
`0xAARRGGBB` little-endian word).

**Framebuffers on screen.** Neither output switches at once: the
framework's scaler takes `FB_BASE` at its vertical sync, the scanout at
the end of a field's active lines, and each reads the framebuffer it took
until its next blank. A frame drawn into a framebuffer one of them still
reads tears on screen (tiles of the new frame above those of an old one),
so the command processor starts a frame's tile rendering only once its
framebuffer has left both screens (`core_top.sv`, `fb_hold`): it is not
the one the scaler took in its last blank, not the scanout's for this
field, and not the base about to be taken. A base that changes while the
scaler's blank (`FB_VBL`) lasts waits for its end, so the scaler never
samples a base in the middle of a change and the core knows which one it
took. Frames that all draw into the framebuffer shown (one framebuffer)
never wait. Blanks that stop for 84 ms (the scaler frozen, no HDMI) end
the waiting for HDMI. The driver takes four framebuffers in turn, so a
frame draws into the one of four frames before. Each screen holds the
framebuffer it took for a whole refresh, at a phase of its own, so that one
can still be on a screen only if the two frames before took less than one
refresh together (above about 120 fps). With three, one frame faster than
a refresh was enough, and fast frames waited often (`BENCHMARKS.md`,
2026-10-31). `+0x40` counts the frames that waited.

**Vertical sync.** At every blank of HDMI, or every field of the scanout,
the input bridge writes that screen's count of refreshes to `0x2008` (§6),
from the blank's start (the scaler takes a new base in it). Which screen
is the OSD's choice ("VSync follows", HDMI by default): HDMI's blanks go
on with the TV off, so the core cannot tell which screen someone watches,
and the scanout counts while HDMI has no blanks. The driver's swap interval
(`pnd_gl_swap_interval`, SDL's) waits for those refreshes (driver/README.md).

**In order.** The driver's vertical sync starts each frame at a refresh, and
a screen shows the last frame finished when it takes a base. A frame that
takes about one refresh from its start to its end then finishes now just
before a refresh, now just after: the screen shows the one before again,
and at the next refresh two have finished, so one is never shown. Quake II's
frames did so in a scene on the device (2026-11-06, `driver/tools/framepace.c`):
1199 frames in 20 s, one per refresh, yet in 312 refreshes no frame finished
and in 312 two did: a frame repeated, and one never shown, as often. With
`0x30` [32] set (the driver sets it while its swap
interval is on), a finished frame whose predecessor the screen the vertical
sync follows has not taken yet waits for that take (`fb_seen` in
`core_top.sv`) instead of taking its place, so each frame is shown, in
order, and such a scene settles at one refresh later. A frame finished
while one waits takes the waiting one's place (frames faster than the
refresh, which the vertical sync does not let through). Without the flag
(no vertical sync, the benchmarks) every frame is shown as soon as possible,
as before. The other screen takes whatever is current at its own phase.
Quake II's demo with the vertical sync, 30 s (1799 refreshes) on one core,
the flag cleared by hand and set (2026-11-07, the framebuffers the refreshes
took, `0x2008` [63:32]): at 640 × 480 98 frames skipped and 122 refreshes
showing the one before again without it, 5 and 23 with it; at 800 × 600 73
and 93 against 4 and 24. What is left follows the game's own pauses (3 to 5
refreshes without a new frame): as it catches up, frames finish faster than
the screen refreshes.

**Waiting for a frame (variable refresh; core 0.11.0, version 11).** A TV
with variable refresh shows a frame when it comes, within the range of
frame rates it follows. Our own framework's output stage can lengthen a
frame's vertical front porch line by line
(`doc/FRAMEWORK_INTERFACE.md` section 17; the old framework's cannot, and
`0x2008` [17] says which is there): it takes `fb_base` where the porch ends
and raises its blank level then, so the level's rise is still the take, the
refresh the driver's vertical sync counts. With a time in `0x50`,
`core_top` holds the porch (`hdmi_wait`) until a frame has been published
since the last take, or that time has passed since it: the frame is on the
screen as soon as it is finished, no sooner than the mode's own frame after
the one before, and a game slower than the time sees its last frame again
and its next one at the refresh after. Not while the vertical sync follows
the scanout, HDMI has no blanks or no frame has been shown yet. Everything
else stays: frames in order with the vertical sync (each is published once
the one before is taken, and taken at once), the framebuffers' rule above.

What the TV needs is not the core's: the driver tells it over the HDMI
transmitter's I2C (`driver/src/tv.c`: the FreeSync packet and the request
for its game mode) and switches the waiting on only after the mode has run
plain for some seconds (`driver/README.md`, `PND_VRR`). On an LG C1
(2026-11-14) the core and the stage did their part, each frame shown once
when it was finished, and the TV did not show it well: it takes lengthened
frames only after the mode's plain ones and in its game mode, follows a
steady or slowly changing rate, and moves the picture sideways or drops
out when the length changes from frame to frame. The driver's fixed frame
rates (`PND_HZ`) came of that; the waiting stays a trial.

## 7. Analog video (scanout)

HDMI shows the framebuffer through the framework's scaler (`FB_EN`),
whose output cannot drive a 15 kHz display. `rtl/core/scanout.sv` reads
the same framebuffer over the core's DDR port (arbiter master 5) and
drives the MiSTer analog port itself. Both outputs show the framebuffer
of the last finished frame: `core_top` takes base, size and stride from
the renderer when a frame completes, not when its descriptor is read
(and not in the scaler's blank, §5). Until the first frame after reset
both are black (`shown`: the scanout's colours, HDMI by `FB_FORCE_BLANK`,
under main's OSD, which stays visible): framebuffer 0 holds whatever was
in memory, white after power-on (seen 2026-11-07).

**Modes.** One OSD choice decides the scan rate: Auto is 31 kHz when
MiSTer.ini sets `forced_scandoubler` (a VGA monitor) and 15 kHz
otherwise. At 15 kHz the lines are interlaced when the framebuffer is
taller than a field (Auto) or as chosen, and the refresh is 60 or 50 Hz.
All modes are 640 pixels wide; the pixel clock is 25 MHz at 31 kHz and
12.5 MHz at 15 kHz, both derived from the 100 MHz core clock.

**Refresh.** Every line of a mode has the same length, so the refresh
is near 60 or 50 Hz rather than on it: 59.97 Hz at 480p and 480i (NTSC
runs at 59.94), 59.94 at 240p, 50.00 at 576i, 50.02 at 288p. HDMI follows
any of them: with `vsync_adjust=1` or `2` in MiSTer.ini, main sets the
HDMI pixel clock so that its frame takes as long as the scanout's field,
which the framework counts at 100 MHz, and the TV shows every frame once.
From 2026-11-06 to 11-07 the modes ran at 60.000 Hz within 2 ppm, so
that a 60 fps capture would never repeat a frame (at 59.97 Hz one every
33 s): a fixed number of lines per field were one pixel longer, spread
evenly. A 15 kHz CRT's line sync follows every line, and the long ones
shifted the lines after them by up to a pixel: a tester's Sony TV showed
every vertical edge jagged, MiSTer's OSD too, which is drawn on this
timing. On the TV itself nothing ever needed 60.000 Hz.

| Mode | Line (pixels) | Sync begin, end | Lines per field | Active | Vsync lines | Line rate, refresh |
|---|---|---|---|---|---|---|
| 480p | 794 | 653, 749 | 525 | 480 | 490–491 | 31.49 kHz, 59.974 Hz |
| 480i | 794 | 664, 722 | 263 / 262 | 240 | 243–245 | 15.74 kHz, 59.974 Hz fields |
| 240p | 796 | 664, 722 | 262 | 240 | 243–245 | 15.70 kHz, 59.937 Hz |
| 576i | 800 | 666, 725 | 313 / 312 | 288 | 290–292 | 15.63 kHz, 50.000 Hz fields |
| 288p | 801 | 666, 725 | 312 | 288 | 290–292 | 15.61 kHz, 50.018 Hz |

In 480i the two fields' vsync-to-vsync times differ by one line's half
(263 and 262 lines from one field's end to the next).

In the interlaced modes the field of the lower lines (`VGA_F1` = 1) has
one line less and its vertical sync starts and ends half a line earlier
(at pixel 397 or 400 of lines 242/245 or 289/292), which puts its lines
between those of the other field.

**Refresh set by a program** (core 1.4.0, identity level 18; 2026-11-24). An emulator shows its
system's frames at the system's own rate: 59.94 a second for a Naomi, a Dreamcast or an NTSC
console, 59.18 for a Neo Geo, 54.7 for some arcade boards, 50 for a PAL console. The control
block's 0x70 and 0x78 (§6) give the scanout a pair of numbers for each of its five modes, taken
with the mode at the end of a field's active lines (as the mode, the framebuffer's height and the
table stood three clocks before: the mode, its entry and its timing are worked out in three
registered steps, which one clock could not hold at 100 MHz):

- **ld**, periods of the 25 MHz video clock added to every line (signed). The framework samples
  the core's video with that clock, so a line is a whole number of its periods, as every line of
  a mode has the same length (above): at 31 kHz a period is a pixel, at 15 kHz half of one. An odd
  ld at 15 kHz makes the line half a pixel longer (or shorter) by a pause of the pixel clock's
  divider at the line's end: the pixel then on the outputs (the last but one of the back porch,
  blank) lasts 12 clocks. Up to core 1.6.2 the framework took a 15 kHz pixel every other period of
  an enable that ran free, and such lines came out a period longer and shorter in turn: on a CRT
  every other line stood half a pixel aside (vertical edges wobbled at 480i, stood jagged at 240p).
  From core 1.6.3 (identity level 21) the scanout names the period (`vid_pe`,
  doc/FRAMEWORK_INTERFACE.md section 28) and the lines keep their length; the driver (0.5.77) gives
  older cores whole pixels at 15 kHz, an even ld.
- **nd**, lines added to every field (signed; an interlaced frame gets twice as many, so its two
  fields keep their 263 and 262).

Time added goes in front of the syncs: the line sync starts ld pixels later, the field sync nd
lines later, so the back porches, and with them the picture's place on a CRT, stay as they are.
Time taken comes out of the front porches as far as they have room (480p: 7 lines and 8 pixels;
15 kHz: 16 pixels, 18 at 50 Hz, and no lines, their front porches being 2 and 3 lines), the syncs
moving earlier by it; the rest comes out of the back porches, and the picture moves by that much
(seen on a 31 kHz monitor on 2026-11-24: 480p at 62.5 a second, all of it from the back porch then,
17 lines higher). The scanout's blanking near the syncs
(above, "Position") applies as before. The rate of a mode with a line of `L + ld` periods (L = 794,
1588, 1592, 1600, 1602 for 480p, 480i, 240p, 576i, 288p) and `N + nd` lines a field (N = 525, 263,
262, 313, 312) is `25 MHz / ((L + ld) (N + nd))` a second, interlaced `50 MHz / ((L + ld) (2 (N +
nd) − 1))`. HDMI follows the scanout where MiSTer.ini has `vsync_adjust=1` or `2`: main sets the HDMI
clock by the fields the framework counts, which it reads again when the framework's "new mode"
signal changes. A change of the refresh alone changes no size, so the scanout pulses `vid_retimed`
(a `core_top` output) at the end of the active lines of a field whose line or field length differs
from the field before, and the framework toggles "new mode" with it as with a size change
(`doc/FRAMEWORK_INTERFACE.md` section 25).

The core checks none of it. The driver (`driver/src/scan.c`, `pnd_gl_set_refresh`, `PND_SCAN_HZ`;
driver 0.5.48) picks for each mode the pair nearest the rate within what CRTs take: line rates of
31.0 to 31.8 kHz and 15.3 to 16.0 kHz, back porches no shorter than the blanking after the syncs,
the 60 Hz modes for 53 to 63 a second and the 50 Hz modes for 47 to 53, so that a player's choice of
a 50 or 60 Hz TV mode holds. Rates come within 0.01 a second at 15 kHz and 0.02 at 31 kHz, real
systems' rates far nearer (59.94: 480p 522 lines of 799 periods, 59.9408; 480i 262 of 1595,
59.9387; 240p 261 of 1598, 59.9408). The scanout's bench (`sim/scanout`, the `scan_` cases) checks
the lines' and fields' lengths in clocks and every pixel against its reference with the table in
every mode; all zeros is the timing above, pixel for pixel.

**Scaling.** Any framebuffer up to 2048 × 2048 fills the whole active
area by nearest neighbour: output pixel X shows source pixel
⌊X · width / 640⌋, output line Y (counted over both fields when
interlaced) source line ⌊Y · height / L⌋ with L = 480, 576, 240 or 288
output lines per frame. 640 × 480 is shown 1:1 in 480p and 480i; the
host renders at the analog mode's size when the analog picture matters.

**Lines mixed against flicker** (core 0.12.0, version 12; 2026-11-14). A detail one
line high is in one field only and is lit 30 times a second (25 at 576i):
it flickers, and so does every hard edge from one line to the next. With
[17:16] of the control block's 0x48 (§6; the position's word and tag) not
0, every line of an interlaced field is mixed with the output line under
it, which is the other field's: three parts of the line to one of the next
(1) or half and half (2), per colour (3a + b + 2) / 4 or (2a + 2b + 2) / 4,
rounded down. The detail is then in both fields, at a quarter or half of
its brightness in the second one, and the picture loses that much of its
sharpness from line to line (it also sits a quarter or half of a line
lower, in both fields alike). "The output line under it" is by the scaling
above: output line Y + 1's source line ⌊(Y + 1) · height / L⌋, so a
framebuffer of another height than the mode's is mixed as it is shown; the
picture's last output line has none under it and is shown as it is. The
scanout fetches the line and the one under it one after the other, the
first into a buffer of its own (512 words, 1,024 pixels), and mixes as the
second arrives; the two-line buffer and the pixels' path are as without
it. That is two lines fetched for every line shown: as many words a second
as the 31 kHz mode reads. A framebuffer wider than 1,024 pixels is shown
unmixed (the buffer's size; a 15 kHz screen shows 640 pixels a line),
and so are the progressive modes, where no field alternates; 3 is no
setting and mixes nothing. MiSTer's OSD is laid over the picture after
the core and keeps its own lines. In the chip: about 100 ALMs and three
memory blocks (compiles with and without it on the same seeds: 37,464 to
37,581 and 37,539 to 37,628 ALMs, 499 to 502 blocks in MiSTer's framework;
36,167 to 36,259 and 480 to 483 in our own), the clocks met as before. On
the device, Doom at 640 × 480 and 100 frames a second with the analog
output at 480i: no line of the scanout came late in eight seconds each
without it, with 2 and with 1, in either framework (the control block's
0x40 [47:32]).

**The OSD's Video page** (core 1.5.0, identity level 19, 2026-11-30;
`doc/DISTRIBUTION.md`, "The Video page"). The option word's
bits 12:8 (H) and 17:13 (V) are the position below and bits 19:18 the
flicker filter's strength (3 taken as 0), whenever the control block's
0x48 has no tag: what a program's OSD sets, saved by MiSTer under its
core name (programs of others; Pinedra's titles have the lines hidden).
With the tag (the daemon's for Pinedra Collection and its games, the
driver's `pnd_gl_position` and `pnd_gl_crt_mix` while Pinedra Collection
previews a value) 0x48 wins, all three from it. The core writes 0x48 to 0
after reset, as 0x60, so a word one program wrote does not hold for the
next core loaded. Bit 7 ("Full screen") goes out as `core_top`'s
`pic_fill`: the framework then reports no aspect ratio for the picture
and MiSTer's scaler fills the HDMI mode with it
(`doc/FRAMEWORK_INTERFACE.md` section 26); the analog scanout does not
change. Bits 24:20, the visible area (100 % − the value, 80 % at most
20), are not the core's: the driver reads them at 0x2010 for a program
without `PND_SAFE` (Pinedra's titles get theirs from `settings.sh`).

**Position** (0.9.0, 2026-11-08). The control block's 0x48 (§6), H in
[4:0] and V in [12:8], two's complement, moves the analog picture 2 pixels
right and 1 line down a step: from 32 pixels left to 30 right and from 16
lines up to 15 down, as a TV's own position controls would, for a set whose
visible part is off the picture's centre. One setting for every game:
Pinedra Collection's (`settings/all.cfg`), which the daemon writes at every load
of one of Pinedra's cores and Config while it is chosen. (0.8.0, a test
build only, took it from two OSD lines, which MiSTer keeps per core: every
game's core would have needed it set on its own.) The syncs
move against the picture: the line sync begins and ends 2 · H pixels
earlier, the field sync's lines V lines earlier (in both fields; the half
line of the field of the lower lines stays at pixel 397 or 400, so the
fields still interleave). The fetch, the lines and the refresh do not
change, nor does HDMI. What comes too near a sync then is blank (black,
data enable low, as the framework's `direct_video` to HDMI needs): pixels
from 2 before the line sync's start, and pixels after its end closer than
24 (31 kHz: 16), across the line's end; the line before the field sync's
line (the field of the lower lines') and every line after it; the first
lines of a field that follow the field sync's end by fewer than 8 (31 kHz:
16) lines, counted in the shorter field. A TV shows none of them: they fall
into its retraces. At 0 nothing is blank that was not, the signal as
before. Taken with the mode at the end of a field's active lines.
`sim/scanout` checks every mode at the ends of both ranges against a
reference written from this paragraph.

| Mode | H 30 right: blank from pixel | H 32 left: blank pixels before | V 15 down: blank from line | V 16 up: blank lines before |
|---|---|---|---|---|
| 480p | 621 | 3 | 474 | – |
| 480i | 632 | – | 227 | 8 |
| 240p | 632 | – | 227 | 8 |
| 576i | 634 | – | 274 | 5 |
| 288p | 634 | – | 274 | 5 |

**Timing of the fetch.** Line l of a field is read into half l mod 2 of a
two-line buffer (2,048 × 48 bits, two RGB pixels per entry) while line
l − 1 is on screen, line 0 during the vertical blank, in bursts of 64
words with one burst in flight. Mode, framebuffer and the per-field
step constants are taken when a field's active lines end. A line whose
fetch has not finished when it starts is shown from stale buffer
contents (`underrun`); the simulation sees none even for a 2048-wide
framebuffer at 31 kHz with half the DDR clocks busy.
