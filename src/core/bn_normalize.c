/* Stage 1: normalization.
 *
 * This is NOT Unicode canonicalization and must not be described as such. NFC
 * unifies the two nukta spellings by DECOMPOSING (measured: NFC(U+09DC) =
 * U+09A1 U+09BC), whereas we compose in the opposite direction because Lucene's
 * rule tables are keyed on precomposed codepoints and Lucene's own
 * IndicNormalizer composes. It is a deliberate, allowlisted, non-NFC rewrite.
 *
 * Stripping ZWJ/ZWNJ and folding digits are search POLICY, not canonicalization.
 * Measured on PG 16+, the parser hands us these characters inside the token, so
 * removing them here is both possible and sufficient -- no pre-parser rewriting.
 */

#include "bn_core.h"

/* The complete nukta allowlist. Exactly three pairs; U+09DC/09DD/09DF carry
 * canonical decompositions and sit on Unicode's composition-exclusion list. */
#define BN_NUKTA 0x09BCu
static const struct { uint32_t base, composed; } bn_nukta_pairs[] = {
    { 0x09A1u, 0x09DCu },  /* ড + ় -> ড় */
    { 0x09A2u, 0x09DDu },  /* ঢ + ় -> ঢ় */
    { 0x09AFu, 0x09DFu },  /* য + ় -> য় */
};
#define BN_NUKTA_PAIRS (sizeof bn_nukta_pairs / sizeof bn_nukta_pairs[0])

#define BN_ZWNJ  0x200Cu
#define BN_ZWJ   0x200Du
#define BN_DANDA 0x0964u
#define BN_DDANDA 0x0965u
#define BN_DIGIT_ZERO 0x09E6u
#define BN_DIGIT_NINE 0x09EFu

/* Two sub-passes, and the ORDER IS LOAD-BEARING.
 *
 * Joiners must go FIRST. A nukta separated from its base by a ZWNJ --
 * ঢ ZWNJ ় -- is not adjacent, so a composition check that runs first simply
 * misses it, and the word never matches its composed spelling. Found by the
 * property tests: with composition first, normalize was not idempotent, because
 * a second pass composed what the first had just made adjacent.
 *
 * Lucene does not have this bug only because Lucene does not handle joiners at
 * all. This stage is ours, so the ordering is ours to get right.
 */
static size_t
bn_strip_and_fold(uint32_t *buf, size_t len, const bn_profile *p)
{
    size_t r = 0, w = 0;

    while (r < len) {
        uint32_t c = buf[r];

        if (p->strip_joiners && (c == BN_ZWNJ || c == BN_ZWJ)) { r++; continue; }

        /* Bangla digits are classified as LETTERS by the parser (measured), so
         * they arrive inside word tokens and would reach the stemmer. Fold them
         * to ASCII here; bn_claims_token then declines digit-only tokens. */
        if (c >= BN_DIGIT_ZERO && c <= BN_DIGIT_NINE) {
            buf[w++] = 0x0030u + (c - BN_DIGIT_ZERO);
            r++;
            continue;
        }

        /* Danda already classifies as punctuation, so the parser splits on it.
         * Mapping it defensively removes the dependence on that holding. */
        if (p->map_danda && (c == BN_DANDA || c == BN_DDANDA)) {
            buf[w++] = 0x0020u;
            r++;
            continue;
        }

        buf[w++] = c;
        r++;
    }
    return w;
}

/* Compose base + nukta into the three precomposed forms. Runs AFTER joiner
 * removal so that separated pairs are adjacent by now. No cascade is possible:
 * the composed results (U+09DC/09DD/09DF) are not themselves nukta bases. */
static size_t
bn_compose_nukta(uint32_t *buf, size_t len)
{
    size_t r = 0, w = 0;

    while (r < len) {
        uint32_t c = buf[r];
        bool composed = false;

        if (r + 1 < len && buf[r + 1] == BN_NUKTA) {
            for (size_t k = 0; k < BN_NUKTA_PAIRS; k++) {
                if (c == bn_nukta_pairs[k].base) {
                    buf[w++] = bn_nukta_pairs[k].composed;
                    r += 2;
                    composed = true;
                    break;
                }
            }
        }
        if (composed)
            continue;

        /* A nukta on any other base has no precomposed form. Keep both
         * codepoints rather than inventing one or dropping the mark. */
        buf[w++] = c;
        r++;
    }
    return w;
}

size_t
bn_normalize(uint32_t *buf, size_t len, const bn_profile *p)
{
    len = bn_strip_and_fold(buf, len, p);
    return bn_compose_nukta(buf, len);
}
