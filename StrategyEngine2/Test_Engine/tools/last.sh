#!/usr/bin/env bash
# Show the artifacts of the most recent run of a strategy (default gs5).
cd "$(dirname "$0")/.."
s=${1:-gs5}
d=$(ls -td out/${s}_* 2>/dev/null | head -1)
[ -z "$d" ] && { echo "no runs for $s"; exit 1; }
echo "run: $d"
ls -lh "$d" | tail -n +2 | awk '{printf "   %-14s %s\n", $9, $5}'
if [ -f "$d/debug.log" ]; then
    echo
    echo "--- debug.log (first entry signal) ---"
    grep -a 'ENTER' "$d/debug.log" | head -2
fi