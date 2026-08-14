# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this is

`pg_bangla_fts` — a PostgreSQL C extension providing Bangla (Bengali) full-text search through
native `tsvector`. PostgreSQL has no Bangla support: Snowball ships no Bengali stemmer, and the
same Bangla word has multiple legal Unicode encodings that never match each other.

**Current state: Phase 1 complete.** `make` builds the core and `bn_cli` with no server
present; `Makefile.pgxs` builds the extension. What
exists is the measurement infrastructure, the differential oracle, vendored upstream rules, the
rule pipeline with its generated C tables, and the specs. Phase 1 tasks 1-9 are complete. The extension builds, installs and passes 21
regression tests (7 suites x PG 16/17/18). The one thing outstanding is
native-speaker sign-off on the gold set.

## Commands

No build system yet. The harnesses run in Docker — **no host PostgreSQL, no host JDK, and no
`sudo`** (passwordless sudo is unavailable on this machine).

```bash
make            # build the pure-C core + bn_cli (no PostgreSQL needed)
make selftest   # assert the length/ordering invariants
make asan       # ASan + UBSan build
make verify     # check + selftest + differential -- run this before committing
make semgrep    # containerised SAST over src/ and tools/
python3 test/diff/compare.py   # differential vs the frozen Lucene oracle

# rule pipeline (Python is BUILD-TIME ONLY; generated headers are committed)
python3 tools/genrules.py check       # generated headers match rules/ ? (CI gate)
python3 tools/genrules.py validate    # rules/*.tsv obey the selection semantics
python3 tools/genrules.py generate    # rules/*.tsv -> src/core/*_table.h
python3 tools/genrules.py extract     # re-derive rules/ from vendor/lucene/ (rare)
python3 tools/genrules.py all         # extract + validate + generate + check

# harnesses
./test/pg/run-pg-tests.sh                   # build + pg_regress on PG 16, 17, 18
./test/matrix/run-matrix.sh                 # parser behaviour, PG 14-18 x glibc/musl
./test/matrix/run-matrix.sh postgres:18     # one environment (much faster)
./test/lucene/run-lucene.sh                 # regenerate the Lucene differential oracle
```

`extract` is deliberately rare and its output is committed: it re-parses the vendored Java, so
running it against a different Lucene version silently changes the rules. `check` is the CI gate —
it fails if the committed headers drift from `rules/`.

Golden files: container startup is occasionally flaky, and `run-matrix.sh` **fails loudly** on a
zero-token probe rather than freezing an empty golden — just re-run the affected image.

## The one rule that matters most

**Never infer PostgreSQL parser behaviour from `iswalpha`/`iswpunct`. Measure it with `ts_parse`
inside a real database.**

This is not a style preference. Three load-bearing predictions in the original design were derived
that way and all three were wrong — including one that had been called "the strongest argument"
for an entire architectural approach. `wparser_def.c` does not decide word boundaries from
`iswpunct`. Running the matrix before writing any code moved the version floor, deleted a whole
wrapper API, and removed three declared limitations.

If you are about to state what the parser does, run `test/matrix/probe.sql` instead.

## Architecture

### PostgreSQL 16+ only — and why

Measured: **PG ≤15 splits Bangla words at ZWJ/ZWNJ before any dictionary sees them; PG ≥16 does
not.** PostgreSQL changed character classification between those majors. On ≤15 a dictionary
physically cannot repair the damage; on ≥16 it receives intact tokens.

This single fact is why the design is what it is. PG 14/15 are still probed by the matrix
*deliberately* — they are the evidence for the floor, and keeping them measured keeps the decision
falsifiable rather than folklore.

libc is irrelevant: glibc and musl are byte-identical on every major.

### Dictionary-only — no pre-parser rewriting

All work happens inside `lexize()`. The extension does **not** rewrite document text before
parsing. Consequences worth internalising, because earlier drafts assumed the opposite:

- `to_tsvector('bangla', …)` is the primary API. There are **no** `bangla_tsvector` /
  `bangla_tsquery` wrapper functions — that family was designed and then deleted.
- `ts_headline` works, because source text is never rewritten and byte offsets stay valid.
- Index/query symmetry is **structural**, not engineered: Postgres runs the same configuration
  over query text as document text, so they cannot diverge.

### Pipeline

`normalize → fold → stopword → stem`, per token, inside `lexize`.

Stopwords run **before** stemming. This was measured against Lucene, not assumed, and it happens
to match the Postgres `snowball` convention — so matching Lucene and being idiomatic want the same
order.

### Rules: partly data, partly hand-written C

Not everything can be a table, and the spec originally got this wrong:

- **10 simple** rules (9 substitutions + 1 deletion) → `rules/fold.tsv`, generated.
- **4 context-sensitive** rules (Khio, Ja Phala, Ba Phalaa, Visarga) → hand-written C, because
  they need lookahead, lookbehind, position and length predicates, and in two cases *gemination*.
  Each must cite the Lucene source it derives from and be covered by oracle-generated test vectors.
- **104 distinct suffix rules** (105 listed upstream, one duplicate) → `rules/suffixes.tsv`. Formal selection semantics (at most one rule fires;
  longest strip first; **units are codepoints, never bytes or grapheme clusters**) are in
  `docs/findings/003-rule-shape.md` §5 and must be settled before the validator is written.

### Profiles

| Profile | Fold | Min stem | Purpose |
|---|---|---|---|
| `conservative` | conservative | 2 + protected list | Production default |
| `aggressive` | aggressive | 2 + protected list | Recall-leaning |
| `lucene-compat` | aggressive | 2, no protection | **Differential oracle only** — reproduces Lucene exactly, bugs included |

`rules/protected.txt` is the only hand-curated rules file: words never stemmed, rescuing the few
short words a guard of 2 damages. Raising the guard instead was measured to wreck recall.

`lucene-compat` exists so the differential test is meaningful. Because Lucene's normalizer folds
aggressively by default, `conservative` is *by construction* not byte-comparable to Lucene — do not
write a test that expects it to be.

Profile must be an explicit immutable argument, **never a GUC**: a session-settable value read
inside an `IMMUTABLE` indexed expression is a correctness bug.

## Working conventions

- **Get adversarial Codex review** (`mcp__codex__codex`) on designs and specs before committing
  them. Prompt it to find what is wrong, list what is already fixed so it does not repeat itself,
  and **verify its claims against primary sources** — it has been right about the `TSLexeme`
  contract and wrong about glibc digit classification in the same session.
- **Ask Taki about Bangla.** He reads and speaks Bangla and is the only oracle for linguistic
  correctness. Differential testing proves faithfulness to Lucene *including Lucene's mistakes* —
  it certified `বাংলা → বাং`, which destroys the word "Bangla", without complaint.
- **Keep wrong claims visible.** The specs and roadmap carry corrections logs. When something
  turns out false, record what was believed and why it was wrong; do not quietly delete it.
- **Doc filenames use per-directory serials** (`001-parser-matrix.md`), never date prefixes. This
  overrides the `superpowers` skills' `YYYY-MM-DD-` default. Serials are assigned at creation and
  never renumbered — they are stable identifiers that cross-references depend on.
- **Golden files are evidence.** Regenerate deliberately and read the diff. A change means
  PostgreSQL, a libc, or the probe changed — each is a finding.
- **Any comparison harness must sort `COLLATE "C"`.** `ORDER BY` on text follows the database
  collation, so glibc and musl order rows differently and manufacture findings that are not real.
  This actually happened here.

## Gotchas

- **Locale metadata comes from `pg_database`, not GUCs.** PG 16 removed `lc_ctype`/`lc_collate` as
  readable parameters, and the columns differ by major (PG 14 has no `datlocprovider`; PG 18
  renamed `daticulocale` → `datlocale`). Project whatever columns exist rather than naming them.
- **Containers here resolve `repo1.maven.org` to IPv6 only and the default bridge has no IPv6
  route.** In-container dependency resolution fails with "Network is unreachable". Fetch on the
  host and mount it — which is why the Lucene oracle uses checksum-pinned jars instead of Maven.
- **A Semgrep Guardian hook can block `Write`/`Edit`** when unauthenticated. Do not route around
  it with shell writes; ask.

## Where truth lives

| Document | Contents |
|---|---|
| `docs/superpowers/specs/001-pg-bangla-fts-phase1-design.md` | Phase 1, implementable detail. **Start here.** |
| `docs/superpowers/specs/002-pg-bangla-fts-roadmap.md` | All phases, invariants, decision log, rejected alternatives |
| `docs/findings/001-parser-matrix.md` | What the parser actually does; the PG 15→16 boundary |
| `docs/findings/002-lucene-stage-order.md` | Stage order, position gaps, the `বাংলা → বাং` defect |
| `docs/findings/003-rule-shape.md` | Rule structure, guards, formal selection semantics |
| `docs/superpowers/plans/001-phase1-investigation.md` | **Superseded** — retained as a record, do not follow |

Open questions and their status are tracked in the Phase 1 spec §14. Three of five are closed; the
two remaining (lexeme length policy, formal token/position contract) block the Postgres layer, not
the core.

## Licensing

Extension code is PostgreSQL License. `vendor/lucene/` holds verbatim Apache-2.0 sources with
headers intact; the stopword list is BSD (Jacques Savoy) with its provenance header preserved.
**Generated rule tables inherit these obligations** — `NOTICE` must carry into generated artifacts,
and any file vendored must update `NOTICE` in the same commit.
