#!/bin/bash
# spritetest.sh - the host check of point sprites and point size arrays (driver 0.5.62, SPEC 4.9,
# D52; after `make host`): tools/spritestream.py's frames give the model's packets in the C driver,
# on the exact path with and without the driver thread, with multisampling and without; the fast
# path's packets differ from the model's in rounding and form (gl_fast.c), so each of its frames is
# captured and rendered through the model (render_capture.py) beside the exact path's: at most one
# code apart. Status 0 when all of it holds.
cd "$(dirname "$0")/.." || exit 1
R=build/host/pndreplay
[ -x $R ] || { echo "spritetest.sh: no $R (make host)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/spritetest.XXXXXX")
trap 'rm -rf "$T"' EXIT
python3 tools/spritestream.py "$T/s.pickle" || exit 1
python3 tools/trace_to_calls.py "$T/s.pickle" "$T/s.pndc" > /dev/null || { echo "FAILED: trace_to_calls"; exit 1; }
bad=0
for ms in "" "--no-msaa"; do
    t=x$(echo "$ms" | tr -d ' -')
    python3 tools/canon_log.py "$T/s.pickle" "$T/s.$t.py.txt" --width 160 --height 120 --trace-size 160x120 $ms > "$T/s.$t.py.log" 2>&1 \
        || { echo "FAILED: the model $ms"; cat "$T/s.$t.py.log"; bad=1; }
    grep -q "unsupported" "$T/s.$t.py.log" && { echo "FAILED: the model left calls out"; cat "$T/s.$t.py.log"; bad=1; }
    for m in "" "--thread"; do
        tag=$t$(echo "$m" | tr -d ' -')
        $R --emulate $m $ms --canon "$T/s.$tag.txt" --size 160x120 --trace-size 160x120 "$T/s.pndc" > "$T/s.$tag.log" 2>&1 \
            || { echo "FAILED: pndreplay $m $ms"; bad=1; }
        grep -q "unsupported" "$T/s.$tag.log" && { echo "FAILED: pndreplay left calls out"; grep unsupported "$T/s.$tag.log"; bad=1; }
        cmp -s "$T/s.$t.py.txt" "$T/s.$tag.txt" || { echo "FAILED: C ($tag): not the model's packets"; diff "$T/s.$t.py.txt" "$T/s.$tag.txt" | head -6; bad=1; }
    done
    nf=$(grep -c '^frame' "$T/s.$t.py.txt"); worst=
    for f in $(seq 0 $((nf - 2))); do
        for p in exact fast; do
            o=; [ $p = fast ] && o=--fast
            d="$T/c.$t.$f.$p"
            $R --emulate $o $ms --capture $f:$d --size 160x120 --trace-size 160x120 "$T/s.pndc" > "$d.log" 2>&1 \
                && python3 tools/render_capture.py "$d" > /dev/null 2>&1 || { echo "FAILED: the $p path's frame $f $ms"; bad=1; }
        done
        got=$(python3 - "$T/c.$t.$f.exact/expect.txt" "$T/c.$t.$f.fast/expect.txt" <<'EOF'
import sys
sys.path.insert(0, "tools")
import image_diff
a, b = image_diff.load(sys.argv[1]), image_diff.load(sys.argv[2])
worst = max(max(abs((x >> s & 255) - (y >> s & 255)) for s in (0, 8, 16, 24)) for x, y in zip(a, b))
lit = sum(1 for x in a if x & 0xFFFFFF != a[0] & 0xFFFFFF)
print(worst, lit)
EOF
)
        set -- $got
        worst="$worst $f:$1/$2"
        [ "$1" -le 1 ] || { echo "FAILED: the fast path's frame $f $ms: $1 codes from the exact path's"; bad=1; }
    done
    echo "spritetest ${ms:-multisampled}: $((nf - 1)) frames, the model's packets on the exact path; the fast path's largest difference (frame:codes/pixels unlike the corner's)$worst"
done
[ $bad = 0 ] && echo "spritetest: ok"
exit $bad
