#!/bin/bash
# vptest.sh - the host check of draws cut to the viewport (tools/vptest.c, after `make host`): its
# second frame captured on both vertex paths, rendered by the model, the pixels looked at: the
# triangle inside the letterbox only, the clears by the scissor alone. The packet logs the same
# with the driver thread. Status 0 when all of it holds.
cd "$(dirname "$0")/.." || exit 1
B=${VPTEST:-build/host/vptest}
[ -x $B ] || { echo "vptest.sh: no $B (make host)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/vptest.XXXXXX")
trap 'rm -rf "$T"' EXIT
bad=0
for p in e f; do
    m=x; [ $p = f ] && m=xf
    $B $m > "$T/$p.log" 2> "$T/$p.err" && $B t${m#x} > "$T/$p.t.log" 2>> "$T/$p.err" || { echo "FAILED: vptest $m"; bad=1; }
    cmp -s "$T/$p.log" "$T/$p.t.log" || { echo "FAILED: path $p: the log differs with the thread"; bad=1; }
    $B $m 1 "$T/$p.cap" > /dev/null 2>> "$T/$p.err" && python3 tools/render_capture.py "$T/$p.cap" > "$T/$p.render" 2>&1
    python3 - "$T/$p.cap/expect.txt" $p <<'PY' || bad=1
import sys
sys.path.insert(0, "tools"); sys.path.insert(0, "../tests")
from image_diff import load
from helpers import rgb
try:
    px = load(sys.argv[1])
except OSError:
    print("FAILED: path %s: not rendered" % sys.argv[2]); sys.exit(1)
W = 160
G, Y, M, WH = (0, 255, 0), (255, 255, 0), (255, 0, 255), (255, 255, 255)
want = [((80, 10), G), ((80, 110), G), ((80, 29), G), ((80, 30), Y), ((80, 60), Y), ((80, 89), Y), ((80, 90), G),
        ((150, 60), Y), ((40, 60), Y), ((39, 60), WH), ((10, 60), WH), ((10, 30), WH), ((10, 29), M), ((10, 10), M),
        ((10, 110), M), ((39, 5), M), ((40, 5), G)]
bad = [(xy, rgb(px[xy[1] * W + xy[0]]), c) for xy, c in want if rgb(px[xy[1] * W + xy[0]]) != c]
for xy, got, c in bad:
    print("FAILED: path %s: pixel %s is %s, not %s" % (sys.argv[2], xy, got, c))
sys.exit(1 if bad else 0)
PY
    echo "path $p: $(grep -c '^0100000[01] ' "$T/$p.log") scissor register packets, $(grep -c '^030' "$T/$p.log") clears; 17 pixels looked at"
done
[ $bad = 0 ] && echo "vptest: ok" || echo "vptest: FAILED"
exit $bad
