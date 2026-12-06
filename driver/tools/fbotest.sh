#!/bin/bash
# fbotest.sh - the host check of renderbuffers and glBlitFramebufferEXT (tools/fbotest.c, after
# `make host`): the pairs of modes whose packets must be the same, each with and without the
# driver thread, and the checks of their own. Status 0 when all of it holds.
cd "$(dirname "$0")/.." || exit 1
B=build/host/fbotest
[ -x $B ] || { echo "fbotest.sh: no $B (make host)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/fbotest.XXXXXX")
trap 'rm -rf "$T"' EXIT
bad=0
run() { $B "$@" > "$T/$1${2:+.$2}.log" 2> "$T/$1${2:+.$2}.err" || { echo "FAILED: fbotest $*"; cat "$T/$1${2:+.$2}.err"; bad=1; }; }
for m in game-window game-fbo menu-fbo menu-tex real-fbo real-tex keep-bound keep-rebind; do run $m; run $m t; done
same() {
    for t in "" .t; do
        if cmp -s "$T/$1$t.log" "$T/$2$t.log" && cmp -s "$T/$1.log" "$T/$1.t.log"; then :
        else echo "FAILED: $1 and $2 differ${t:+ (thread)}"; diff "$T/$1$t.log" "$T/$2$t.log" | head -20; bad=1; fi
    done
    echo "$1 = $2: $(wc -l < "$T/$1.log") lines, $(md5sum < "$T/$1.log" | cut -c1-12), with the thread the same"
}
same game-fbo game-window
same menu-fbo menu-tex
same real-fbo real-tex
same keep-bound keep-rebind
for m in restore end1 end2 end3 queries; do
    for t in "" t; do run $m $t; done
    cmp -s "$T/$m.log" "$T/$m.t.log" || { echo "FAILED: $m differs with the thread"; bad=1; }
    grep -h "pinedra:\|restore:" "$T/$m.err" | sed "s/^/  $m: /"
    case $m in end*) grep -q "surface of its own" "$T/$m.err" && grep -q "surface of its own" "$T/$m.t.err" \
        || { echo "FAILED: $m did not end the object's standing for the window"; bad=1; } ;; esac
done
# calls that change nothing and draws that reuse their arrays (tools/sametest.c): the same packets
# without the thread, with it, and with it and every call recorded
S=build/host/sametest
if [ -x $S ]; then
    $S > "$T/same.log" 2> "$T/same.err"; $S t > "$T/same.t.log" 2>> "$T/same.err"; PND_SAME=0 $S t > "$T/same.t0.log" 2>> "$T/same.err"
    if cmp -s "$T/same.log" "$T/same.t.log" && cmp -s "$T/same.log" "$T/same.t0.log" && [ -s "$T/same.log" ] && ! [ -s "$T/same.err" ]; then
        echo "sametest: $(wc -l < "$T/same.log") lines, $(md5sum < "$T/same.log" | cut -c1-12), the same with the thread and with every call recorded"
    else
        echo "FAILED: sametest differs"; diff "$T/same.log" "$T/same.t.log" | head -10; diff "$T/same.log" "$T/same.t0.log" | head -10; head -5 "$T/same.err"; bad=1
    fi
else
    echo "FAILED: no $S (make host)"; bad=1
fi
[ $bad = 0 ] && echo "fbotest: ok" || echo "fbotest: FAILED"
exit $bad
