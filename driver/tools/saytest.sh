#!/bin/bash
# saytest.sh - the host check of the driver's lines written by a thread of their own (driver 0.5.79,
# src/say.c; after `make host`): tools/saytest.c with stderr a small pipe it reads when it chooses.
# No call waits for a log that takes nothing, the lines arrive whole and in order, a full ring's
# lost lines are told, the flush and the library's end write everything (two seconds at most when
# nobody reads), a fork's child writes none of the parent's lines, the library unloaded leaves no
# thread, PND_LOG_THREAD=0 writes at once. Status 0 when all of it holds. Five seconds.
cd "$(dirname "$0")/.." || exit 1
B=build/host/saytest
[ -x $B ] && [ -f build/host/libsaytest.so ] || { echo "saytest.sh: no $B (make host)"; exit 1; }
out=$($B "$PWD/build/host/libsaytest.so" 2> /dev/null)
if [ "$(echo "$out" | tail -n 1)" != "saytest: ok" ]; then
    echo "$out" | grep -E "FAIL|^ " | head -20
    echo "saytest: FAILED"
    exit 1
fi
echo "saytest: ok"
