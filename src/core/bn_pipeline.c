/* Profile registry, script claiming, the assembled pipeline, and the self-test
 * that guards the length invariant this API's safety rests on.
 */

#include "bn_core.h"
#include "bn_fold_table.h"
#include "bn_stem_table.h"

#include <string.h>

/* ---------------------------------------------------------------- profiles */

static const bn_profile bn_profiles[] = {
    /* id                      name           aggr stem khio joinr danda claim prot */
    { BN_PROFILE_CONSERVATIVE, "conservative",false, 2,  true, true, true, true, true },
    { BN_PROFILE_AGGRESSIVE,   "aggressive",  true,  2,  true, true, true, true, true },
    /* lucene-compat MUST reproduce Lucene exactly -- its bugs, and ONLY its
     * behaviours -- or the differential test proves nothing. */
    { BN_PROFILE_LUCENE_COMPAT,"lucene-compat",true, 2,  false,false,false,false,false },
};
#define BN_PROFILE_COUNT (sizeof bn_profiles / sizeof bn_profiles[0])

const bn_profile *
bn_profile_by_id(bn_profile_id id)
{
    for (size_t i = 0; i < BN_PROFILE_COUNT; i++)
        if (bn_profiles[i].id == id)
            return &bn_profiles[i];
    return NULL;
}

const bn_profile *
bn_profile_by_name(const char *name)
{
    if (name == NULL)
        return NULL;
    for (size_t i = 0; i < BN_PROFILE_COUNT; i++)
        if (strcmp(bn_profiles[i].name, name) == 0)
            return &bn_profiles[i];
    return NULL;
}

/* ---------------------------------------------------------- script claiming */

static bool
is_bangla_letter(uint32_t c)
{
    return (c >= 0x0985u && c <= 0x09B9u) ||   /* vowels + consonants */
           c == 0x09CEu ||                      /* khanda ta */
           (c >= 0x09DCu && c <= 0x09DFu) ||    /* ড় ঢ় য় */
           (c >= 0x09F0u && c <= 0x09F1u);      /* Assamese ra/wa */
}

static bool
is_latin_letter(uint32_t c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= 0x00C0u && c <= 0x024Fu);      /* Latin-1 Supp + Ext-A/B */
}

bool
bn_claims_token(const uint32_t *cp, size_t len)
{
    size_t bangla = 0;

    for (size_t i = 0; i < len; i++) {
        if (is_latin_letter(cp[i]))
            return false;      /* Latin present: let english_stem/simple have it */
        if (is_bangla_letter(cp[i]))
            bangla++;
    }
    /* Requires a Bangla LETTER, not merely a Bangla codepoint: a digit-only
     * token (Bangla digits are folded to ASCII by stage 1) must fall through
     * rather than enter suffix stripping. */
    return bangla > 0;
}

/* ------------------------------------------------------------------ lexize */

bn_result
bn_lexize(const uint32_t *in, size_t in_len,
          uint32_t *out, size_t *out_len,
          const bn_profile *p, const bn_stopset *stops,
          const bn_protectset *prot)
{
    size_t len;

    if (in_len == 0)
        return BN_NOT_CLAIMED;

    memcpy(out, in, in_len * sizeof(uint32_t));
    len = in_len;

    len = bn_normalize(out, len, p);
    if (len == 0)
        return BN_NOT_CLAIMED;   /* e.g. a token of joiners only */

    /* Claim AFTER normalization: digits are ASCII by now, and joiners that
     * would otherwise confuse the predicate are gone. */
    if (p->claim_script && !bn_claims_token(out, len))
        return BN_NOT_CLAIMED;

    len = bn_fold(out, len, p);
    if (len == 0)
        return BN_NOT_CLAIMED;

    if (stops != NULL && bn_stopset_contains(stops, out, len))
        return BN_STOPWORD;

    /* Protected words are emitted unstemmed. Checked after folding, like
     * stopwords, because that is the form the stemmer would see. */
    if (!p->use_protected || prot == NULL ||
        !bn_protectset_contains(prot, out, len))
        len = bn_stem(out, len, p);
    if (len == 0)
        return BN_NOT_CLAIMED;

    *out_len = len;
    return BN_LEXEME;
}

bn_result
bn_lexize_utf8(const char *in, size_t in_bytes,
               char *out, size_t out_cap, size_t *out_bytes,
               const bn_profile *p, const bn_stopset *stops,
          const bn_protectset *prot)
{
    uint32_t cp_in[512], cp_out[512];
    size_t n, ol = 0;
    bn_result r;

    if (in_bytes > sizeof cp_in / sizeof cp_in[0])
        return BN_NOT_CLAIMED;   /* absurdly long token: leave it alone */

    n = bn_utf8_decode(in, in_bytes, cp_in, sizeof cp_in / sizeof cp_in[0]);
    if (n == (size_t) -1)
        return BN_NOT_CLAIMED;   /* malformed: never raise from the core */

    r = bn_lexize(cp_in, n, cp_out, &ol, p, stops, prot);
    if (r != BN_LEXEME)
        return r;

    n = bn_utf8_encode(cp_out, ol, out, out_cap);
    if (n == (size_t) -1)
        return BN_NOT_CLAIMED;

    *out_bytes = n;
    return BN_LEXEME;
}

/* --------------------------------------------------------------- self-test */

static size_t
utf8_len_of(uint32_t c)
{
    if (c < 0x80) return 1;
    if (c < 0x800) return 2;
    if (c < 0x10000) return 3;
    return 4;
}

int
bn_selftest(void)
{
    int bad = 0;

    /* The invariant every caller relies on: no fold rule may grow a token, in
     * codepoints OR in UTF-8 bytes. If this ever fails, the allocation-free
     * API becomes unsafe and callers can be truncated. */
    for (int i = 0; i < BN_FOLD_RULE_COUNT; i++) {
        uint32_t s = bn_fold_rules[i].src, d = bn_fold_rules[i].dst;
        if (d == 0)
            continue;                       /* deletion always shrinks */
        if (utf8_len_of(d) > utf8_len_of(s))
            bad++;
    }

    /* Stem rules must be ordered longest-strip-first or selection is wrong. */
    for (int i = 1; i < BN_STEM_RULE_COUNT; i++)
        if (bn_stem_rules[i].strip > bn_stem_rules[i - 1].strip)
            bad++;

    /* Every profile must resolve both ways. */
    for (size_t i = 0; i < BN_PROFILE_COUNT; i++) {
        const bn_profile *p = bn_profile_by_name(bn_profiles[i].name);
        if (p == NULL || p->id != bn_profiles[i].id)
            bad++;
        if (bn_profile_by_id(bn_profiles[i].id) != &bn_profiles[i])
            bad++;
    }

    return bad;
}
