# Finding: the actual shape of Lucene's Bangla rules

**Date:** 2026-08-15
**Method:** direct reading of the vendored Lucene 9.11.1 sources, plus structural extraction.
**Evidence:** `vendor/lucene/BengaliNormalizer.java`, `vendor/lucene/BengaliStemmer.java`
**Affects:** Phase 1 spec §5.3 (rules-as-data) and §6.5 (stemming guard)

---

## 1. The stemmer: 105 listed / 104 distinct suffixes, and Lucene DOES have a length guard

| Strip | Guard | Min remaining | Suffixes |
|---|---|---|---|
| 8 | `len > 9` | 2 | 6 |
| 7 | `len > 8` | 2 | 7 |
| 6 | `len > 7` | 2 | 7 |
| 5 | `len > 6` | 2 | 12 |
| 4 | `len > 5` | 2 | 16 |
| 3 | `len > 4` | 2 | 27 |
| 2 | `len > 3` | 2 | 23 |
| 1 | `len > 2` | 2 | 7 |
| | | | **105 listed, 104 distinct** |

**Correction.** The spec said the stemmer has "a **minimum-stem-length guard** Lucene lacks."
Lucene does not lack one — every rule requires `len > strip + 1`, i.e. **at least 2 codepoints
must remain**, uniformly.

So our change is not "add a guard Lucene is missing"; it is **raise Lucene's guard from 2 to 4**
in the conservative profile. That is a smaller, more honest claim, and it explains the measured
`বাংলা → বাং` exactly: 5 codepoints, 2-char suffix `লা`, guard requires `len > 3`, 5 > 3, so it
strips and leaves 3. A guard of 4 blocks it.

`lucene-compat` keeps Lucene's value of 2.

## 2. The normalizer is NOT a flat codepoint table

Nine conditional branches. Of the **14** normalization cases, **four are context-sensitive** and
cannot be expressed as a codepoint→codepoint mapping:

| Rule | Why it is not a simple mapping |
|---|---|
| **Khio** ক+্+ি → খ | 3-codepoint lookahead; behaves differently at position 0 |
| **Ja Phala** ্য | Lookbehind at −1, position predicate, conditional deletion of a following া |
| **Ba Phalaa** ্ব | Lookbehind at −1 *and* −3, three branches, and **gemination** — copies the codepoint at −2 over −1 |
| **Visarga** ঃ | Depends on position *and* total length (`len <= 3` → হ, else delete); mid-word it geminates by copying the next codepoint |

The remaining **ten** are simple substitutions or deletions: delete ঁ; ী→ি; ূ→ু; ঙ→ং; শ→স; ষ→স;
ণ→ন; ড়→র; ঢ়→র; ৎ→ত.

**Correction.** Spec §5.3 specified `rules/fold.tsv` as "codepoint mappings, tagged
conservative | aggressive". That cannot express the four context-sensitive rules. This is the
concrete instance of a design-review warning that a flat TSV cannot encode ordering,
context, or whether rules operate on codepoints versus grapheme clusters.

## 3. Design response

Split by rule kind rather than inventing a rule DSL:

- **`rules/fold.tsv`** keeps the ten simple rules (9 substitutions + 1 deletion), tier-tagged. Generated into a C
  lookup table and, later, into the Phase 3 SQL backend.
- **The four context-sensitive rules are hand-written C** in `src/core/bn_fold.c`, one function
  each, each carrying a comment citing the Lucene source lines it derives from.
- **Every one of the four is covered by generated test vectors** extracted from the Lucene
  oracle, so hand-written does not mean unverified. Phase 3 reimplements the same four in
  PL/pgSQL against the *same* vectors, which is how the two backends are kept honest.

Writing a general rule DSL to express four rules would be more machinery than the problem
deserves, and the generator's complexity is itself a correctness risk.

## 4. Two suspected Lucene defects, for the gold set

Flagged for native-speaker adjudication rather than blind porting:

- **Ja Phala** guards with `if (i - 2 == 0 && ...)` — that is `i == 2` *exactly*, not `i >= 2`.
  It reads like an intended `i - 2 >= 0`. As written, the rule fires only when the ja-phala sits
  at exactly the third codepoint.
- **Ba Phalaa** guards one branch with `i - 5 >= 0 && s[i - 3] == '্'`, a very specific
  window that may not generalise.

- **A duplicate suffix.** `তে` is listed twice in the 2-strip group (`BengaliStemmer.java` lines
  134 and 148). Behaviourally inert — the `||` chain short-circuits, so the second test is dead
  code — but it means the group holds 22 distinct suffixes, not 23, and the file's total is 105
  listed / **104 distinct**. Found by `tools/genrules.py`, which deduplicates at extraction and
  reports it; the validator stays strict so any future duplicate fails loudly rather than being
  silently absorbed.

Neither of the first two is a portability question — each is a question about what is *correct
for Bangla*, which only the reviewed gold set can answer. If Lucene is wrong, `lucene-compat` must reproduce the
bug faithfully while `conservative` fixes it; that divergence is exactly what named profiles
exist for.

## 5. Rule-selection semantics (formal, for the validator)

Stemming selects **at most one** rule per token:

1. Rules are grouped by strip length, descending from 8 to 1.
2. Within a group, the first `endsWith` match wins; groups are tried longest-first.
3. A group is only entered if `len > strip + guard_margin`, where `guard_margin` is 1 in
   `lucene-compat` and 3 in `conservative` (giving min remaining of 2 and 4 respectively).
4. On a match, exactly `strip` codepoints are removed from the end and matching stops.
5. No rule ever fires twice; there is no iteration to a fixed point.

The validator must therefore reject: duplicate suffixes within a group, a suffix in a shorter
group that is a proper suffix of one in a longer group *and* unreachable because of it, and any
suffix whose length disagrees with its declared group.

**Units are codepoints, not bytes and not grapheme clusters.** Lucene operates on Java `char`
(UTF-16 code units); every codepoint in the Bengali block is BMP, so codepoints and UTF-16
units coincide here — but our C implementation must count codepoints explicitly, never bytes.
