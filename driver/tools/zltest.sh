#!/bin/bash
# zltest.sh - the host check of the held clears and the depth layers (tools/zltest.c, after
# `make host`): four frames of its scene captured with the features off (PND_CLEAR_TAIL=0
# PND_ZLAYERS=0), with the defaults, with two layers at most and with the layers but no clear held
# (PND_CLEAR_TAIL=0), on both vertex paths, each
# rendered by the model (tools/render_capture.py): the pictures must be the same. The packet logs
# must be the same with and without the driver thread, and the defaults' must have fewer CLEAR
# packets than the features off. Status 0 when all of it holds. About half a minute.
cd "$(dirname "$0")/.." || exit 1
B=${ZLTEST:-build/host/zltest}
[ -x $B ] || { echo "zltest.sh: no $B (make host)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/zltest.XXXXXX")
trap 'rm -rf "$T"' EXIT
bad=0
# the model's renders side by side, as many as there are cores (PND_JOBS): all 32 at once filled a
# CI runner's 16 GB and it was shut down
J=${PND_JOBS:-$(nproc)}
v_env() { case $1 in off) echo "PND_CLEAR_TAIL=0 PND_ZLAYERS=0";; two) echo "PND_ZLAYERS=2";; now) echo "PND_CLEAR_TAIL=0";; *) echo "PND_NONE=0";; esac; }
for p in e f; do
    m=""; [ $p = f ] && m=f
    for v in off on two now; do
        env $(v_env $v) $B "x$m" > "$T/$p.$v.log" 2> "$T/$p.$v.err" || { echo "FAILED: zltest x$m ($v)"; bad=1; }
        env $(v_env $v) $B "t$m" > "$T/$p.$v.t.log" 2>> "$T/$p.$v.err" || { echo "FAILED: zltest t$m ($v)"; bad=1; }
        cmp -s "$T/$p.$v.log" "$T/$p.$v.t.log" || { echo "FAILED: path $p, $v: the log differs with the thread"; bad=1; }
        for f in 2 3 4 5; do
            while [ "$(jobs -rp | wc -l)" -ge "$J" ]; do wait -n; done   # $J renders at a time
            ( env $(v_env $v) $B "x$m" $f "$T/$p.$v.$f" > /dev/null 2>> "$T/$p.$v.err" \
                && python3 tools/render_capture.py "$T/$p.$v.$f" > "$T/$p.$v.$f.render" 2>&1 ) &
        done
    done
done
wait
for p in e f; do
    c() { grep -c "^030[0-7]0000" "$T/$p.$1.log"; }
    [ "$(c on)" -lt "$(c off)" ] && [ "$(c two)" -lt "$(c off)" ] && [ "$(c on)" -le "$(c two)" ] \
        || { echo "FAILED: path $p: CLEAR packets $(c off) with the features off, $(c on) with the defaults, $(c two) with two layers"; bad=1; }
    for f in 2 3 4 5; do
        for v in on two now; do
            [ -s "$T/$p.off.$f/expect.txt" ] && [ -s "$T/$p.$v.$f/expect.txt" ] || { echo "FAILED: path $p frame $f ($v): not rendered"; cat "$T/$p.$v.$f.render" | tail -3; bad=1; continue; }
            d=$(python3 tools/image_diff.py "$T/$p.off.$f/expect.txt" "$T/$p.$v.$f/expect.txt" | head -1)
            case "$d" in "0 of "*) ;; *) echo "FAILED: path $p frame $f, $v against the features off: $d"; bad=1;; esac
        done
    done
    echo "path $p: CLEAR packets $(c off) with the features off, $(c on) with the defaults, $(c two) with two layers; frames 2 to 5 the same pictures"
done
[ -n "$ZLTEST_KEEP" ] && cp -r "$T" "$ZLTEST_KEEP"
[ $bad = 0 ] && echo "zltest: ok" || echo "zltest: FAILED"
exit $bad
