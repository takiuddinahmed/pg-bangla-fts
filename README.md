# pg_bangla_fts

Bangla (Bengali) full-text search for PostgreSQL, using native `tsvector`.

PostgreSQL cannot search Bangla well out of the box. Snowball ships no Bengali
stemmer, so inflected forms never match their base. Worse, the same Bangla word
has more than one legal Unicode encoding — বড় can be written as `U+09AC U+09DC`
or as `U+09AC U+09A1 U+09BC` — and without normalization those are different
lexemes that never match each other.

**Requires PostgreSQL 16 or later.** See [Why 16](#why-postgresql-16) below.

## Install

```sh
make -f Makefile.pgxs
sudo make -f Makefile.pgxs install
```

```sql
CREATE EXTENSION pg_bangla_fts;
```

Requires a UTF-8 database. Creating the extension needs superuser, because a
text search template can crash the backend if faulty and PostgreSQL restricts
`CREATE TEXT SEARCH TEMPLATE` accordingly.

## Use

It is ordinary PostgreSQL full-text search. There are no wrapper functions to
learn and no way to hold it wrong:

```sql
CREATE TABLE docs (
    id   serial PRIMARY KEY,
    body text,
    tsv  tsvector GENERATED ALWAYS AS (to_tsvector('bangla', body)) STORED
);
CREATE INDEX docs_tsv_idx ON docs USING gin (tsv);

SELECT * FROM docs WHERE tsv @@ plainto_tsquery('bangla', 'বাংলাদেশ');
SELECT ts_headline('bangla', body, plainto_tsquery('bangla', 'বাংলা')) FROM docs;
```

`plainto_tsquery`, `phraseto_tsquery`, `websearch_to_tsquery`, `ts_rank` and
`ts_headline` all work, because nothing here rewrites your text.

### What it does

```sql
-- Inflected forms collapse onto one lexeme
SELECT to_tsvector('bangla', 'দেশ দেশের দেশে');       -- 'দেশ':1,2,3

-- Both legal spellings of the same word agree
SELECT to_tsvector('bangla', U&'\09AC\09A1\09BC')
     = to_tsvector('bangla', U&'\09AC\09DC');          -- t

-- Mixed script in one document, routed per token
SELECT to_tsvector('bangla', 'PostgreSQL databases বাংলাদেশের জন্য');
-- 'databas':2 'postgresql':1 'জন্য':4 'বাংলাদেশ':3
```

Non-Bangla tokens are **declined** by the Bangla dictionary rather than mangled,
so `english_stem` claims `café` and `simple` keeps `PostgreSQLবাংলা` intact.

### Introspection

```sql
SELECT bangla_normalize('বাংলাদেশের');  -- normalization + folding, no stemming
SELECT bangla_stem_word('বাংলাদেশের');  -- full pipeline; NULL for stopword/declined
SELECT bangla_rules_version();          -- content hash of the linguistic rules
```

## Profiles

| Profile | Folding | Use |
|---|---|---|
| `conservative` | variant-only | **Default.** Precision-leaning. |
| `aggressive` | phonetic folds too (শ/ষ→স, ড়/ঢ়→র, ী→ি) | Recall-leaning. |
| `lucene-compat` | matches Apache Lucene exactly | **Testing only.** Reproduces Lucene's bugs deliberately. |

```sql
ALTER TEXT SEARCH DICTIONARY bangla_stem (profile = 'aggressive');
REINDEX INDEX docs_tsv_idx;   -- REQUIRED. See OPERATIONS.md.
```

The profile is a dictionary option and a function argument, never a GUC — a
session-settable value inside an `IMMUTABLE` indexed expression would let an
index be built one way and probed another.

## Why PostgreSQL 16

Measured across PostgreSQL 14–18 on both glibc and musl: **PostgreSQL ≤15 splits
Bangla words at ZWJ/ZWNJ before any dictionary sees them.** A dictionary cannot
repair a word the parser has already torn apart. PostgreSQL 16 changed character
classification and hands the dictionary intact tokens, which is what makes this
design possible at all.

Supporting 14 and 15 would mean permanently carrying a parallel pre-parser API
to serve two majors that reach end of life in November 2026 and 2027.

Evidence: [`docs/findings/001-parser-matrix.md`](docs/findings/001-parser-matrix.md).

## Known limitations

- **Folding is not idempotent.** `bangla_normalize(bangla_normalize(x))` may
  differ from `bangla_normalize(x)`. This is faithful to Lucene, whose
  normalizer has the same property. Documents and queries are each folded once,
  so search is unaffected. [Details](docs/findings/005-fold-not-idempotent.md).
- **The stemmer is Lucene's, and Lucene's has defects.** `ক্ষ` never folds to `খ`
  because Lucene tests the wrong codepoint
  ([details](docs/findings/004-lucene-khio-typo.md)); `ছেলেরা` does not collapse
  with `ছেলে`; `বাংলার` does not collapse with `বাংলা` because the suffix `ার`
  is simply absent from the rule set.
- **Linguistic correctness is not yet certified.** The gold set in
  `test/gold/gold.tsv` marks 32 of 46 cases as awaiting native-speaker review.
  Automated tests prove faithfulness to Lucene, *including* Lucene's mistakes —
  they certified `বাংলা → বাং` without complaint until a guard was added.
- **No Roman-script (Banglish) search.** Planned; see the roadmap.

## Development

The linguistic core is pure C with no PostgreSQL dependency, so it builds and
tests with no server present:

```sh
make verify       # rules check, selftest, property tests, gold set, Lucene diff
make verify-full  # the above plus fuzzing under sanitizers and Semgrep
make fuzz         # property tests, 8 seeds, ASan + UBSan
./test/pg/run-pg-tests.sh    # build + pg_regress on PostgreSQL 16, 17 and 18
```

Everything runs in Docker; no host PostgreSQL, JDK or `sudo` required.

## Licence

PostgreSQL License. Bundles Apache-2.0 material from Apache Lucene and a
BSD-licensed stopword list; see [`NOTICE`](NOTICE).
