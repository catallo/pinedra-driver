#!/bin/sh
# Started by the launcher (launcher.sh, launcher.txt) when the core is loaded under the name
# "SDK Raw GL". The libraries are the port's own copy of the SDK's, in lib/ beside this script.
cd "$(dirname "$0")" || exit 1
export LD_LIBRARY_PATH="$PWD/lib"
export LD_PRELOAD="$PWD/lib/segv_report.so"     # a crash writes where it happened into the log
exec ./rawgl
