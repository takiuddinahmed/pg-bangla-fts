# pg_bangla_fts — Phase 1 Design

**Date:** 2026-08-15
**Status:** Draft, pending review
**Scope:** Phase 1 only (normalization, stemming, stopwords, dictionary). Transliteration
and the managed-cloud SQL backend are separate phases with their own specs.

---

## 1. Problem

PostgreSQL has no Bangla full-text search support. `to_tsvector` on Bangla text produces
lexemes that are wrong in ways that silently destroy recall:

- Bangla has no stemmer in Snowball, so PostgreSQL's bundled `snowball` dictionary template
  cannot be configured for it. Inflected forms never match their base form.
- The same Bangla word has multiple legal Unicode encodings. Without normalization they are
  different lexemes and never match each other.
- Characters that are word-internal in Bangla are classified as punctuation by the C library,
  so the default parser splits Bangla words in half.

Phase 1 fixes all three for self-hosted PostgreSQL 14–18.

## 2. Non-goals for Phase 1

Explicitly out of scope, each deferred to a later phase with its own spec:

- **Banglish / transliteration** (Roman-script queries against Bangla documents and the
  reverse). Requires a shared phonetic key space; research-grade.
- **Pure-SQL backend** for managed clouds (RDS, Cloud SQL) that cannot load `.so` files.
  Phase 1 must not foreclose it — see §5.3 — but does not build it.
- **`ts_headline` on unnormalized source text.** Declared unsupported; see §10.1.
- **Prefix / autocomplete / typo tolerance.** Workload-specific; no data yet to tune against.
- **A `TEXT SEARCH CONFIGURATION` named `bangla`.** Deliberately withheld; see §7.2.

## 3. Decisions and rationale

| Decision | Choice | Why |
|---|---|---|
| Deployment | Self-hosted C extension first | Managed clouds block `.so` files, `CREATE TEXT SEARCH TEMPLATE`, and `$SHAREDIR/tsearch_data/` files alike. Phase 1 targets what is achievable; Phase 3 adds the fallback. |
| Rule source | Port Apache Lucene `org.apache.lucene.analysis.bn` | The only production-tested, permissively-licensed Bangla analysis stack. Runs behind every Elasticsearch/Solr Bangla index. |
| License | PostgreSQL License; Lucene-derived files vendored Apache-2.0 + NOTICE | Extension-ecosystem norm, PGXN-friendly, legally clean. |
| Folding | Configurable, conservative default | Without query logs we cannot settle recall-vs-precision empirically. Shipping both defers a decision we cannot yet make honestly. |
| Tokenization | Approach A (pre-parser normalization + wrapper functions) in v1 | Cheapest correct path, and it is on the critical path for Phase 3 regardless. The custom parser upgrades it later. |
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

### 4.1 Character classification (glibc, C.UTF-8 and en_US.UTF-8 — identical in both)

PostgreSQL's `t_isalpha`/`t_isdigit` bottom out in these classifiers for multibyte encodings.

| Codepoint | `iswalpha` | `iswdigit` | `iswpunct` | Implication |
|---|---|---|---|---|
| ZWNJ U+200C | 0 | 0 | 1 | Splits words |
| ZWJ U+200D | 0 | 0 | 1 | Splits words |
| **Nukta U+09BC** | 0 | 0 | **1** | **Splits words written in decomposed form** |
| Bangla digits U+09E6–U+09EF | **1** | 0 | 0 | Become `word` tokens, reach the stemmer |
| Danda U+0964 | 0 | 0 | 1 | Separator, as desired |
| Chandrabindu U+0981 | 1 | 0 | 0 | Word-internal, as desired |
| Bangla letters (U+0995, U+09DC) | 1 | 0 | 0 | Word-internal, as desired |

Two consequences drive the design:

1. **Bangla digits are classified as letters, not digits.** `১২৩` becomes a `word` token and
   is fed to the Bangla stemmer, where suffix rules will corrupt it. Digits must be folded
   before parsing, and the stemmer must refuse to strip suffixes from digit strings.
2. **The nukta splits words.** A word in decomposed form — ব + ড + ◌় for বড় — is torn apart
   by the parser. This is the strongest argument for pre-parser normalization: it is a
   *tokenization* failure, not merely a matching failure.

### 4.2 Unicode normalization of nukta forms (Python unicodedata 16.0.0)

```
NFC(U+09DC)          → U+09A1 U+09BC     (decomposed)
NFC(U+09A1 U+09BC)   → U+09A1 U+09BC     equal — NFC DOES unify them
```

U+09DC, U+09DD and U+09DF carry canonical decompositions and sit on Unicode's composition
exclusion list, so NFC unifies the two spellings **by decomposing**, not by composing.

This matters because **NFC produces exactly the form that breaks tokenization** (§4.1).
"Just apply NFC" would make things worse. We compose base+nukta into precomposed form
instead — which is also what Lucene's `IndicNormalizer` does, verified from source, and which
is why Lucene's Bengali rule tables are keyed on precomposed codepoints.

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
  bn_funcs.c         SQL-callable functions and wrappers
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

Rule-selection semantics are defined formally in the spec *before* the validator is written;
otherwise "unreachable" and "shadowed" rule detection cannot be sound when guards, ordering,
normalization and minimum lengths interact.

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

147 entries, Jacques Savoy, BSD. The stopword list is passed through **the same normalization
and folding** as documents, with duplicate detection after folding. Not stemmed.

Returns the stopword result form from §4.3 — never `NULL`.

### 6.4 Script claiming

`bangla_stem` claims a token only when its **letter** codepoints are exclusively Bangla,
permitting inherited marks and joiners. It returns `NULL` — deferring to the next dictionary —
when any Latin letter co-occurs with a Bangla letter.

Chain: `word → bangla_stem, english_stem, simple`

This chain lives in a configuration named **`bangla_normalized`** (§7.2), which the wrapper
functions use internally.

This routes `café` (Latin letters, non-ASCII) to `english_stem` rather than the Bangla
stemmer, and leaves mixed-script identifiers like `PostgreSQLবাংলা` intact via `simple`.
Splitting mixed tokens into components is segmentation, not stemming; it belongs to the
parser phase, not here.

"Has a Bangla codepoint" is explicitly **not** the predicate — Bangla digits alone must not
pull a Latin token into the Bangla stemmer, and must not enter suffix stripping at all.

### 6.5 Stem

Longest-match-first over ~106 suffix rules ported from Lucene, plus a **minimum-stem-length
guard** Lucene lacks. Without it a 3-character suffix rule applied to a 4-character word
leaves a 1-character stem that matches nearly everything.

The guard is an independent option from the fold tier. Bundling them would make behaviour
hard to reason about and indexes fragile.

### 6.6 Stage order

Normalize → fold → stopword → stem, with stopword before stem so folded spelling variants of
stopwords are caught.

**Open:** Lucene's `BengaliAnalyzer` appears to apply stopwords *after* stemming, the reverse
of the Postgres `snowball` convention. This must be pinned from Lucene source **before** core
is implemented (§13), because stage order changes observable output and would invalidate the
differential oracle and the generated goldens.

## 7. Public API

### 7.1 Functions

```sql
bangla_normalize(text, profile text DEFAULT 'conservative') → text
bangla_stem_word(text, profile text DEFAULT 'conservative') → text
bangla_tsvector(text, profile text DEFAULT 'conservative') → tsvector
bangla_tsquery(text, profile text DEFAULT 'conservative') → tsquery
bangla_plainto_tsquery(...)  bangla_phraseto_tsquery(...)  bangla_websearch_tsquery(...)
bangla_rules_version() → text
```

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
TEXT SEARCH CONFIGURATION bangla_normalized   -- internal to the wrappers; see below
```

**No `TEXT SEARCH CONFIGURATION bangla` in Phase 1.** Under Approach A,
`to_tsvector('bangla', …)` would bypass pre-parser normalization and silently produce
differently-indexed data than `bangla_tsvector(…)`. Shipping an object that looks like the
idiomatic API but is subtly wrong is a trap that documentation reliably loses. The name is
reserved for the parser-backed version, where it will be correct.

A configuration object is still required, since the wrappers must pass *some* `regconfig` to
`to_tsvector`. It is named `bangla_normalized` — deliberately not a name anyone reaches for by
reflex — and documented as valid **only** on text that has already been through
`bangla_normalize()`. Wrappers accept an optional `regconfig` argument rather than hard-coding
a name lookup, so the binding is explicit and schema-safe.

### 7.3 Query path

**Open, must be resolved before implementation.** `bangla_tsquery` must define whether
normalization runs before or after Postgres parses query syntax. Normalizing raw query text
risks mangling operators (`&`, `|`, `!`, quotes, `:*` prefixes, weights); normalizing after
parsing requires structured traversal of the tsquery tree. The latter is more likely correct.
Whichever is chosen, document and query paths must be provably symmetric.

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
| `conservative` | conservative | on | Postgres convention | Default. Precision-leaning. |
| `aggressive` | aggressive | on | Postgres convention | Recall-leaning. |
| `lucene-compat` | aggressive | off | Lucene's | Differential-test oracle only. Not recommended for production. |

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

### 10.1 `ts_headline` on unnormalized source text — unsupported in v1

Normalization changes byte offsets (nukta composition maps two codepoints to one, ZWNJ
deletion shortens text) and `tsvector` does not retain source spans. Offset-preserving
normalization is not viable: equal-length substitution is impossible for these
transformations, and padding with invisible characters would feed artifacts back into parsing.

v1 declares this **unsupported**, not approximate. Restoring it requires either a custom
parser that deliberately preserves or reconstructs original offsets, or storing the normalized
document and highlighting that. Offset fidelity is therefore an explicit acceptance criterion
for the parser spike, not an assumed side-effect of it.

### 10.2 Locale and libc sensitivity

Phase 1 relies on the default parser, whose character classification follows the database's
`LC_CTYPE` and libc. Pre-parser normalization materially shrinks the exposed surface — it
removes precisely the fragile characters (ZWNJ, ZWJ, decomposed nukta) — but does not
eliminate it. v1 documents a supported libc/locale matrix. A true determinism guarantee
requires the custom parser; this raises the parser from an improvement to a requirement for
that guarantee.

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

7. **Compile-time API compatibility** across PG 14–18. Extension APIs are not ABI-stable
   across majors, so a runtime regression matrix is not sufficient.

## 12. Build and packaging

PGXS `Makefile`; `META.json` for PGXN; `pg_bangla_fts.control`; upgrade scripts
(`--1.0--1.1.sql`) disciplined from the first release. Generated headers committed and shipped.
CI matrix: PG 14–18 × {gcc, clang} × {glibc, musl}, with one sanitizer build.

Licensing provenance is carried into generated headers — a table generated from Apache-licensed
source remains derived material and needs correct notices.

## 13. Task sequence

Ordered so that anything capable of invalidating later work happens first.

| # | Task | Invalidates if wrong |
|---|---|---|
| 1 | Provision PG 14–18 build/test environments (server headers and PGXS are absent today) | everything |
| 2 | Pin Lucene version, stage order, normalization tables, stopword behaviour, analyzer construction | core, generator, all goldens |
| 3 | Run the in-database parser × locale × libc matrix | the whole Approach-A premise |
| 4 | Minimal feasibility spike: wrapper positions, query symmetry, `ts_headline`, custom-parser viability | architecture |
| 5 | Freeze profile semantics and the rules schema, including formal rule-selection semantics | generator and validator |
| 6 | `tools/genrules.py` + validator | core |
| 7 | `src/core/` + `bn_cli` | — |
| 8 | Core tests: differential, property, native-reviewed gold set | quality gate before any Postgres code |
| 9 | `src/pg/` dictionary + wrappers + `pg_regress` + end-to-end metamorphic tests | — |
| 10 | Packaging, upgrade and reindex documentation | — |

Task 3 is not a half-day exercise if the target servers and locales are not already
provisioned; budget accordingly.

The custom parser (Phase 1b) proceeds only if task 4 shows it can satisfy: correct positions,
phrase queries, `ts_headline` offset fidelity, PG 14–18 compatibility, and memory-context
correctness. "The tokens look right" is not sufficient evidence.

## 14. Open questions

Each must be closed before the implementation it blocks.

1. **Lucene stage order** — stopwords before or after stemming? Blocks task 7. Resolve in task 2.
2. **Query normalization point** — before or after tsquery parsing (§7.3)? Blocks task 9.
3. **Lexeme length policy** — reject, omit, or error at the Postgres limit? Blocks task 9.
4. **Supported libc/locale matrix** — how narrowly scoped? Resolve from task 3 results.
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
