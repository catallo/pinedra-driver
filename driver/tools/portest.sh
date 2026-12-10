#!/bin/bash
# portest.sh - the host check of a window on end (tools/portest.c, after `make host`): its second frame
# captured, rendered by the model, the pixels looked at: black at both sides of the window, the window
# in the middle of a 4:3 framebuffer of its height (120 x 160 in 214 x 160; 360 x 480 with half the
# lines in 640 x 240), the scissor's columns at the window's left edge. The packet logs the same with
# the driver thread, the queries the program's own values. Status 0 when all of it holds.
cd "$(dirname "$0")/.." || exit 1
B=${PORTEST:-build/host/portest}
[ -x $B ] || { echo "portest.sh: no $B (make host)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/portest.XXXXXX")
trap 'rm -rf "$T"' EXIT
bad=0
for m in x h; do
    $B $m > "$T/$m.log" 2> "$T/$m.err" && $B t${m#x} > "$T/$m.t.log" 2>> "$T/$m.err" || { echo "FAILED: portest $m"; cat "$T/$m.err"; bad=1; }
    cmp -s "$T/$m.log" "$T/$m.t.log" || { echo "FAILED: $m: the log differs with the thread"; bad=1; }
    $B $m 1 "$T/$m.cap" > /dev/null 2>> "$T/$m.err" && python3 tools/render_capture.py "$T/$m.cap" > "$T/$m.render" 2>&1
    python3 - "$T/$m.cap/expect.txt" $m <<'PY' || bad=1
import sys
sys.path.insert(0, "tools"); sys.path.insert(0, "../tests")
from image_diff import load
from helpers import rgb
try:
    px = load(sys.argv[1])
except OSError:
    print("FAILED: %s: not rendered" % sys.argv[2]); sys.exit(1)
K, M, Y = (0, 0, 0), (255, 0, 255), (255, 255, 0)
if sys.argv[2] == "h":
    W, H, x0, ww = 640, 240, 140, 360
else:
    W, H, x0, ww = 214, 160, 47, 120
if len(px) != W * H:
    print("FAILED: %s: %d pixels, not %d x %d" % (sys.argv[2], len(px), W, H)); sys.exit(1)
want = []
for y in (0, H // 2, H - 1):
    want += [((0, y), K), ((x0 - 1, y), K), ((x0, y), M), ((x0 + 9, y), M), ((x0 + 10, y), Y),
             ((x0 + ww - 1, y), Y), ((x0 + ww, y), K), ((W - 1, y), K)]
bad = [(xy, rgb(px[xy[1] * W + xy[0]]), c) for xy, c in want if rgb(px[xy[1] * W + xy[0]]) != c]
for xy, got, c in bad:
    print("FAILED: %s: pixel %s is %s, not %s" % (sys.argv[2], xy, got, c))
print("%s: %d x %d framebuffer, the window at x %d to %d, 24 pixels looked at" % (sys.argv[2], W, H, x0, x0 + ww - 1))
sys.exit(1 if bad else 0)
PY
done
[ $bad = 0 ] && echo "portest: ok" || echo "portest: FAILED"
exit $bad
