/* Stage 3: stopwords.
 *
 * The set is stored RAW and folded here, by the same code that folds documents.
 * The folded form is profile-dependent, so pre-folding in the generator would
 * mean a second implementation of the fold rules in Python -- the thing most
 * likely to drift from the C. One implementation, used twice.
 *
 * Stopwords are normalized and folded but NEVER stemmed: the stopword check
 * runs before stemming (measured against Lucene 9.11.1), so the set must hold
 * unstemmed forms.
 */

#include "bn_core.h"
#include "bn_stop_table.h"
#include "bn_protect_table.h"

void
bn_stopset_init(bn_stopset *set, const bn_profile *p)
{
    uint16_t n = 0;

    for (int i = 0; i < BN_STOP_COUNT; i++) {
        uint32_t tmp[BN_STOP_MAX_CP];
        size_t len = bn_stop_words[i].len;
        bool dup;

        for (size_t k = 0; k < len; k++)
            tmp[k] = bn_stop_words[i].cp[k];

        len = bn_normalize(tmp, len, p);
        len = bn_fold(tmp, len, p);

        /* Folding can collapse two raw stopwords onto one form. Keeping both
         * would only waste comparisons, so drop the duplicate. */
        dup = false;
        for (uint16_t j = 0; j < n && !dup; j++) {
            if (set->len[j] != len)
                continue;
            dup = true;
            for (size_t k = 0; k < len; k++)
                if (set->cp[j][k] != tmp[k]) { dup = false; break; }
        }
        if (dup)
            continue;

        for (size_t k = 0; k < len; k++)
            set->cp[n][k] = tmp[k];
        set->len[n] = (uint8_t) len;
        n++;
    }

    set->n = n;
    set->profile = p->id;
    set->ready = true;
}

bool
bn_stopset_contains(const bn_stopset *set, const uint32_t *cp, size_t len)
{
    if (!set->ready || len == 0 || len > BN_STOP_MAX_CP)
        return false;

    for (uint16_t i = 0; i < set->n; i++) {
        bool eq = true;
        if (set->len[i] != len)
            continue;
        for (size_t k = 0; k < len; k++)
            if (set->cp[i][k] != cp[k]) { eq = false; break; }
        if (eq)
            return true;
    }
    return false;
}

/* --------------------------------------------------------------------------
 * Protected words. Identical machinery to the stopword set; the difference is
 * what the caller does with a hit -- a stopword yields nothing, a protected
 * word yields itself unstemmed.
 * -------------------------------------------------------------------------- */

void
bn_protectset_init(bn_protectset *set, const bn_profile *p)
{
    uint16_t n = 0;

    for (int i = 0; i < BN_PROTECT_COUNT; i++) {
        uint32_t tmp[BN_PROTECT_MAX_CP];
        size_t len = bn_protect_words[i].len;

        for (size_t k = 0; k < len; k++)
            tmp[k] = bn_protect_words[i].cp[k];

        len = bn_normalize(tmp, len, p);
        len = bn_fold(tmp, len, p);

        for (size_t k = 0; k < len; k++)
            set->cp[n][k] = tmp[k];
        set->len[n] = (uint8_t) len;
        n++;
    }
    set->n = n;
    set->profile = p->id;
    set->ready = true;
}

bool
bn_protectset_contains(const bn_protectset *set, const uint32_t *cp, size_t len)
{
    if (!set->ready || len == 0 || len > BN_PROTECT_MAX_CP)
        return false;

    for (uint16_t i = 0; i < set->n; i++) {
        bool eq = true;
        if (set->len[i] != len)
            continue;
        for (size_t k = 0; k < len; k++)
            if (set->cp[i][k] != cp[k]) { eq = false; break; }
        if (eq)
            return true;
    }
    return false;
}
