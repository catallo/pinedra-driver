#!/bin/bash
# listtest.sh - the host check of display lists and of 0.5.25's OpenGL 1.0 calls (tools/listtest.c,
# after `make host`): each scene's two ways must give the same packets, on both vertex paths, with
# and without the driver thread. Status 0 when all of it holds.
cd "$(dirname "$0")/.." || exit 1
B=${LISTTEST:-build/host/listtest}
[ -x $B ] || { echo "listtest.sh: no $B (make host)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/listtest.XXXXXX")
trap 'rm -rf "$T"' EXIT
bad=0
run() { $B "$1" "$2" > "$T/out.$3" 2> "$T/err.$3" || { echo "FAILED: listtest $1 $2"; cat "$T/err.$3"; bad=1; }; }
for s in a e c v x i; do
    for p in "" f; do
        for t in "" t; do
            run $s "$p$t" a; run $s "n$p$t" b
            [ -s "$T/out.a" ] || { echo "FAILED: $s $p$t: no log"; bad=1; }
            cmp -s "$T/out.a" "$T/out.b" || { echo "FAILED: scene $s, flags '$p$t': the two ways differ"; diff "$T/out.a" "$T/out.b" | head -4; bad=1; }
        done
    done
    echo "scene $s: the two ways the same"
done
# a material between glBegin and glEnd: the fast path as the exact one
for t in "" t; do
    run m "$t" a; run m "f$t" b
    cmp -s "$T/out.a" "$T/out.b" || { echo "FAILED: scene m, thread '$t': the fast path differs from the exact one"; diff "$T/out.a" "$T/out.b" | head -4; bad=1; }
done
echo "scene m: the fast path as the exact one"
[ $bad = 0 ] && echo "listtest: ok" || echo "listtest: FAILED"
exit $bad
