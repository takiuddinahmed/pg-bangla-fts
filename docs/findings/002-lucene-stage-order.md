# Finding: Lucene BengaliAnalyzer stage order and behaviour

**Date:** 2026-08-15
**Method:** `test/lucene/run-lucene.sh` — every pipeline stage dumped separately with offsets and
position increments, then compared against the assembled `BengaliAnalyzer`.
**Pinned:** Lucene **9.11.1**, Java 21.0.11, jars verified against `test/lucene/jars/SHA256SUMS`
**Evidence:** `test/lucene/golden/bengali-analyzer.txt`
**Closes:** Phase 1 spec open question 1 (stage order)

---

## 1. Stage order: stopwords are removed BEFORE stemming

The spec recorded this as open, and guessed wrong — it said Lucene "appears to apply stopwords
*after* stemming, the reverse of the Postgres `snowball` convention."

The discriminator: `থেকে` is a Lucene stopword **and** ends in `কে`, a 2-character stemmer
suffix. So the two candidate orders predict different observable output.

```
stopword_thekhe   5_bnstem    থে          <- stemming alone produces থে
                  6_analyzer  <EMPTY>     <- but the analyzer emits nothing
```

`থে` is not in the stopword list. Had stemming run first, `থে` would have escaped the stopword
check and survived. It did not survive, so the stopword filter saw the *unstemmed* form.

Confirmed independently by `আমাদের` (stems to `আমা`, also not a stopword, also `<EMPTY>`).

**Order:** tokenize → lowercase → indic-normalize → bengali-normalize → **stopwords** → stem.

**Consequence:** this is the same order the spec already specified for §6.6 on Postgres
convention grounds. No conflict between matching Lucene and being idiomatic — the differential
oracle and the natural Postgres design want the same thing.

## 2. Position gaps around removed stopwords are preserved

```
gap_probe  "আমার এই বাংলা"
  6_analyzer  আমার   off=0-4   posIncr=1
  6_analyzer  বাং    off=8-13  posIncr=2      <- gap left by the removed stopword এই
```

Lucene does **not** close the gap. PostgreSQL behaves the same way — a stopword consumes its
position — but that agreement must be **asserted by a test**, not assumed. Two implementations
can produce byte-identical terms and still disagree on phrase-query behaviour, which is
precisely why the oracle captures position increments and not just terms.

## 3. Lucene's normalizer defaults to aggressive folding

```
nonstop_stemmed  4_bnnorm  বাংলাদেশের -> বাংলাদেসের      (শ -> স)
```

Confirms that stock `BengaliNormalizer` behaviour equals the spec's **aggressive** tier. Our
`lucene-compat` profile must therefore select aggressive folding, and `conservative` — the
production default — is by construction *not* byte-comparable to Lucene. The differential
oracle is only valid in `lucene-compat`.

## 4. Lucene's stemmer destroys short words — the guard is justified

```
gap_probe  5_bnstem  বাংলা -> বাং
```

**Lucene's stemmer strips `লা` from বাংলা, destroying the word "Bangla" itself.** বাংলা is not
বাং + a `লা` inflection; this is simple over-stripping on a short word.

This is the concrete justification for the **minimum-stem-length guard** the spec adds and
Lucene lacks. It is also a clean demonstration of the limit of differential testing: a test that
asserts "identical to Lucene" would happily certify this result forever. Only the
native-speaker-reviewed gold set can catch it.

Design confirmation, unchanged: the guard defaults **on** in `conservative` (so বাংলা survives)
and **off** in `lucene-compat` (so the differential diff stays clean).

## 5. Correction to a previously recorded fact

The spec recorded the stopword list as **147 entries**, taken from a web summary. The actual
vendored file contains **118**. Corrected. The provenance header is intact:

```
# See http://members.unine.ch/jacques.savoy/clef/index.html.
# This file was created by Jacques Savoy and is distributed under the BSD license
```

## 6. Harness notes

Maven is deliberately not used. Containers here resolve `repo1.maven.org` to IPv6 only and the
default bridge has no IPv6 route, so in-container dependency resolution fails with "Network is
unreachable". Jars are fetched on the host and verified against a committed checksum instead —
which is better practice anyway: **an oracle whose inputs can change underneath it cannot
distinguish "our port drifted" from "upstream changed"**, and that is the only question this
harness exists to answer.

An empty token stream is emitted explicitly as `<EMPTY>` rather than as no rows, so that a
legitimately-empty result (the correct answer for a stopword) is distinguishable from a harness
failure.

## 7. Reproducing

```bash
./test/lucene/run-lucene.sh
```
