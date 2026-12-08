#!/usr/bin/env bash
# Sanity-check each --path mode: generate it, print the spot range it produced.
cd "$(dirname "$0")/.."
run() {
    echo "----- $*"
    ./bin/gen_ticks --ticks 2000 --noise 3 --outdir /tmp/shape "$@" 2>/dev/null \
        | grep -E '^  path|^  chain'
}
run --path trend  --spot 24000 --spot-end 24500
run --path trend  --spot 24000 --spot-end 23500
run --path vshape --spot 24000 --spot-mid 23600 --spot-end 24100
run --path spike  --spot 24000 --spike-size -300 --spike-at 0.3
run --path revert --spot 24000 --revert-k 0.02
run --path chop   --spot 24000 --noise 20
run --path walk   --spot 24000