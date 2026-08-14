# pg_bangla_fts — Program Roadmap (all phases)

**Date:** 2026-08-15
**Status:** Living document
**Companion:** [Phase 1 design](./2026-08-15-pg-bangla-fts-phase1-design.md)

---

## 0. What this document is for

The Phase 1 spec says *what* to build first. This says *why the program is shaped this way*,
what every later phase is for, and which alternatives were already considered and rejected.

It exists so a future session — human or agent — can pick up the work without re-deriving the
reasoning and without re-litigating settled decisions. Where a decision came from evidence,
the evidence is cited. Where it came from judgement, that is said plainly. Where a claim in an
earlier draft turned out to be wrong, it is recorded in §11 rather than quietly deleted.

## 1. The layer model

Six layers, each depending only on those below. Phases cut across this stack so that every
phase ends at something shippable.

| # | Layer | What it is | Difficulty |
|---|---|---|---|
| 0 | Normalizer | Unicode + orthographic canonicalization | Medium, well-defined |
| 1 | Stemmer + stopwords | Bangla inflectional morphology | Medium |
| 2 | Dictionary + configuration | Wires 0+1 into `tsvector` | Easy once 0+1 exist |
| 3 | Bangla-aware parser | Bangla numerals; insulation from classification changes | Medium-hard |
| 4 | Phonetic / transliteration | Banglish ↔ Bangla, both directions | **Research-grade** |
| 5 | Pure-SQL backend | Same rules, no `.so`, for restricted installs | Medium-hard |

**Why this order.** Layer 0 is the foundation everything assumes; getting it wrong invalidates
everything above. Layer 4 is the only research-grade piece and is deliberately last among the
linguistic layers so it cannot destabilise the parts that must be dependable. Layer 5 is a
*port*, and porting semantics that are still moving guarantees drift.

## 2. Phases at a glance

| Phase | Layers | Delivers | Gate to start |
|---|---|---|---|
| **1** | 0, 1, 2 | Working Bangla FTS via stock `to_tsvector('bangla', …)`, self-hosted **PG 16–18** | — |
| **1b** | 3 | *(demoted)* Parser-level Bangla numerals; insulation from future classification changes | Evidence that it is worth the cost — no longer a correctness prerequisite |
| **E** | — | Evaluation infrastructure: gold datasets, annotation protocol, IR metrics harness | Phase 1 shipped |
| **2** | 4 | Banglish ↔ Bangla retrieval | **Phase E complete** — see §6.1 |
| **3** | 5 | Runs where native extensions cannot be installed | Declared parity level frozen — see §7.3 |
| **4** | — | Production tuning from real traffic | Real corpus + query logs exist |

Phase **E** is new and non-optional. An earlier draft placed all evaluation work in Phase 4,
at the end. That was wrong: Phase 2 cannot responsibly *choose* a phonetic architecture without
a labelled benchmark to choose against. Offline evaluation infrastructure must precede Phase 2;
production A/B tuning legitimately stays in Phase 4.

---

## 3. Phase 1 — Core extension

Fully specified in the [Phase 1 design](./2026-08-15-pg-bangla-fts-phase1-design.md).

**Supported range: PostgreSQL 16+** (not 14–18). Measured: PG ≤15 splits Bangla words at
ZWJ/ZWNJ before any dictionary can see them, so a dictionary cannot repair it; PG ≥16 does not.
Supporting 14/15 would mean carrying pre-parser normalization permanently for two majors at
EOL in Nov 2026 and Nov 2027. See `docs/findings/2026-08-15-parser-matrix.md`.

**Delivers.** `TEXT SEARCH CONFIGURATION bangla`, usable directly via stock
`to_tsvector('bangla', …)`, `plainto_tsquery`, `websearch_to_tsquery` and `ts_headline`; a
configurable `bangla_stem` dictionary; mixed Bangla+English routing via dictionary fallthrough;
plus `bangla_normalize` / `bangla_stem_word` / `bangla_rules_version` for introspection.

**No limitations carried forward.** The three the original draft listed — `ts_headline`
unsupported, the `to_tsvector('bangla', …)` trap, and locale/libc sensitivity — were all
consequences of pre-parser normalization or of predictions that measured false. All withdrawn.

---

## 4. Phase 1b — Bangla-aware parser

**Status: demoted.** The original justification — that the parser splits Bangla words and only
a custom parser could fix it — measured false on PG 16+. `to_tsvector('bangla', …)` is already
correct and ships in Phase 1, and `ts_headline` already works.

**Remaining goal.** Two narrower wins: handling Bangla digits at the *parser* level rather than
defensively inside the dictionary (`১২৩` currently arrives as a `word` token, and `১২.৫` parses
as `word|blank|word`), and insulating the extension from any future PostgreSQL major changing
character classification again — as 15→16 already did once.

This is now a genuine enhancement competing on merit with Phases 2 and 3, not a correctness
prerequisite. Given its cost and risk profile below, it should probably lose that competition
until there is evidence Bangla-numeral search actually matters to users.

**Approach (spike-gated).** A *wrapping* parser that internally calls the built-in
`prsd_start` / `prsd_nexttoken` / `prsd_end` via `OidFunctionCall` — real `pg_proc` entries
referenced from the `pg_ts_parser` catalog row — then post-processes the token stream: merge
tokens split at ZWJ/ZWNJ or a decomposed nukta, reclassify Bangla numerals.

This retains all 23 built-in token types (URLs, emails, hostnames, paths, versions). A
from-scratch parser means reimplementing ~2,500 lines of `wparser_def.c` that are almost
entirely those token types.

**Acceptance criteria — all required. "The tokens look right" is not evidence.**

1. Correct token positions, verified through phrase queries
2. `ts_headline` offset fidelity against the *original* document
3. PG 14–18, including compile-time API compatibility (extension APIs are not ABI-stable)
4. Memory-context correctness and cleanup under `ERROR`/longjmp
5. Token pointer lifetime and buffer contiguity proven, not assumed
6. Deterministic output across the supported libc/locale matrix

**Risks.** Input-backed token spans are an implementation property of `wparser_def.c`, not a
documented contract, and may change across majors — the Phase 1 parser matrix is the
early-warning system. Merging by span includes joiner bytes, which is safe only if the
dictionary later removes them, coupling parser behaviour to one dictionary pipeline. PostgreSQL
has no documented parser-composition API; this leans on stable-but-internal convention by
necessity.

**Unlocks.** `TEXT SEARCH CONFIGURATION bangla`; `ts_headline`; a real determinism guarantee.

---

## 5. Phase E — Evaluation infrastructure

**Goal.** Build the ability to *measure* Bangla search quality before making architectural bets
that depend on quality.

**Why it is its own phase.** Phase 2's central question — does a shared phonetic key space
actually retrieve well? — is an empirical question. Answering it after implementation means
discovering the answer at the most expensive possible moment.

**Delivers.**

- **Versioned gold datasets**: Bangla↔Banglish word pairs, judged query/document pairs,
  known-hard minimal pairs, per-category splits (names, native vocabulary, loanwords,
  inflections, short words — these behave very differently and must be scored separately).
- **Annotation protocol**, so judgements are reproducible rather than ad hoc.
- **IR metrics harness**: recall@k, precision, MRR, NDCG, plus frequency-weighted candidate
  fanout and bucket-size distribution.
- **Baselines to beat**: transliteration-plus-normal-search, and character n-gram matching.
  An architecture that cannot beat a simple baseline is not worth its complexity.

**Known limitation, stated plainly.** Taki is currently the single native-speaker annotator.
Single-annotator gold data has no inter-annotator agreement measurement and encodes one
person's dialect and intuitions. Mitigations: publish the annotation protocol, version the
dataset, open it for community correction, and treat disagreement reports as first-class bugs.
This is a real limitation, not a solved problem.

---

## 6. Phase 2 — Phonetic / transliteration (Banglish)

**Goal.** Both directions requested at design time: Roman-script queries (*amar sonar bangla*)
match Bangla documents, and Bangla queries match Roman-script documents.

### 6.1 Status: research gate, not a settled design

An earlier draft called the shared-key approach "robust by construction." **That claim was
wrong and is withdrawn.** Phase 2 is an evaluated retrieval experiment with a gate, not an
architecture to start implementing.

**Gate:** Phase E complete, a shared phoneme model specified, and the chosen approach measured
against baselines on the labelled benchmark. Only then does implementation start.

### 6.2 The architecture gap the first draft missed

Two independently-designed encoders do **not** land in a comparable key space merely because
both are "phonetic". The missing piece is a canonical intermediate:

```
Bangla text ──┐
              ├─► canonical Bangla phoneme inventory ──► common key encoder ──► key
Roman text  ──┘
```

Without a specified shared phoneme inventory, a Bangla Double Metaphone encoder and a
Roman-derived encoder will disagree on: inherent vowels and vowel deletion; শ/ষ/স, জ/য/য়, ণ/ন;
aspirated consonants; conjuncts and gemination; word-final vowels; English-origin words;
dialectal Banglish conventions; and primary vs secondary Metaphone codes.

**Defining that inventory is the first task of Phase 2, before any encoder is written.**

Also worth naming honestly: mapping `k`→ক, `kh`→খ with automatic vowel attachment **is
transliteration**, whatever we call it. It may be approximate transliteration feeding a
phonetic encoder, but it inherits exactly the ambiguity the design claims to avoid. The
argument for the shared-key approach is that the ambiguity is absorbed by a *lossy* target
representation — not that it disappears.

### 6.3 One key is probably too brittle

Banglish input frequently admits several plausible analyses (vowel length, inherent vowels,
consonant sequences). Committing to one deterministic key discards the alternatives at the
worst moment. The design should emit a **small bounded candidate set** of keys — `tsvector`
represents alternatives naturally — with an explicit cap so fanout cannot explode.

### 6.4 Technical foundations

**Bangla side.** Double Metaphone for Bangla from the published CRBLP papers by Naushad UzZaman
and Mumit Khan — *A Double Metaphone encoding for Bangla and its application in spelling
checker* (2005) and *A Double Metaphone Encoding for Approximate Name Searching and Matching in
Bangla*. These handle Bangla's consonant-cluster repertoire with context-sensitive rules.
Lucene's `BengaliNormalizer` cites the first paper, so Phases 1 and 2 share lineage.

**Roman side.** Two options, decided at Phase 2 spec time:

- **(a) Implement Roman→phoneme rules ourselves**, informed by the Avro Phonetic *scheme* — the
  convention Bangladeshis actually type in. Recommended, but see the licensing caveat in §9.
- **(b) Vendor Avro Phonetic's rules** (MPL). Costs a third license in the tree and carries
  source-availability obligations for modified files.

### 6.5 Integration — separate channels, not a concatenated vector

An earlier draft proposed
`setweight(bangla_tsvector(body),'A') || setweight(bangla_phonetic_tsvector(body),'D')` and
claimed it makes exact matches outrank phonetic ones through stock `ts_rank`. **That was
wrong.** Recorded in §11.

Why it fails: `ts_rank` weights are *contributions*, not strict tiers — enough D-weighted
matches outrank one A-weighted match. Worse, `tsvector || tsvector` **shifts the right-hand
vector's positions** past the left's, so the two channels become two consecutive virtual
documents rather than parallel analyses of one. Phrase queries across the combination are
meaningless and `ts_rank_cd`'s cover-density calculation sees displaced positions.

**Correct design: two separate generated columns with separate indexes.**

```sql
body_tsv      tsvector GENERATED ALWAYS AS (bangla_tsvector(body)) STORED
body_phon_tsv tsvector GENERATED ALWAYS AS (bangla_phonetic_tsvector(body)) STORED
```

Retrieve with an OR across both; rank explicitly. For a soft preference, combine the two stock
ranks (`exact_rank + coefficient * phonetic_rank`). For **strict** precedence — which a scalar
weight can never guarantee — order by *has-exact-match* first, then exact rank, then phonetic
rank. Phrase semantics stay meaningful within each channel because positions are never
displaced.

Surface: `bangla_phonetic_key(text)`, `bangla_phonetic_tsvector(text)`,
`bangla_phonetic_tsquery(text)`.

### 6.6 Measuring collisions properly

Raw "percentage of vocabulary keys that collide" is close to useless. Two rare words colliding
is cheap; a *common query key* matching several *common unrelated words* is catastrophic.
Required measurements:

- Recall@k on validated Bangla↔Banglish pairs
- False-positive rate over unrelated pairs
- **Corpus-frequency-weighted candidate fanout** — how many documents each query key retrieves
- Bucket-size distribution, including the largest and highest-frequency buckets
- Precision/recall, MRR and NDCG against judged queries
- Separate scores per category (names, native vocabulary, loanwords, inflections, short words)
- Ablations against the §5 baselines

### 6.7 Additional Phase 2 concerns

- **Query-language semantics** must be specified: negation, prefix queries, phrases, weight
  restrictions, and queries mixing exact and phonetic terms.
- **Collision observability**: operators need diagnostics exposing high-fanout keys.
- **Abuse surface**: deliberately collision-heavy phonetic queries are a cheap way to force
  enormous candidate sets. Needs analysis and probably a cap.
- **Tokenization dependency** — see §8.

---

## 7. Phase 3 — Pure-SQL backend for restricted installs

**Goal.** Run where custom native extensions cannot be installed.

### 7.1 The constraint, stated by capability rather than by vendor

Verified from PostgreSQL's own documentation: *"You must be a superuser to use `CREATE TEXT
SEARCH TEMPLATE`."* Managed-service admin roles such as `rds_superuser` are explicitly not true
superusers and cannot install arbitrary C functions, so a custom template backed by this
extension is effectively unavailable there.

An earlier draft also claimed that *any* dictionary reading `$SHAREDIR/tsearch_data/` is
unusable on managed clouds. **That was too strong.** The accurate statement: customers
generally cannot *upload new* files into the server installation, but files the provider
already installed remain usable, and provider-supported extensions may install their own.

So the target is defined by capability, not by vendor name:

> Phase 3 targets installations where arbitrary native extensions cannot be loaded and custom
> server-side dictionary files cannot be deployed.

Vendor-specific claims about RDS/Aurora, Cloud SQL and Azure belong in a **capability matrix
that is re-tested periodically**, not in permanent prose. Managed-platform capabilities change.

### 7.2 The implementation shape — corrected

An earlier draft proposed
`to_tsvector('simple', array_to_string(bangla_lexize_sql(body), ' '))`. **That is wrong.**
Recorded in §11. It discards original token positions, reparses generated strings with the
default parser, cannot represent a lexeme containing whitespace, is perturbed by empty
elements and delimiters, and lets `simple` reprocess output that was supposed to be final.

`array_to_tsvector` avoids the reparse but produces lexemes with no useful source positions,
so it does not rescue phrase search either.

A correct SQL backend needs a **position-bearing token stream** and a safe vector construction
method. This is materially more work than "mostly codegen," and the roadmap's earlier
difficulty rating has been raised accordingly.

### 7.3 Parity must be declared, not implied

The earlier draft implied semantic identity with the C backend while proposing an
implementation that cannot deliver it. Phase 3 must instead pick and publish a **parity level**:

| Level | Claim |
|---|---|
| Lexical | Same lexeme set |
| Positional | Same positions |
| Phrase | Phrase queries behave identically |
| Ranking | `ts_rank`/`ts_rank_cd` scores match |
| Feature | Same supported feature surface |

Whatever is not claimed is documented as a **degraded mode**, explicitly. "Identical lexemes"
is a lexical-parity claim only — positions and weights are part of a `tsvector`, so lexeme-set
comparison alone cannot establish anything stronger.

### 7.4 What still holds

Rules come from the same `rules/` source that generates the C tables — this is why Phase 1
mandates rules-as-data on day one. Stopwords are inlined or table-held, never files. Phase 1
deliberately does **not** generate `sql/*_fallback.sql` yet: generating a second implementation
while the first's semantics are still moving guarantees silent drift. Test vectors now, backend
later.

---

## 8. Dependency graph — corrected

The earlier claim — "Phases 2 and 3 are independent; neither depends on 1b" — was wrong, and
"Gate: C semantics frozen" was not a dependency definition at all. Accurate version:

- **Phase 1b** depends on Phase 1 feasibility.
- **Phase E** depends on Phase 1 shipped.
- **Phase 2 research** depends on Phase E *and* on a stable tokenization contract.
- **Phase 2 production** depends on **Phase 1b**, unless Phase 2 supplies its own script-aware
  segmentation contract — which duplicates part of layer 3 and creates two tokenizers to keep
  in sync. Phase 2 consuming default-parser tokens inherits every mixed-script, joiner,
  decomposed-nukta and numeral boundary problem that Phase 1b exists to fix.
- **Phase 3** depends on **every layer whose parity it claims** (§7.3). A Phase-1-only fallback
  depends on Phase 1; promising parser-compatible positions pulls in 1b; promising managed-cloud
  Banglish pulls in Phase 2. Without a declared parity level, Phase 3 can start after Phase 1
  and be obsolete the moment 1b lands.
- **Phase 4** depends on production usage data.

## 9. Licensing analysis

**Apache-2.0 (Lucene).** Vendored verbatim in `vendor/lucene/` with headers intact plus a
top-level `NOTICE`. Straightforward.

**MPL (Avro, if option (b) in §6.4 is chosen).** MPL-2.0 is file-level copyleft and can live in
a larger work alongside PostgreSQL-licensed files — but it is **not** operationally equivalent
to vendoring Apache-2.0. Modified MPL files stay MPL, their source must be made available to
recipients under the MPL, notices must be preserved, file boundaries must be clean, and release
packaging must let recipients identify and obtain the Covered Software.

**MPL-1.1 and MPL-2.0 are not interchangeable** and an earlier draft wrote them as if they
were. Before choosing option (b), establish the exact license version and notice of the
specific Avro rule files, including whether a later-version election applies.

**"Implement from the paper" is risk reduction, not clearance.** An earlier draft asserted that
implementing from published papers "avoids license entanglement entirely because algorithms are
not copyrightable." That overstates it. Copying pseudocode, tables, examples or rule wording
too closely can still infringe; so can reconstructing code structure after studying an
implementation. Papers and supplementary materials carry their own terms.

Clean-room discipline for Phase 2: implement from the papers' rule descriptions, document every
ambiguity resolved independently, avoid consulting incompatibly-licensed source during
implementation, and compare only observable results.

Similarly, do not describe a Roman implementation as "guided by the Avro scheme" until it is
settled whether Avro's rule *tables* carry protectable selection and arrangement. A large
declarative rule set can be protected expression even where each individual mapping is obvious.

**Generated artifacts inherit provenance.** A table generated from Apache- or MPL-licensed
source remains derived material and carries its notice obligations into the generated header.

## 10. Cross-phase invariants

1. **Index/query symmetry.** Every normalization, fold tier, guard, stopword set and parser
   choice is identical on document and query paths. Asymmetry is the likeliest source of
   silent wrongness.
2. **Rules live in `rules/`, once.** Every backend is generated from it. No hand-maintained
   second copy, ever.
3. **Profile is an explicit immutable argument, never a GUC.** A session-settable value read
   inside an `IMMUTABLE` indexed expression is a correctness bug.
4. **A formal token/position contract** is shared by all backends and layers. Lexeme equality
   is not sufficient to establish equivalence.
5. **Parity is claimed per level** (§7.3), never as an undifferentiated "identical".
6. **Any change to indexed output** bumps the rules version and requires `REINDEX`. Extension
   version and rules version stay separately queryable, and version provenance is discoverable
   from the database so operators can tell which rules built an index.
7. **Generated artifacts are committed and shipped.** Building never requires Python.
8. **Oracles are plural, and each has a scope.** Native-speaker judgement is the oracle for
   *linguistic relevance* — and nothing else. Unicode conformance, tokenizer offsets,
   index/query symmetry, and IR metrics are independent oracles with their own methods. An
   earlier draft called native-speaker review "the only oracle"; that was wrong, and one
   speaker's intuition is not ground truth in any case.
9. **Declare limitations; never approximate silently.** `ts_headline` is *unsupported* in v1,
   not "approximate".
10. **Migration and coexistence are planned, not assumed.** A rules bump plus `REINDEX` is
    insufficient when old and new application nodes query concurrently. Every rules release
    needs a coexistence story and a rollback path.

## 11. Corrections log

Claims made in earlier drafts of this roadmap that turned out to be wrong. Kept visible so they
are not reintroduced.

| Claim | Why it was wrong |
|---|---|
| The decomposed nukta splits Bangla words | **Measured false on every version and libc.** It was inferred from glibc `iswpunct(U+09BC)==1`; `wparser_def.c` does not decide word boundaries that way. This had been called "the strongest argument for pre-parser normalization." |
| ZWJ/ZWNJ split words (stated unconditionally) | True on PG ≤15 only. **False on PG ≥16** — PostgreSQL changed classification between those majors. |
| libc variation is the main portability risk | **Measured as zero.** glibc 2.41 and musl are byte-identical on all five majors. The real variation was across PostgreSQL majors, which nobody predicted. |
| Approach A (pre-parser normalization + wrapper functions) is needed | Unnecessary on PG 16+: the dictionary receives intact tokens. Dropped, along with the whole wrapper API. |
| `ts_headline` must be unsupported in v1 | Only true under Approach A, which rewrote source text and destroyed offsets. Withdrawn — it works. |
| Shipping `TEXT SEARCH CONFIGURATION bangla` would be a trap | The trap was pre-parser rewriting. With a dictionary-only design the idiomatic API is simply correct, so it ships. |
| NFC "would make tokenization worse" | Measured: NFC's decomposed output tokenizes fine. Composition is still right, but only for Lucene rule-table compatibility. |
| Shared phonetic keys are "robust by construction" | Two independently-designed encoders do not share a key space without a specified canonical phoneme inventory. Phase 2 is now research-gated. |
| `setweight(exact,'A') \|\| setweight(phonetic,'D')` makes exact outrank phonetic | `ts_rank` weights are contributions, not tiers; and `\|\|` shifts positions, destroying phrase semantics and `ts_rank_cd`. Replaced by separate columns and explicit rank combination. |
| Managed clouds block *any* `tsearch_data` file use | Too strong. Customers cannot upload *new* files; provider-installed files remain usable. Reframed by capability. |
| `to_tsvector('simple', array_to_string(...))` is the Phase 3 shape | Discards positions, reparses, cannot carry whitespace-containing lexemes. Phase 3 needs a position-bearing construction. |
| Phase 3 produces "identical" lexemes to the C path | Lexeme-set equality is lexical parity only. Parity levels must be declared separately. |
| Phases 2 and 3 are independent of Phase 1b | Phase 2 production inherits tokenization from whatever parser it consumes; Phase 3 depends on whichever layers it claims parity with. |
| Implementing from papers "avoids license entanglement entirely" | Risk reduction, not clearance. Clean-room discipline required. |
| Native-speaker review is "the only oracle" | Only for linguistic relevance. Conformance, symmetry and IR metrics are independent oracles. |
| Phase 3 is "medium, mostly codegen" | Raised to medium-hard once position preservation is required. |

## 12. Decision log

| Date | Decision | Rationale |
|---|---|---|
| 2026-08-15 | Target self-hosted first; restricted installs as Phase 3 | `CREATE TEXT SEARCH TEMPLATE` requires true superuser, which managed roles are not |
| 2026-08-15 | Port Lucene's `analysis.bn` rather than write from scratch | Only production-tested permissively-licensed Bangla stack; ~210 lines total |
| 2026-08-15 | PostgreSQL License + vendored Apache-2.0 | Ecosystem norm, PGXN-friendly |
| 2026-08-15 | Configurable folding, conservative default | No query logs exist; the recall/precision question cannot be settled honestly yet |
| 2026-08-15 | Approach A (normalize before parser) for v1 | Cheapest correct path, and on Phase 3's critical path regardless |
| 2026-08-15 | Ship no `bangla` configuration in Phase 1 | It would silently bypass normalization; documentation loses that fight |
| 2026-08-15 | Compose base+nukta rather than apply NFC | Measured: NFC unifies by *decomposing*, producing the form that breaks tokenization |
| 2026-08-15 | Insert Phase E before Phase 2 | Architecture choices that depend on retrieval quality need a benchmark to choose against |
| 2026-08-15 | Phase 2 uses separate exact/phonetic channels, not a concatenated vector | Concatenation displaces positions and cannot guarantee precedence |
| 2026-08-15 | Taki reviews Bangla linguistic correctness personally | Removes the main credibility gap; single-annotator limitation documented in §5 |
| 2026-08-15 | **Version floor raised to PostgreSQL 16** | Measured: PG ≤15 splits words at ZWJ/ZWNJ pre-dictionary. Both 14 and 15 are near EOL; supporting them would mean permanent architectural complexity for a shrinking audience |
| 2026-08-15 | **Approach A dropped; dictionary-only design** | Measured: on PG 16+ the dictionary receives intact tokens. Removes the wrapper API, the config trap, and the `ts_headline` limitation in one move |
| 2026-08-15 | Keep probing PG 14/15 in the matrix despite not supporting them | They are the evidence for the version floor; keeping them measured keeps the decision falsifiable rather than folklore |

## 13. Rejected alternatives

Recorded so they are not revisited without new information.

| Rejected | Why |
|---|---|
| Snowball `bengali` stemmer | **Does not exist.** Snowball covers Hindi, Nepali, Tamil — not Bengali |
| banglakit/bengali-stemmer (MIT) | Only verb stemming implemented; not production-grade |
| gdebasis/BengaliStemmer | No clear license |
| BNLP / indic-nlp-library | Python plus ML models; cannot run in-process in a C extension |
| Plain NFC as the normalization step | Measured to produce the decomposed nukta form the parser splits on — worse than nothing |
| Full from-scratch parser (Approach C) | ~2,500 lines of `wparser_def.c` is mostly URL/email/host handling to reimplement or lose |
| `asciiword`/`word` split for mixed script | Breaks on `café` and mixed tokens; dictionary NULL-fallthrough is the correct mechanism |
| Offset-preserving normalization to save `ts_headline` | Impossible: nukta composition maps 2 codepoints to 1, ZWNJ deletion shortens text, invisible padding corrupts parsing |
| Roman→Bangla transliteration as the whole Banglish answer | Brittle against unstandardised spelling — though note §6.2: the Roman side is transliteration regardless, feeding a lossy encoder |
| Two-tier index (exact + folded lexemes) | ~2x index size and custom ranking; revisit in Phase 4 if data justifies it |

## 14. Known unknowns

- Whether the wrapping parser (Phase 1b) is viable at all — the spike decides
- Whether a shared phoneme inventory can actually be specified well enough to make Phase 2 work
- Frequency-weighted collision fanout on real Bangla vocabulary (Phase 2, measured in Phase E)
- Whether a position-bearing pure-SQL vector construction exists that is fast enough (Phase 3)
- How narrow the supported libc/locale matrix needs to be (Phase 1 task 3)
- Whether Lucene's stemmer is good enough for production Bangla, or merely the best available
  permissively-licensed starting point
- Performance gates not yet set: index growth, GIN pending-list behaviour, query fanout, build
  time, update cost, adversarial collision keys
