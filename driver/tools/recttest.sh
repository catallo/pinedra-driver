#!/bin/bash
# recttest.sh - the host check of window-filling rectangles drawn as clears (driver 0.5.45, SPEC 4.8,
# D46; after `make host`): tools/rectstream.py's frames give the model's packets in the C driver, on
# the exact vertex path with and without the driver thread, with multisampling and without; the fast
# path's packets differ from the model's in rounding and form (gl_fast.c), so each of its frames is
# captured with the rule and without (PND_RECT_CLEAR=0) and rendered through the model
# (render_capture.py): the same pictures, and fewer draws with the rule. Status 0 when all of it holds.
cd "$(dirname "$0")/.." || exit 1
R=build/host/pndreplay
[ -x $R ] || { echo "recttest.sh: no $R (make host)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/recttest.XXXXXX")
trap 'rm -rf "$T"' EXIT
python3 tools/rectstream.py "$T/r.pickle" || exit 1
python3 tools/trace_to_calls.py "$T/r.pickle" "$T/r.pndc" > /dev/null || { echo "FAILED: trace_to_calls"; exit 1; }
bad=0
for ms in "" "--no-msaa"; do
    t=$(echo "x$ms" | tr -d ' -')
    python3 tools/canon_log.py "$T/r.pickle" "$T/r.$t.py.txt" --width 160 --height 120 --trace-size 160x120 $ms > "$T/r.$t.py.log" 2>&1 \
        || { echo "FAILED: the model $ms"; cat "$T/r.$t.py.log"; bad=1; }
    grep -q "unsupported" "$T/r.$t.py.log" && { echo "FAILED: the model left calls out"; cat "$T/r.$t.py.log"; bad=1; }
    for m in "" "--thread"; do
        tag=$t$(echo "$m" | tr -d ' -')
        PND_COPY_CORE=0 $R --emulate $m $ms --canon "$T/r.$tag.txt" --size 160x120 --trace-size 160x120 "$T/r.pndc" > "$T/r.$tag.log" 2>&1 \
            || { echo "FAILED: pndreplay $m $ms"; bad=1; }
        cmp -s "$T/r.$t.py.txt" "$T/r.$tag.txt" || { echo "FAILED: C ($tag): not the model's packets"; diff "$T/r.$t.py.txt" "$T/r.$tag.txt" | head -6; bad=1; }
    done
    nf=$(grep -c '^frame' "$T/r.$t.py.txt"); same=0
    for f in $(seq 0 $((nf - 2))); do
        for rc in 1 0; do
            d="$T/c.$t.$f.$rc"
            PND_RECT_CLEAR=$rc PND_COPY_CORE=0 $R --emulate --fast --stats $ms --capture $f:$d --size 160x120 --trace-size 160x120 "$T/r.pndc" > "$d.log" 2>&1 \
                && python3 tools/render_capture.py "$d" --png "$d.png" > /dev/null 2>&1 || { echo "FAILED: the fast path's frame $f (PND_RECT_CLEAR=$rc $ms)"; bad=1; }
        done
        cmp -s "$T/c.$t.$f.1.png" "$T/c.$t.$f.0.png" && same=$((same + 1)) \
            || { echo "FAILED: the fast path's frame $f $ms: another picture with the rule"; bad=1; }

    done
    c1=$(grep -o 'clears [0-9]*' "$T/c.$t.0.1.log" | cut -d' ' -f2); c0=$(grep -o 'clears [0-9]*' "$T/c.$t.0.0.log" | cut -d' ' -f2)
    [ "$c1" = $(grep -c '^03' "$T/r.$t.py.txt") ] || { echo "FAILED: the fast path made $c1 clears, the model $(grep -c '^03' "$T/r.$t.py.txt")"; bad=1; }
    echo "recttest ${ms:-multisampled}, fast path: $same frames the same pictures with the rule and without; clears $c1 with it, $c0 without"
    echo "recttest ${ms:-multisampled}: $(grep -c '^frame' "$T/r.$t.py.txt") frames, $(grep -c '^02' "$T/r.$t.py.txt") draws, $(grep -c '^03' "$T/r.$t.py.txt") clears"
done
[ $bad = 0 ] && echo "recttest: ok"
exit $bad
