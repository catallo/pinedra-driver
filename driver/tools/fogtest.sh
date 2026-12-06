#!/bin/bash
# fogtest.sh - the host check of the fog at vertices made by clipping and under flat shading (driver
# 0.5.50, SPEC D50; after `make host`): tools/fogstream.py's frames give the model's packets in the C
# driver, on the exact vertex path with and without the driver thread, with multisampling and
# without; the fast path's packets differ from the model's in rounding and form (gl_fast.c), so each
# of its frames is captured and rendered through the model (render_capture.py) beside the exact
# path's: at most one code apart. And the floor in front of the eye is lit in the frames with fog
# (frame 0 smooth, frame 4 flat-shaded: the drivers before 0.5.50 drew it dark, the fog of the
# floor's corners behind the eye or of its far provoking vertex). Status 0 when all of it holds.
cd "$(dirname "$0")/.." || exit 1
R=build/host/pndreplay
[ -x $R ] || { echo "fogtest.sh: no $R (make host)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/fogtest.XXXXXX")
trap 'rm -rf "$T"' EXIT
python3 tools/fogstream.py "$T/f.pickle" || exit 1
python3 tools/trace_to_calls.py "$T/f.pickle" "$T/f.pndc" > /dev/null || { echo "FAILED: trace_to_calls"; exit 1; }
bad=0
for ms in "" "--no-msaa"; do
    t=$(echo "x$ms" | tr -d ' -')
    python3 tools/canon_log.py "$T/f.pickle" "$T/f.$t.py.txt" --width 160 --height 120 --trace-size 160x120 $ms > "$T/f.$t.py.log" 2>&1 \
        || { echo "FAILED: the model $ms"; cat "$T/f.$t.py.log"; bad=1; }
    grep -q "unsupported" "$T/f.$t.py.log" && { echo "FAILED: the model left calls out"; cat "$T/f.$t.py.log"; bad=1; }
    for m in "" "--thread"; do
        tag=$t$(echo "$m" | tr -d ' -')
        $R --emulate $m $ms --canon "$T/f.$tag.txt" --size 160x120 --trace-size 160x120 "$T/f.pndc" > "$T/f.$tag.log" 2>&1 \
            || { echo "FAILED: pndreplay $m $ms"; bad=1; }
        cmp -s "$T/f.$t.py.txt" "$T/f.$tag.txt" || { echo "FAILED: C ($tag): not the model's packets"; diff "$T/f.$t.py.txt" "$T/f.$tag.txt" | head -6; bad=1; }
    done
    nf=$(grep -c '^frame' "$T/f.$t.py.txt"); near=
    for f in $(seq 0 $((nf - 2))); do
        for p in exact fast; do
            o=; [ $p = fast ] && o=--fast
            d="$T/c.$t.$f.$p"
            $R --emulate $o $ms --capture $f:$d --size 160x120 --trace-size 160x120 "$T/f.pndc" > "$d.log" 2>&1 \
                && python3 tools/render_capture.py "$d" > /dev/null 2>&1 || { echo "FAILED: the $p path's frame $f $ms"; bad=1; }
        done
        got=$(python3 - "$T/c.$t.$f.exact/expect.txt" "$T/c.$t.$f.fast/expect.txt" <<'EOF'
import sys
sys.path.insert(0, "tools")
import image_diff
a, b = image_diff.load(sys.argv[1]), image_diff.load(sys.argv[2])
worst = max(max(abs((x >> s & 255) - (y >> s & 255)) for s in (0, 8, 16, 24)) for x, y in zip(a, b))
print(worst, a[119 * 160 + 80] >> 16 & 255)         # the largest difference, the red of the bottom row's middle
EOF
)
        set -- $got
        [ "$1" -le 1 ] || { echo "FAILED: the fast path's frame $f $ms: $1 codes from the exact path's"; bad=1; }
        case $f in 0|4) near="$near $f:$2"; [ "$2" -ge 200 ] || { echo "FAILED: frame $f $ms: the floor in front of the eye dark (red $2)"; bad=1; } ;; esac
    done
    echo "fogtest ${ms:-multisampled}: $((nf - 1)) frames, the model's packets on the exact path, the fast path within one code; the floor's red in front of the eye (frame:red)$near"
done
[ $bad = 0 ] && echo "fogtest: ok"
exit $bad
