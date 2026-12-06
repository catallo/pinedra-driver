#!/bin/sh
# sdk.sh [COMMAND ...] - runs COMMAND (a shell without one) in the SDK's build container: the
# cross compiler for the MiSTer's ARM (Debian bullseye: glibc 2.31 as on the MiSTer), the SDK at
# its own path, the current folder as the working folder, your user's id on the files it writes.
# The image, "pinedra-sdk", is built from Dockerfile beside this script the first time (a few
# minutes; docker needs to be installed and usable by your user).
#
#     cd examples/cube && ../../toolchain/sdk.sh make
set -e
SDK=$(cd "$(dirname "$0")/.." && pwd)
if ! docker image inspect pinedra-sdk > /dev/null 2>&1; then
    echo "Building the image pinedra-sdk (once) ..."
    docker build -t pinedra-sdk "$SDK/toolchain"
fi
case "$PWD/" in
"$SDK"/*) MOUNT="-v $SDK:$SDK" ;;
*) MOUNT="-v $SDK:$SDK -v $PWD:$PWD" ;;
esac
TTY=; [ -t 0 ] && TTY=-it
# shellcheck disable=SC2086
exec docker run --rm $TTY -u "$(id -u):$(id -g)" $MOUNT -w "$PWD" -e SDK="$SDK" pinedra-sdk "${@:-bash}"
