/* Stage 2: orthographic folding.
 *
 * Ten simple rules come from the generated table (rules/fold.tsv). Four are
 * context-sensitive and live here as hand-written C, because they need
 * lookahead, lookbehind, position and length predicates, and in two cases
 * gemination -- none of which a codepoint table can express. Each is a faithful
 * port of vendor/lucene/BengaliNormalizer.java, cited by line, including its
 * in-place mutation and index-rewind semantics.
 *
 * TIERING OF THE CONTEXT-SENSITIVE RULES IS OUR JUDGEMENT, NOT LUCENE'S.
 * Lucene applies all four unconditionally. All four are phonetic folds derived
 * from the Double Metaphone paper -- inherently lossy -- so they are classed
 * AGGRESSIVE here and the conservative profile skips them. That is the cautious
 * default, and it is flagged for native-speaker review: if any of them merely
 * unify spellings of the same word, it belongs in the conservative tier.
 */

#include "bn_core.h"
#include "bn_fold_table.h"

/* Mirrors Lucene's StemmerUtil.delete: remove buf[i], shift left, return the
 * new length. Callers rewind the index exactly as the Java does. */
static size_t
bn_delete(uint32_t *buf, size_t i, size_t len)
{
    if (i + 1 < len)
        for (size_t k = i; k + 1 < len; k++)
            buf[k] = buf[k + 1];
    return len - 1;
}

/* --------------------------------------------------------------------------
 * Khio: BengaliNormalizer.java:57-68
 *
 * Lucene's comment says "Ka + Hoshonto + Murdorno Sh" (U+09B7) but the code
 * tests U+09BF, the i-kar vowel sign. One hex digit apart. VERIFIED against
 * Lucene 9.11.1: ক্ষ is left alone (then ষ->স makes it ক্স) while the
 * meaningless ক্ি becomes খ. See docs/findings/004-lucene-khio-typo.md.
 *
 * profile->fix_khio selects which behaviour to reproduce. lucene-compat must
 * keep the bug or the differential test is meaningless.
 * -------------------------------------------------------------------------- */
static size_t
bn_rule_khio(uint32_t *buf, size_t *i, size_t len, const bn_profile *p)
{
    const uint32_t trigger = p->fix_khio ? 0x09B7u   /* ষ  - as intended */
                                         : 0x09BFu;  /* ি  - as written  */
    size_t k = *i;

    if (k + 2 < len && buf[k + 1] == 0x09CDu && buf[k + 2] == trigger) {
        if (k == 0) {
            buf[k] = 0x0996u;                 /* খ */
            len = bn_delete(buf, k + 2, len);
            len = bn_delete(buf, k + 1, len);
        } else {
            buf[k + 1] = 0x0996u;
            len = bn_delete(buf, k + 2, len);
        }
    }
    return len;
}

/* --------------------------------------------------------------------------
 * Ja Phala: BengaliNormalizer.java:76-90
 *
 * NOTE the first guard is `i - 2 == 0`, i.e. i == 2 EXACTLY, not i >= 2. It
 * reads like an intended `i - 2 >= 0`. Ported verbatim and flagged for
 * native-speaker adjudication; see docs/findings/003-rule-shape.md §4.
 * -------------------------------------------------------------------------- */
static size_t
bn_rule_ja_phala(uint32_t *buf, size_t *i, size_t len)
{
    size_t k = *i;

    if (k == 2 && buf[k - 1] == 0x09CDu) {
        buf[k - 1] = 0x09C7u;                 /* -> ে */
        if (k + 1 < len && buf[k + 1] == 0x09BEu)
            len = bn_delete(buf, k + 1, len);
        len = bn_delete(buf, k, len);
        (*i)--;
    } else if (k >= 1 && buf[k - 1] == 0x09CDu) {
        len = bn_delete(buf, k, len);
        len = bn_delete(buf, k - 1, len);
        /* Java does `i -= 2`, which at k==1 yields -1; the for-increment then
         * makes it 0, so index 0 IS re-examined. Clamping to 0 here would skip
         * the codepoint just shifted into index 0. Unsigned wraparound is
         * well-defined and reproduces the Java loop exactly: SIZE_MAX + 1 == 0.
         * Verified divergence before this fix: ্যঃ gave ঃ instead of হ. */
        *i = k - 2;
    }
    return len;
}

/* --------------------------------------------------------------------------
 * Ba Phalaa: BengaliNormalizer.java:93-110
 *
 * The third branch GEMINATES: it copies buf[i-2] over buf[i-1]. The
 * `i - 5 >= 0 && buf[i-3] == hoshonto` window is very specific and may not
 * generalise; ported verbatim and flagged.
 * -------------------------------------------------------------------------- */
static size_t
bn_rule_ba_phalaa(uint32_t *buf, size_t *i, size_t len)
{
    size_t k = *i;

    if (k == 0 || buf[k - 1] != 0x09CDu)
        return len;                            /* not a ba-phalaa */

    if (k == 2) {
        len = bn_delete(buf, k, len);
        len = bn_delete(buf, k - 1, len);
        *i = 0;
    } else if (k >= 5 && buf[k - 3] == 0x09CDu) {
        len = bn_delete(buf, k, len);
        len = bn_delete(buf, k - 1, len);
        *i = k - 2;
    } else if (k >= 2) {
        buf[k - 1] = buf[k - 2];               /* gemination */
        len = bn_delete(buf, k, len);
        (*i)--;
    }
    return len;
}

/* --------------------------------------------------------------------------
 * Visarga: BengaliNormalizer.java:113-123
 *
 * Position- AND length-dependent, and geminates mid-word by copying the next
 * codepoint over itself.
 * -------------------------------------------------------------------------- */
static size_t
bn_rule_visarga(uint32_t *buf, size_t i, size_t len)
{
    if (i == len - 1) {
        if (len <= 3)
            buf[i] = 0x09B9u;                  /* হ */
        else
            len = bn_delete(buf, i, len);
    } else {
        buf[i] = buf[i + 1];                   /* gemination */
    }
    return len;
}

/* -------------------------------------------------------------------------- */

size_t
bn_fold(uint32_t *buf, size_t len, const bn_profile *p)
{
    for (size_t i = 0; i < len; i++) {
        uint32_t c = buf[i];
        bool matched = false;

        /* Context-sensitive rules first: they are keyed on codepoints that the
         * generated table deliberately excludes, so there is no overlap. All
         * four are aggressive-tier (see the file header). */
        if (p->aggressive_fold) {
            switch (c) {
                case 0x0995u: len = bn_rule_khio(buf, &i, len, p); matched = true; break;
                case 0x09AFu: len = bn_rule_ja_phala(buf, &i, len); matched = true; break;
                case 0x09ACu: len = bn_rule_ba_phalaa(buf, &i, len); matched = true; break;
                case 0x0983u: len = bn_rule_visarga(buf, i, len);   matched = true; break;
                default: break;
            }
        }
        if (matched)
            continue;

        for (int r = 0; r < BN_FOLD_RULE_COUNT; r++) {
            if (bn_fold_rules[r].src != c)
                continue;
            if (bn_fold_rules[r].aggressive_only && !p->aggressive_fold)
                break;                          /* rule exists but this tier skips it */
            if (bn_fold_rules[r].dst == 0) {
                len = bn_delete(buf, i, len);
                i--;                            /* re-examine the shifted codepoint */
            } else {
                buf[i] = bn_fold_rules[r].dst;
            }
            break;
        }
    }
    return len;
}
