#!/usr/bin/env bash
# How expensive is keeping debug.log? Runs N ticks with logging ON, then
# extrapolates to a full 10ms trading day (2,190,000 ticks).
cd "$(dirname "$0")/.."
N=${1:-100000}
S=${2:-gs5}

start=$(date +%s.%N)
./bin/run "$S" --ticks "$N" --tickMs 10 --quiet 0 --mdMode traded --noise 0.16 >/dev/null 2>&1
end=$(date +%s.%N)

d=$(ls -td out/${S}_* | head -1)
bytes=$(stat -c %s "$d/debug.log")
lines=$(wc -l < "$d/debug.log")
secs=$(echo "$end - $start" | bc)

scale=$(echo "2190000 / $N" | bc -l)
echo "sample: $N ticks, logging ON, mdMode=traded"
printf "  time      %.1f s      -> full day ~ %.0f s (%.1f min)\n" \
       "$secs" "$(echo "$secs*$scale" | bc -l)" "$(echo "$secs*$scale/60" | bc -l)"
printf "  log       %.1f MB     -> full day ~ %.1f GB\n" \
       "$(echo "$bytes/1048576" | bc -l)" "$(echo "$bytes*$scale/1073741824" | bc -l)"
printf "  lines     %s          -> full day ~ %.0f M lines\n" \
       "$lines" "$(echo "$lines*$scale/1000000" | bc -l)"