#!/bin/bash
# textest.sh - the host check of textures uploaded straight into the core's memory (driver 0.5.30;
# after `make host`): tools/texstream.py's call stream (every pixel format, sizes from 1 x 1 up, and
# what may follow such an upload) gives the model's packets in the C driver with and without the
# driver thread (on the fast vertex path, which draws otherwise, the model's texture binds: each
# image's bytes and descriptor), and the C driver uploaded textures straight (its copy from the
# window by the CPU, PND_COPY_CORE=0, as the model has it). Status 0 when all
# of it holds. Some seconds.
cd "$(dirname "$0")/.." || exit 1
R=build/host/pndreplay
[ -x $R ] || { echo "textest.sh: no $R (make host)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/textest.XXXXXX")
trap 'rm -rf "$T"' EXIT
python3 tools/texstream.py "$T/tex.pickle" || exit 1
bad=0
python3 tools/canon_log.py "$T/tex.pickle" "$T/tex.py.txt" --width 160 --height 120 --trace-size 160x120 > "$T/tex.py.log" 2>&1 \
    || { echo "FAILED: the model"; cat "$T/tex.py.log"; bad=1; }
python3 tools/trace_to_calls.py "$T/tex.pickle" "$T/tex.pndc" > /dev/null || { echo "FAILED: trace_to_calls"; bad=1; }
for m in "" "--fast" "--thread" "--thread --fast"; do
    tag=$(echo "x$m" | tr -d ' -')
    PND_COPY_CORE=0 $R --emulate $m --canon "$T/tex.$tag.txt" --size 160x120 --trace-size 160x120 "$T/tex.pndc" > "$T/tex.$tag.log" 2>&1 \
        || { echo "FAILED: pndreplay $m"; bad=1; }
    if [ "$tag" = x ] || [ "$tag" = xthread ]; then
        cmp -s "$T/tex.py.txt" "$T/tex.$tag.txt" || { echo "FAILED: C ($tag): not the model's packets"; diff "$T/tex.py.txt" "$T/tex.$tag.txt" | head -6; bad=1; }
    else                                # the fast path draws otherwise (indexed): its binds the model's
        cmp -s <(grep '^06' "$T/tex.py.txt") <(grep '^06' "$T/tex.$tag.txt") \
            || { echo "FAILED: C ($tag): not the model's binds"; diff <(grep '^06' "$T/tex.py.txt") <(grep '^06' "$T/tex.$tag.txt") | head -6; bad=1; }
    fi
done
grep -q "unsupported" "$T/tex.x.log" && { echo "FAILED: calls the driver did not know:"; grep unsupported "$T/tex.x.log"; bad=1; }
r=$(grep "straight from" "$T/tex.x.log")
[ -z "$r" ] && { echo "FAILED: no texture uploaded straight"; bad=1; }
echo "textest: $(grep -c '^frame' "$T/tex.x.txt") frames, $(grep -c '^06' "$T/tex.x.txt") binds; $r"
[ $bad = 0 ] && echo "textest: ok"
exit $bad
