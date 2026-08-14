# Finding: Lucene's Khio rule tests the wrong codepoint

**Date:** 2026-08-15
**Method:** read `vendor/lucene/BengaliNormalizer.java`, then confirmed empirically
against Lucene 9.11.1 via `test/lucene/run-lucene.sh`.
**Evidence:** `test/lucene/golden/bengali-analyzer.txt`, cases `khio_real`, `khio_literal`,
`khio_word`

---

## The defect

`BengaliNormalizer.java:56-68`:

```java
// Khio (Ka + Hoshonto + Murdorno Sh)
case 'ক':
  if (i + 2 < len && s[i + 1] == '্' && s[i + 2] == 'ি') {
```

The comment says **Murdorno Sh** — ষ, `U+09B7`. The code tests `U+09B**F**`, the i-kar vowel
sign. One hex digit apart.

## Confirmed empirically

| input | codepoints | Lucene 9.11.1 output |
|---|---|---|
| ক্ষ (the real conjunct) | 0995 09CD 09B7 | **ক্স** — rule did not fire; ষ→স ran instead |
| ক্ি (what the code tests) | 0995 09CD 09BF | **খ** — rule fired on a meaningless sequence |
| ক্ষমা (*forgiveness*) | 0995 09CD 09B7 09AE 09BE | **ক্সম** |

So the rule never fires on the conjunct it was written for, and does fire on a sequence that
does not occur in well-formed Bangla.

## Why it matters, and why it is not catastrophic

ক্ষ is extremely common — ক্ষমা, ক্ষতি, লক্ষ, রক্ষা, শিক্ষা. Every one of them normalizes to
ক্স instead of খ.

But the treatment is **self-consistent**: documents and queries pass through the same code, so
search still matches. The cost is recall against the algorithm's intent — ক্ষ never unifies with
খ, so a user typing খমা will not find ক্ষমা.

## Handling

`bn_profile.fix_khio` selects the behaviour:

| Profile | `fix_khio` | Khio trigger |
|---|---|---|
| `conservative` | true | `U+09B7` (ষ) — as intended |
| `aggressive` | true | `U+09B7` |
| `lucene-compat` | **false** | `U+09BF` — reproduces the bug |

`lucene-compat` must keep the bug. Its only purpose is to isolate *port fidelity*, and a
profile that silently improves on Lucene cannot do that.

Note that with `fix_khio` on, the Khio rule is only reachable in the **aggressive** tier,
because all four context-sensitive rules are classed aggressive (see `src/core/bn_fold.c`).
Whether Khio in particular belongs in the conservative tier is a linguistic question: it folds
ক্ষ→খ, which is a phonetic merge rather than a spelling-variant unification, so the cautious
default is aggressive.

## Open for native-speaker ruling

1. Is ক্ষ→খ desirable at all for search, or does it merge words that should stay distinct?
2. If desirable, does it belong in the conservative tier?

Until answered, `conservative` does not apply it, and ক্ষমা stems to ক্ষম rather than খম.
