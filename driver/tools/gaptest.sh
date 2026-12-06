#!/bin/bash
# gaptest.sh - the host check of the library's front (tools/gaptest.c, after `make host`): the
# type variants, the integer lights and materials, transposed matrices, glListBase, buffer objects,
# several draws in one call and glInterleavedArrays must make the packets of the same scene said
# with the calls the driver had before; on both vertex paths, with the driver thread, and with it
# and every call recorded (PND_SAME=0). Status 0 when all of it holds.
cd "$(dirname "$0")/.." || exit 1
B=${GAPTEST:-build/host/gaptest}
[ -x $B ] || { echo "gaptest.sh: no $B (make host)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/gaptest.XXXXXX")
trap 'rm -rf "$T"' EXIT
bad=0
for p in "" f; do
    for m in "" n t nt; do
        $B "$m$p" > "$T/$m$p.log" 2> "$T/$m$p.err" || { echo "FAILED: gaptest $m$p"; cat "$T/$m$p.err"; bad=1; }
    done
    PND_SAME=0 $B "nt$p" > "$T/nt0$p.log" 2> "$T/nt0$p.err" || { echo "FAILED: gaptest nt$p (PND_SAME=0)"; cat "$T/nt0$p.err"; bad=1; }
    [ -s "$T/$p.log" ] || { echo "FAILED: no log"; bad=1; }
    for m in n t nt nt0; do
        cmp -s "$T/$p.log" "$T/$m$p.log" || { echo "FAILED: path ${p:-exact}: '$m' differs from the old calls' log"; diff "$T/$p.log" "$T/$m$p.log" | head -6; bad=1; }
    done
    # stderr: nothing from the old calls, the one note of buffer objects from the new
    [ -s "$T/$p.err" ] && { echo "FAILED: the old calls print:"; head -3 "$T/$p.err"; bad=1; }
    grep -v "draws from buffer objects" "$T/n$p.err" | grep -q . && { echo "FAILED: the new calls print:"; head -5 "$T/n$p.err"; bad=1; }
    grep -q "draws from buffer objects" "$T/n$p.err" || { echo "FAILED: no note of buffer objects"; bad=1; }
    echo "path ${p:-exact}: $(wc -l < "$T/$p.log") lines, $(md5sum < "$T/$p.log" | cut -c1-12): the new calls, the thread and PND_SAME=0 the same"
done
[ $bad = 0 ] && echo "gaptest: ok" || echo "gaptest: FAILED"
exit $bad
