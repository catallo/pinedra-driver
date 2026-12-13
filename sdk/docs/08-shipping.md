# Building bigger projects and shipping them

## Building

Inside the SDK's container (`toolchain/sdk.sh`), `$SDK` is the SDK's folder.

- **Make / plain compiler:** `arm-linux-gnueabihf-gcc -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard`
  with `-I$SDK/include` and `-L$SDK/lib -lSDL2 -lGL`.
- **CMake:** `cmake -DCMAKE_TOOLCHAIN_FILE=$SDK/toolchain/pinedra-arm.cmake -S . -B build`. It puts
  the SDK's headers and libraries first, points pkg-config at `$SDK/lib/pkgconfig`, and sets
  `OPENGL_gl_LIBRARY` to Pinedra's libGL.
- **Autotools and others:** `PKG_CONFIG_LIBDIR=$SDK/lib/pkgconfig ./configure --host=arm-linux-gnueabihf`
  with the CFLAGS above. `pkg-config` knows `sdl2`, `SDL2_image`, `SDL2_mixer`, `sdl`, `gl`, `glu`,
  `openal`.

The container also has Debian bullseye's armhf libraries (`libpng`, `zlib`, `libvorbis`,
`freetype`, `physfs`, ...) and their headers. Use the SDK's SDL2 and GL, never the container's
(Debian's SDL2 2.0.14 has no Pinedra drivers). For libraries the MiSTer doesn't have, link the
static `.a` from the container, or ship the `.so` files in your `lib/` with the SDK's.

Things that help on this CPU: `-O2` (or `-O3` for hot code), link-time optimisation (`-flto`),
`-Wl,-Bsymbolic-functions` for shared libraries that call their own exported functions. Profile
before tuning (`07-debugging.md`).

### Profile-guided builds

The compiler can arrange your code by how it really runs on the MiSTer: which branches are taken,
which functions are hot. On Pinedra's ports and a port we helped with this saved 3 to 7 % of the
frame time where the game's own code was the limit (Jedi Outcast 5.6 %, Jedi Academy 3.5 %, a
decompiled game's renderer 7 %), on top of `-O2` and `-flto`, without a change to the code. Where
the time goes into a script engine's generated code or `memcpy`, it gained nothing (Elite Force):

1. Build with `-fprofile-generate=/tmp/myprof -fprofile-update=atomic` (compile and link). The
   paths of the profile files include the object files' paths, so build in the same directory
   you will build the final version in.
2. Run it on the MiSTer through what players do most (menus, a level, the busy scenes), and let
   it end normally: the profile is written at exit (a program that is killed writes nothing; end
   it on `SIGTERM` with `exit()`, or call `__gcov_dump()` yourself if yours never exits). Several runs add up in the same files, so
   train every path that matters, settings that change the code taken included.
3. Copy `/tmp/myprof/*.gcda` into your source tree and build with `-fprofile-use=DIR
   -fprofile-correction -Wno-missing-profile -Wno-coverage-mismatch`. The last flag lets a
   function changed since the profile build without it, so an old profile never breaks a build.

Check that the pictures and the frame times are what you expect afterwards: a profile from one
scene can make another one slower.

## A standalone port

A port brings everything it needs: players install it and nothing else. `make dist` in the
examples builds exactly this. On the card, below `/media/fat`:

```
myport/                     your folder (any name, anywhere on the card)
  core/My Port.rbf          a copy of the SDK's core/Pinedra SDK.rbf (125 MHz), under any file name
  lib/                      a copy of the SDK's lib/ (the *.so.N files and segv_report.so)
  launcher.sh               the SDK's daemon, standalone/launcher.sh, unchanged (or your own)
  launcher.txt              My Port|run.sh
  run.sh                    sets LD_LIBRARY_PATH to lib/ and starts your program
  (your program and its data)
Scripts/myport_setup.sh     the SDK's standalone/setup.sh, its first four lines set
```

The player runs `myport_setup` once from MiSTer's Scripts menu. It:

1. adds one line to `/media/fat/linux/user-startup.sh` that starts your daemon at every boot,
2. starts the daemon now,
3. writes your shortcut(s) into a menu folder:

   ```xml
   <mistergamedescription>
     <rbf>myport/core/My Port</rbf>
     <setname>My Port</setname>
   </mistergamedescription>
   ```

Picking the shortcut loads the core under your name, the daemon sees the name and starts your
program (the SDK's daemon by the lines of `launcher.txt`). Several games in one port: one line each in
`launcher.txt` (`My Port 2|run2.sh`), one entry each in the setup's `SHORTCUTS`.

The `setname` is your core's name for MiSTer: its OSD settings, controller maps and `MiSTer.ini`
sections go by it (`[My Port]`). Choose one that won't collide with another project's core,
19 characters at most. Pinedra's own games use `p_` names, don't use that prefix.

MiSTer also sends the name over HDMI, in the packet that tells the TV or a scaler what plays
(a RetroTINK 4K picks its profile by it, and sees the first 16 characters, 14 with Direct Video),
and puts the OSD's screenshots in `screenshots/My Port`. Leave out `same_dir="1"` in
`<setname>`: with it MiSTer sends the core file's name instead and uses the core file's folder.

`setup.sh --off` (over ssh) removes the boot line and the shortcuts. A player who just deletes
your folder leaves a boot line that does nothing (it checks for the daemon first).

### What travels together

The core and the driver of one SDK belong together: the driver talks to the core it was built
for. Ship `core/` and `lib/` from the same SDK, and update both when you move to a newer SDK.
The driver and the runtime's own files are under the LGPL-3.0, the core under the GPL-3.0: ship
them as they are and point to their source (github.com/catallo/pinedra-driver,
github.com/catallo/pinedra-gpu).
Ports with different SDK versions live side by side on one card, each with its own copy.

### Beside Pinedra's game collection

Players may also have Pinedra Collection (the game collection) installed. That's fine: its daemon acts
only on its own games' names, your daemon only on yours, and each runs its own copy of the core
and the driver. Never put files into `/media/fat/pinedra` or `/media/fat/games/pinedra`: they
belong to the collection and its updates.

### In Pinedra's collection, if you like

Your port is yours, and shipping it on your own as above is the normal way. If you'd ever like it
to become part of Pinedra's game collection as well (installed through update_all with the other
games, started from Pinedra Collection), you're welcome to: open a pull request at
github.com/pinedra-collection/collection, or an issue there to talk it over first. It's an offer, not something you're asked to do.

## Starting your program

MiSTer loads cores, but it never starts a program on the ARM. Something has to watch for your
core and start your program. Pick one:

1. **The SDK's daemon,** `standalone/launcher.sh`: ship it with a `launcher.txt`, and the setup
   script runs it. It's what `make dist` uses, a hundred lines of bash you can read and adapt.
2. **Your own daemon,** if you want other behaviour (your own menu on exit, error screens,
   several programs, logs where you like). Set `DAEMON` and `DAEMON_STOP` in the setup script to
   its start and stop commands, or `DAEMON=""` and start it your own way. It has to follow the
   rules below.
3. **Pinedra's collection daemon,** when the player has Pinedra GPU installed (20261121 or
   later): a line in `/media/fat/pinedra/cores.d/` (see "Shortcuts while developing"). Handy
   while developing. A port shouldn't count on it.
4. **`main=`** in your `MiSTer.ini` section, for a program that replaces MiSTer's main program.

### Rules for your own daemon

- **Watch `/tmp/CORENAME`.** MiSTer writes the core's name there at every load (your
  `setname`), and often a second time about 4 s later for the same load: treat writes within a
  few seconds as one load. inotify on `/tmp` (`close_write`, `moved_to`) beats polling.
- **Act on your own names only, and only on a Pinedra core:** `/tmp/RBFNAME` holds the core's
  own name, `Pinedra SDK` for the SDK's core (`Pinedra Collection` or `p_...` for the collection's).
  Other daemons, the SDK's and Pinedra's, do the same for theirs: several live on one card.
- **Clear the screen** before starting (optional): until your first frame a freshly loaded core
  shows whatever the program before left in its first framebuffer. The SDK's daemon has
  `blank_screen` to copy.
- **One program on the GPU at a time.** When a core is loaded again, the program before it gets
  told to leave and ends within about 3 s with status 75. Wait for it (processes that have a
  `libGL.so` mapped) before starting yours. If you don't, the driver hands the GPU to the program
  that opened it last and the old one leaves anyway, but both run for a moment.
- **Start your program with `PND_GONE_NOTE=FILE`** (a file name of your choice): the driver writes
  that file when the core goes away, also for programs that end with their own status.
- **When it ends:** status 75 or the note there means the player loaded another core: do
  nothing. Status 0: bring back MiSTer's menu, `echo "load_core /media/fat/menu.rbf" >
  /dev/MiSTer_cmd`. Anything else is your call (the SDK's daemon logs it and loads the menu).
  Write to `/dev/MiSTer_cmd` with a timeout: without MiSTer's main program running it blocks.
- **Run from `/media/fat/linux/user-startup.sh`** at boot, detached (the boot script waits for
  each line), one instance (a lock file).

## What the player gets

- MiSTer's OSD (F12) over your program, with the core's Video page (core 1.5.0 and newer), saved by
  your core's name: the picture's shape on HDMI (Original or Full screen), the analog output and its
  15 kHz modes, the vertical sync's source, and for a CRT the picture's position, a flicker filter and
  the visible area. The core applies all of them itself, and the driver the visible area (a 640 x 480
  window drawn reduced in the middle, as with `PND_SAFE`, which wins when you set it). Programs can't
  add OSD entries of their own yet.
- A `MiSTer.ini` section named as your setname applies to your program: video mode, scaler and so
  on.
- Status 0 at the end brings back MiSTer's menu, so give your program a Quit.

## Distributing

An update_all database of your own (MiSTer's Downloader format) can carry the whole port: the
folder, the setup script in `Scripts/`. The player then runs the setup once. Avoid symbolic links
in what you ship (the card's file system may not keep them): the `lib/` copy needs only the
`*.so.N` files.

## Shortcuts while developing

On a card with Pinedra's collection installed (release 20261121 or later) you can skip your own
daemon while you iterate: a line `My Port Dev|/media/fat/myport/run.sh` in a file in
`/media/fat/pinedra/cores.d/` makes Pinedra's daemon start your program when its core
(`pinedra/config/Pinedra Collection`) is loaded under that name. Use another name than your shipped
port's, or both would start it.
