# Cross compiler for the MiSTer's ARM (Cortex-A9, armhf). Debian bullseye has
# glibc 2.31 and SDL2 2.0.14, the MiSTer's, so dynamically linked programs and
# libraries load there too (its libstdc++ is GCC 10's, as here). The SDL2, GL,
# PhysicsFS and PNG headers, scons and CMake (3.25 from bullseye-backports, as
# ioquake3 asks) are for the game ports, and so is the rest for Warzone 2100: a native
# compiler and autotools, bison, flex, zip, the X11 headers GL/glx.h includes, and the
# armhf libraries it links. Bullseye lives on archive.debian.org now.
FROM debian:bullseye-slim
RUN printf 'deb http://archive.debian.org/debian bullseye main\ndeb http://archive.debian.org/debian-security bullseye-security main\ndeb http://archive.debian.org/debian bullseye-backports main\n' > /etc/apt/sources.list \
    && dpkg --add-architecture armhf \
    && apt-get -o Acquire::Check-Valid-Until=false update \
    && apt-get install -y --no-install-recommends \
        gcc-arm-linux-gnueabihf g++-arm-linux-gnueabihf libc6-dev-armhf-cross make pkg-config scons \
        libsdl2-dev:armhf libudev-dev:armhf mesa-common-dev libphysfs-dev:armhf libpng-dev:armhf \
        build-essential autoconf automake libtool gettext autopoint bison flex zip unzip libx11-dev \
        libtheora-dev:armhf libvorbis-dev:armhf libogg-dev:armhf libpopt-dev:armhf libfreetype6-dev:armhf \
        libfontconfig1-dev:armhf zlib1g-dev:armhf \
    && apt-get install -y --no-install-recommends -t bullseye-backports cmake \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /work
