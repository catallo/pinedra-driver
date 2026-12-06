#!/bin/bash
# t16test.sh - the host check of PND_TEX16 (tools/t16test.c, after `make host`): its six frames with
# the switch off, 1 and 2, on both vertex paths. From the packet logs: the format of every texture
# in every frame as t16test.c's head has it, with as many levels as without the switch; the log
# without the switch the same as with PND_TEX16=0; the same with the driver thread; a texture
# back in 16 bits (frame 4) the image it was before to the bit; and with no level released
# (PND_KEEP_TEXTURES=1) the same logs wherever a released texture comes back in the format it was
# stored in, and other ones where it comes back in 32 bits (or nothing was released). Frames 1, 2,
# 3 and 5 rendered by the model (tools/render_capture.py): every pixel within 9 of the picture
# without the switch with 1, within 18 with 2, and not the same picture.
# Status 0 when all of it holds. About a minute. Seven of the driver's safeguards taken out one at
# a time each make it fail (2026-11-13).
cd "$(dirname "$0")/.." || exit 1
B=${T16TEST:-build/host/t16test}
[ -x $B ] || { echo "t16test.sh: no $B (make host)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/t16test.XXXXXX")
trap 'rm -rf "$T"' EXIT
bad=0
# the model's renders side by side, as many as there are cores (PND_JOBS): all 24 at once filled a
# CI runner's 16 GB
J=${PND_JOBS:-$(nproc)}
for p in e f; do
    m=""; [ $p = f ] && m=f
    $B "x$m" > "$T/$p.unset.log" 2> "$T/$p.err" || { echo "FAILED: t16test x$m"; bad=1; }
    for v in 0 1 2; do
        PND_TEX16=$v $B "x$m" > "$T/$p.$v.log" 2>> "$T/$p.err" || { echo "FAILED: t16test x$m (PND_TEX16=$v)"; bad=1; }
        PND_TEX16=$v $B "t$m" > "$T/$p.$v.t.log" 2>> "$T/$p.err" || { echo "FAILED: t16test t$m (PND_TEX16=$v)"; bad=1; }
        PND_TEX16=$v PND_KEEP_TEXTURES=1 $B "x$m" > "$T/$p.$v.keep.log" 2>> "$T/$p.err" || { echo "FAILED: t16test x$m (PND_TEX16=$v, kept)"; bad=1; }
        cmp -s "$T/$p.$v.log" "$T/$p.$v.t.log" || { echo "FAILED: path $p, PND_TEX16=$v: the log differs with the thread"; bad=1; }
        for f in 1 2 3 5; do
            while [ "$(jobs -rp | wc -l)" -ge "$J" ]; do wait -n; done   # $J renders at a time
            ( PND_TEX16=$v $B "x$m" $f "$T/$p.$v.$f" > /dev/null 2>> "$T/$p.err" \
                && python3 tools/render_capture.py "$T/$p.$v.$f" > "$T/$p.$v.$f.render" 2>&1 ) &
        done
    done
    cmp -s "$T/$p.unset.log" "$T/$p.0.log" || { echo "FAILED: path $p: PND_TEX16=0 is not the driver without the switch"; bad=1; }
done
wait
for p in e f; do
    python3 - "$T" $p <<'PY' || bad=1
import sys
T, p = sys.argv[1], sys.argv[2]
def binds(path):
    """per frame, the BIND_TEXTURE packets: (image crc, format, levels)"""
    fr = [[]]
    for l in open(path):
        w = l.split()
        if w[0] == "frame":
            fr.append([])
        elif w[0].startswith("06"):
            d = int(w[2], 16)
            fr[-1].append((w[1], (d >> 12) & 15, ((d >> 8) & 15) + 1))
    return [f for f in fr if f]
NAMES = {0: "RGBA8888", 1: "RGB565", 2: "RGBA5551", 3: "RGBA4444"}
# the formats of A to F in frames 0 to 5
WANT = {0: [[0] * 6] * 6,
        1: [[1, 1, 2, 0, 0, 0]] * 2 + [[1, 0, 2, 0, 0, 0], [0, 0, 2, 0, 0, 0]] + [[1, 0, 2, 0, 0, 0]] * 2,
        2: [[1, 1, 2, 3, 0, 3]] * 2 + [[1, 3, 2, 3, 0, 3], [0, 3, 2, 3, 0, 3]] + [[1, 3, 2, 3, 0, 3]] * 2}
bad = 0
base = binds("%s/%s.0.log" % (T, p))
for v in (0, 1, 2):
    b = binds("%s/%s.%d.log" % (T, p, v))
    k = binds("%s/%s.%d.keep.log" % (T, p, v))
    if [len(f) for f in b] != [6] * 6 or [len(f) for f in k] != [6] * 6:
        print("FAILED: path %s, PND_TEX16=%d: %s texture binds a frame, not six in six frames" % (p, v, [len(f) for f in b]))
        bad = 1
        continue
    for f in range(6):
        got = [x[1] for x in b[f]]
        if got != WANT[v][f]:
            print("FAILED: path %s, PND_TEX16=%d, frame %d: formats %s, not %s" % (
                p, v, f, " ".join(NAMES.get(x, str(x)) for x in got), " ".join(NAMES[x] for x in WANT[v][f])))
            bad = 1
        if [x[2] for x in b[f]] != [x[2] for x in base[f]]:
            print("FAILED: path %s, PND_TEX16=%d, frame %d: levels %s, not %s" % (p, v, f, [x[2] for x in b[f]], [x[2] for x in base[f]]))
            bad = 1
    if v and b[4][0] != b[2][0]:
        print("FAILED: path %s, PND_TEX16=%d: A back in 16 bits is not the image it was (%s, %s)" % (p, v, b[2][0][0], b[4][0][0]))
        bad = 1
    # released levels: where a texture comes back in the format it was stored in the packets are
    # those without a release (B's alpha of frame 2 with 1 and A's 32 bits of frame 3 are from the
    # 16 bits the image held: other bytes, by design)
    for f in range(6):
        for i in range(6):
            lossy = v and ((i == 1 and f >= 2 and v == 1) or (i == 0 and f == 3))
            if not lossy and b[f][i] != k[f][i]:
                print("FAILED: path %s, PND_TEX16=%d, frame %d, texture %s: %s with its levels released, %s without" % (
                    p, v, f, "ABCDEF"[i], b[f][i], k[f][i]))
                bad = 1
            if lossy and b[f][i] == k[f][i]:
                print("FAILED: path %s, PND_TEX16=%d, frame %d, texture %s: the same image with and without its levels "
                      "released: a texture in 16 bits for 32 was not released" % (p, v, f, "ABCDEF"[i]))
                bad = 1
sys.exit(bad)
PY
    for v in 1 2; do
        tol=9; [ $v = 2 ] && tol=18
        for f in 1 2 3 5; do
            [ -s "$T/$p.0.$f/expect.txt" ] && [ -s "$T/$p.$v.$f/expect.txt" ] || { echo "FAILED: path $p frame $f (PND_TEX16=$v): not rendered"; tail -n 3 "$T/$p.$v.$f.render"; bad=1; continue; }
            d=$(python3 tools/image_diff.py "$T/$p.0.$f/expect.txt" "$T/$p.$v.$f/expect.txt" --width 160 | head -n 1)
            n=${d%% *}; w=${d##* }
            [ "$n" -gt 0 ] && [ "$w" -le $tol ] || { echo "FAILED: path $p frame $f, PND_TEX16=$v against the switch off: $d (within $tol and not the same picture)"; bad=1; }
            eval "d_${v}_$f=\"\$n pixels, \$w at most\""
        done
    done
    echo "path $p: the formats of six textures in six frames with PND_TEX16 0, 1 and 2; frame 1 against the switch off: $d_1_1 with 1, $d_2_1 with 2"
done
[ -n "$T16TEST_KEEP" ] && cp -r "$T" "$T16TEST_KEEP"
[ $bad = 0 ] && echo "t16test: ok" || echo "t16test: FAILED"
exit $bad
