# includes_Test/Makefile — offline tests + replay for the uTrade strategies.
#
#   make run S=gs5           replay a strategy, print the trade log
#   make run S=skew
#   make run S=gs5 A="--qty 650 --ticks 4000"
#   make data                generate market data for the whole chain -> data/
#   make replay S=gs5        generate data, then replay off the CSVs
#   make list                show registered strategies
#   make test                build + run the unit tests
#   make clean
#
# No muTrade SDK, no Boost, no gtest — mock_api/ supplies the whole API2 surface.
# The tests and runner compile the REAL includes/StrategyBase.h and the REAL
# signal/decision/exit/hedge blocks; nothing in those is modified.
#
# WHY A SINGLE -I IS ENOUGH (and why mock_api/ + src/common/ sit where they do):
#   includes/StrategyBase.h      #include "sgContext.h"                  -> mock_api/sgContext.h
#   includes/OrderReq.h          #include "apiDataTypes.h"               -> mock_api/apiDataTypes.h
#   includes/Signals.h           #include "sharedDefines.h"              -> mock_api/sharedDefines.h
#   includes/StrategyBase.h      #include <boost/shared_ptr.hpp>         -> mock_api/boost/shared_ptr.hpp
#   includes/CircularOrderPool.h #include <../src/common/orderWrapper.h> -> mock_api/../src/common/orderWrapper.h
# That last one is an ANGLE include of a RELATIVE path in production code, which
# is what forces src/common/ to sit next to mock_api/. Do not "tidy" it away.

CXX      ?= g++
# The -Wno-* below silence warnings raised inside the PRODUCTION headers
# (StrategyBase.h, PositionLogger.h, ExpiryUtil.h), not in our code — so the
# test and blotter output stays readable. Drop them to audit those.
CXXFLAGS ?= -std=c++17 -O2 -g -Wall -pthread \
            -Wno-unused-variable -Wno-unused-but-set-variable \
            -Wno-misleading-indentation -Wno-format-truncation \
            -DGS_LOG_TEST_MODE
INCLUDES := -I mock_api

TESTS := sk
TBINS := $(addprefix bin/,$(TESTS))

S ?= gs5          # strategy for `make run` / `make replay`
A ?=              # extra args, e.g.  make run S=gs5 A="--qty 650"
G ?=              # extra args for gen_ticks, e.g. make data G="--ticks 5000"

.PHONY: all test build run replay data list clean $(TESTS)

all: test

# ── Unit tests ────────────────────────────────────────────────────────────────
test: $(TBINS)
	@fail=0; \
	for t in $(TESTS); do \
	    echo ""; echo "########## $$t ##########"; \
	    ./bin/$$t || fail=1; \
	done; \
	exit $$fail

build: $(TBINS) bin/run bin/gen_ticks

bin/%: tests/test_%.cpp
	@mkdir -p bin
	$(CXX) $(CXXFLAGS) $(INCLUDES) $< -o $@

bin/run: tools/run.cpp
	@mkdir -p bin
	$(CXX) $(CXXFLAGS) $(INCLUDES) $< -o $@

bin/gen_ticks: tools/gen_ticks.cpp
	@mkdir -p bin
	$(CXX) $(CXXFLAGS) $(INCLUDES) $< -o $@

# ── Replay ────────────────────────────────────────────────────────────────────
# Trade log on stdout. The strategy's own logging is timestamped to the
# microsecond and captured in the run's own out/<S>_<stamp>/debug.log.
run: bin/run
	./bin/run $(S) $(A)

# ── Full trading day at a real tick rate ──────────────────────────────────────
# 09:20 -> 15:25 = 21,900 s. At MS=10 that is 2,190,000 ticks.
#
#   make fullday S=gs5              ~17 s, no debug.log      (LOG=0, the default)
#   make fullday S=gs5 LOG=1        ~8 min, ~0.5 GB debug.log
#   make fullday S=gs5 MS=1         1ms grid: 21.9M ticks
#
# LOG=0 passes --quiet 1, which discards the strategy's own logging. That is what
# makes the fast path fast: the blocks log a few lines per ticked symbol per tick,
# which is ~4M lines over a day even with mdMode=traded. Turn it on when you need
# to see WHY the strategy did something; leave it off when you only want the
# trade log. Measure it yourself with tools/bench_log.sh.
#
# NOISE is the per-tick sigma, so it must scale with sqrt(tick size): a ~240-point
# day over N ticks is 240/sqrt(N) per tick.  100ms -> 0.5,  10ms -> 0.16,  1ms -> 0.05.
MS    ?= 10
LOG   ?= 0
TICKS  = $(shell echo $$(( 21900 * 1000 / $(MS) )))
NOISE ?= 0.16
QUIET  = $(if $(filter 1,$(LOG)),0,1)

fullday: bin/run
	@echo "full session 09:20->15:25 @ $(MS)ms = $(TICKS) ticks   (LOG=$(LOG))"
	./bin/run $(S) --ticks $(TICKS) --tickMs $(MS) \
	    --quiet $(QUIET)      --mdMode traded --noise $(NOISE) $(A)
#--quiet $(QUIET)
list: bin/run
	@./bin/run --list

# Market data for EVERY option in the chain -> data/symbols.csv + data/ticks.csv
data: bin/gen_ticks
	./bin/gen_ticks $(G)

replay: data bin/run
	@echo ""
	./bin/run $(S) --symbolsCsv data/symbols.csv --ticksCsv data/ticks.csv $(A)

clean:
	rm -rf bin

