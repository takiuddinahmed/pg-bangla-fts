/* Stage 4: suffix stripping.
 *
 * Selection semantics (docs/findings/003-rule-shape.md §5):
 *   - at most ONE rule fires per token; there is no iteration to a fixed point
 *   - groups are tried longest-strip-first (the generated table is pre-ordered)
 *   - within a group the first match wins
 *   - units are CODEPOINTS
 *
 * The guard differs from Lucene's only in magnitude. Lucene requires
 * `len > strip + 1`, i.e. 2 codepoints remain -- which lets বাংলা lose লা and
 * become বাং, destroying the word "Bangla". Production profiles keep Lucene's 2
 * and rescue the casualties via rules/protected.txt -- raising the guard was
 * measured to wreck recall on common short words.
 */

#include "bn_core.h"
#include "bn_stem_table.h"

size_t
bn_stem(uint32_t *buf, size_t len, const bn_profile *p)
{
    for (int r = 0; r < BN_STEM_RULE_COUNT; r++) {
        size_t strip = bn_stem_rules[r].strip;
        const uint32_t *sfx;
        const uint32_t *tail;
        bool eq = true;

        if (len < strip)
            continue;
        /* The guard: this many codepoints must REMAIN. */
        if (len - strip < p->min_stem_cp)
            continue;

        sfx = bn_stem_rules[r].cp;
        tail = buf + (len - strip);
        for (size_t k = 0; k < strip; k++) {
            if (tail[k] != sfx[k]) { eq = false; break; }
        }
        if (eq)
            return len - strip;   /* first match wins; stop immediately */
    }
    return len;
}
