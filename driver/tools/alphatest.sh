#!/bin/bash
# alphatest.sh - the host check of the window without alpha (driver 0.5.61, SPEC D51; after `make
# host`): tools/alphastream.py's frames, blended by the factors that read the destination's alpha,
# give the model's packets in the C driver with the window's alpha and without it (pndreplay
# --no-alpha, the driver's PND_ALPHA_BITS=0; canon_log.py --no-alpha), on the exact path with and
# without the driver thread; and without alpha the packets are other ones. Status 0 when all of it
# holds. (Render targets keep their alpha: the model has none, tools/fbotest.c draws through them.)
cd "$(dirname "$0")/.." || exit 1
R=build/host/pndreplay
[ -x $R ] || { echo "alphatest.sh: no $R (make host)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/alphatest.XXXXXX")
trap 'rm -rf "$T"' EXIT
python3 tools/alphastream.py "$T/a.pickle" || exit 1
python3 tools/trace_to_calls.py "$T/a.pickle" "$T/a.pndc" > /dev/null || { echo "FAILED: trace_to_calls"; exit 1; }
bad=0
for na in "" "--no-alpha"; do
    t=x$(echo "$na" | tr -d ' -')
    python3 tools/canon_log.py "$T/a.pickle" "$T/a.$t.py.txt" --width 160 --height 120 --trace-size 160x120 $na > "$T/a.$t.py.log" 2>&1 \
        || { echo "FAILED: the model $na"; cat "$T/a.$t.py.log"; bad=1; }
    grep -q "unsupported" "$T/a.$t.py.log" && { echo "FAILED: the model left calls out"; cat "$T/a.$t.py.log"; bad=1; }
    for m in "" "--thread"; do
        tag=$t$(echo "$m" | tr -d ' -')
        $R --emulate $m $na --canon "$T/a.$tag.txt" --size 160x120 --trace-size 160x120 "$T/a.pndc" > "$T/a.$tag.log" 2>&1 \
            || { echo "FAILED: pndreplay $m $na"; bad=1; }
        cmp -s "$T/a.$t.py.txt" "$T/a.$tag.txt" || { echo "FAILED: C ($tag): not the model's packets"; diff "$T/a.$t.py.txt" "$T/a.$tag.txt" | head -6; bad=1; }
    done
done
cmp -s "$T/a.x.py.txt" "$T/a.xnoalpha.py.txt" && { echo "FAILED: the same packets with the window's alpha and without"; bad=1; }
# a render target keeps its alpha: the blend register's values in order (register 9) from the
# stream's blend function on (before it the context's start and glEnable), with the window's alpha
# the factors' own once (0x131: on, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA), without it changed at
# the window (0x003: GL_ONE, GL_ZERO), back at the object and again at the window at the end
python3 tools/alphastream.py --fbo "$T/f.pickle" && python3 tools/trace_to_calls.py "$T/f.pickle" "$T/f.pndc" > /dev/null \
    || { echo "FAILED: the render target's stream"; bad=1; }
for na in "" "--no-alpha"; do
    $R --emulate $na --canon "$T/f$na.txt" --size 160x120 --trace-size 160x120 "$T/f.pndc" > "$T/f$na.log" 2>&1 \
        || { echo "FAILED: pndreplay $na (render target)"; bad=1; }
done
got=$(grep '^01000009 ' "$T/f.txt" | cut -c10- | tr '\n' ' ' | sed 's/^.*\(00000131 \)/\1/')
got_na=$(grep '^01000009 ' "$T/f--no-alpha.txt" | cut -c10- | tr '\n' ' ' | sed 's/^[^1]*\(00000131 \)/\1/')
[ "$got" = "00000131 " ] || { echo "FAILED: with the window's alpha the blend register $got"; bad=1; }
[ "$got_na" = "00000131 00000003 00000131 00000003 " ] || { echo "FAILED: without it, render target, window, render target, window: $got_na"; bad=1; }
echo "alphatest: the blend register through a render target, the window and the render target: $got(with alpha), $got_na(without)"
echo "alphatest: $(grep -c '^frame' "$T/a.x.py.txt") frames, the model's packets in the C driver with and without the window's alpha," \
    "$(diff "$T/a.x.py.txt" "$T/a.xnoalpha.py.txt" | grep -c '^>') lines other ones without it"
[ $bad = 0 ] && echo "alphatest: ok"
exit $bad
