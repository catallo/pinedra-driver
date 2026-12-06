#!/bin/bash
# ordtest.sh - the host check of ordered translucency and window-space vertices (driver 0.5.44, SPEC
# 4.6, 4.7; triangles past the guard band cut at it, 0.5.46, D47; after `make host`):
# tools/ordstream.py's sets give the model's packets in the C driver, on the exact vertex path and
# on the fast one (which leaves these draws to the exact path), with and without the driver thread,
# with multisampling and without, window-space array draws the short way (gl_draw.c, win_arrays)
# and the exact one (PND_ORD_FAST=0); copies by the CPU (PND_COPY_CORE=0), as the model has them;
# every texture block a frame binds unchanged at its end (PND_TEX_CHECK=1: a set draws its
# triangles with the images they were drawn with); window-space vertices into and from a texture
# (render targets are the C driver's alone): its paths alike; and (0.5.46) the stream replayed at
# 1.5 times its size, window coordinates mapped as the viewport is (the short way in binary64).
# Status 0 when all of it holds.
cd "$(dirname "$0")/.." || exit 1
R=build/host/pndreplay
[ -x $R ] || { echo "ordtest.sh: no $R (make host)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/ordtest.XXXXXX")
trap 'rm -rf "$T"' EXIT
python3 tools/ordstream.py "$T/o.pickle" || exit 1
python3 tools/trace_to_calls.py "$T/o.pickle" "$T/o.pndc" > /dev/null || { echo "FAILED: trace_to_calls"; exit 1; }
bad=0
for ms in "" "--no-msaa"; do
    t=$(echo "x$ms" | tr -d ' -')
    python3 tools/canon_log.py "$T/o.pickle" "$T/o.$t.py.txt" --width 160 --height 120 --trace-size 160x120 $ms > "$T/o.$t.py.log" 2>&1 \
        || { echo "FAILED: the model $ms"; cat "$T/o.$t.py.log"; bad=1; }
    grep -q "unsupported" "$T/o.$t.py.log" && { echo "FAILED: the model left calls out"; cat "$T/o.$t.py.log"; bad=1; }
    for of in 1 0; do
    for m in "" "--thread" "--fast" "--fast --thread"; do
        tag=$t$(echo "$m" | tr -d ' -')$of
        PND_TEX_CHECK=1 PND_ORD_FAST=$of PND_COPY_CORE=0 $R --emulate $m $ms --canon "$T/o.$tag.txt" --size 160x120 --trace-size 160x120 "$T/o.pndc" > "$T/o.$tag.log" 2>&1 \
            || { echo "FAILED: pndreplay $m $ms PND_ORD_FAST=$of"; bad=1; }
        grep -h "changed after it was bound" "$T/o.$tag.log" && { echo "FAILED: ($tag): a texture image a set still draws with was changed in place"; bad=1; }
        cmp -s "$T/o.$t.py.txt" "$T/o.$tag.txt" || { echo "FAILED: C ($tag): not the model's packets"; diff "$T/o.$t.py.txt" "$T/o.$tag.txt" | head -6; bad=1; }
    done
    done
    echo "ordtest ${ms:-multisampled}: $(grep -c '^frame' "$T/o.$t.py.txt") frames, $(grep -c '^02' "$T/o.$t.py.txt") draws, $(grep -c '^06' "$T/o.$t.py.txt") binds"
done
cmp -s "$T/o.x.py.txt" "$T/o.xnomsaa.py.txt" && { echo "FAILED: the same packets with and without multisampling"; bad=1; }
# a replay's scale: 240 x 180 from the stream's 160 x 120
python3 tools/canon_log.py "$T/o.pickle" "$T/s.py.txt" --width 240 --height 180 --trace-size 160x120 --no-msaa > "$T/s.py.log" 2>&1 \
    || { echo "FAILED: the model, scaled"; cat "$T/s.py.log"; bad=1; }
for of in 1 0; do
    for m in "" "--thread" "--fast"; do
        tag=s$(echo "$m" | tr -d ' -')$of
        PND_ORD_FAST=$of PND_COPY_CORE=0 $R --emulate $m --no-msaa --canon "$T/$tag.txt" --size 240x180 --trace-size 160x120 "$T/o.pndc" > "$T/$tag.log" 2>&1 \
            || { echo "FAILED: pndreplay $m PND_ORD_FAST=$of (scaled)"; bad=1; }
        cmp -s "$T/s.py.txt" "$T/$tag.txt" || { echo "FAILED: C ($tag): not the model's packets"; diff "$T/s.py.txt" "$T/$tag.txt" | head -6; bad=1; }
    done
done
echo "ordtest scaled 1.5: $(grep -c '^frame' "$T/s.py.txt") frames, $(grep -c '^02' "$T/s.py.txt") draws"
# window-space vertices into a texture and from it (its coordinates scaled): the C paths alike
python3 tools/ordstream.py --rt "$T/r.pickle" && python3 tools/trace_to_calls.py "$T/r.pickle" "$T/r.pndc" > /dev/null \
    || { echo "FAILED: the render target's stream"; exit 1; }
for of in 1 0; do
    for m in "" "--thread"; do
        tag=r$(echo "$m" | tr -d ' -')$of
        PND_ORD_FAST=$of PND_COPY_CORE=0 $R --emulate $m --canon "$T/$tag.txt" --size 160x120 --trace-size 160x120 "$T/r.pndc" > "$T/$tag.log" 2>&1 \
            || { echo "FAILED: pndreplay $m PND_ORD_FAST=$of (render target)"; bad=1; }
        grep -q "unsupported" "$T/$tag.log" && { echo "FAILED: ($tag) calls left out"; grep unsupported "$T/$tag.log" | head -3; bad=1; }
        cmp -s "$T/r1.txt" "$T/$tag.txt" || { echo "FAILED: C ($tag): not the same packets as r1"; diff "$T/r1.txt" "$T/$tag.txt" | head -6; bad=1; }
    done
done
echo "ordtest render target: $(grep -c '^frame' "$T/r1.txt") frames, $(grep -c '^02' "$T/r1.txt") draws, the C paths alike"
[ $bad = 0 ] && echo "ordtest: ok"
exit $bad
