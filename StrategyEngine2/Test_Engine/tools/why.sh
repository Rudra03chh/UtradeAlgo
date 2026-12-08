#!/usr/bin/env bash
# Show why a strategy did / did not trade: the init + setup + signal lines from
# its most recent run's debug.log.
cd "$(dirname "$0")/.."
for s in "$@"; do
    d=$(ls -td out/${s}_* 2>/dev/null | head -1)
    echo "===================== $s   ($d)"
    if [ -z "$d" ]; then echo "  no run found"; continue; fi
    grep -aiE 'failinit|not set|invalid|no valid|no bracket|spot=0|setup|queued|ENTER|SELL_SKEW|BUY_SKEW|no PE|skipping' "$d/debug.log" \
        | sed 's/^\[[^]]*\] //' | head -8
done