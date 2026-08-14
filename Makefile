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

.PHONY: all clean check rules selftest asan semgrep verify
all: bn_cli

bn_cli: $(CORE_OBJ) src/core/bn_cli.o
	$(CC) $(CFLAGS) -o $@ $^

$(CORE_OBJ) src/core/bn_cli.o: $(GENERATED)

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

# Sanitizers matter here: the core does in-place buffer mutation with index
# rewinding ported from Java, which is exactly where off-by-one lives.
asan: CFLAGS := -std=c11 -O1 -g -Wall -Wextra -Werror -pedantic \
                -fsanitize=address,undefined -fno-omit-frame-pointer
asan: clean bn_cli

# SAST on the C. Containerised for the same reason everything else here is:
# no host install, reproducible. vendor/ is excluded - it is upstream Java we
# deliberately do not modify.
semgrep:
	docker run --rm --network host -v "$(CURDIR):/src" -w /src semgrep/semgrep:latest \
	  semgrep --config=p/c --config=p/secrets --metrics=off --error --quiet \
	  --exclude=vendor --exclude=test/lucene/jars src/ tools/

# Everything a change must pass before it is committed.
verify: check selftest
	python3 test/diff/compare.py

clean:
	rm -f $(CORE_OBJ) src/core/bn_cli.o bn_cli
