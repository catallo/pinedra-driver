#!/bin/bash
# paltest.sh - the host check of paletted textures (SPEC D35; after `make host`): the two call streams
# of tools/palstream.py, one with paletted textures, one with the same pictures as ordinary
# textures, give the same packets in the model and in the C driver, on both vertex paths, with
# and without the driver thread; the C driver's paletted stream gives the model's packets, and it
# bound images made with a palette before again. Status 0 when all of it holds. Some seconds.
cd "$(dirname "$0")/.." || exit 1
R=build/host/pndreplay
[ -x $R ] || { echo "paltest.sh: no $R (make host)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/paltest.XXXXXX")
trap 'rm -rf "$T"' EXIT
python3 tools/palstream.py "$T/pal.pickle" "$T/rgba.pickle" || exit 1
bad=0
for s in pal rgba; do
    python3 tools/canon_log.py "$T/$s.pickle" "$T/$s.py.txt" --width 160 --height 120 --trace-size 160x120 > "$T/$s.py.log" 2>&1 \
        || { echo "FAILED: the model on $s"; cat "$T/$s.py.log"; bad=1; }
    python3 tools/trace_to_calls.py "$T/$s.pickle" "$T/$s.pndc" > /dev/null || { echo "FAILED: trace_to_calls $s"; bad=1; }
    for m in "" "--fast" "--thread" "--thread --fast"; do
        tag=$(echo "x$m" | tr -d ' -')
        $R --emulate $m --canon "$T/$s.$tag.txt" --size 160x120 --trace-size 160x120 "$T/$s.pndc" > "$T/$s.$tag.log" 2>&1 \
            || { echo "FAILED: pndreplay $m $s"; bad=1; }
    done
done
grep -q "unsupported" "$T/pal.x.log" && { echo "FAILED: calls the driver did not know:"; grep unsupported "$T/pal.x.log"; bad=1; }
cmp -s "$T/pal.py.txt" "$T/rgba.py.txt" || { echo "FAILED: the model: paletted and ordinary textures differ"; diff "$T/pal.py.txt" "$T/rgba.py.txt" | head -5; bad=1; }
for tag in x xfast xthread xthreadfast; do
    cmp -s "$T/pal.$tag.txt" "$T/rgba.$tag.txt" || { echo "FAILED: C ($tag): paletted and ordinary textures differ"; diff "$T/pal.$tag.txt" "$T/rgba.$tag.txt" | head -5; bad=1; }
done
cmp -s "$T/pal.x.txt" "$T/pal.xthread.txt" || { echo "FAILED: C: the thread changes the packets"; bad=1; }
cmp -s "$T/pal.py.txt" "$T/pal.x.txt" || { echo "FAILED: the C driver's packets are not the model's"; diff "$T/pal.py.txt" "$T/pal.x.txt" | head -5; bad=1; }
r=$(grep "paletted textures:" "$T/pal.x.log")
case "$r" in *" 0 images bound again"*|"") echo "FAILED: no image bound again ($r)"; bad=1;; esac
echo "paltest: $(grep -c '^frame' "$T/pal.x.txt") frames, $(grep -c '^06' "$T/pal.x.txt") binds; $r"
[ $bad = 0 ] && echo "paltest: ok"
exit $bad
