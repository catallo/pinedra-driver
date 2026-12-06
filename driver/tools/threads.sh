#!/bin/sh
# threads.sh [PROGRAM] [SECONDS] - on the MiSTer, over ssh while a program runs: every thread's share
# of a CPU over SECONDS (5), busiest first, with the core it last ran on; and for PROGRAM (the first
# process of that name) how long its main thread waited for its core while ready to run, and how often
# another thread pushed it off. A program whose frame time grows while its own CPU time doesn't is
# usually waiting there: something else runs on its core (doc/BENCHMARKS.md, 2026-11-23: a polling
# tool on the game's core cost it over a millisecond a frame).
P=${1:-}
S=${2:-5}
HZ=$(getconf CLK_TCK 2> /dev/null || echo 100)
snap() {
    cat /proc/[0-9]*/task/[0-9]*/stat 2> /dev/null | awk '{
        c = $0; sub(/^[^(]*\(/, "", c); sub(/\).*/, "", c); gsub(/ /, "_", c)
        r = $0; sub(/^.*\) /, "", r); split(r, f, " ")
        print $1, c, f[12] + f[13], f[37] }'
}
waits() { [ -n "$G" ] && echo "$(cut -d' ' -f2 /proc/$G/task/$G/schedstat) $(sed -n 's/^nonvoluntary_ctxt_switches:[^0-9]*//p' /proc/$G/task/$G/status)"; }
G=
[ -z "$P" ] || G=$(pidof "$P" | cut -d' ' -f1)
[ -z "$P" ] || [ -n "$G" ] || { echo "no $P running"; exit 1; }
A=$(mktemp) B=$(mktemp)
snap > "$A"; w1=$(waits)
sleep "$S"
snap > "$B"; w2=$(waits)
echo "threads over $S s (share of one core, the core last run on):"
awk -v s="$S" -v hz="$HZ" 'NR == FNR { a[$1] = $3; next }
    ($1 in a) && $3 > a[$1] { printf "%6.1f %%  core %s  %s (%s)\n", 100 * ($3 - a[$1]) / (s * hz), $4, $2, $1 }' "$A" "$B" |
    sort -rn | head -20
rm -f "$A" "$B"
[ -z "$G" ] || echo "$w1 $w2" | awk -v p="$P" -v s="$S" '{ printf "%s: its main thread waited %.0f ms of %s s for its core while ready to run, and was pushed off %d times\n", p, ($3 - $1) / 1e6, s, $4 - $2 }'
