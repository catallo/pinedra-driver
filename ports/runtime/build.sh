#!/bin/bash
# build.sh - The runtime the game ports share on the MiSTer: the Pinedra driver (driver/) as
# libGL.so.1, the GLU functions the ports need (glu.c), SDL2 2.30.9 with the "pinedra" video
# and joystick drivers, SDL2_image 2.8.2 and SDL2_mixer 2.8.0, and for programs written for SDL 1.2
# sdl12-compat 1.2.72 on that SDL2 with SDL_mixer 1.2. Builds in the pinedra-arm docker image
# (driver/docker/Dockerfile), on the build server:
#
#     ports/runtime/build.sh WORKDIR [gl|openal|sdl12|mixer]
#
# gl: only libGL.so.1 and libGLU.so.1 (a driver change, or glu.c's). openal: only libopenal.so.1 (OpenAL Soft 1.23.1, its SDL2
# backend: the mixing runs in SDL's audio thread, not the game's; ioquake3 and Lilium Voyager load
# it), on a runtime built before. sdl12: only SDL 1.2 and its mixer, on a runtime built before. mixer:
# only SDL2_mixer, on a runtime built before.
#
# SDL 1.2 (since 2026-11-16; Warzone 2100's build has had an sdl12-compat of its own): the library
# a program of that time asks for, libSDL-1.2.so.0, is sdl12-compat, which hands every call to the
# runtime's SDL2 and so to the "pinedra" drivers. SDL_mixer 1.2 (the SDL-1.2 branch, 1.2.13) with
# what needs no library the MiSTer lacks: WAV, MIDI through its own Timidity (the instruments of
# timidity.sh; TIMIDITY_CFG names the file, as for SDL2_mixer) and Ogg Vorbis through libvorbisfile,
# which the MiSTer has not: libvorbisfile.so.3, libvorbis.so.0 and libogg.so.0 of the image (Debian
# bullseye's, armhf) go into lib/ beside it. No MOD, MP3 or FLAC.
#
# Out: WORKDIR/runtime/lib/ (libGL.so.1, segv_report.so, libGLU.so.1, libSDL2-2.0.so.0,
# libSDL2_image-2.0.so.0, libSDL2_mixer-2.0.so.0, libopenal.so.1, libSDL-1.2.so.0, libSDL_mixer-1.2.so.0 with the three Vorbis
# libraries, and their link names) for the device's /media/fat/pinedra/lib/, WORKDIR/runtime/sdl2/ (headers, sdl2-config) and
# WORKDIR/runtime/sdl12/ (SDL 1.2's headers, sdl-config, sdl.pc) for the games' builds and
# WORKDIR/runtime/tools/ (ports/tools: input tests, blank for recordings, sdl12_mixer_test).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
mkdir -p "$1"
W=$(cd "$1" && pwd)
MIXER12=16407659fd7a3af53171d6561fd7681593591509
ONLY_GL=0 ONLY_AL=0 ONLY_12=0 ONLY_MIX=0
[ "${2:-}" = gl ] && ONLY_GL=1
[ "${2:-}" = openal ] && ONLY_AL=1
[ "${2:-}" = sdl12 ] && ONLY_12=1
[ "${2:-}" = mixer ] && ONLY_MIX=1

[ $ONLY_GL = 1 ] || [ -d "$W/sdl2-src" ] || git clone -q --depth 1 --branch release-2.30.9 https://github.com/libsdl-org/SDL.git "$W/sdl2-src"
[ $ONLY_GL = 1 ] || [ -d "$W/sdl2-image-src" ] || git clone -q --depth 1 --branch release-2.8.2 https://github.com/libsdl-org/SDL_image.git "$W/sdl2-image-src"
[ $ONLY_GL = 1 ] || [ -d "$W/sdl2-mixer-src" ] || git clone -q --depth 1 --branch release-2.8.0 https://github.com/libsdl-org/SDL_mixer.git "$W/sdl2-mixer-src"
[ $ONLY_GL = 1 ] || (cd "$W/sdl2-src" && git checkout -q -- . && git clean -qfd src && git apply "$HERE/sdl2-2.30.9-pinedra.patch")
[ $ONLY_GL = 1 ] || [ -d "$W/openal-soft" ] || git clone -q --depth 1 --branch 1.23.1 https://github.com/kcat/openal-soft.git "$W/openal-soft"
[ $ONLY_GL = 1 ] || [ -d "$W/sdl12-compat-src" ] || git clone -q --depth 1 --branch release-1.2.72 https://github.com/libsdl-org/sdl12-compat.git "$W/sdl12-compat-src"
# the SDL-1.2 branch has no release tag after 1.2.12: the commit is named, so every build is the same
[ $ONLY_GL = 1 ] || [ -d "$W/sdl-mixer12-src" ] || { git clone -q --branch SDL-1.2 https://github.com/libsdl-org/SDL_mixer.git "$W/sdl-mixer12-src" && git -C "$W/sdl-mixer12-src" checkout -q "$MIXER12"; }

docker run --rm -u "$(id -u):$(id -g)" -e ONLY_GL=$ONLY_GL -e ONLY_AL=$ONLY_AL -e ONLY_12=$ONLY_12 -e ONLY_MIX=$ONLY_MIX -v "$W:/w" -v "$REPO:/repo:ro" -w /w pinedra-arm bash -e -c '
CC=arm-linux-gnueabihf-gcc
ARCH="-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard"
mkdir -p /w/runtime/lib
openal() {
    echo "=== OpenAL Soft (the SDL2 backend only)"
    rm -rf /w/openal-build
    cmake -S /w/openal-soft -B /w/openal-build -DCMAKE_BUILD_TYPE=Release -DCMAKE_SYSTEM_NAME=Linux \
        -DCMAKE_SYSTEM_PROCESSOR=arm -DCMAKE_C_COMPILER=$CC -DCMAKE_CXX_COMPILER=arm-linux-gnueabihf-g++ \
        -DCMAKE_C_FLAGS="$ARCH" -DCMAKE_CXX_FLAGS="$ARCH" -DALSOFT_UTILS=OFF -DALSOFT_EXAMPLES=OFF \
        -DALSOFT_TESTS=OFF -DALSOFT_REQUIRE_SDL2=ON -DALSOFT_BACKEND_SDL2=ON -DALSOFT_BACKEND_ALSA=OFF \
        -DALSOFT_BACKEND_OSS=OFF -DALSOFT_BACKEND_PULSEAUDIO=OFF -DALSOFT_BACKEND_PIPEWIRE=OFF \
        -DALSOFT_BACKEND_JACK=OFF -DALSOFT_BACKEND_PORTAUDIO=OFF -DALSOFT_BACKEND_SNDIO=OFF \
        -DALSOFT_BACKEND_WAVE=OFF -DSDL2_DIR=/w/runtime/sdl2/lib/cmake/SDL2 > /dev/null
    cmake --build /w/openal-build -j32 > /dev/null
    cp -L /w/openal-build/libopenal.so.1 /w/runtime/lib/
    arm-linux-gnueabihf-strip /w/runtime/lib/libopenal.so.1
}
[ $ONLY_AL = 1 ] && { openal; exit 0; }

sdl12() {
    echo "=== SDL 1.2 (sdl12-compat on the SDL2 above)"
    rm -rf /w/sdl12-build /w/runtime/sdl12
    cmake -S /w/sdl12-compat-src -B /w/sdl12-build -DCMAKE_BUILD_TYPE=Release -DCMAKE_SYSTEM_NAME=Linux \
        -DCMAKE_SYSTEM_PROCESSOR=arm -DCMAKE_C_COMPILER=$CC -DCMAKE_C_FLAGS="$ARCH" \
        -DCMAKE_INSTALL_PREFIX=/w/runtime/sdl12 -DSDL2_INCLUDE_DIR=/w/runtime/sdl2/include/SDL2 -DSDL12TESTS=OFF > /dev/null
    cmake --build /w/sdl12-build -j32 > /dev/null
    cmake --install /w/sdl12-build > /dev/null
    ln -sf sdl12_compat.pc /w/runtime/sdl12/lib/pkgconfig/sdl.pc      # the name configure scripts ask pkg-config for
    cp -L /w/runtime/sdl12/lib/libSDL-1.2.so.0 /w/runtime/lib/
    ln -sf libSDL-1.2.so.0 /w/runtime/lib/libSDL.so

    echo "=== SDL_mixer 1.2 (WAV, MIDI through its Timidity, Ogg Vorbis through libvorbisfile)"
    rm -rf /w/sdl-mixer12-build && mkdir -p /w/sdl-mixer12-build && cd /w/sdl-mixer12-build
    /w/sdl-mixer12-src/configure -q --host=arm-linux-gnueabihf --prefix=/w/runtime/sdl12 CFLAGS="-O2 $ARCH" \
        --with-sdl-prefix=/w/runtime/sdl12 --disable-sdltest --disable-static --disable-music-cmd \
        --enable-music-wave --disable-music-mod --disable-music-mod-modplug --enable-music-midi \
        --enable-music-timidity-midi --disable-music-native-midi --disable-music-fluidsynth-midi \
        --enable-music-ogg --disable-music-ogg-tremor --disable-music-ogg-shared --disable-music-flac \
        --disable-music-mp3 --disable-music-mp3-mad-gpl
    make -s -j32
    make -s install
    cp -L /w/runtime/sdl12/lib/libSDL_mixer-1.2.so.0 /w/runtime/lib/
    ln -sf libSDL_mixer-1.2.so.0 /w/runtime/lib/libSDL_mixer.so
    # what its Ogg Vorbis needs and the MiSTer has not
    for l in libvorbisfile.so.3 libvorbis.so.0 libogg.so.0; do
        cp -L /usr/lib/arm-linux-gnueabihf/$l /w/runtime/lib/
    done
    mkdir -p /w/runtime/tools
    $CC -O2 $ARCH -Wall -Wextra $(/w/runtime/sdl12/bin/sdl-config --cflags) -o /w/runtime/tools/sdl12_mixer_test \
        /repo/ports/tools/sdl12_mixer_test.c -L/w/runtime/lib -Wl,-rpath-link,/w/runtime/lib -lSDL_mixer -lSDL -lm
}
[ $ONLY_12 = 1 ] && { sdl12; exit 0; }

mixer() {
    # built-in decoders only: WAV, Ogg Vorbis through stb_vorbis (CD music cut by Config), MP3 through
    # minimp3 (the music of Tomb Raider from GOG and of Half-Life, for the music player of Pinedra
    # Collection 0.20.0), MIDI through its Timidity (Doom, Duke Nukem 3D; the instruments are in
    # /media/fat/pinedra/timidity)
    echo "=== SDL2_mixer (WAV, Ogg Vorbis, MP3, MIDI)"
    rm -rf /w/sdl2-mixer-build
    cmake -S /w/sdl2-mixer-src -B /w/sdl2-mixer-build -DCMAKE_BUILD_TYPE=Release -DCMAKE_SYSTEM_NAME=Linux \
        -DCMAKE_SYSTEM_PROCESSOR=arm -DCMAKE_C_COMPILER=$CC -DCMAKE_C_FLAGS="-O2 $ARCH" \
        -DCMAKE_INSTALL_PREFIX=/w/runtime/sdl2 -DSDL2_DIR=/w/runtime/sdl2/lib/cmake/SDL2 \
        -DSDL2MIXER_VENDORED=OFF -DSDL2MIXER_SAMPLES=OFF -DSDL2MIXER_WAVE=ON -DSDL2MIXER_VORBIS=STB \
        -DSDL2MIXER_FLAC=OFF -DSDL2MIXER_MOD=OFF -DSDL2MIXER_MIDI=ON -DSDL2MIXER_MIDI_TIMIDITY=ON -DSDL2MIXER_MIDI_FLUIDSYNTH=OFF -DSDL2MIXER_MIDI_NATIVE=OFF -DSDL2MIXER_OPUS=OFF \
        -DSDL2MIXER_MP3=ON -DSDL2MIXER_MP3_MINIMP3=ON -DSDL2MIXER_MP3_MPG123=OFF -DSDL2MIXER_WAVPACK=OFF -DSDL2MIXER_GME=OFF > /dev/null
    cmake --build /w/sdl2-mixer-build -j32 > /dev/null
    cmake --install /w/sdl2-mixer-build > /dev/null
    cp -L /w/runtime/sdl2/lib/libSDL2_mixer-2.0.so.0 /w/runtime/lib/
    ln -sf libSDL2_mixer-2.0.so.0 /w/runtime/lib/libSDL2_mixer.so
}
[ $ONLY_MIX = 1 ] && { mixer; exit 0; }

echo "=== libGL.so.1 (the Pinedra driver)"
rm -rf /w/gl-build && mkdir -p /w/gl-build && cd /w/gl-build
for f in /repo/driver/src/*.c; do
    $CC -c -std=gnu11 -O2 -fPIC -ffp-contract=off -fno-fast-math $ARCH -DPND_VERSION="\"$(cat /repo/driver/VERSION)\"" \
        -o "$(basename "$f" .c).o" "$f"
done
$CC -shared $ARCH -Wl,-soname,libGL.so.1 -Wl,--version-script=/repo/ports/runtime/libGL.map -Wl,--no-undefined \
    -o /w/runtime/lib/libGL.so.1 ./*.o -lm -lpthread -ldl
ln -sf libGL.so.1 /w/runtime/lib/libGL.so

echo "=== segv_report.so (ports/tools: where a game died, preloaded by launch.sh)"
$CC -shared -fPIC -O2 -Wall -Wextra $ARCH -o /w/runtime/lib/segv_report.so /repo/ports/tools/segv_report.c
echo "=== libGLU.so.1 (ports/runtime/glu.c, and the tessellator of Mesa GLU: libtess, ten objects of the libGLU.a of the image)"
rm -rf /w/glu-tess && mkdir -p /w/glu-tess
(cd /w/glu-tess && arm-linux-gnueabihf-ar x /usr/lib/arm-linux-gnueabihf/libGLU.a dict.o geom.o memalloc.o mesh.o normal.o \
    priorityq.o render.o sweep.o tess.o tessmono.o)
cp /usr/share/doc/libglu1-mesa-dev/copyright /w/glu-tess/LICENSE-Mesa-GLU.txt
# linked in the folder of the tessellator, by the names of its objects alone: their paths go into
# the symbol table of the library, and the driver/build.sh of the SDK builds the same elsewhere
(cd /w/glu-tess && $CC -shared -fPIC -std=gnu11 -O2 $ARCH -I/repo/driver/include -Wl,-soname,libGLU.so.1 \
    -Wl,--no-undefined -o /w/runtime/lib/libGLU.so.1 /repo/ports/runtime/glu.c *.o -L/w/runtime/lib -lGL -lm)
ln -sf libGLU.so.1 /w/runtime/lib/libGLU.so
[ $ONLY_GL = 1 ] && exit 0

echo "=== SDL2"
rm -rf /w/sdl2-build && mkdir -p /w/sdl2-build && cd /w/sdl2-build
/w/sdl2-src/configure -q --host=arm-linux-gnueabihf --prefix=/w/runtime/sdl2 CFLAGS="-O2 $ARCH" \
    --disable-static --enable-video-dummy --disable-video-x11 --disable-video-wayland \
    --disable-video-kmsdrm --disable-video-vulkan --enable-video-opengl --disable-video-opengles \
    --disable-video-opengles2 --disable-video-rpi --disable-video-vivante --disable-video-offscreen \
    --disable-video-directfb --enable-libudev --disable-dbus --disable-ime \
    --disable-ibus --disable-fcitx --enable-alsa --enable-alsa-shared --disable-pulseaudio \
    --disable-pipewire --disable-jack --disable-sndio --disable-esd --disable-arts --disable-nas \
    --disable-oss --disable-hidapi
make -s -j32
make -s install
cp -L /w/runtime/sdl2/lib/libSDL2-2.0.so.0 /w/runtime/lib/
ln -sf libSDL2-2.0.so.0 /w/runtime/lib/libSDL2.so

echo "=== SDL2_image (built-in decoders only: PCX, BMP, PNG and JPG through stb_image)"
# the checkout leaves the autotools inputs as new as their outputs: make would want to rerun them
find /w/sdl2-image-src \( -name configure.ac -o -name "*.m4" -o -name Makefile.am \) -exec touch -d 2000-01-01 {} +
touch /w/sdl2-image-src/aclocal.m4 /w/sdl2-image-src/Makefile.in /w/sdl2-image-src/configure
rm -rf /w/sdl2-image-build && mkdir -p /w/sdl2-image-build && cd /w/sdl2-image-build
/w/sdl2-image-src/configure -q --host=arm-linux-gnueabihf --prefix=/w/runtime/sdl2 CFLAGS="-O2 $ARCH" \
    --with-sdl-prefix=/w/runtime/sdl2 --disable-static --enable-stb-image --disable-avif --disable-jxl \
    --disable-tif --disable-webp --disable-svg --disable-png-shared --disable-jpg-shared
make -s -j32
make -s install
cp -L /w/runtime/sdl2/lib/libSDL2_image-2.0.so.0 /w/runtime/lib/
ln -sf libSDL2_image-2.0.so.0 /w/runtime/lib/libSDL2_image.so

mixer

openal
sdl12

echo "=== test tools (ports/tools)"
mkdir -p /w/runtime/tools
$CC -O2 $ARCH -I/w/runtime/sdl2/include -o /w/runtime/tools/sdl_input_test /repo/ports/tools/sdl_input_test.c \
    -L/w/runtime/lib -lSDL2
$CC -O2 $ARCH -I/w/runtime/sdl2/include -o /w/runtime/tools/sdl_audio_test /repo/ports/tools/sdl_audio_test.c \
    -L/w/runtime/lib -lSDL2 -lm
$CC -O2 $ARCH -Wall -Wextra -I/w/runtime/sdl2/include -o /w/runtime/tools/sdl_2d_test /repo/ports/tools/sdl_2d_test.c \
    -L/w/runtime/lib -lSDL2 -lm
# the text of --show: stb_truetype, as the build of Pinedra Collection fetched it (ports/config/build.sh);
# without it the benchmark is built without that mode
STBI=$(ls -d /w/stb-*/ 2> /dev/null | head -1)
$CC -O2 $ARCH -Wall -Wextra -I/w/runtime/sdl2/include ${STBI:+-DBENCH_TTF -I$STBI} -o /w/runtime/tools/sdl_2d_bench /repo/ports/tools/sdl_2d_bench.c \
    -L/w/runtime/lib -lSDL2 -lm
$CC -O2 $ARCH -static -o /w/runtime/tools/uinput_test /repo/ports/tools/uinput_test.c
$CC -O2 $ARCH -I/w/runtime/sdl2/include -I/repo/driver/include -o /w/runtime/tools/blank /repo/ports/tools/blank.c \
    -L/w/runtime/lib -lSDL2 -lGL
$CC -O2 $ARCH -static -o /w/runtime/tools/evgrab_test /repo/ports/tools/evgrab_test.c
'
# the driver's headers that programs built against the runtime include (pinedra_area.h: Pinedra
# Collection's CRT area), where the runtime's dev bundle has them too (release/runtime_bundle.sh)
mkdir -p "$W/runtime/include"
cp "$REPO/driver/include/pinedra_area.h" "$W/runtime/include/"
ls -la "$W/runtime/lib"
