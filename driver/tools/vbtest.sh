#!/bin/bash
# vbtest.sh - the host check of a frame's vertex data beyond its 8 MB buffer (tools/vbtest.c, after
# `make host`): on both vertex paths, with and without the driver thread, with PND_VTX_CHECK=1 (the
# driver compares the bytes at every draw's address with the draw's own): every frame borrows, no
# draw is dropped, no data misplaced, the same packet log with and without the thread. Status 0
# when all of it holds. A few seconds.
cd "$(dirname "$0")/.." || exit 1
B=${VBTEST:-build/host/vbtest}
[ -x $B ] || { echo "vbtest.sh: no $B (make host)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/vbtest.XXXXXX")
trap 'rm -rf "$T"' EXIT
bad=0
for m in "" f; do
    for t in "" t; do
        PND_VTX_CHECK=1 $B "$t$m" > "$T/log.$t$m" 2> "$T/err.$t$m" || { echo "FAILED: vbtest $t$m"; bad=1; }
        r=$(tail -n 1 "$T/err.$t$m")
        case "$r" in "borrows 4 dropped 0 "*) ;; *) echo "FAILED: vbtest $t$m: $r"; bad=1;; esac
        grep -q "is not the draw's" "$T/err.$t$m" && { echo "FAILED: vbtest $t$m: misplaced vertex data"; grep -m 3 "is not the draw's" "$T/err.$t$m"; bad=1; }
        echo "vbtest ${t:-.}${m:-.}: $r"
    done
    cmp -s "$T/log.$m" "$T/log.t$m" || { echo "FAILED: vbtest $m: the log differs with the thread"; bad=1; }
done
[ $bad = 0 ] && echo "vbtest: ok"
exit $bad
