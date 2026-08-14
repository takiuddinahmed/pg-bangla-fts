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

size_t
bn_normalize(uint32_t *buf, size_t len, const bn_profile *p)
{
    size_t r = 0, w = 0;

    while (r < len) {
        uint32_t c = buf[r];

        /* Compose base + nukta. Must run before anything else, because the fold
         * rules are keyed on the composed forms. */
        if (r + 1 < len && buf[r + 1] == BN_NUKTA) {
            bool composed = false;
            for (size_t k = 0; k < BN_NUKTA_PAIRS; k++) {
                if (c == bn_nukta_pairs[k].base) {
                    buf[w++] = bn_nukta_pairs[k].composed;
                    r += 2;
                    composed = true;
                    break;
                }
            }
            if (composed) continue;
            /* A nukta on any other base has no precomposed form. Keep both
             * codepoints rather than inventing one or silently dropping the
             * mark -- either would change the word. */
        }

        /* Joiners: invisible, and they make two spellings of one word unequal. */
        if (p->strip_joiners && (c == BN_ZWNJ || c == BN_ZWJ)) { r++; continue; }

        /* Bangla digits are classified as LETTERS by the parser (measured), so
         * they arrive inside word tokens and would reach the stemmer. Fold them
         * to ASCII here; bn_claims_token then declines digit-only tokens, so
         * they never enter suffix stripping. */
        if (c >= BN_DIGIT_ZERO && c <= BN_DIGIT_NINE) {
            buf[w++] = 0x0030u + (c - BN_DIGIT_ZERO);
            r++;
            continue;
        }

        /* Danda already classifies as punctuation, so the parser splits on it
         * and we rarely see one. Mapping it defensively costs nothing and
         * removes the dependence on that classification holding everywhere. */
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
