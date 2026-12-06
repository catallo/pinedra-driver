#!/bin/bash
# linetest.sh - the host check of single-sampled lines (driver 0.5.39, SPEC D40; after `make host`):
# tools/linestream.py's lines give the model's packets in the C driver, on the exact vertex path,
# with and without the driver thread, with multisampling and without. Status 0 when all of it holds.
cd "$(dirname "$0")/.." || exit 1
R=build/host/pndreplay
[ -x $R ] || { echo "linetest.sh: no $R (make host)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/linetest.XXXXXX")
trap 'rm -rf "$T"' EXIT
python3 tools/linestream.py "$T/l.pickle" || exit 1
python3 tools/trace_to_calls.py "$T/l.pickle" "$T/l.pndc" > /dev/null || { echo "FAILED: trace_to_calls"; exit 1; }
bad=0
for ms in "" "--no-msaa"; do
    t=$(echo "x$ms" | tr -d ' -')
    python3 tools/canon_log.py "$T/l.pickle" "$T/l.$t.py.txt" --width 160 --height 120 --trace-size 160x120 $ms > "$T/l.$t.py.log" 2>&1 \
        || { echo "FAILED: the model $ms"; cat "$T/l.$t.py.log"; bad=1; }
    for m in "" "--thread"; do
        tag=$t$(echo "$m" | tr -d ' -')
        $R --emulate $m $ms --canon "$T/l.$tag.txt" --size 160x120 --trace-size 160x120 "$T/l.pndc" > "$T/l.$tag.log" 2>&1 \
            || { echo "FAILED: pndreplay $m $ms"; bad=1; }
        cmp -s "$T/l.$t.py.txt" "$T/l.$tag.txt" || { echo "FAILED: C ($tag): not the model's packets"; diff "$T/l.$t.py.txt" "$T/l.$tag.txt" | head -6; bad=1; }
    done
    echo "linetest ${ms:-multisampled}: $(grep -c '^frame' "$T/l.$t.py.txt") frames, $(grep -c '^02' "$T/l.$t.py.txt") draws"
done
cmp -s "$T/l.x.py.txt" "$T/l.xnomsaa.py.txt" && { echo "FAILED: the same packets with and without multisampling"; bad=1; }
[ $bad = 0 ] && echo "linetest: ok"
exit $bad
