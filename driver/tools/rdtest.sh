#!/bin/bash
# rdtest.sh - the host check of reads of the frame being drawn and glCopyPixels (tools/rdtest.c, after
# `make host`): every mode with and without the driver thread, the logs of both the same. Status 0
# when all of it holds.
cd "$(dirname "$0")/.." || exit 1
B=build/host/rdtest
[ -x $B ] || { echo "rdtest.sh: no $B (make host)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/rdtest.XXXXXX")
trap 'rm -rf "$T"' EXIT
bad=0
for m in read depth cleared front copy copycpu raster texcopy texdepth pixlist; do
    for t in "" t; do
        $B $m $t > "$T/$m$t.log" 2> "$T/$m$t.err" || { echo "FAILED: rdtest $m $t"; cat "$T/$m$t.err"; bad=1; }
    done
    cmp -s "$T/$m.log" "$T/${m}t.log" || { echo "FAILED: $m differs with the thread"; diff "$T/$m.log" "$T/${m}t.log" | head; bad=1; }
    tail -n 1 "$T/$m.err"; grep -h "pinedra:" "$T/$m.err" | sed "s/^/  /"
done
exit $bad
