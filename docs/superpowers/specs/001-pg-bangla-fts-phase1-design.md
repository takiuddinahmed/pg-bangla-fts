# pg_bangla_fts — Phase 1 Design

**Date:** 2026-08-15
**Status:** Revised after measurement
**Scope:** Phase 1 only (normalization, stemming, stopwords, dictionary). Transliteration
and the managed-cloud SQL backend are separate phases with their own specs.

> **Revised 2026-08-15 after the parser matrix was actually run.** Three predictions in the
> original §4.1 were wrong, and the architecture changed as a result: the supported range is now
> **PG 16+**, pre-parser normalization ("Approach A") and its wrapper functions are **dropped**,
> `TEXT SEARCH CONFIGURATION bangla` **ships**, and `ts_headline` is **supported**. Evidence and
> full reasoning: [`docs/findings/001-parser-matrix.md`](../../findings/001-parser-matrix.md).

---

## 1. Problem

PostgreSQL has no Bangla full-text search support. `to_tsvector` on Bangla text produces
lexemes that are wrong in ways that silently destroy recall:

- Bangla has no stemmer in Snowball, so PostgreSQL's bundled `snowball` dictionary template
  cannot be configured for it. Inflected forms never match their base form.
- The same Bangla word has multiple legal Unicode encodings. Without normalization they are
  different lexemes and never match each other.
- Bangla digits are classified as *letters*, so `১২৩` reaches the stemmer as a word token and
  suffix-stripping rules corrupt it.

Phase 1 fixes all three for self-hosted **PostgreSQL 16–18**.

**Why 16 and not 14.** Measured: PG ≤15 splits Bangla words at ZWJ/ZWNJ *before* any dictionary
sees them, so a dictionary cannot repair them; PG ≥16 does not. Supporting 14/15 would mean
carrying pre-parser normalization and a parallel wrapper API permanently, to serve PG 14 (EOL
November 2026) and PG 15 (EOL November 2027). The floor is 16 so the design can stay simple.

## 2. Non-goals for Phase 1

Explicitly out of scope, each deferred to a later phase with its own spec:

- **Banglish / transliteration** (Roman-script queries against Bangla documents and the
  reverse). Requires a shared phonetic key space; research-grade.
- **Pure-SQL backend** for managed clouds (RDS, Cloud SQL) that cannot load `.so` files.
  Phase 1 must not foreclose it — see §5.3 — but does not build it.
- **Prefix / autocomplete / typo tolerance.** Workload-specific; no data yet to tune against.
- **PostgreSQL 14 and 15.** See §1. Their tokenization cannot be repaired by a dictionary.

Two items that were non-goals in the original draft are now **in scope**, because the
measurement removed the obstacles: `ts_headline` (§10) and `TEXT SEARCH CONFIGURATION bangla`
(§7.2).

## 3. Decisions and rationale

| Decision | Choice | Why |
|---|---|---|
| Deployment | Self-hosted C extension first | Managed clouds block `.so` files, `CREATE TEXT SEARCH TEMPLATE`, and `$SHAREDIR/tsearch_data/` files alike. Phase 1 targets what is achievable; Phase 3 adds the fallback. |
| Rule source | Port Apache Lucene `org.apache.lucene.analysis.bn` | The only production-tested, permissively-licensed Bangla analysis stack. Runs behind every Elasticsearch/Solr Bangla index. |
| License | PostgreSQL License; Lucene-derived files vendored Apache-2.0 + NOTICE | Extension-ecosystem norm, PGXN-friendly, legally clean. |
| Folding | Configurable, conservative default | Without query logs we cannot settle recall-vs-precision empirically. Shipping both defers a decision we cannot yet make honestly. |
| Deployment floor | PostgreSQL 16+ | Measured: PG ≤15 splits words at ZWJ/ZWNJ pre-dictionary. Both are near EOL. |
| Tokenization | **Dictionary-only.** No pre-parser rewriting, no wrappers | Measured: on PG 16+ the dictionary receives intact tokens, so it can normalize them itself. Keeps the stock API, keeps `ts_headline` working. |
| Quality oracle | Native-speaker review of a hand-authored gold set | Automated tests can only prove faithfulness to Lucene, never linguistic correctness. |

### 3.1 Why not Snowball

Verified: Snowball ships stemmers for Hindi, Nepali and Tamil among Indic languages, but
**not Bengali**. PostgreSQL's bundled `snowball` template therefore cannot serve Bangla, and
the cheapest possible implementation path does not exist.

### 3.2 Sources evaluated and rejected

- **banglakit/bengali-stemmer** (MIT) — only verb stemming implemented. Not production-grade.
- **gdebasis/BengaliStemmer** — no clear license.
- **BNLP / indic-nlp-library** — Python plus ML models; cannot run in-process in a C extension.

## 4. Empirical findings

These were measured, not inferred, and they are load-bearing. Any change to them invalidates
parts of this design.

### 4.1 Parser behaviour, measured in-database

Source: `test/matrix/golden/*.txt` — `ts_parse('default', …)` across PG 14–18 × {glibc 2.41,
musl}, 10 environments. Full analysis in `docs/findings/001-parser-matrix.md`.

| Behaviour | PG 14–15 | PG 16–18 | libc effect |
|---|---|---|---|
| ZWJ / ZWNJ inside a word | **splits** (3 tokens) | **intact** (1 token) | none |
| Decomposed nukta (ব + ড + ◌়) | intact | intact | none |
| Bangla digits ০–৯ | `word` token | `word` token | none |
| Danda ।  | separator | separator | none |
| `café` | `word`, not `asciiword` | same | none |
| Two nukta encodings equal as lexemes? | **no** | **no** | none |

Three consequences drive the design:

1. **The version floor is 16.** On PG ≤15 the parser destroys ZWJ/ZWNJ words before any
   dictionary sees them. On PG ≥16 the dictionary receives intact tokens and can normalize
   them itself — which is what makes the dictionary-only architecture possible at all.
2. **Bangla digits are classified as letters.** `১২৩` becomes a `word` token and reaches the
   Bangla stemmer, where suffix rules would corrupt it. The dictionary must fold Bangla digits
   and refuse to stem digit-only tokens.
3. **Normalization is still required.** Both nukta encodings tokenize cleanly but are 9 and 6
   bytes respectively, so they are different lexemes and never match. This is a *recall*
   problem, not a tokenization one.

**Correction, kept visible.** The original draft of this section predicted from host `iswalpha`
/`iswpunct` values that ZWJ, ZWNJ *and* the decomposed nukta all split words, and called the
nukta case "the strongest argument for pre-parser normalization." The nukta claim was wrong on
every version; the ZWJ/ZWNJ claim held only for PG ≤15. `wparser_def.c` does not decide word
boundaries from `iswpunct`. **A standalone `isw*` probe is not a substitute for `ts_parse` in a
real database** — that is the durable lesson, and it is why the matrix harness is a permanent
CI job rather than a one-off.

The original draft also treated libc variation as the major portability risk. It measured as
exactly zero: glibc and musl are byte-identical on every major. The real variation was across
PostgreSQL majors, which nobody predicted.

### 4.2 Unicode normalization of nukta forms (Python unicodedata 16.0.0)

```
NFC(U+09DC)          → U+09A1 U+09BC     (decomposed)
NFC(U+09A1 U+09BC)   → U+09A1 U+09BC     equal — NFC DOES unify them
```

U+09DC, U+09DD and U+09DF carry canonical decompositions and sit on Unicode's composition
exclusion list, so NFC unifies the two spellings **by decomposing**, not by composing.

We compose base+nukta into precomposed form rather than applying NFC — but the reason is
**purely Lucene rule-table compatibility**, not tokenization. Lucene's `IndicNormalizer`
composes (verified from source), so Lucene's Bengali rules are keyed on precomposed codepoints;
feeding them NFC's decomposed output would simply miss.

*The original draft justified this differently, claiming NFC "produces exactly the form that
breaks tokenization." That was downstream of the wrong §4.1 prediction — measured, the
decomposed form tokenizes perfectly well (§4.1). NFC would be a correct unification for
matching; it is only wrong as an input to Lucene-derived rules.*

This step is **not** Unicode canonicalization and must not be described as such. It is a
deliberate, allowlisted, non-NFC rewrite. The allowlist is exactly the three pairs above.

### 4.3 The dictionary lexize contract

Verified in `src/backend/tsearch/ts_parse.c`:

```c
if (!res)       /* dictionary doesn't know this lexeme */
    continue;
```

- **`NULL` return** — token not recognized; Postgres tries the next dictionary in the chain.
- **Non-NULL array whose first entry has `lexeme == NULL`** — token recognized, yields no
  lexemes. *This* is a stopword.
- Memory is owned by PostgreSQL after return and must be `palloc`'d in the calling context.

Returning `NULL` for a stopword is a bug: a later dictionary in the chain would index the
stopword. This contract is also the mechanism for script routing (§6.4).

## 5. Architecture

### 5.1 Module layout

```
src/core/            pure C — no Postgres headers, no palloc, no ereport
  bn_utf8.[ch]       codepoint decode/encode/iterate
  bn_normalize.[ch]  §6.1
  bn_fold.[ch]       §6.2  (generated table)
  bn_stop.[ch]       §6.3  (generated set)
  bn_stem.[ch]       §6.5  (generated table)
  bn_pipeline.[ch]   composition + profile dispatch
  bn_cli.c           standalone binary: stdin → lexemes
src/pg/              the only place server headers appear
  bn_dict.c          dictionary template init + lexize
  bn_funcs.c         SQL-callable introspection functions (§7.1)
  bn_parser.c        custom parser — Phase 1b, gated on the spike
vendor/lucene/       unmodified Apache-2.0 originals, for NOTICE and diffing
rules/               single source of truth (validated declarative schema, §5.3)
tools/genrules.py    rules/ → generated C tables + semantic test vectors
```

### 5.2 Core/adapter boundary

The linguistic core takes an **allocator callback plus explicit size-out**; it does not
impose caller-provided fixed buffers, which would force awkward two-pass sizing and
truncation risk. The core never retains pointers into memory whose lifetime it does not own.
The PG adapter binds the allocator to `palloc` and copies core output into correctly-owned
`TSLexeme` structures; `bn_cli` binds it to `malloc`.

Rationale: the core compiles and tests without a database, is directly fuzzable, and keeps
the Postgres memory-context model at exactly one boundary.

### 5.3 Rules as data

All linguistic rules live in `rules/` under a **validated declarative schema** — not bare TSV,
because the schema must also carry ordering invariants, tier membership, minimum stem length,
provenance and license, Unicode version, whether a rule matches codepoints or grapheme
clusters, and expected examples.

`tools/genrules.py` generates C tables and semantic test vectors. Generated artifacts are
**committed and shipped in the release tarball**, and CI regenerates and fails on any diff —
so building the extension never requires Python.

Rule-selection semantics are defined formally *before* the validator is written; otherwise
"unreachable" and "shadowed" rule detection cannot be sound when guards, ordering, normalization
and minimum lengths interact. They are now written down in
`docs/findings/003-rule-shape.md` §5. **Units are codepoints** — never bytes, never
grapheme clusters.

**Not everything can be data.** Reading the vendored sources showed that 4 of the 14
normalization rules — Khio, Ja Phala, Ba Phalaa and Visarga — are context-sensitive, with
lookahead, lookbehind, position and length predicates, and in two cases *gemination* (copying a
neighbouring codepoint). A codepoint→codepoint table cannot express them.

The split is therefore by rule kind, not a general rule DSL:

- the **10 simple** rules (9 substitutions + 1 deletion) live in `rules/fold.tsv`, tier-tagged and generated;
- the **4 context-sensitive** rules are hand-written C in `src/core/bn_fold.c`, one function
  each, each citing the Lucene source it derives from;
- **all 4 are covered by test vectors generated from the Lucene oracle**, so hand-written does
  not mean unverified, and Phase 3 reimplements the same four against the same vectors.

Writing a rule DSL to express four rules would be more machinery than the problem deserves, and
generator complexity is itself a correctness risk.

Phase 3's SQL backend reuses the generated **data and test vectors**, not C code. Generating
`sql/*_fallback.sql` is deferred until the C semantics are frozen, so two implementations
cannot silently diverge while the first is still moving.

## 6. Pipeline

### 6.1 Normalize (`bn_normalize`)

Applied to whole text **before parsing**, and identically to query text.

1. Compose the three allowlisted base+nukta pairs into precomposed form (§4.2).
2. Delete ZWJ U+200D and ZWNJ U+200C.
3. Fold Bangla digits U+09E6–U+09EF to ASCII 0–9.
4. Replace danda U+0964 and double danda U+0965 with ASCII space U+0020.

Steps 2 and 3 are search policy, not canonicalization, and are documented as such.

Step 4 is defensive rather than strictly necessary: §4.1 shows both danda characters already
classify as punctuation in the locales tested, so the parser treats them as separators
already. Replacing them explicitly removes the dependence on that classification holding in
every supported locale. Task 3 confirms whether the dependence was real.

### 6.2 Fold (`bn_fold`) — tier-gated

- **Conservative:** ঙ→ং, ৎ→ত, ণ→ন, delete ঁ. Folds genuine spelling variants of one word.
- **Aggressive:** adds ী→ি, ূ→ু, শ/ষ→স, ড়/ঢ়→র. Tolerates misspelling at the cost of merging
  distinct words (বড়/বর, পড়া/পরা, নীল/নিল).

### 6.3 Stopword

**118** entries, Jacques Savoy, BSD (an earlier draft said 147, taken from a web summary; the
vendored file has 118). The stopword list is passed through **the same normalization
and folding** as documents, with duplicate detection after folding. Not stemmed.

Returns the stopword result form from §4.3 — never `NULL`.

### 6.4 Script claiming

`bangla_stem` claims a token only when its **letter** codepoints are exclusively Bangla,
permitting inherited marks and joiners. It returns `NULL` — deferring to the next dictionary —
when any Latin letter co-occurs with a Bangla letter.

Chain: `word → bangla_stem, english_stem, simple`

This chain lives in the `bangla` configuration (§7.2) and is reached directly via
`to_tsvector('bangla', …)`.

This routes `café` (Latin letters, non-ASCII) to `english_stem` rather than the Bangla
stemmer, and leaves mixed-script identifiers like `PostgreSQLবাংলা` intact via `simple`.
Splitting mixed tokens into components is segmentation, not stemming; it belongs to the
parser phase, not here.

"Has a Bangla codepoint" is explicitly **not** the predicate — Bangla digits alone must not
pull a Latin token into the Bangla stemmer, and must not enter suffix stripping at all.

### 6.5 Stem

Longest-match-first over **104 distinct** suffix rules ported from Lucene (105 listed upstream; one is a duplicate), with the
**minimum-stem-length guard raised from Lucene's 2 to 4** in the conservative profile.

*An earlier draft said Lucene "lacks" a guard. It does not — every rule requires
`len > strip + 1`, i.e. at least 2 codepoints remain. Our change is a raise, not an addition.
Formal rule-selection semantics: `docs/findings/003-rule-shape.md`.*

The raise is not hypothetical. Measured on Lucene 9.11.1:

```
বাংলা  ->  বাং          Lucene strips লা and destroys the word "Bangla" itself
```

বাংলা is not বাং + a `লা` inflection — this is plain over-stripping on a short word. It is also
a clean illustration of the limit of differential testing: a test asserting "identical to
Lucene" would certify this result forever. Only the native-speaker-reviewed gold set catches it.

The guard is an independent option from the fold tier. Bundling them would make behaviour
hard to reason about and indexes fragile.

### 6.6 Stage order

Normalize → fold → stopword → stem, with stopword before stem so folded spelling variants of
stopwords are caught.

**Measured and closed.** Lucene 9.11.1 removes stopwords **before** stemming — the same order
specified above. Evidence: `থেকে` is a stopword that stems to `থে`, which is *not* a stopword;
the analyzer emits nothing, so the stopword filter must have seen the unstemmed form. Full
reasoning in `docs/findings/002-lucene-stage-order.md`.

*The original draft guessed the opposite — that Lucene applied stopwords after stemming, "the
reverse of the Postgres convention." There is no conflict: matching Lucene and being idiomatic
in Postgres want the same order.*

**Also measured:** Lucene preserves the positional gap left by a removed stopword
(`posIncr=2`). Postgres does the same, but `pg_regress` must **assert** it rather than assume
it — two implementations can emit byte-identical terms and still disagree on phrase queries.

## 7. Public API

### 7.1 Functions

**The primary API is stock PostgreSQL.** Nothing in this extension needs to be wrapped:

```sql
to_tsvector('bangla', body)              -- indexing
plainto_tsquery('bangla', q)             -- and every other stock query constructor
websearch_to_tsquery('bangla', q)
ts_headline('bangla', body, query)       -- works: source text is never rewritten
```

The extension additionally exposes these, for introspection and testing rather than as the
path users are expected to take:

```sql
bangla_normalize(text, profile text DEFAULT 'conservative') → text
bangla_stem_word(text, profile text DEFAULT 'conservative') → text
bangla_rules_version() → text
```

*The original draft specified a `bangla_tsvector` / `bangla_tsquery` /
`bangla_plainto_tsquery` / `bangla_phraseto_tsquery` / `bangla_websearch_tsquery` wrapper
family. **Dropped.** They existed only to apply pre-parser normalization, which the measurement
showed is unnecessary on PG 16+. Every one of them would have been a way for a user to hold the
extension wrong.*

Every function declares `IMMUTABLE` and `PARALLEL SAFE` explicitly, is schema-qualified
internally, and declares `STRICT` where it takes arguments (`bangla_rules_version()` takes
none). Leakproofness is decided per function and stated, not left to default.

**Profile must never come from a GUC.** A session-settable value read inside an `IMMUTABLE`
indexed expression is a correctness bug. Profile is an explicit argument with a fixed set of
accepted values; unknown values raise.

### 7.2 Objects

```sql
TEXT SEARCH TEMPLATE      bangla_stem_template
TEXT SEARCH DICTIONARY    bangla_stem (profile, fold, min_stem_len, stopwords)
TEXT SEARCH CONFIGURATION bangla        -- the real thing, usable directly
```

**`TEXT SEARCH CONFIGURATION bangla` ships in Phase 1** and is the intended entry point.
`to_tsvector('bangla', …)` is correct, so there is exactly one API and no way to hold it wrong.

*The original draft withheld this name, on the grounds that under Approach A
`to_tsvector('bangla', …)` would silently bypass pre-parser normalization and produce
differently-indexed data — a trap documentation reliably loses. That trap existed only because
of pre-parser rewriting. With the dictionary doing the work, the idiomatic API is simply
correct, and the awkward `bangla_normalized` placeholder configuration is dropped with it.*

### 7.3 Query path — resolved by the architecture change

Index/query symmetry is now **structural rather than something we must engineer**. PostgreSQL
runs the same configuration, and therefore the same dictionary chain, over query text as over
document text. `to_tsvector('bangla', body)` and `plainto_tsquery('bangla', q)` cannot diverge,
because they execute identical `lexize` calls.

*This closes original open question 2. The question — whether to normalize raw query text
(risking mangled `&`, `|`, `!`, quotes, `:*` prefixes and weights) or to traverse the parsed
tsquery tree — only existed because Approach A applied normalization outside the configuration.
Operators are never at risk now: query syntax is parsed by PostgreSQL before any lexeme reaches
our dictionary.*

### 7.4 Error handling

`lexize` never raises — a malformed token must not abort a long index build. Option validation
raises in dictionary `init`, at DDL time, where a human is watching. Lexeme length policy
(reject / omit / truncate) is declared explicitly; silent truncation is not acceptable.

Non-UTF-8 databases are rejected at `CREATE EXTENSION`.

## 8. Profiles

Named, versioned profiles fix the complete set of semantics; the individual options remain
available for experimentation.

| Profile | Fold | Guard | Stage order | Purpose |
|---|---|---|---|---|
| `conservative` | conservative | **min stem 2 + protected list** | stopword → stem | Default. Precision-leaning. |
| `aggressive` | aggressive | min stem 2 + protected list | stopword → stem | Recall-leaning. |
| `lucene-compat` | aggressive | min stem 2, **no protected list** | stopword → stem | Differential-test oracle only. Reproduces Lucene exactly, bugs included. Not for production. |

**Correction (measured).** An earlier draft set the production guard to 4 on the strength of a
single example (বাংলা → বাং). Across word families that proved far too blunt: at 4, দেশের stops
matching দেশ and বইটি stops matching বই — a serious recall failure on very common words. Only
2 of 5 test families collapsed correctly, versus 4 of 5 at a guard of 2.

The guard is therefore Lucene's 2, with the few casualties rescued individually by
`rules/protected.txt` — a hand-curated list of words never stemmed. This is idiomatic rather
than a deviation: Lucene's own `BengaliAnalyzer` carries a `stemExclusionSet` for exactly this.
`lucene-compat` disables it, since Lucene ships no default exclusion set.

All three share the same stage order, because Lucene's measured order and the Postgres
convention turned out to be identical (§6.6). The only axes that vary are the fold tier and the
stem-length guard.

Profile identity is index-visible and versioned so an index's linguistic provenance is
auditable after the fact.

## 9. Versioning and reindex policy

Extension SQL version and **rules version are separately queryable**. Any change to
normalization, folding, stopwords, stemming, Unicode tables, stage order or script policy can
require a `REINDEX`. Upgrade notes must enumerate which transitions are index-incompatible.

`ALTER TEXT SEARCH DICTIONARY` invalidates dictionary caches but **cannot** find and rebuild
indexes whose contents depend on the old behaviour. Those indexes remain physically valid and
logically stale. This hazard is inherent to Postgres text search, not specific to this
extension, and is documented prominently rather than papered over.

## 10. Declared limitations

### 10.1 `ts_headline` — supported

`ts_headline('bangla', body, query)` works normally. Source text is never rewritten, so byte
offsets into the original document stay valid and PostgreSQL's own headline generator does the
work.

*The original draft declared this **unsupported in v1**, because Approach A normalized a copy
of the document before parsing, destroying offsets that `tsvector` does not retain. With
normalization inside `lexize`, the problem does not arise. Withdrawn.*

Still worth verifying rather than assuming: headline generation runs the dictionary over
candidate fragments, so `pg_regress` must cover highlighting of a word whose indexed lexeme
differs from its source spelling — a decomposed-nukta document matched by a precomposed query
is the sharpest case.

### 10.2 Locale and libc sensitivity — measured as negligible

glibc 2.41 and musl produce byte-identical tokenization on every supported major (§4.1). The
libc dimension, which an earlier review argued was the program's main portability risk, is not
one.

The real variation is across **PostgreSQL majors**, and the version floor of 16 is what
contains it. The matrix harness stays in CI so that a future major changing classification
again fails loudly instead of silently altering everyone's indexes.

*The original draft claimed Phase 1 inherited significant locale/libc sensitivity that only a
custom parser could close. Measured, that is not the case.*

**Residual, honestly stated:** only `en_US.utf8` was exercised, because every official image
initdb's with it. `C`, `C.UTF-8` and ICU-provider databases are untested. Given zero variation
across two libcs and five majors on the characters that matter, the residual risk is low but
not zero, and extending the matrix is cheap when it matters.

## 11. Test strategy

1. **Differential vs Lucene.** `bn_cli` plus a Java harness, valid only in `lucene-compat`.
   The exact Lucene artifact version, analyzer construction, stopword set, Java version and
   input decoding are pinned. Coverage is **exhaustive generated combinations around every
   normalization mapping and suffix boundary**, not merely a corpus sample — a Wikipedia dump
   alone is corpus testing, not a differential suite. Assertions include **positions**, not
   just lexeme bytes: Lucene and Postgres can disagree on positional gaps around removed
   stopwords even when surviving bytes are identical.

2. **Property tests under fuzzing, ASan and UBSan.** `normalize(normalize(x)) == normalize(x)`.
   Output is always valid UTF-8. Length invariants are stated per stage in explicit units
   (bytes vs codepoints) — "stemming never lengthens" is not well-formed as stated, since
   folding can change byte length while shrinking codepoint length. Preferred form: output is
   either unchanged or equals an explicitly valid rule transformation. Also tested: maximum
   expansion/contraction, integer overflow in size computation, input/output aliasing,
   allocator failure, failure atomicity.

3. **Hand-authored Bangla gold set, native-speaker reviewed.** Both nukta encodings of the
   same word, ZWNJ-bearing words, বড়/বর and পড়া/পরা minimal pairs, Bangla digits,
   mixed-script tokens, stopword spelling variants. Authored as reviewable TSV — input,
   expected output, rationale — so review does not require reading code. **This is the only
   oracle for linguistic correctness**; the differential suite can only prove faithfulness to
   Lucene, including faithfulness to Lucene's mistakes.

4. **End-to-end metamorphic tests in a real database.** For input pairs `bn_normalize` deems
   equivalent, assert identical `tsvector`, identical `tsquery`, identical `@@` results **both
   with and without a GIN index**, consistent phrase-query positions and ranking, and
   stability across dump/restore and extension upgrade. This is the highest-value leg: it
   catches dictionary fallthrough errors, document/query asymmetry, volatility mistakes and
   memory-lifetime bugs that core-level testing structurally cannot see.

5. **Parser behaviour matrix.** `ts_parse('default', …)` golden files run **inside real
   databases** across PG 14–18 × `LC_CTYPE` × libc implementation (glibc and musl, since
   Alpine containers are common). Records PG patch release, libc identity and version, locale
   data version, database encoding, token type, token bytes, byte length and position. A
   standalone `isw*` probe is supporting evidence only — Postgres follows the database's
   `LC_CTYPE`, not the shell's.

6. **SQL-layer fuzzing**, distinct from core fuzzing: TOASTed values, very large inputs,
   repeated calls across memory contexts, parallel query, prepared plans, error cleanup.

7. **Compile-time API compatibility** across PG 16–18. Extension APIs are not ABI-stable
   across majors, so a runtime regression matrix is not sufficient.

## 12. Build and packaging

PGXS `Makefile`; `META.json` for PGXN; `pg_bangla_fts.control`; upgrade scripts
(`--1.0--1.1.sql`) disciplined from the first release. Generated headers committed and shipped.
CI build/test matrix: PG **16–18** × {gcc, clang} × {glibc, musl}, with one sanitizer build.
The *parser probe* matrix separately keeps covering PG 14–18 — 14 and 15 are the evidence for
the version floor, and keeping them measured keeps that decision falsifiable.

Licensing provenance is carried into generated headers — a table generated from Apache-licensed
source remains derived material and needs correct notices.

## 13. Task sequence

Ordered so that anything capable of invalidating later work happens first.

| # | Task | Status | Invalidates if wrong |
|---|---|---|---|
| 1 | Containerised PG test environments (Docker; no host install, no `sudo`) | **done** | everything |
| 2 | Run the in-database parser × major × libc matrix | **done** — see §4.1 | the whole architecture |
| 3 | Pin Lucene version, stage order, normalization tables, stopword behaviour, analyzer construction | **done** — see §6.6, findings/002 | core, generator, all goldens |
| 4 | Freeze profile semantics and the rules schema, including formal rule-selection semantics | **done** — see §8, findings/003 | generator and validator |
| 5 | `tools/genrules.py` + validator | **done** | core |
| 6 | `src/core/` + `bn_cli` | **next** | — |
| 7 | Core tests: differential, property, native-reviewed gold set | | quality gate before any Postgres code |
| 8 | `src/pg/` dictionary + `bangla` configuration + `pg_regress` + end-to-end metamorphic tests | | — |
| 9 | Packaging, upgrade and reindex documentation | | — |

**Phase 1 is NOT done: 5 of 9.** Nothing is installable yet — there is no `Makefile`, no
`.control`, no install SQL, no hand-written C and no `pg_regress` suite. What exists is the
measurement infrastructure, the differential oracle, the vendored rules and the generated tables.
The extension itself begins at task 6.

Keep this table current as tasks land. It went stale between tasks 2 and 5, which made the
project's actual state unanswerable from the documents — the failure mode these specs exist to
prevent.

Task 2 ran before any code was written, and it was worth it: it invalidated three predictions,
moved the version floor, and deleted an entire wrapper API from the design. The original
sequence had the feasibility spike at position 4, *after* the Postgres integration — that
ordering would have built the wrong architecture first.

The former "minimal feasibility spike" task is gone. Its questions were either answered by the
matrix (Approach A premise, `ts_headline`, query symmetry) or belong to Phase 1b's own gate
(custom-parser viability), which is no longer on Phase 1's critical path.

The custom parser (Phase 1b) proceeds only if its own spike shows it can satisfy: correct
positions, phrase queries, `ts_headline` offset fidelity, PG 16–18 compatibility, and
memory-context correctness. "The tokens look right" is not sufficient evidence.

## 14. Open questions

| # | Question | Status |
|---|---|---|
| 1 | Lucene stage order — stopwords before or after stemming? | **closed** by measurement — *before* (§6.6) |
| 2 | Query normalization point — before or after tsquery parsing? | **closed** by architecture (§7.3) |
| 3 | Lexeme length policy — reject, omit, or truncate at the limit? | **open** — blocks task 8 |
| 4 | Supported libc/locale matrix — how narrowly scoped? | **closed** by measurement (§4.1, §10.2) |
| 5 | Formal token/position contract | **open** — blocks task 8 and all later parity claims |

Detail on the two that changed:

**#2 closed.** Postgres runs the same configuration over query text as document text, so
symmetry is structural. The question only existed because Approach A normalized outside the
configuration.

**#4 closed.** libc is irrelevant; PostgreSQL major version is what varies, and the floor of 16
contains it. Residual: only `en_US.utf8` exercised (§10.2).

Detail on #5, unchanged:

5. **Formal token/position contract.** Phase 1 is the reference implementation, so it must
   define the contract every later backend is measured against: what a token is, how positions
   are assigned, and what happens to positions around removed stopwords and merged tokens.
   Lexeme-set equality is *not* sufficient to establish that two backends agree — positions and
   weights are part of a `tsvector`. Without this contract written down, Phase 3 cannot make a
   meaningful parity claim and Phase 2 cannot rely on stable token boundaries. Blocks task 9,
   and blocks any parity claim in the roadmap's later phases.

## 15. License and attribution

Extension code: PostgreSQL License. Lucene-derived files: Apache-2.0, retained verbatim in
`vendor/lucene/` with headers intact, plus a top-level `NOTICE`. Stopword list: BSD, Jacques
Savoy, provenance header preserved.

## 16. References

- Apache Lucene `org.apache.lucene.analysis.bn` — `BengaliNormalizer`, `BengaliStemmer`,
  `stopwords.txt`; `org.apache.lucene.analysis.in.IndicNormalizer`
- Sengupta & Chaudhuri, *NLP in an Indian Language (Bengali)-I: Verb Phrase Analysis*
- UzZaman & Khan, *A Double Metaphone encoding for Bangla and its application in spelling
  checker* — foundation for the Phase 2 phonetic layer
- Jacques Savoy, IR resources, Université de Neuchâtel
- PostgreSQL `src/backend/tsearch/ts_parse.c`, `wparser_def.c`, `src/include/tsearch/ts_public.h`
