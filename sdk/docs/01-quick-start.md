# Quick start

From nothing to the example cube on the MiSTer's screen, as a port that brings everything it
needs.

## 1. The MiSTer

Any MiSTer will do, nothing needs to be installed on it. You'll want ssh (it's on by default,
user `root`, password `1`).

## 2. Build

You need Docker on the PC. `toolchain/sdk.sh` runs any command inside the SDK's build container
(it builds the image the first time, a few minutes):

```sh
cd examples/cube
../../toolchain/sdk.sh make dist
```

`make` alone is a plain cross compile:

```sh
arm-linux-gnueabihf-gcc -O2 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard \
    -I$SDK/include -o cube cube.c -L$SDK/lib -lSDL2 -lGL -lm
```

`make dist` then puts together what goes onto the card (below). `../../toolchain/sdk.sh` with no
command gives you a shell in the container, where `$SDK` is the SDK's folder. For CMake projects
there's `toolchain/pinedra-arm.cmake`, for autotools and others
`PKG_CONFIG_LIBDIR=$SDK/lib/pkgconfig` (`08-shipping.md`).

The container is Debian bullseye: glibc 2.31 and GCC 10, like the MiSTer's Linux, so binaries
built in it run there. Don't link glibc statically.

## 3. What a port is

`dist/` mirrors the card's top folder, `/media/fat`:

```
dist/
  sdk-cube/
    cube, run.sh            your program and its start script
    core/SDK Cube.rbf       the GPU core: a copy of the SDK's core/Pinedra SDK.rbf, any file name
    lib/                    a copy of the SDK's lib/: the driver and the runtime
    launcher.sh             the SDK's standalone/launcher.sh
    launcher.txt            SDK Cube|run.sh
  Scripts/
    sdk_cube_setup.sh       the SDK's standalone/setup.sh, filled in
```

How they fit together:

- **The core** runs under your name. MiSTer loads a core from a shortcut (`.mgl`), and
  `<setname>` gives it a name of your choice:

  ```xml
  <mistergamedescription>
    <rbf>sdk-cube/core/SDK Cube</rbf>
    <setname>SDK Cube</setname>
  </mistergamedescription>
  ```

  MiSTer then uses that name everywhere a core's name counts: the OSD's settings, the controller
  maps, `MiSTer.ini` sections (`[SDK Cube]`), `/tmp/CORENAME`, the name it sends over HDMI and the
  screenshots' folder.
- **The launcher** starts your program. MiSTer's main program loads cores but starts no programs
  on the ARM. `launcher.sh`, the SDK's daemon, waits for core loads, and when the name is one of
  `launcher.txt`'s lines (`NAME|PROGRAM`) it starts that program. When the program ends with
  status 0, MiSTer's menu comes back. You can use your own daemon instead (`08-shipping.md`).
- **The setup script** is what the player runs once from MiSTer's Scripts menu: it starts the
  launcher at every boot (a line in `/media/fat/linux/user-startup.sh`), starts it now, and writes
  the shortcut into a menu folder (here `_Pinedra SDK`). `setup.sh --off` undoes it.
- **The libraries** come with the port: `run.sh` sets `LD_LIBRARY_PATH` to its own `lib/`.

  ```sh
  #!/bin/sh
  cd "$(dirname "$0")" || exit 1
  export LD_LIBRARY_PATH="$PWD/lib"
  exec ./cube
  ```

## 4. Copy and set up

```sh
scp -r dist/* root@mister:/media/fat/
ssh root@mister /media/fat/Scripts/sdk_cube_setup.sh
```

(The player would run `sdk_cube_setup` from MiSTer's Scripts menu instead.)

## 5. Run

Pick "Pinedra SDK", "SDK Cube" in MiSTer's menu. The core loads, the launcher sees the name and
starts `run.sh`. Arrows or d-pad change the speed, Enter or A toggles the light, Escape or Start
quits back to MiSTer's menu.

From an ssh session: `echo "load_core /media/fat/_Pinedra SDK/SDK Cube.mgl" > /dev/MiSTer_cmd`.
With the core loaded you can also stop the program and start your own builds by hand
(`LD_LIBRARY_PATH=/media/fat/sdk-cube/lib ./cube`), one program at a time on the GPU.

## 6. When it doesn't work

- `/tmp/pnd-launcher-*.log`: what the launcher did ("starting ... on SDK Cube", how it ended)
  and your program's output, with the driver's messages (`pinedra: ...`).
- A crash writes nothing by itself: see `07-debugging.md` for getting a backtrace.
- Nothing starts: check that `cat /tmp/CORENAME` shows your name, that `launcher.txt`'s line
  matches it exactly, that `run.sh` is executable, and that the launcher runs
  (`ps | grep launcher`).

Next: `02-the-gpu.md` for what the hardware does and what it costs.
