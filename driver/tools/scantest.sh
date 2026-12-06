#!/bin/bash
# scantest.sh - the host check of the analog output's refresh as a program asks for it (driver 0.5.48,
# src/scan.c; core 1.4.0, doc/CORE.md section 7; after `make host`): tools/scantest.c over 40 to 70 a
# second in thousandths and real systems' rates, every entry decoded as the core takes it and
# checked against the modes' timing and the bounds CRTs take. Status 0 when all of it holds.
cd "$(dirname "$0")/.." || exit 1
[ -x build/host/scantest ] || { echo "scantest.sh: no build/host/scantest (make host)"; exit 1; }
build/host/scantest > /dev/null || { build/host/scantest | grep -E "FAIL|failures" | head -20; exit 1; }
echo "scantest: ok"
