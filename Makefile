# pg_bangla_fts -- core build.
#
# This builds ONLY the pure-C linguistic core and bn_cli. It deliberately does
# not use PGXS: the core must compile and be testable with no PostgreSQL
# present, which is what lets the differential and property tests run in CI in
# milliseconds. The PGXS makefile for the extension arrives with src/pg/.

CC      ?= cc
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Werror -pedantic
CPPFLAGS += -Isrc/core

CORE_SRC := src/core/bn_utf8.c src/core/bn_normalize.c src/core/bn_fold.c \
            src/core/bn_stop.c src/core/bn_stem.c src/core/bn_pipeline.c
CORE_OBJ := $(CORE_SRC:.c=.o)
GENERATED := src/core/bn_fold_table.h src/core/bn_stem_table.h src/core/bn_stop_table.h

.PHONY: all clean check rules selftest asan semgrep verify verify-full proptest fuzz gold
all: bn_cli bn_proptest

bn_cli: $(CORE_OBJ) src/core/bn_cli.o
	$(CC) $(CFLAGS) -o $@ $^

bn_proptest: $(CORE_OBJ) test/property/bn_proptest.o
	$(CC) $(CFLAGS) -o $@ $^

$(CORE_OBJ) src/core/bn_cli.o test/property/bn_proptest.o: $(GENERATED)

%.o: %.c
	$(CC) $(CFLAGS) $(CPPFLAGS) -c -o $@ $<

# The generated tables are committed, so a plain build never needs Python.
# `make rules` regenerates them; `make check` is the CI gate against drift.
rules:
	python3 tools/genrules.py generate

check:
	python3 tools/genrules.py check
	python3 tools/genrules.py validate

selftest: bn_cli
	./bn_cli --selftest

proptest: bn_proptest
	./bn_proptest 200000

# Property tests under sanitizers is where the in-place mutation and index
# rewinding actually get stressed. Several seeds, because generation is
# deterministic per seed and one seed explores one path.
# Sequential recipe, not unordered prerequisites: `make -j fuzz` would otherwise
# let asan's clean race the bn_proptest build.
fuzz:
	$(MAKE) asan
	@for s in 1 2 3 4 5 6 7 8; do ./bn_proptest 100000 $$s || exit 1; done
	$(MAKE) clean && $(MAKE) all

# Sanitizers matter here: the core does in-place buffer mutation with index
# rewinding ported from Java, which is exactly where off-by-one lives.
asan: CFLAGS := -std=c11 -O1 -g -Wall -Wextra -Werror -pedantic \
                -fsanitize=address,undefined -fno-omit-frame-pointer
asan: clean
	$(MAKE) CFLAGS="$(CFLAGS)" bn_cli bn_proptest

# SAST on the C. Containerised for the same reason everything else here is:
# no host install, reproducible. vendor/ is excluded - it is upstream Java we
# deliberately do not modify.
semgrep:
	docker run --rm --network host -v "$(CURDIR):/src" -w /src semgrep/semgrep:latest \
	  semgrep --config=p/c --config=p/secrets --metrics=off --error --quiet \
	  --exclude=vendor --exclude=test/lucene/jars src/ tools/

# Everything a change must pass before it is committed.
gold: bn_cli
	python3 test/gold/run-gold.py

verify: check selftest proptest gold
	python3 test/diff/compare.py

# The full gate. Slow; run before a release or a risky change.
verify-full: verify fuzz semgrep

clean:
	rm -f $(CORE_OBJ) src/core/bn_cli.o test/property/bn_proptest.o bn_cli bn_proptest
