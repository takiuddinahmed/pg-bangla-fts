/* Property-based tests for the linguistic core.
 *
 * The differential suite proves we match Lucene on a handful of curated inputs.
 * It cannot prove we never crash, never grow a buffer, and never emit invalid
 * UTF-8 -- and it structurally cannot catch a bug Lucene shares with us. These
 * properties can, over inputs nobody thought to write down.
 *
 * Generation is DETERMINISTIC and seeded, so a failure is reproducible from the
 * printed seed alone. Inputs are biased hard toward the codepoints that actually
 * exercise the rules -- joiners, nukta, visarga, hoshonto, ja/ba phala triggers,
 * Bengali digits -- because uniform random Unicode almost never hits them.
 *
 * Usage: bn_proptest [iterations] [seed]
 */

#include "bn_core.h"
#include "bn_stem_table.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXCP 64

/* xorshift64*, so a seed reproduces a run exactly on any platform. */
static uint64_t rng_state;
static uint64_t
rnd(void)
{
    uint64_t x = rng_state;
    x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
    rng_state = x;
    return x * 0x2545F4914F6CDD1DULL;
}
static uint32_t rnd_below(uint32_t n) { return (uint32_t) (rnd() % n); }

/* Codepoints chosen to hit rule triggers far more often than chance would. */
static const uint32_t interesting[] = {
    0x09CDu,  /* hoshonto - gates ja phala, ba phalaa, khio */
    0x09AFu,  /* ja       - ja phala trigger */
    0x09ACu,  /* ba       - ba phalaa trigger */
    0x0983u,  /* visarga  - gemination + length-dependent */
    0x0995u,  /* ka       - khio trigger */
    0x09B7u, 0x09BFu,        /* the two Khio candidates (real vs typo) */
    0x09BCu,                  /* nukta - composition */
    0x09A1u, 0x09A2u,         /* nukta bases */
    0x200Cu, 0x200Du,         /* ZWNJ / ZWJ */
    0x0981u,                  /* chandrabindu - deletion rule */
    0x0964u,                  /* danda */
    0x09E7u, 0x09EFu,         /* Bengali digits */
    0x09BEu, 0x09C7u,         /* vowel signs seen in the rules */
    0x0985u, 0x09B0u, 0x09B2u, 0x09AEu, 0x09B8u,  /* ordinary letters */
    0x0041u, 0x007Au, 0x0030u,                     /* Latin + ASCII digit */
    0x00E9u,                  /* é - non-ASCII Latin, exercises claiming */
    0x1F600u,                 /* emoji - supplementary, exercises byte growth */
};
#define N_INTERESTING (sizeof interesting / sizeof interesting[0])

/* Uniform noise reaches an exact 8-codepoint suffix with probability ~27^-8,
 * so the longest stem rules were effectively UNREACHABLE and the suite only
 * ever exercised generic truncation. Construct stem candidates deliberately:
 * random stem + a real suffix drawn from the generated table. */
static size_t
gen(uint32_t *buf, size_t maxlen)
{
    /* Length biased to boundaries -- 0/1/2 and the min_stem_cp neighbourhood
     * are where the guards live -- rather than uniform over 1..63. */
    static const size_t boundaries[] = { 1, 2, 3, 4, 5, 6, 8, 9, 16, 63 };
    size_t n;

    if (rnd_below(100) < 40) {
        /* Stem-shaped: a body plus a REAL suffix, so every rule is reachable
         * and longest-match ordering actually gets exercised. */
        const bn_stem_rule *rule = &bn_stem_rules[rnd_below(BN_STEM_RULE_COUNT)];
        size_t body = rnd_below(6);
        n = 0;
        for (size_t i = 0; i < body && n < maxlen; i++)
            buf[n++] = interesting[rnd_below(N_INTERESTING)];
        for (size_t i = 0; i < rule->strip && n < maxlen; i++)
            buf[n++] = rule->cp[i];
        if (n == 0)
            buf[n++] = 0x0995u;
        return n;
    }

    n = boundaries[rnd_below(sizeof boundaries / sizeof boundaries[0])];
    if (n > maxlen) n = maxlen;
    for (size_t i = 0; i < n; i++)
        buf[i] = interesting[rnd_below(N_INTERESTING)];
    return n;
}

static void
dump(const char *label, const uint32_t *cp, size_t n)
{
    fprintf(stderr, "  %s (%zu cp):", label, n);
    for (size_t i = 0; i < n; i++)
        fprintf(stderr, " U+%04X", cp[i]);
    fprintf(stderr, "\n");
}

static size_t
utf8_bytes(const uint32_t *cp, size_t n)
{
    size_t b = 0;
    for (size_t i = 0; i < n; i++)
        b += cp[i] < 0x80 ? 1 : cp[i] < 0x800 ? 2 : cp[i] < 0x10000 ? 3 : 4;
    return b;
}

int
main(int argc, char **argv)
{
    unsigned long iters = (argc > 1) ? strtoul(argv[1], NULL, 10) : 200000UL;
    rng_state = (argc > 2) ? strtoull(argv[2], NULL, 10)
                           : 0x9E3779B97F4A7C15ULL;
    uint64_t seed0 = rng_state;
    int fail = 0;

    static bn_stopset stops[3];
    static bn_protectset prot[3];
    for (int i = 0; i < 3; i++) {
        const bn_profile *p = bn_profile_by_id((bn_profile_id) i);
        bn_stopset_init(&stops[i], p);
        bn_protectset_init(&prot[i], p);
    }

    for (unsigned long it = 0; it < iters && fail < 10; it++) {
        uint32_t in[MAXCP], a[MAXCP], b[MAXCP], c[MAXCP];
        size_t n = gen(in, MAXCP);

        for (int pi = 0; pi < 3; pi++) {
            const bn_profile *p = bn_profile_by_id((bn_profile_id) pi);
            size_t na, nb, nc;

            /* P1: normalize never grows, in codepoints. */
            memcpy(a, in, n * sizeof *a);
            na = bn_normalize(a, n, p);
            if (na > n) { dump("normalize grew", in, n); fail++; continue; }

            /* P2: normalize is idempotent. Anything else means the output is
             * not a fixed point and a second pass would change an index. */
            memcpy(b, a, na * sizeof *b);
            nb = bn_normalize(b, na, p);
            if (nb != na || memcmp(a, b, na * sizeof *a) != 0) {
                dump("normalize not idempotent, input", in, n);
                dump("  pass1", a, na); dump("  pass2", b, nb);
                fail++; continue;
            }

            /* P3: fold never grows in codepoints. */
            memcpy(b, a, na * sizeof *b);
            nb = bn_fold(b, na, p);
            if (nb > na) { dump("fold grew", a, na); fail++; continue; }

            /* P4: fold CONVERGES.
             *
             * Single-pass idempotence is deliberately NOT asserted, because it
             * is false and faithfully so: Visarga's gemination writes a new
             * codepoint at index i and the loop then moves past it, so a rule
             * owed to that new codepoint fires only on a later pass. Lucene's
             * BengaliNormalizer does exactly the same (`break` then `i++`), so
             * asserting idempotence would be asserting a divergence from the
             * oracle. See docs/findings/005-fold-not-idempotent.md.
             *
             * What MUST hold is convergence: repeated folding reaches a fixed
             * point and never grows. Oscillation or unbounded shrinking would
             * be a genuine bug, and this catches both. */
            {
                size_t prev = nb;
                memcpy(c, b, nb * sizeof *c);
                bool converged = false;
                for (int pass = 0; pass < 8; pass++) {
                    uint32_t tmp[MAXCP];
                    size_t nt;
                    memcpy(tmp, c, prev * sizeof *tmp);
                    nt = bn_fold(tmp, prev, p);
                    if (nt > prev) {
                        dump("fold grew on repeat, input", in, n);
                        fail++; goto next_profile;
                    }
                    if (nt == prev && memcmp(tmp, c, nt * sizeof *tmp) == 0) {
                        converged = true;
                        break;
                    }
                    memcpy(c, tmp, nt * sizeof *c);
                    prev = nt;
                }
                if (!converged) {
                    dump("fold did not converge in 8 passes, input", in, n);
                    fail++; goto next_profile;
                }
                nc = prev;
            }
            /* Downstream stages consume the SINGLE-pass fold, matching lexize. */
            memcpy(c, b, nb * sizeof *c);
            nc = nb;

            /* P5: stem only ever truncates. */
            nc = bn_stem(c, nb, p);
            if (nc > nb || memcmp(b, c, nc * sizeof *b) != 0) {
                dump("stem did not truncate, input", b, nb);
                fail++; continue;
            }

            /* P6: whatever comes out must be encodable and must decode back to
             * exactly itself. Catches any codepoint the pipeline invents. */
            {
                char enc[MAXCP * 4 + 8];
                uint32_t back[MAXCP + 8];
                size_t eb = bn_utf8_encode(c, nc, enc, sizeof enc);
                if (eb == (size_t) -1) {
                    dump("output not encodable", c, nc); fail++; continue;
                }
                size_t db = bn_utf8_decode(enc, eb, back, sizeof back / sizeof back[0]);
                if (db != nc || memcmp(c, back, nc * sizeof *c) != 0) {
                    dump("utf8 round-trip lost data", c, nc); fail++; continue;
                }
                /* P7: bytes never grow for BMP-only input. Supplementary input
                 * is exempt by the documented contract -- gemination can copy a
                 * 4-byte codepoint over a 3-byte one. */
                bool bmp = true;
                for (size_t i = 0; i < n; i++)
                    if (in[i] > 0xFFFF) { bmp = false; break; }
                if (bmp && eb > utf8_bytes(in, n)) {
                    dump("BMP input grew in bytes", in, n);
                    dump("  output", c, nc);
                    fail++; continue;
                }
            }

            /* P8: bn_lexize EQUALS an independently staged pipeline.
             *
             * The previous version compared bn_lexize against a second call to
             * bn_lexize, which only proved determinism -- a consistently wrong
             * pipeline passed. Reconstructing the stages here is what actually
             * catches a reordered stage, a skipped stopword check, a double
             * fold, or wrong result classification. */
            {
                uint32_t ref[MAXCP], got[MAXCP];
                size_t rl, gl = 0;
                bn_result expect, actual;

                memcpy(ref, in, n * sizeof *ref);
                rl = bn_normalize(ref, n, p);
                if (rl == 0)
                    expect = BN_NOT_CLAIMED;
                else if (p->claim_script && !bn_claims_token(ref, rl))
                    expect = BN_NOT_CLAIMED;
                else {
                    rl = bn_fold(ref, rl, p);
                    if (rl == 0)
                        expect = BN_NOT_CLAIMED;
                    else if (stops[pi].profile == p->id &&
                             bn_stopset_contains(&stops[pi], ref, rl))
                        expect = BN_STOPWORD;
                    else {
                        bool prot_hit = p->use_protected &&
                                        prot[pi].profile == p->id &&
                                        bn_protectset_contains(&prot[pi], ref, rl);
                        if (!prot_hit && bn_has_bangla_letter(ref, rl))
                            rl = bn_stem(ref, rl, p);
                        expect = (rl == 0) ? BN_NOT_CLAIMED : BN_LEXEME;
                    }
                }

                actual = bn_lexize(in, n, got, &gl, p, &stops[pi], &prot[pi]);
                if (actual != expect) {
                    dump("lexize result disagrees with staged pipeline", in, n);
                    fprintf(stderr, "    expect=%d actual=%d profile=%s\n",
                            (int) expect, (int) actual, p->name);
                    fail++; goto next_profile;
                }
                if (expect == BN_LEXEME &&
                    (gl != rl || memcmp(got, ref, gl * sizeof *got) != 0)) {
                    dump("lexize output disagrees with staged pipeline", in, n);
                    dump("  staged", ref, rl); dump("  lexize", got, gl);
                    fail++; goto next_profile;
                }
                if (expect == BN_LEXEME && gl > n) {
                    dump("lexize grew", in, n); fail++; goto next_profile;
                }
            }
        next_profile: ;
        }
    }

    printf("proptest: %s  iters=%lu seed=%llu failures=%d\n",
           fail ? "FAIL" : "OK", iters, (unsigned long long) seed0, fail);
    return fail ? 1 : 0;
}
