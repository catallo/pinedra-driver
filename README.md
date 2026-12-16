<p align="center"><img src="assets/branding/png/pinedra-banner.png" alt="Pinedra GPU" width="100%"></p>

# Pinedra driver & SDK

> **This repository has moved into [pinedra-gpu](https://github.com/catallo/pinedra-gpu).** The driver, the runtime and the SDK are there now, beside the core and the driver model they follow. Issues and pull requests go there, and so do new releases (tagged `driver-vX.Y.Z`). The releases up to 0.5.81 stay here.

The driver of Pinedra GPU, a fixed-function 3D graphics processor for the MiSTer FPGA. It runs on the
DE10-Nano's ARM (a dual Cortex-A9 with NEON) as the system's OpenGL library, `libGL.so.1`, and gives
programs OpenGL 1.x and OpenGL ES 1.1: the state machine, transformation, lighting, clipping, texture
conversion, display lists and buffer objects. It turns all of it into the packets the GPU core reads
from a command ring in shared memory. The runtime beside it gives SDL2 video, input and sound drivers
for the MiSTer.

<p align="center"><img src="doc/architecture.svg" alt="How Pinedra GPU draws a frame: the driver on the ARM, shared DDR3, the FPGA core with two pixel pipelines per tile, and the video outputs" width="760"></p>

The driver is the top lane of this picture, and the rest is the core in pinedra-gpu.

Pinedra GPU is two repositories. This one holds the driver, the runtime and the SDK with its porters'
guide (`sdk/docs/`), and **[pinedra-gpu](https://github.com/catallo/pinedra-gpu)** the GPU core, its
specification and the bit-exact Python model the driver is a C port of. Any program on the MiSTer's ARM
can draw with them.

There is also **[Pinedra Collection](https://github.com/pinedra-collection/collection)**, a separate
project: a collection of games, apps and demos for players, with a launcher, that runs on Pinedra GPU.
Each of its releases ships a tested core and driver, as a game ships its engine.

## What is here

| Folder | What |
|---|---|
| `driver/include/` | `pinedra_gl.h`, the GL subset and the driver's own calls, and `pinedra_area.h`, a CRT's visible area as the driver and Pinedra Collection share it |
| `driver/src/` | The library: the device and its command ring (`dev.c`), GL state, drawing, textures, the fast path, display lists, buffer objects, queries and pixel copies, the driver thread on the second core (`thread.c`), the context games run with (`glue.c`), the start animation, the overlay, the TV's modes (`tv.c`) |
| `driver/replay/` | `pndreplay`, which replays a recorded call stream on the GPU or on the emulated device |
| `driver/tools/` | Host checks (`*test.sh`), benchmarks and measuring tools for the MiSTer, call-stream and trace converters |
| `driver/docker/` | The build container: Debian bullseye's ARM cross compiler (glibc 2.31, as on the MiSTer) |
| `sdk/` | The porters' guide (`sdk/docs/`), the SDK's header and examples, its CMake toolchain file and container script |
| `ports/runtime/` | The runtime the ports share: the build of `libGL.so.1` and `libGLU.so.1` (`glu.c`), SDL2 2.30.9 with the Pinedra video, joystick and sound drivers (`sdl2-2.30.9-pinedra.patch`), SDL2_image, SDL2_mixer, sdl12-compat, OpenAL Soft, the MIDI instruments |
| `doc/` | The driver thread (`DRIVER_THREAD.md`) and the SDL2 drivers (`SDL2.md`) |

The packets, the core's memory layout and the command ring are specified in pinedra-gpu's
`doc/SPEC.md` and `doc/CORE.md`.

## Building

**On the PC.** `make` builds the driver against an emulated device, with `pndreplay` and the host
checks, in `driver/build/host/`. It needs a C compiler and make:

```sh
git clone https://github.com/catallo/pinedra-gpu.git gpu
for d in model tests tools sim; do ln -s "gpu/$d" "$d"; done
make -C driver
for t in driver/tools/*test.sh; do bash "$t" || echo "FAILED: $t"; done
```

The host checks run the driver's calls and compare the packets it writes: two ways of saying the same
thing against each other, or the driver against the model. The ones that use the model, its tests and
its benches' scene tools find them at this repository's top level, hence the links to a checkout of
pinedra-gpu (the CI makes the same links).

**For the MiSTer.** The ARM builds run in the `pinedra-arm` container. Docker is all the PC needs:

```sh
docker build -t pinedra-arm driver/docker
make -C driver arm                         # pndreplay and the tools for the MiSTer: driver/build/arm/
ports/runtime/build.sh work gl             # libGL.so.1 and libGLU.so.1: work/runtime/lib/
ports/runtime/build.sh work                # the whole runtime: SDL2, its add-ons, OpenAL Soft, SDL 1.2
```

To try a driver on a MiSTer with games that use it, install Pinedra Collection, which brings a core
and a driver, and copy `work/runtime/lib/libGL.so.1` over the one in `/media/fat/pinedra/lib/`. Keep a copy of the file you replace: update_all or the offline
installer's repair puts the released one back.

## Writing programs for Pinedra

`sdk/docs/` is the guide for porters: what the GPU does and what it costs, the OpenGL functions and
extensions the driver has, SDL2, the driver's own calls, environment variables, debugging and
shipping a port. It is written for the Pinedra SDK, the package of the built driver and runtime, the
GPU core, the examples and the toolchain.

## Contributing

Pull requests are welcome: see `CONTRIBUTING.md`. Bug reports go to the issues.

## Licences

The driver, the SDK's files and the runtime's own files are under the GNU Lesser General Public
License, version 3 (`COPYING.LESSER`, with the GNU General Public License it builds on in `COPYING`).
Programs that link the driver keep their own licences. The SDL2 patch, the libraries the runtime
builds and the logo have their own terms: `NOTICE.md`.
