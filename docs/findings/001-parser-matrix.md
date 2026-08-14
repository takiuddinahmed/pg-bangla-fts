# Finding: what PostgreSQL's default parser actually does with Bangla

**Date:** 2026-08-15
**Method:** `test/matrix/run-matrix.sh` — `ts_parse('default', …)` inside real databases across
PostgreSQL 14–18 × {glibc 2.41 (Debian), musl (Alpine)}. 10 environments, all UTF-8.
**Evidence:** `test/matrix/golden/*.txt`
**Closes:** Phase 1 spec open question 4 (supported libc/locale matrix)

---

## Summary

Three of the spec's §4.1 predictions were wrong, one was right, and the measurement produced a
finding nobody predicted. The design changed as a result — see §5.

| Prediction (spec §4.1) | Verdict | Reality |
|---|---|---|
| ZWJ/ZWNJ split words | **Partly wrong** | True on PG ≤15. **False on PG ≥16.** |
| Decomposed nukta splits words | **Wrong** | Never splits, on any version or libc |
| Bangla digits become `word` tokens | **Correct** | Confirmed on all 10 environments |
| Danda separates | **Correct** | Confirmed on all 10 environments |
| libc is a portability risk | **Wrong** | glibc and musl are byte-identical everywhere |

## 1. The PG 15 → 16 behaviour change

PostgreSQL changed character classification between major 15 and major 16.

```
PG 14, 15:   র‍্যাব  ->  word[র] | blank[‍্] | word[যাব]      3 tokens, SPLIT
PG 16,17,18: র‍্যাব  ->  word[র‍্যাব]                            1 token,  intact

PG 14, 15:   ক‌খ    ->  word[ক] | blank[‌] | word[খ]          3 tokens, SPLIT
PG 16,17,18: ক‌খ    ->  word[ক‌খ]                              1 token,  intact
```

This is the single most consequential result in the matrix. On PG ≤15 the parser destroys the
word **before any dictionary can see it**, so a dictionary physically cannot repair it. On
PG ≥16 the dictionary receives the complete token with the joiner bytes intact and can
normalize it itself.

## 2. The decomposed nukta never splits

The spec called this "the strongest argument for pre-parser normalization." It was wrong.

```
nukta_decomp  (ব + ড + ◌়)  -> 1 token, 9 bytes     on every version and libc
nukta_precomp (ব + ড়)       -> 1 token, 6 bytes     on every version and libc
```

The inference that produced the wrong prediction was: glibc reports `iswpunct(U+09BC) == 1`,
therefore the parser treats it as a separator. `wparser_def.c` does not decide word boundaries
that way. **A standalone `isw*` probe cannot substitute for `ts_parse` in a real database** —
which is exactly why the spec required this measurement before implementation.

## 3. Normalization is still required — and this is why

```
EQ|nukta_encodings_equal|false        ...in all 10 environments
```

Both encodings tokenize cleanly, but they are 9 bytes and 6 bytes respectively, so they are
**different lexemes** and never match each other. The normalizer's justification survives
intact; only its urgency and its mechanism changed. It is a recall problem, not a tokenization
catastrophe.

## 4. libc does not matter

glibc 2.41 and musl produce byte-identical token streams on every major tested. The musl
dimension was added because a design review argued libc variation was a serious portability
risk. It measured as zero risk.

One caveat worth keeping: an earlier version of the probe appeared to show a cross-libc
difference. That was an artifact of the harness — `ORDER BY c.id` follows the database
collation, and the two libcs sort differently. The probe now sorts `COLLATE "C"`. **Golden
files must differ only when behaviour differs**, and a comparison harness that is itself
locale-sensitive will manufacture findings that are not real.

Only `en_US.utf8` was exercised; the official images all initdb with it. Extending the matrix
to `C`, `C.UTF-8` and ICU providers remains open, but given zero variation across two libcs and
five majors on the characters that matter, the residual risk is low.

## 5. Design consequences

The Phase 1 architecture changed on the strength of this measurement:

1. **Supported range is now PG 16+**, not 14–18. PG 14 reaches EOL in November 2026 and PG 15
   in November 2027; supporting them would mean carrying pre-parser normalization permanently
   to serve two versions whose behaviour is about to be irrelevant.
2. **Approach A (pre-parser normalization + wrapper functions) is dropped.** On PG 16+ a plain
   dictionary receives intact tokens and can do all the work.
3. **`TEXT SEARCH CONFIGURATION bangla` ships in Phase 1.** The "trap" it was withheld to avoid
   only existed because of pre-parser rewriting.
4. **`ts_headline` is supported.** Source text is never rewritten, so byte offsets stay valid.
   The v1 limitation is withdrawn.
5. **The wrapper function family is unnecessary.** Stock `to_tsvector`/`to_tsquery` work.
6. **Phase 1b (custom parser) is demoted** from "required for correctness" to "wanted for
   Bangla-digit handling and stricter determinism."
7. **Composing base+nukta is still correct**, but purely for Lucene rule-table compatibility.
   The "NFC would make tokenization worse" reasoning is void — NFC's decomposed output
   tokenizes fine. It just does not match Lucene's precomposed rule keys.

## 6. Still true, still needs handling

- **Bangla digits are `word` tokens on every environment.** `১২৩` reaches the stemmer, where
  suffix rules would corrupt it. The dictionary must fold Bangla digits and refuse to stem
  digit-only tokens.
- **`১২.৫` parses as `word | blank | word`**, not as a number — a consequence of the same
  classification. Decide explicitly whether that matters.
- **`café` is `word`, not `asciiword`.** The script-claiming predicate still matters: the Bangla
  dictionary must return `NULL` for it so `english_stem` can claim it.

## 7. Reproducing

```bash
./test/matrix/run-matrix.sh                 # all 10 environments
./test/matrix/run-matrix.sh postgres:18     # one
```

PG 14 and 15 remain in the default image list on purpose. They are the evidence for the
version floor, and keeping them probed means that decision stays falsifiable instead of
becoming folklore.
