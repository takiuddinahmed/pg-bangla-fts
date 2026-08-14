/* UTF-8 <-> codepoint conversion.
 *
 * Strict: rejects overlong encodings, surrogates, and out-of-range values.
 * PostgreSQL validates UTF-8 on input so the adapter should never hand us
 * malformed data, but the core is also fuzzed directly and must not be
 * exploitable through it.
 */

#include "bn_core.h"

#define BN_BAD ((size_t) -1)

size_t
bn_utf8_decode(const char *in, size_t nbytes, uint32_t *out, size_t out_cap)
{
    const unsigned char *s = (const unsigned char *) in;
    size_t i = 0, n = 0;

    while (i < nbytes) {
        unsigned char c = s[i];
        uint32_t cp;
        size_t need;

        if (c < 0x80) { cp = c; need = 1; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1Fu; need = 2; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0Fu; need = 3; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07u; need = 4; }
        else return BN_BAD;                       /* continuation or invalid lead */

        if (need > nbytes - i) return BN_BAD;     /* truncated; phrased to avoid overflow */

        for (size_t k = 1; k < need; k++) {
            if ((s[i + k] & 0xC0) != 0x80) return BN_BAD;
            cp = (cp << 6) | (uint32_t) (s[i + k] & 0x3Fu);
        }

        /* Overlong encodings are a classic filter-bypass; reject them. */
        if ((need == 2 && cp < 0x80) ||
            (need == 3 && cp < 0x800) ||
            (need == 4 && cp < 0x10000))
            return BN_BAD;
        if (cp > 0x10FFFF) return BN_BAD;
        if (cp >= 0xD800 && cp <= 0xDFFF) return BN_BAD;  /* lone surrogate */

        if (n >= out_cap) return BN_BAD;
        out[n++] = cp;
        i += need;
    }
    return n;
}

size_t
bn_utf8_encode(const uint32_t *cp, size_t n, char *out, size_t out_cap)
{
    size_t o = 0;

    for (size_t i = 0; i < n; i++) {
        uint32_t c = cp[i];

        /* Strict on the way out too. Internally-decoded input cannot contain
         * these, but this function is public and takes arbitrary uint32_t. */
        if (c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF))
            return BN_BAD;

        if (c < 0x80) {
            if (o + 1 > out_cap) return BN_BAD;
            out[o++] = (char) c;
        } else if (c < 0x800) {
            if (o + 2 > out_cap) return BN_BAD;
            out[o++] = (char) (0xC0 | (c >> 6));
            out[o++] = (char) (0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            if (o + 3 > out_cap) return BN_BAD;
            out[o++] = (char) (0xE0 | (c >> 12));
            out[o++] = (char) (0x80 | ((c >> 6) & 0x3F));
            out[o++] = (char) (0x80 | (c & 0x3F));
        } else {
            if (o + 4 > out_cap) return BN_BAD;
            out[o++] = (char) (0xF0 | (c >> 18));
            out[o++] = (char) (0x80 | ((c >> 12) & 0x3F));
            out[o++] = (char) (0x80 | ((c >> 6) & 0x3F));
            out[o++] = (char) (0x80 | (c & 0x3F));
        }
    }
    return o;
}
