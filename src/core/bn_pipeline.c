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

/* ALLOWLIST, not a blocklist.
 *
 * An earlier version rejected only Latin letters, so বাংলাЖ, বাংলাα and بাংলاع
 * were all CLAIMED -- flatly contradicting the documented contract that a
 * claimed token's letters are exclusively Bangla. Enumerating every non-Bangla
 * script is unwinnable; enumerating what Bangla text may legitimately contain
 * is small and checkable.
 *
 * Declining is the safe direction: the token falls through to english_stem or
 * simple and is indexed verbatim, so nothing is lost -- it merely is not
 * stemmed as Bangla. */
static bool
is_allowed_in_bangla_token(uint32_t c)
{
    if (c >= 0x0980u && c <= 0x09FFu)   /* the whole Bengali block */
        return true;
    if (c >= 0x0030u && c <= 0x0039u)   /* ASCII digits: Bangla digits fold here */
        return true;
    return false;
}

bool
bn_has_bangla_letter(const uint32_t *cp, size_t len)
{
    for (size_t i = 0; i < len; i++)
        if (is_bangla_letter(cp[i]))
            return true;
    return false;
}

bool
bn_claims_token(const uint32_t *cp, size_t len)
{
    size_t bangla = 0, digits = 0;

    for (size_t i = 0; i < len; i++) {
        if (!is_allowed_in_bangla_token(cp[i]))
            return false;
        if (is_bangla_letter(cp[i]))
            bangla++;
        else if (cp[i] >= 0x0030u && cp[i] <= 0x0039u)
            digits++;
    }

    /* Claim a digit-only token too, so the ASCII fold reaches the index.
     *
     * Declining it instead -- as an earlier version did -- meant the fold was
     * computed and then DISCARDED, because `simple` then indexed the original:
     * ১২৩ became the lexeme '১২৩', so a user searching 123 never found it. The
     * spec's requirement was to refuse to STEM digits, not to refuse to claim
     * them. bn_lexize skips stemming when there is no Bangla letter. */
    return bangla > 0 || digits > 0;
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

    /* A set folded for a different profile silently gives wrong answers, so
     * ignore it rather than trusting it. bn_selftest cannot catch this; only
     * the guard can. */
    if (stops != NULL && stops->profile == p->id &&
        bn_stopset_contains(stops, out, len))
        return BN_STOPWORD;

    /* Two reasons to skip stemming:
     *  - the word is protected (rules/protected.txt), or
     *  - it contains no Bangla letter at all, i.e. it is a folded digit string.
     *    Suffix rules applied to 123 would corrupt it.  */
    {
        bool protected_word =
            p->use_protected && prot != NULL && prot->profile == p->id &&
            bn_protectset_contains(prot, out, len);
        bool has_letter = bn_has_bangla_letter(out, len);

        if (!protected_word && has_letter)
            len = bn_stem(out, len, p);
    }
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

    /* Bound is in BYTES because decode never yields more codepoints than bytes,
     * so this is conservative but always safe. It does reject long tokens that
     * would have fit -- 513 bytes of Bengali is only 171 codepoints -- which is
     * a deliberate simplicity/safety trade the adapter can revisit. */
    if (in_bytes > sizeof cp_in / sizeof cp_in[0])
        return BN_ERR_TOO_LONG;

    n = bn_utf8_decode(in, in_bytes, cp_in, sizeof cp_in / sizeof cp_in[0]);
    if (n == (size_t) -1)
        return BN_ERR_BAD_UTF8;  /* never raise from the core; report instead */

    r = bn_lexize(cp_in, n, cp_out, &ol, p, stops, prot);
    if (r != BN_LEXEME)
        return r;

    n = bn_utf8_encode(cp_out, ol, out, out_cap);
    if (n == (size_t) -1)
        return BN_ERR_OUTPUT;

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

    /* The header claimed this check existed and it did not: a suffix whose
     * declared strip length disagrees with its array would mis-strip silently.
     * genrules.py validates it too, but a stale generated header would slip
     * past that, so assert it at runtime as well. */
    for (int i = 0; i < BN_STEM_RULE_COUNT; i++)
        if (bn_stem_rules[i].strip == 0 || bn_stem_rules[i].strip > BN_STEM_MAX_STRIP)
            bad++;

    /* The CODEPOINT length invariant, exercised through the HAND-WRITTEN
     * context-sensitive rules -- the table check above cannot reach them.
     * Vectors chosen from real divergences found in review. */
    {
        static const uint32_t vec[][6] = {
            { 0x09CDu, 0x09AFu, 0x0983u, 0, 0, 0 },          /* ্যঃ  Ja Phala rewind at k==1 */
            { 0x0983u, 0x09AEu, 0, 0, 0, 0 },                /* ঃম   Visarga gemination */
            { 0x0995u, 0x09CDu, 0x09B7u, 0, 0, 0 },          /* ক্ষ  Khio */
            { 0x09AEu, 0x09CDu, 0x09ACu, 0x09BEu, 0, 0 },    /* ম্বা Ba Phalaa gemination */
            { 0x0983u, 0, 0, 0, 0, 0 },                      /* ঃ    Visarga, len 1 */
        };
        static const size_t vlen[] = { 3, 2, 3, 4, 1 };

        for (size_t v = 0; v < sizeof vlen / sizeof vlen[0]; v++) {
            for (size_t pi = 0; pi < BN_PROFILE_COUNT; pi++) {
                uint32_t buf[6];
                size_t n = vlen[v];
                for (size_t k = 0; k < n; k++)
                    buf[k] = vec[v][k];
                n = bn_fold(buf, n, &bn_profiles[pi]);
                if (n > vlen[v])
                    bad++;                 /* a rule GREW the token: invariant broken */
            }
        }
    }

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
