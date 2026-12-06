#!/bin/bash
# mstest.sh - the host check of GL_MULTISAMPLE switched while a program runs (driver 0.5.49, SPEC
# D49; after `make host`): tools/msstream.py's frames give the model's packets in the C driver, on
# the exact vertex path, with and without the driver thread, with multisampling and without, and
# the framebuffer's setting (FB_CONFIG) at the start of the frames it names. Status 0 when all of
# it holds.
cd "$(dirname "$0")/.." || exit 1
R=build/host/pndreplay
[ -x $R ] || { echo "mstest.sh: no $R (make host)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/mstest.XXXXXX")
trap 'rm -rf "$T"' EXIT
python3 tools/msstream.py "$T/m.pickle" || exit 1
python3 tools/trace_to_calls.py "$T/m.pickle" "$T/m.pndc" > /dev/null || { echo "FAILED: trace_to_calls"; exit 1; }
bad=0
# the frames whose packets hold FB_CONFIG (register 0x1B), after the context's own at its start
fbcfg() { awk '/^frame/ { f = $2 } /^0100001b/ { printf "%s:%s ", f, $2 }' "$1"; }
for ms in "" "--no-msaa"; do
    t=$(echo "x$ms" | tr -d ' -')
    python3 tools/canon_log.py "$T/m.pickle" "$T/m.$t.py.txt" --width 160 --height 120 --trace-size 160x120 $ms > "$T/m.$t.py.log" 2>&1 \
        || { echo "FAILED: the model $ms"; cat "$T/m.$t.py.log"; bad=1; }
    for m in "" "--thread"; do
        tag=$t$(echo "$m" | tr -d ' -')
        $R --emulate $m $ms --canon "$T/m.$tag.txt" --size 160x120 --trace-size 160x120 "$T/m.pndc" > "$T/m.$tag.log" 2>&1 \
            || { echo "FAILED: pndreplay $m $ms"; bad=1; }
        cmp -s "$T/m.$t.py.txt" "$T/m.$tag.txt" || { echo "FAILED: C ($tag): not the model's packets"; diff "$T/m.$t.py.txt" "$T/m.$tag.txt" | head -6; bad=1; }
    done
    got=$(fbcfg "$T/m.$t.py.txt")
    want=$([ -z "$ms" ] && echo "0:00000001 1:00000000 2:00000001 4:00000000 5:00000001 " || echo "0:00000000 ")
    [ "$got" = "$want" ] || { echo "FAILED: FB_CONFIG ${ms:-multisampled} at frame:value $got, not $want"; bad=1; }
    echo "mstest ${ms:-multisampled}: $(grep -c '^frame' "$T/m.$t.py.txt") frames, FB_CONFIG at $got"
done
[ $bad = 0 ] && echo "mstest: ok"
exit $bad
