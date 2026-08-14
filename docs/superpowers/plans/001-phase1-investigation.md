# pg_bangla_fts Phase 1 — Investigation Block Implementation Plan

> **Status: executed 2026-08-15. Retained as a record; do not follow it as written.**
>
> Tasks 1–3 completed. **Task 4 was dropped**, not skipped: the parser matrix (Task 2) answered
> its questions outright — the Approach A premise, `ts_headline`, and query symmetry — and the
> only remaining item, custom-parser viability, moved to Phase 1b's own gate when Phase 1b was
> demoted off the critical path.
>
> The plan also assumed an architecture that the measurement invalidated. It targets PG 14–18
> and pre-parser normalization; the extension now targets **PG 16+** with a **dictionary-only**
> design. Current truth lives in
> [`../specs/001-pg-bangla-fts-phase1-design.md`](../specs/001-pg-bangla-fts-phase1-design.md)
> and the three findings documents.
>
> Kept because it shows *why* the investigation ran before any code was written, which is the
> decision that saved the design.

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build the measurement and oracle infrastructure that answers Phase 1's four open questions, so the implementation block (tasks 5–10) can be planned against facts instead of predictions.

**Architecture:** Everything runs in Docker containers — no host PostgreSQL, no host JDK, no `sudo`. Arch ships only PG 18, but official `postgres:{14..18}` images exist in both Debian (glibc) and Alpine (musl) variants, which gives us the PG-major × libc × locale matrix the spec requires. Two harnesses are produced: a parser probe that captures `ts_parse` behaviour inside real databases, and a Lucene analyzer harness that becomes the differential oracle. Both are committed and become CI jobs.

**Tech Stack:** Docker, PostgreSQL 14–18 (official images), bash, psql, Java 21 + Apache Lucene (containerised), Python 3.14 (later, for `genrules.py`).

**Spec:** `docs/superpowers/specs/001-pg-bangla-fts-phase1-design.md`
**Roadmap:** `docs/superpowers/specs/002-pg-bangla-fts-roadmap.md`

## Global Constraints

- **PostgreSQL support range:** 14, 15, 16, 17, 18 (all currently-supported majors).
- **libc dimension is mandatory**, not optional: glibc (Debian variants) and musl (Alpine variants). Identical UTF-8 documents may classify differently across them.
- **No host installs, no `sudo`.** `sudo -n` fails on this machine; everything runs in containers.
- **Database encoding is UTF-8 only.** Non-UTF-8 databases are out of scope and rejected at install time in the final extension.
- **A standalone `isw*` probe is supporting evidence only.** PostgreSQL classification follows the *database's* `LC_CTYPE`, so every classification claim must be established with `ts_parse` inside a real database.
- **Golden files record environment, not just output:** PG patch version, libc implementation and version, `LC_CTYPE`, `LC_COLLATE`, server encoding, token type, token text, byte length, ordinal.
- **License hygiene:** anything vendored keeps its original headers verbatim; `NOTICE` is updated in the same commit that vendors a file.
- **Commit style:** Conventional Commits (`feat:`, `test:`, `docs:`, `chore:`).

## File Structure

| Path | Responsibility |
|---|---|
| `test/matrix/probe.sql` | The parser probe. Pure SQL, no shell assumptions. Emits `META\|…` and `TOK\|…` lines. |
| `test/matrix/run-matrix.sh` | Spins up each image, detects libc, runs `probe.sql`, writes one golden file per environment. |
| `test/matrix/golden/` | Frozen per-environment output. One file per `pg<major>-<libc>-<lcctype>`. |
| `test/matrix/README.md` | How to run it, how to read the output, how to add an environment. |
| `test/lucene/Analyze.java` | Runs `BengaliAnalyzer` (and its component filters individually) over probe inputs, dumps tokens + positions. |
| `test/lucene/run-lucene.sh` | Containerised build+run. No host JDK. |
| `test/lucene/golden/` | Frozen analyzer output — the differential oracle. |
| `vendor/lucene/` | Verbatim Lucene sources with Apache-2.0 headers intact. |
| `NOTICE` | Attribution for all vendored material. |
| `docs/findings/` | One markdown file per resolved open question. |

---

### Task 1: Parser probe harness

**Files:**
- Create: `test/matrix/probe.sql`
- Create: `test/matrix/run-matrix.sh`
- Create: `test/matrix/README.md`
- Create: `.gitignore`

**Interfaces:**
- Consumes: nothing.
- Produces: `test/matrix/run-matrix.sh [image...]` writing `test/matrix/golden/pg<major>-<libc>-<lcctype>.txt`. Output line grammar: `META|<key>|<value>` and `TOK|<case_id>|<ordinal>|<token_type_alias>|<token_text>|<octet_length>`.

- [ ] **Step 1: Write the probe SQL**

Create `test/matrix/probe.sql`. Codepoints use `U&'…'` escapes rather than literal characters, so the file cannot be corrupted by editor or terminal encoding issues.

```sql
-- pg_bangla_fts parser probe.
-- Establishes what PostgreSQL's default parser ACTUALLY does with Bangla,
-- inside a real database, under this environment's LC_CTYPE.
-- Emits machine-diffable lines only.

\pset format unaligned
\pset fieldsep '|'
\pset tuples_only on
\pset footer off

SELECT 'META|server_version|'  || current_setting('server_version');
SELECT 'META|lc_ctype|'        || current_setting('lc_ctype');
SELECT 'META|lc_collate|'      || current_setting('lc_collate');
SELECT 'META|server_encoding|' || current_setting('server_encoding');

WITH cases(id, txt) AS (VALUES
  -- ZWJ inside a word: র‍্যাব (RAB). Predicted to split.
  ('zwj_rya',       U&'\09B0\200D\09CD\09AF\09BE\09AC'),
  -- ZWNJ between two letters: ক ZWNJ খ. Predicted to split.
  ('zwnj_pair',     U&'\0995\200C\0996'),
  -- বড় written DECOMPOSED (ব + ড + nukta). Predicted to split at the nukta.
  ('nukta_decomp',  U&'\09AC\09A1\09BC'),
  -- বড় written PRECOMPOSED (ব + ড়). Predicted to stay one token.
  ('nukta_precomp', U&'\09AC\09DC'),
  -- Bangla digits ১২৩. Predicted to become a word token, not a number.
  ('bn_digits',     U&'\09E7\09E8\09E9'),
  -- ২০২৪সাল - Bangla digits fused to a Bangla word.
  ('bn_digit_word', U&'\09E8\09E6\09E8\09EA\09B8\09BE\09B2'),
  -- ১২.৫ - does the decimal point behave numerically?
  ('bn_decimal',    U&'\09E7\09E8.\09EB'),
  -- আমি।তুমি - danda as a separator.
  ('danda',         U&'\0986\09AE\09BF\0964\09A4\09C1\09AE\09BF'),
  -- চাঁদ - chandrabindu, predicted word-internal.
  ('chandrabindu',  U&'\099A\09BE\0981\09A6'),
  -- PGবাংলা - Latin and Bangla fused in one token.
  ('mixed_latin_bn',U&'\0050\0047\09AC\09BE\0982\09B2\09BE'),
  -- café - Latin with a non-ASCII letter. Should be `word`, not `asciiword`.
  ('latin_accent',  U&'\0063\0061\0066\00E9'),
  -- আমার - plain Bangla control case.
  ('plain_bangla',  U&'\0986\09AE\09BE\09B0'),
  -- Two plain Bangla words separated by a space - position sanity check.
  ('two_words',     U&'\0986\09AE\09BE\09B0 \09AC\09BE\0982\09B2\09BE')
)
SELECT 'TOK|' || c.id
     || '|' || t.ord
     || '|' || tt.alias
     || '|' || t.token
     || '|' || octet_length(t.token)
FROM cases c
CROSS JOIN LATERAL ts_parse('default', c.txt) WITH ORDINALITY AS t(tokid, token, ord)
JOIN ts_token_type('default') tt ON tt.tokid = t.tokid
ORDER BY c.id, t.ord;
```

- [ ] **Step 2: Write the runner**

Create `test/matrix/run-matrix.sh`:

```bash
#!/usr/bin/env bash
# Runs probe.sql inside each PostgreSQL image and freezes one golden file per environment.
# Usage: ./run-matrix.sh [image ...]      (default: PG 14-18, Debian + Alpine)
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="$HERE/golden"
mkdir -p "$OUT"

IMAGES=("$@")
if [ ${#IMAGES[@]} -eq 0 ]; then
  IMAGES=(postgres:14 postgres:14-alpine postgres:15 postgres:15-alpine \
          postgres:16 postgres:16-alpine postgres:17 postgres:17-alpine \
          postgres:18 postgres:18-alpine)
fi

probe_one() {
  local img="$1" cname="bnfts-probe-$$-${img//[:.\/]/-}"
  echo "==> $img"

  docker run --rm -d --name "$cname" -e POSTGRES_PASSWORD=probe "$img" >/dev/null

  # Wait for readiness. Bounded so a broken image fails fast instead of hanging CI.
  local tries=0
  until docker exec "$cname" pg_isready -q -U postgres 2>/dev/null; do
    tries=$((tries+1))
    if [ $tries -gt 60 ]; then
      echo "    !! never became ready" >&2
      docker logs "$cname" 2>&1 | tail -20 >&2
      docker rm -f "$cname" >/dev/null 2>&1 || true
      return 1
    fi
    sleep 1
  done

  # libc identity. musl's ldd writes its banner to stderr; glibc to stdout.
  local libc_raw libc
  libc_raw="$(docker exec "$cname" sh -c 'ldd --version 2>&1 | head -1' || echo unknown)"
  case "$libc_raw" in
    *musl*) libc="musl" ;;
    *GLIBC*|*GNU\ libc*|*glibc*) libc="glibc" ;;
    *) libc="unknown" ;;
  esac

  local body
  body="$(docker exec -i "$cname" psql -U postgres -X -q -v ON_ERROR_STOP=1 -f - < "$HERE/probe.sql")"

  docker rm -f "$cname" >/dev/null 2>&1 || true

  local major lcctype fname
  major="$(printf '%s\n' "$body"  | sed -n 's/^META|server_version|\([0-9]*\).*/\1/p' | head -1)"
  lcctype="$(printf '%s\n' "$body" | sed -n 's/^META|lc_ctype|\(.*\)/\1/p' | head -1)"
  fname="$OUT/pg${major}-${libc}-${lcctype//[^A-Za-z0-9]/_}.txt"

  {
    echo "META|image|$img"
    echo "META|libc|$libc"
    echo "META|libc_version|$libc_raw"
    printf '%s\n' "$body"
  } > "$fname"

  echo "    wrote $(basename "$fname")  ($(grep -c '^TOK|' "$fname") tokens)"
}

rc=0
for img in "${IMAGES[@]}"; do probe_one "$img" || rc=1; done
exit $rc
```

- [ ] **Step 3: Make it executable and add `.gitignore`**

```bash
chmod +x test/matrix/run-matrix.sh
cat > .gitignore <<'EOF'
*.o
*.so
*.bc
/build/
/results/
EOF
```

- [ ] **Step 4: Run it against one image to verify the harness works**

Run: `./test/matrix/run-matrix.sh postgres:18-alpine`

Expected: prints `==> postgres:18-alpine` then `wrote pg18-musl-<lcctype>.txt (N tokens)` with N well above zero. If `ts_parse` output is empty, the harness is broken — fix before proceeding, because every later task trusts these files.

- [ ] **Step 5: Inspect the result and confirm it answers the probe questions**

Run: `grep -E '^TOK\|(nukta_decomp|nukta_precomp|bn_digits|zwj_rya)\|' test/matrix/golden/*.txt`

Read it against the spec §4.1 predictions:
- `nukta_decomp` producing **more than one** token confirms the nukta splits words.
- `nukta_precomp` producing **exactly one** token confirms composition fixes it.
- `bn_digits` with alias `word` confirms Bangla digits reach the stemmer as letters.
- `zwj_rya` producing more than one token confirms ZWJ splits.

Any prediction that fails here changes the spec, not the harness. Record what actually happened.

- [ ] **Step 6: Write the README**

Create `test/matrix/README.md` documenting: what the probe establishes, the output line grammar, how to add an environment, and the rule that golden files are evidence — regenerate them deliberately, never casually.

- [ ] **Step 7: Commit**

```bash
git add test/matrix .gitignore
git commit -m "test: add containerised PostgreSQL parser probe harness

Establishes what the default parser actually does with Bangla inside a
real database, rather than inferring it from glibc isw* classification.
Runs across PG 14-18 on both glibc and musl with no host install."
```

---

### Task 2: Run the full matrix and freeze the findings

**Files:**
- Create: `test/matrix/golden/*.txt` (10 environments)
- Create: `docs/findings/001-parser-matrix.md`
- Modify: `docs/superpowers/specs/001-pg-bangla-fts-phase1-design.md` (§4.1 and open question 4)

**Interfaces:**
- Consumes: `run-matrix.sh` from Task 1.
- Produces: frozen goldens, plus a findings document that either confirms spec §4.1 or supersedes it.

- [ ] **Step 1: Run the full matrix**

Run: `./test/matrix/run-matrix.sh`

Expected: 10 golden files. This pulls several GB of images on first run; that is expected and one-time.

- [ ] **Step 2: Diff environments against each other**

```bash
cd test/matrix/golden
for f in *.txt; do grep '^TOK|' "$f" > "/tmp/$f.tok"; done
for f in *.txt; do echo "=== $f"; diff -q /tmp/pg18-glibc-*.txt.tok "/tmp/$f.tok" || true; done
```

Expected: this is the whole point of the task. **Any** difference between environments is a portability finding that constrains the supported matrix.

- [ ] **Step 3: Write the findings document**

Create `docs/findings/001-parser-matrix.md` recording, for each of the four spec §4.1 predictions: what was predicted, what was measured, and whether it held across all 10 environments. State explicitly which environments disagree, if any.

- [ ] **Step 4: Update the spec**

Amend spec §4.1 to cite measured in-database results rather than the standalone glibc probe, and close **open question 4** (supported libc/locale matrix) with the measured answer.

- [ ] **Step 5: Commit**

```bash
git add test/matrix/golden docs/findings docs/superpowers/specs
git commit -m "test: freeze parser behaviour goldens across PG 14-18 x glibc/musl

Closes Phase 1 open question 4 (supported libc/locale matrix) with
measured in-database results."
```

---

### Task 3: Pin Lucene semantics and build the differential oracle

**Files:**
- Create: `test/lucene/Analyze.java`
- Create: `test/lucene/run-lucene.sh`
- Create: `test/lucene/golden/bengali-analyzer.txt`
- Create: `vendor/lucene/` (verbatim sources)
- Create: `NOTICE`
- Create: `docs/findings/002-lucene-stage-order.md`
- Modify: spec §6.6 and open question 1

**Interfaces:**
- Consumes: nothing from earlier tasks.
- Produces: `test/lucene/run-lucene.sh` writing `golden/bengali-analyzer.txt` with line grammar `LUC|<stage>|<case_id>|<ordinal>|<term>|<startOffset>|<endOffset>|<positionIncrement>`.

**Why offsets and position increments are captured:** the spec's differential test asserts more than lexeme bytes. Lucene and PostgreSQL can disagree on positional gaps around removed stopwords even when surviving terms are byte-identical, so position data is part of the oracle, not a nicety.

This position data is also the raw input to spec **open question 5** (the formal token/position contract). That question is closed in the implementation plan, not here — but it cannot be answered without the `positionIncrement` values this task captures, which is why they are collected now rather than later.

- [ ] **Step 1: Write the analyzer harness**

Create `test/lucene/Analyze.java`. It must dump each pipeline stage *separately*, not only the assembled `BengaliAnalyzer` — that is what reveals the stage order.

```java
import org.apache.lucene.analysis.*;
import org.apache.lucene.analysis.bn.*;
import org.apache.lucene.analysis.in.IndicNormalizationFilter;
import org.apache.lucene.analysis.core.*;
import org.apache.lucene.analysis.standard.StandardTokenizer;
import org.apache.lucene.analysis.tokenattributes.*;
import java.io.StringReader;

public class Analyze {
  static final String[][] CASES = {
    {"zwj_rya",       "র‍্যাব"},
    {"zwnj_pair",     "ক‌খ"},
    {"nukta_decomp",  "বড়"},
    {"nukta_precomp", "বড়"},
    {"bn_digits",     "১২৩"},
    {"chandrabindu",  "চাঁদ"},
    {"plain_bangla",  "আমার"},
    {"two_words",     "আমার বাংলা"},
  };

  static void dump(String stage, String id, TokenStream ts) throws Exception {
    CharTermAttribute term = ts.addAttribute(CharTermAttribute.class);
    OffsetAttribute off = ts.addAttribute(OffsetAttribute.class);
    PositionIncrementAttribute pos = ts.addAttribute(PositionIncrementAttribute.class);
    ts.reset();
    int ord = 0;
    while (ts.incrementToken()) {
      System.out.printf("LUC|%s|%s|%d|%s|%d|%d|%d%n",
        stage, id, ord++, term.toString(),
        off.startOffset(), off.endOffset(), pos.getPositionIncrement());
    }
    ts.end();
    ts.close();
  }

  public static void main(String[] args) throws Exception {
    System.out.println("META|lucene_version|" + org.apache.lucene.util.Version.LATEST);
    for (String[] c : CASES) {
      String id = c[0], txt = c[1];

      // Each stage in isolation, so the assembled order can be verified rather than assumed.
      Tokenizer t1 = new StandardTokenizer(); t1.setReader(new StringReader(txt));
      dump("tokenizer", id, t1);

      Tokenizer t2 = new StandardTokenizer(); t2.setReader(new StringReader(txt));
      dump("indicnorm", id, new IndicNormalizationFilter(new LowerCaseFilter(t2)));

      Tokenizer t3 = new StandardTokenizer(); t3.setReader(new StringReader(txt));
      dump("bnnorm", id, new BengaliNormalizationFilter(
          new IndicNormalizationFilter(new LowerCaseFilter(t3))));

      Tokenizer t4 = new StandardTokenizer(); t4.setReader(new StringReader(txt));
      dump("bnstem", id, new BengaliStemFilter(new BengaliNormalizationFilter(
          new IndicNormalizationFilter(new LowerCaseFilter(t4)))));

      // The assembled analyzer - the thing we must actually match.
      try (Analyzer a = new BengaliAnalyzer()) {
        dump("analyzer", id, a.tokenStream("f", txt));
      }
    }
  }
}
```

- [ ] **Step 2: Write the containerised runner**

Create `test/lucene/run-lucene.sh`. `LUCENE_VERSION` is pinned explicitly — an unpinned oracle is not an oracle.

```bash
#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LUCENE_VERSION="${LUCENE_VERSION:-9.11.1}"
mkdir -p "$HERE/golden" "$HERE/.m2"

docker run --rm \
  -v "$HERE:/w" -v "$HERE/.m2:/root/.m2" -w /w \
  -e LUCENE_VERSION="$LUCENE_VERSION" \
  maven:3-eclipse-temurin-21 bash -euo pipefail -c '
    mkdir -p /tmp/p/src/main/java && cp Analyze.java /tmp/p/src/main/java/
    cat > /tmp/p/pom.xml <<POM
<project xmlns="http://maven.apache.org/POM/4.0.0">
  <modelVersion>4.0.0</modelVersion>
  <groupId>bnfts</groupId><artifactId>analyze</artifactId><version>1</version>
  <properties>
    <maven.compiler.source>21</maven.compiler.source>
    <maven.compiler.target>21</maven.compiler.target>
    <project.build.sourceEncoding>UTF-8</project.build.sourceEncoding>
  </properties>
  <dependencies>
    <dependency>
      <groupId>org.apache.lucene</groupId>
      <artifactId>lucene-analysis-common</artifactId>
      <version>${LUCENE_VERSION}</version>
    </dependency>
  </dependencies>
</project>
POM
    cd /tmp/p
    mvn -q -B compile
    mvn -q -B exec:java -Dexec.mainClass=Analyze -Dexec.cleanupDaemonThreads=false \
      > /w/golden/bengali-analyzer.txt
  '

echo "wrote golden/bengali-analyzer.txt ($(grep -c "^LUC|" "$HERE/golden/bengali-analyzer.txt") rows)"
echo "pinned lucene: $LUCENE_VERSION"
```

- [ ] **Step 3: Run it**

Run: `chmod +x test/lucene/run-lucene.sh && ./test/lucene/run-lucene.sh`

Expected: `golden/bengali-analyzer.txt` with rows for all five stages across all eight cases. If Maven cannot resolve `lucene-analysis-common`, the artifact was renamed in that Lucene line — check the coordinates before changing anything else.

- [ ] **Step 4: Determine the stage order from the output**

Run: `grep -E '^LUC\|(bnstem|analyzer)\|plain_bangla\|' test/lucene/golden/bengali-analyzer.txt`

Compare the `analyzer` rows against the isolated `bnstem` rows across all cases. Then confirm against a stopword: pick any term from Lucene's `stopwords.txt`, add it as a case, and observe whether it survives stemming and is then removed, or is removed before stemming. **This closes spec open question 1.**

- [ ] **Step 5: Vendor the Lucene sources and write NOTICE**

Fetch verbatim, headers untouched, at the pinned version:

```bash
mkdir -p vendor/lucene
B="https://raw.githubusercontent.com/apache/lucene/releases/lucene/9.11.1/lucene/analysis/common/src"
curl -fsSL "$B/java/org/apache/lucene/analysis/bn/BengaliNormalizer.java" -o vendor/lucene/BengaliNormalizer.java
curl -fsSL "$B/java/org/apache/lucene/analysis/bn/BengaliStemmer.java"    -o vendor/lucene/BengaliStemmer.java
curl -fsSL "$B/java/org/apache/lucene/analysis/in/IndicNormalizer.java"   -o vendor/lucene/IndicNormalizer.java
curl -fsSL "$B/resources/org/apache/lucene/analysis/bn/stopwords.txt"     -o vendor/lucene/stopwords.txt
head -20 vendor/lucene/BengaliStemmer.java   # verify the Apache-2.0 header survived
head -3  vendor/lucene/stopwords.txt         # verify Savoy's BSD provenance line survived
```

Create `NOTICE`:

```
pg_bangla_fts
Copyright 2026 the pg_bangla_fts authors

This product includes software developed by
The Apache Software Foundation (https://www.apache.org/).

Files in vendor/lucene/ derived from Apache Lucene are licensed under the
Apache License, Version 2.0. See vendor/lucene/ for the original headers.

vendor/lucene/stopwords.txt was created by Jacques Savoy
(http://members.unine.ch/jacques.savoy/clef/index.html) and is distributed
under the BSD license. Its provenance header is preserved verbatim.
```

- [ ] **Step 6: Write the findings document and update the spec**

Create `docs/findings/002-lucene-stage-order.md` stating the pinned version, the measured stage order, and the evidence. Amend spec §6.6 to replace the "Open" note with the measured answer, and close open question 1.

- [ ] **Step 7: Commit**

```bash
git add test/lucene vendor NOTICE docs/findings docs/superpowers/specs
git commit -m "test: pin Lucene semantics and build the differential oracle

Dumps every pipeline stage separately with offsets and position
increments, so stage order is measured rather than assumed and the
oracle covers positions, not just terms.

Closes Phase 1 open question 1 (Lucene stopword/stem stage order).
Vendors Lucene sources under Apache-2.0 with NOTICE."
```

---

### Task 4: Feasibility spike

**Files:**
- Create: `spike/` (throwaway — labelled as such)
- ~~Create: `docs/findings/004-approach-a-spike.md`~~ — **never written; task dropped, see banner at top**
- Modify: spec open questions 2 and 3

**Interfaces:**
- Consumes: matrix goldens (Task 2) for the environment to test in.
- Produces: a go/no-go recommendation on Approach A's query path and on Phase 1b's parser, with evidence.

**This task is a spike, not production code.** Everything under `spike/` is throwaway and must be labelled so in the findings document. Its output is an answer.

- [ ] **Step 1: Prove the normalize-before-parse premise end to end**

Start a PG 18 container and run this. No extension exists yet, so `translate()` fakes the normalizer well enough for a spike — it is throwaway by design.

```bash
docker run --rm -d --name bnfts-spike -e POSTGRES_PASSWORD=x postgres:18
# wait for pg_isready, then:
docker exec -i bnfts-spike psql -U postgres -X -v ON_ERROR_STOP=1 <<'SQL'
-- Fake normalizer: compose the three nukta pairs, strip ZWJ/ZWNJ.
CREATE FUNCTION spike_norm(t text) RETURNS text LANGUAGE sql IMMUTABLE AS $$
  SELECT translate(
           replace(replace($1, U&'\200D', ''), U&'\200C', ''),
           U&'\09A1\09BC' || U&'\09A2\09BC' || U&'\09AF\09BC',
           U&'\09DC'      || U&'\09DD'      || U&'\09DF'
         );
$$;

\echo '--- raw decomposed vs precomposed (expect DIFFERENT, decomposed split) ---'
SELECT 'raw_decomp'  AS k, to_tsvector('simple', U&'\09AC\09A1\09BC')
UNION ALL
SELECT 'raw_precomp',      to_tsvector('simple', U&'\09AC\09DC');

\echo '--- normalized decomposed vs precomposed (expect IDENTICAL) ---'
SELECT to_tsvector('simple', spike_norm(U&'\09AC\09A1\09BC'))
     = to_tsvector('simple', spike_norm(U&'\09AC\09DC')) AS premise_holds;

\echo '--- ZWJ rejoin (expect 1 token after normalization) ---'
SELECT numnode(to_tsquery('simple', 'x')) IS NOT NULL AS _ignore,
       length(to_tsvector('simple', U&'\09B0\200D\09CD\09AF\09BE\09AC')::text) AS raw_len,
       to_tsvector('simple', spike_norm(U&'\09B0\200D\09CD\09AF\09BE\09AC')) AS normalized;
SQL
```

Expected: `premise_holds` is **`t`**. That single boolean is the entire premise of Approach A. If it is `f`, stop and report — the architecture is wrong and this goes back to brainstorming rather than forward to implementation.

Note `translate()` operates on characters, so the multi-character source/target strings above map codepoint-by-codepoint; verify the mapping actually produced precomposed forms rather than assuming it. If `translate` proves unsuitable for the two-codepoint→one-codepoint composition, use nested `replace()` calls instead — the spike only needs the transformation to be correct, not fast.

- [ ] **Step 2: Resolve open question 2 — where query normalization happens**

Test both candidate designs against a query containing tsquery operators, e.g. `বড় & !পড়া` and a phrase `'আমার সোনার'`:
- **(a) normalize raw text, then parse as tsquery** — check whether `&`, `!`, quotes and `:*` survive normalization intact.
- **(b) parse to tsquery first, then normalize each lexeme** — check whether the tree can be traversed and rewritten in SQL, and whether the result still matches documents indexed via the document path.

Record which one preserves both operator semantics and index/query symmetry. **This closes open question 2.**

- [ ] **Step 3: Resolve open question 3 — lexeme length policy**

Find the actual limit empirically: build a token of increasing length until `to_tsvector` errors, and record the exact byte boundary and the error. Then decide and document: reject, omit, or truncate. Silent truncation is not an acceptable answer.

- [ ] **Step 4: Assess the Phase 1b parser gate**

Establish whether a custom parser can call the built-in parser's support functions:

```sql
SELECT p.prsname, p.prsstart, p.prstoken, p.prsend, p.prsheadline, p.prslextype
FROM pg_ts_parser p WHERE p.prsname = 'default';
```

Confirm these resolve to real `pg_proc` entries. Then record honestly what remains unproven without writing C — token pointer lifetime, buffer contiguity, headline delegation — since those are the parts that decide the gate and cannot be settled from SQL.

- [ ] **Step 5: Write the findings document**

*(Not written — task dropped.)* Would have created `docs/findings/004-approach-a-spike.md` with: the Approach A verdict, answers to open questions 2 and 3, the parser-gate assessment against the spec's six acceptance criteria (marking each proven / unproven / refuted), and an explicit statement that `spike/` is throwaway.

- [ ] **Step 6: Update the spec and commit**

```bash
git add spike docs/findings docs/superpowers/specs
git commit -m "spike: validate Approach A and close open questions 2 and 3

Proves the normalize-before-parse premise end to end, settles where
query normalization happens, and fixes the lexeme length policy.
Assesses the Phase 1b parser gate against its acceptance criteria.

spike/ is throwaway and labelled as such."
```

---

## After this plan

All four Phase 1 open questions are closed and every §4.1 prediction is either confirmed in-database or superseded. Tasks 5–10 (rules schema, `genrules.py`, core C + `bn_cli`, core tests, PG layer + `pg_regress`, packaging) get their own plan, written against measured facts.

If Task 4 refutes the Approach A premise, that plan does not get written — the architecture goes back to brainstorming instead, which is exactly what the spike is for.
