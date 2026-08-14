/* pg_bangla_fts -- linguistic core, public API.
 *
 * PURE C. This header and every bn_*.c file below it must never include
 * postgres.h, call palloc, or ereport. The core compiles into bn_cli for
 * database-free testing and fuzzing; the Postgres adapter is the ONLY place
 * server headers appear.
 *
 * UNITS ARE CODEPOINTS. Never bytes, never grapheme clusters. Every rule in
 * rules/ is defined in codepoints, and a byte-based comparison would silently
 * mis-strip. See docs/findings/003-rule-shape.md §5.
 *
 * THE LENGTH INVARIANT that makes this API allocation-free:
 *
 *     output codepoints <= input codepoints, always.
 *
 * Every transformation either substitutes 1:1, deletes, composes 2->1, or
 * truncates. Nothing grows. Callers therefore size a CODEPOINT output buffer at
 * exactly the input length and can never be truncated.
 *
 * THE UTF-8 BYTE INVARIANT IS WEAKER, and an earlier version of this comment
 * overstated it. Two context-sensitive rules geminate by copying a neighbouring
 * codepoint, so a 3-byte Bengali codepoint can be overwritten by a 4-byte one:
 *
 *     ঃ😀  (U+0983 U+1F600, 7 bytes)  ->  😀😀  (8 bytes)
 *
 * Byte length therefore never grows for input drawn from the BMP -- which is
 * all well-formed Bangla, and all the Postgres parser will hand a dictionary --
 * but CAN grow by up to one byte per geminated codepoint for arbitrary input,
 * which bangla_normalize(text) will see. bn_lexize_utf8 sizes for the worst
 * case and reports BN_ERR_OUTPUT rather than silently mis-reporting.
 */

#ifndef BN_CORE_H
#define BN_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bn_stop_table.h"    /* BN_STOP_COUNT / BN_STOP_MAX_CP */
#include "bn_rules_version.h" /* BN_RULES_VERSION */
#include "bn_protect_table.h" /* BN_PROTECT_COUNT / BN_PROTECT_MAX_CP */

/* ---------------------------------------------------------------- profiles */

typedef enum {
    BN_PROFILE_CONSERVATIVE = 0,
    BN_PROFILE_AGGRESSIVE,
    BN_PROFILE_LUCENE_COMPAT
} bn_profile_id;

typedef struct {
    bn_profile_id id;
    const char *name;

    /* Apply the aggressive fold tier (ী->ি, ূ->ু, শ/ষ->স, ড়/ঢ়->র) in addition
     * to the conservative one. Lucene applies these unconditionally. */
    bool aggressive_fold;

    /* Minimum codepoints that must REMAIN after a suffix is stripped.
     * We use Lucene's value of 2 everywhere. A higher guard was measured to
     * wreck recall on common short words -- at 4, দেশের stops matching দেশ and
     * বইটি stops matching বই. The few casualties of a guard of 2 (বাংলা -> বাং)
     * are rescued individually by the protected-word set below, which is what
     * Lucene's own stemExclusionSet is for. */
    uint8_t min_stem_cp;

    /* Correct Lucene's Khio typo: it tests U+09BF (i-kar) where its own comment
     * says U+09B7 (ssa), so ক্ষ never normalizes to খ and ক্ি wrongly does.
     * Verified against Lucene 9.11.1; see docs/findings/004-lucene-khio-typo.md.
     * false reproduces the bug, which lucene-compat must do. */
    bool fix_khio;

    /* Behaviours Lucene DOES NOT HAVE. They must be off in lucene-compat, or
     * the differential test conflates "our port drifted" with "we deliberately
     * do more than Lucene" -- which is the one distinction it exists to make. */
    bool strip_joiners;  /* remove ZWJ/ZWNJ (Lucene keeps them) */
    bool map_danda;      /* danda -> space (Lucene has no rule) */
    bool claim_script;   /* decline non-Bangla tokens (Lucene has no concept) */
    bool use_protected;  /* honour rules/protected.txt (Lucene ships no default
                          * stemExclusionSet, so lucene-compat must not) */
} bn_profile;

const bn_profile *bn_profile_by_id(bn_profile_id id);
const bn_profile *bn_profile_by_name(const char *name); /* NULL if unknown */

/* ------------------------------------------------------------------- UTF-8 */

/* Decode UTF-8 into codepoints. Returns the number written, or (size_t)-1 on
 * malformed input. out_cap must be >= nbytes (one codepoint per byte is the
 * worst case). Never reads past in + nbytes. */
size_t bn_utf8_decode(const char *in, size_t nbytes, uint32_t *out, size_t out_cap);

/* Encode codepoints back to UTF-8. Returns bytes written, or (size_t)-1 if
 * out_cap is insufficient. Does not NUL-terminate. */
size_t bn_utf8_encode(const uint32_t *cp, size_t n, char *out, size_t out_cap);

/* ------------------------------------------------------------------- stages */

/* All stages operate IN PLACE and return the new length, which is always <=
 * the length passed in. */

/* Stage 1: compose base+nukta, strip ZWJ/ZWNJ, fold Bangla digits to ASCII,
 * map danda/double-danda to space. NOT Unicode canonicalization -- it is a
 * deliberate, allowlisted, non-NFC rewrite; see the spec §4.2. */
size_t bn_normalize(uint32_t *buf, size_t len, const bn_profile *p);

/* Stage 2: orthographic folding, tier-gated by the profile. */
size_t bn_fold(uint32_t *buf, size_t len, const bn_profile *p);

/* Stage 4: longest-match-first suffix stripping, guarded by min_stem_cp. */
size_t bn_stem(uint32_t *buf, size_t len, const bn_profile *p);

/* ---------------------------------------------------------------- stopwords */

/* Stopwords are stored raw and folded HERE, by the same code that folds
 * documents, because the folded form is profile-dependent. Pre-folding them in
 * the generator would mean a second implementation of the fold rules, which is
 * the thing most likely to drift. Statically sizable: no allocation. */
typedef struct {
    uint32_t cp[BN_STOP_COUNT][BN_STOP_MAX_CP];
    uint8_t len[BN_STOP_COUNT];
    uint16_t n;
    bn_profile_id profile;
    bool ready;
} bn_stopset;

void bn_stopset_init(bn_stopset *set, const bn_profile *p);
bool bn_stopset_contains(const bn_stopset *set, const uint32_t *cp, size_t len);

/* Words that must never be stemmed. Same mechanism as stopwords -- stored raw,
 * folded at init by the same code -- but a different outcome: a protected word
 * IS emitted as a lexeme, just unstemmed. Hand-curated, not extracted. */
typedef struct {
    uint32_t cp[BN_PROTECT_COUNT][BN_PROTECT_MAX_CP];
    uint8_t len[BN_PROTECT_COUNT];
    uint16_t n;
    bn_profile_id profile;   /* folded per-profile; mismatches are a silent bug */
    bool ready;
} bn_protectset;

void bn_protectset_init(bn_protectset *set, const bn_profile *p);
bool bn_protectset_contains(const bn_protectset *set, const uint32_t *cp, size_t len);

/* ------------------------------------------------------------------ lexize */

typedef enum {
    BN_LEXEME = 0,  /* out/out_len hold the lexeme */
    BN_STOPWORD,    /* recognized, yields no lexeme */
    BN_NOT_CLAIMED, /* not Bangla; the next dictionary in the chain should try */

    /* Operational failures. Kept DISTINCT from BN_NOT_CLAIMED: the latter is a
     * linguistic verdict that legitimately hands the token onward, whereas
     * these mean we could not process it at all. Conflating them would let an
     * over-long or malformed token silently vanish from an index while looking
     * like a normal fall-through. The adapter decides policy per code. */
    BN_ERR_BAD_UTF8,
    BN_ERR_TOO_LONG,
    BN_ERR_OUTPUT
} bn_result;

/* Script-claiming predicate (spec §6.4). Claims a token only when its LETTER
 * codepoints are exclusively Bangla, permitting inherited marks and joiners.
 * Returns false when any Latin letter co-occurs with a Bangla letter, so mixed
 * identifiers fall through to `simple` intact rather than being mangled.
 *
 * A digit-only token IS claimed, so that the ASCII fold reaches the index --
 * declining it would compute the fold and discard it, leaving ১২৩ and 123 as
 * unrelated lexemes. Stemming is skipped instead, via bn_has_bangla_letter. */
bool bn_claims_token(const uint32_t *cp, size_t len);

/* True if the token contains at least one Bangla LETTER (not merely a Bangla
 * codepoint). Stemming is skipped when this is false: a folded digit string
 * like "123" must not have suffix rules applied to it. Exposed so the property
 * tests can mirror bn_lexize exactly instead of keeping a copy that drifts. */
bool bn_has_bangla_letter(const uint32_t *cp, size_t len);

/* The full pipeline for one token: normalize -> fold -> stopword -> stem.
 * Reads `in`, writes to `out` (capacity must be >= in_len; see the length
 * invariant above). `in` and `out` must not overlap. */
bn_result bn_lexize(const uint32_t *in, size_t in_len,
                    uint32_t *out, size_t *out_len,
                    const bn_profile *p, const bn_stopset *stops,
                    const bn_protectset *prot);

/* Convenience UTF-8 wrapper.
 *
 * out_cap must be >= 4 * (codepoints in `in`). Sizing at in_bytes is ALMOST
 * always enough and is exactly enough for BMP input, but see the byte-invariant
 * note at the top: gemination on supplementary codepoints can grow the output.
 * Insufficient capacity returns BN_ERR_OUTPUT rather than truncating. */
bn_result bn_lexize_utf8(const char *in, size_t in_bytes,
                         char *out, size_t out_cap, size_t *out_bytes,
                         const bn_profile *p, const bn_stopset *stops,
                         const bn_protectset *prot);

/* ---------------------------------------------------------------- self-test */

/* Asserts the invariants this API's safety rests on: no fold rule grows a
 * token in codepoints or UTF-8 bytes, stem rules are ordered longest-first,
 * and every suffix's declared length matches its array. Returns 0 on success,
 * or the number of violations. Cheap; run it from bn_cli and from the
 * extension's regression suite. */
int bn_selftest(void);

#endif /* BN_CORE_H */
