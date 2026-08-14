# Finding: folding is not idempotent, and that is faithful

**Date:** 2026-08-15
**Method:** property-based testing (`test/property/bn_proptest.c`), then confirmed against
`vendor/lucene/BengaliNormalizer.java`.

---

## What the property tests found

A property asserting `fold(fold(x)) == fold(x)` fails. Minimal case:

```
ঃঁ  (U+0983 U+0981)   pass 1 -> U+0981     pass 2 -> (empty)
```

Visarga's mid-word branch does `s[i] = s[i+1]`, writing a **new** codepoint at index `i`. The
loop then advances past `i`, so a rule owed to that new codepoint — here, the chandrabindu
deletion — never fires on this pass.

## It is Lucene's behaviour, not a port defect

`BengaliNormalizer.java:113-123` ends the visarga case with `break`, and the enclosing `for`
does `i++`. Index `i` is not revisited. Structurally identical to ours.

Asserting idempotence would therefore be asserting a **divergence from the oracle**. The
property was wrong; the code was right.

## What is asserted instead

**Convergence.** Repeated folding must reach a fixed point and must never grow. Oscillation or
unbounded shrinking would be genuine bugs, and the property catches both, without demanding a
behaviour Lucene does not have.

## Why it does not break search

Documents and queries are folded exactly once each, by the same code, so they stay symmetric.
Stopwords and protected words are folded once at init and compared against once-folded tokens.
Nothing in the pipeline folds twice.

The one exposure is the SQL surface: `bangla_normalize(bangla_normalize(x))` will not equal
`bangla_normalize(x)`. That must be documented rather than papered over.

## Open for native-speaker ruling

Should the production profiles fold to a **fixed point** instead of once, so ঃঁ fully reduces?
It would make the SQL function idempotent and arguably more correct, but it changes indexed
output and diverges from Lucene, so it needs a linguistic decision — not an engineering one.
`lucene-compat` must keep single-pass regardless.

## A separate, real bug this uncovered

The same run found genuine non-idempotence in `bn_normalize`: composition ran **before** joiner
stripping, so `ঢ ZWNJ ়` did not compose, and only a second pass produced ঢ়. In messy
user-generated Bangla — this extension's whole target — that is a silent recall loss.

Fixed by splitting the stage: strip joiners, digits and danda first, then compose nukta. Lucene
does not have this bug only because Lucene does not handle joiners at all; the stage is ours,
so the ordering was ours to get wrong.
