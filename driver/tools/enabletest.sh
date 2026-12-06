#!/bin/bash
# enabletest.sh - the host check of glIsEnabled from the shadow (driver 0.5.33; after `make host`):
# tools/enabletest.c through the driver thread with PND_SHADOW_CHECK=1, which asks the driver too;
# no answer of the shadow may differ. Status 0 when none does. A few seconds.
cd "$(dirname "$0")/.." || exit 1
B=build/host/enabletest
[ -x $B ] || { echo "enabletest.sh: no $B (make host)"; exit 1; }
out=$(PND_SHADOW_CHECK=1 $B 2>&1)
bad=$(echo "$out" | grep -c "shadow's gl")
echo "$out" | grep "^enabletest:"
if [ "$bad" != 0 ]; then
    echo "$out" | grep "shadow's gl" | head -5
    echo "enabletest: FAILED ($bad answers differ, the first 50 printed)"
    exit 1
fi
echo "enabletest: ok"
