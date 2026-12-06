# Notices

Pinedra's own files in this repository are under the GNU Lesser General Public License, version 3
(`COPYING.LESSER`, with the GNU General Public License in `COPYING`). This file lists what comes from
elsewhere or has other terms.

## In this repository

| File | What | Terms |
|---|---|---|
| `ports/runtime/sdl2-2.30.9-pinedra.patch` | Pinedra's video, joystick and sound drivers for SDL2 2.30.9, as a change to SDL | SDL's zlib licence, as SDL itself |
| `driver/src/hud_font.h` | The overlay's font: ASCII glyphs of DejaVu Sans Bold, drawn by `driver/tools/mkfont.py` | The DejaVu fonts' licence (Bitstream Vera's, with the DejaVu changes in the public domain) |
| `ports/runtime/glu.c` | The GLU functions the ports call, written for Pinedra. Its arithmetic follows Mesa GLU's, so that the results are the same | Pinedra's own (LGPL 3). Mesa GLU is under the SGI Free Software License B 2.0 |
| `assets/branding/`, `driver/src/splash_mesh.h` | The logo, its palette and its geometry for the start animation | `assets/branding/BRAND.md` |

## Built by the runtime, not included

`ports/runtime/build.sh` downloads these projects at the versions it names and builds them for the
MiSTer. Their sources stay in their own repositories, and each keeps its licence:

| Project | Licence |
|---|---|
| SDL2 2.30.9, with the patch above | zlib |
| SDL2_image 2.8.2, SDL2_mixer 2.8.0 | zlib (some of SDL2_mixer's built-in decoders have their own terms, stated in its source) |
| sdl12-compat 1.2.72, SDL_mixer 1.2 (its SDL-1.2 branch) | zlib |
| OpenAL Soft 1.23.1 | LGPL 2 or later |
| Mesa GLU's tessellator (libtess), linked into `libGLU.so.1` from the build container's `libGLU.a` | SGI Free Software License B 2.0 (the build puts its text beside the library) |
| libvorbisfile, libvorbis and libogg of Debian bullseye, beside SDL_mixer 1.2 | Xiph.Org's BSD-style licence |
| FreePats, the MIDI instruments (`ports/runtime/timidity.sh`, from Debian's package) | GPL 2 or later, with an exception for music made with them |

## Tools used, not included

The build container (`driver/docker/Dockerfile`) is Debian bullseye with its ARM cross compiler (GCC
10) and libraries.

## The logo and the name

The files in `assets/branding/` and the names "Pinedra", "Pinedra GPU" and "Pinedra Collection" have
their own terms: `assets/branding/BRAND.md`.
