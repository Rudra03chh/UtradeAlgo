#!/usr/bin/env bash
# Is the latest run of $1 still making progress, or wedged?
cd "$(dirname "$0")/.."
s=${1:-gs3}
d=$(ls -td out/${s}_* 2>/dev/null | head -1)
echo "run dir: $d"
a=$(stat -c %s "$d/debug.log" 2>/dev/null || echo 0)
sleep 4
b=$(stat -c %s "$d/debug.log" 2>/dev/null || echo 0)
echo "debug.log: ${a} -> ${b} bytes  (delta $((b-a)))"
if [ "$a" = "$b" ]; then echo "STALLED (no new log output in 4s)"; else echo "still progressing"; fi
echo "--- last lines ---"
tail -c 1200 "$d/debug.log" 2>/dev/null | tail -6