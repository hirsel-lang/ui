# Invoke from the ui repository root.
REV := ebba9ff1d0f1ee2b6899e4319c65d20a7745c04d
HIRSEL ?= hirsel
CPU ?= $(shell awk '/Cpus_allowed_list/{print int($$2)}' /proc/self/status)
ROUNDS ?= 5
PASSES ?= 9
SRC := spatial_rtree/bench/peer
BIN := $(SRC)/build
FLAGS := -O3 -DNDEBUG -march=x86-64-v3 -std=c++17
EXACT := $(FLAGS) -ffp-contract=off
HFLAGS := --release --target-cpu x86-64-v3
.PHONY: run check verify

# The median ns per query of each engine over every pass of every round, engines taking turns.
run: check
	@for round in $$(seq $(ROUNDS)); do \
	  taskset -c $(CPU) $(BIN)/hirsel time $(PASSES) | sed 's/^/hirsel /'; \
	  taskset -c $(CPU) $(BIN)/exact time $(PASSES) | sed 's/^/exact /'; \
	  taskset -c $(CPU) $(BIN)/exact stock $(PASSES) | sed 's/^/stock /'; \
	  taskset -c $(CPU) $(BIN)/fused stock $(PASSES) | sed 's/^/fused /'; \
	done > $(BIN)/samples
	@awk '{ k = $$2 " " $$3 " " $$4; \
	    if ($$2 != "build" && ($$1 == "hirsel" || $$1 == "exact")) { \
	      if (k in sum && sum[k] != $$5) { print "answers differ: " k > "/dev/stderr"; exit 1 } sum[k] = $$5 } \
	    for (i = 6; i <= NF; i++) print $$3, $$4, $$2, $$1, $$i }' $(BIN)/samples \
	| sort -k1,1n -k2,2n -k3,3V -k4,4 -k5,5n \
	| awk 'function engine() { if (n) at[e] = v[int((n + 1) / 2)] / (op == "build" ? 1 : 4096); n = 0 } \
	  function row() { if (key != "") printf "%-24s %12.1f %12.1f %12.1f %12.1f %8.2f\n", key, at["hirsel"], at["exact"], at["stock"], at["fused"], at["hirsel"] / at["exact"] } \
	  BEGIN { printf "%-24s %12s %12s %12s %12s %8s\n", "axes points search, ns", "hirsel", "exact", "stock", "fused", "ratio" } \
	  { k = $$1 " " $$2 " " $$3; if (k != key || $$4 != e) engine(); if (k != key) row(); \
	    key = k; op = $$3; e = $$4; v[++n] = $$5 } \
	  END { engine(); row() }'

# Both programs make the same inputs, and both trees answer as measuring every point does.
check: $(BIN)/hirsel $(BIN)/exact $(BIN)/fused
	@set -e; \
	for cloud in 0 1 2 3 4 5; do $(BIN)/exact measured $$cloud > $(BIN)/measured.$$cloud & done; \
	for mode in inputs answers; do \
	  $(BIN)/hirsel $$mode > $(BIN)/$$mode; $(BIN)/exact $$mode > $(BIN)/$$mode.peer; \
	  cmp $(BIN)/$$mode $(BIN)/$$mode.peer; sha256sum $(BIN)/$$mode; \
	done; wait; cat $(BIN)/measured.[0-5] | cmp - $(BIN)/answers

verify:
	@test -n "$(NANOFLANN)" && test "$$(git -C "$(NANOFLANN)" rev-parse HEAD)" = "$(REV)" && \
	test -z "$$(git -C "$(NANOFLANN)" status --porcelain -- include)" || \
	{ echo 'Set NANOFLANN to a clean jlblancoc/nanoflann checkout at $(REV)' >&2; exit 1; }
	@mkdir -p $(BIN)

$(BIN)/exact: $(SRC)/nanoflann.cpp | verify
	$(CXX) $(EXACT) -I$(NANOFLANN)/include $< -o $@

$(BIN)/fused: $(SRC)/nanoflann.cpp | verify
	$(CXX) $(FLAGS) -I$(NANOFLANN)/include $< -o $@

$(BIN)/hirsel: spatial_rtree/spatial_rtree.hirsel spatial_rtree/bench/bench.hirsel | verify
	$(HIRSEL) build spatial_rtree/bench $(HFLAGS) -o $@
