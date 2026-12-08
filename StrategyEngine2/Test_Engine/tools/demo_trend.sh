#!/usr/bin/env bash
# End-to-end: generate a trending market, replay GS5 against it.
set -e
cd "$(dirname "$0")/.."

echo "===== 1. generate a steady rally 24000 -> 24400"
./bin/gen_ticks --path trend --spot 24000 --spot-end 24400 \
                --ticks 3000 --interval-ms 100 --noise 3 --strikes 14 2>/dev/null \
    | grep -E '^wrote|^  path|^  chain'

echo
echo "===== 2. replay GS5 against it"
./bin/run gs5 --symbolsCsv data/symbols.csv --ticksCsv data/ticks.csv \
              --tickMs 100 --quiet 1 2>/dev/null \
    | grep -E '^  chain|^=== |^  [0-9]{2}:[0-9]{2} t=|^  fills=|TOTAL|^  [a-z_]+ +[0-9]' \
    | head -20

echo
echo "===== 3. same thing from your OWN spot path (--path file)"
python3 - <<'PY'
import math
with open('/tmp/myday.csv','w') as f:
    f.write('t,spot\n')
    for t in range(3000):
        # a slow rally with an intraday dip - any shape you can express
        f.write(f"{t},{24000 + 400*t/3000 - 120*math.sin(3.14159*t/3000)*2:.2f}\n")
PY
./bin/gen_ticks --path file --spot-file /tmp/myday.csv --strikes 14 2>/dev/null \
    | grep -E '^  path|^  chain'

./bin/gen_ticks \
 --path kurt \
 --spot 24000 \
 --ticks 225000 \
 --interval-ms 100 \
 --vol 0.15 \
 --kurt-nu 5 \
 --kurt-noise 0.2