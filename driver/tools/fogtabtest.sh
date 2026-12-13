#!/bin/bash
# fogtabtest.sh - the host check of the fast path's fog tables (driver 0.5.80; after `make host`):
# tools/fogtabtest.c, the table from the search that starts at the fog formula's edges against the blind
# search of 0.5.67 to 0.5.79, over edge and random fog settings. Status 0 when every table is the same.
cd "$(dirname "$0")/.." || exit 1
B=build/host/fogtabtest
[ -x $B ] || { echo "fogtabtest.sh: no $B (make host)"; exit 1; }
$B
