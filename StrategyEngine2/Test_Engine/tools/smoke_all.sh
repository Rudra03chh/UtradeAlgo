#!/usr/bin/env bash
# Runs every registered strategy once and reports whether it traded.
# A strategy that builds a chain and reaches "fills=" has its whole
# signal -> decision -> exit path working against the mock exchange.
cd "$(dirname "$0")/.."
for s in gs1 gs2 gs3 gs4 gs5 skew; do
    printf '%-6s ' "$s"
    out=$(./bin/run "$s" 2>/dev/null | grep -E '^  fills=')
    if [ -n "$out" ]; then echo "$out"; else echo "-- no trades / failed to start"; fi
done
