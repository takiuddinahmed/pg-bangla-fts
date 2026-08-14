/* SQL-callable introspection functions.
 *
 * These are NOT the primary API -- `to_tsvector('bangla', …)` is. They exist so
 * a DBA can see what the pipeline does to a given word, and so the gold set can
 * be checked from SQL as well as from bn_cli.
 *
 * Every function here is IMMUTABLE and PARALLEL SAFE, and the profile is an
 * explicit ARGUMENT. It must never come from a GUC: a session-settable value
 * read inside an IMMUTABLE indexed expression is a correctness bug -- the index
 * would be built with one profile and probed with another.
 */

#include "postgres.h"

#include "mb/pg_wchar.h"
#include "utils/builtins.h"
/* VARDATA_ANY / VARSIZE_ANY_EXHDR moved here in PostgreSQL 16, which is our
 * floor anyway. */
#include "varatt.h"

#include "bn_core.h"

PG_FUNCTION_INFO_V1(bangla_normalize);
PG_FUNCTION_INFO_V1(bangla_stem_word);
PG_FUNCTION_INFO_V1(bangla_rules_version);

static const bn_profile *
profile_arg(text *t)
{
    char *name = text_to_cstring(t);
    const bn_profile *p = bn_profile_by_name(name);

    if (p == NULL)
        ereport(ERROR,
                (errcode(ERRCODE_INVALID_PARAMETER_VALUE),
                 errmsg("unrecognized pg_bangla_fts profile: \"%s\"", name),
                 errhint("Valid profiles are \"conservative\", \"aggressive\" "
                         "and \"lucene-compat\".")));
    return p;
}

static void
require_utf8(void)
{
    if (GetDatabaseEncoding() != PG_UTF8)
        ereport(ERROR,
                (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
                 errmsg("pg_bangla_fts requires a UTF-8 database encoding")));
}

/* Run the pipeline up to, but not including, stemming. */
Datum
bangla_normalize(PG_FUNCTION_ARGS)
{
    text *in = PG_GETARG_TEXT_PP(0);
    const bn_profile *p = profile_arg(PG_GETARG_TEXT_PP(1));
    char *s = VARDATA_ANY(in);
    int len = VARSIZE_ANY_EXHDR(in);
    uint32 *cp;
    char *out;
    size_t n, nb;

    require_utf8();
    if (len <= 0)
        PG_RETURN_TEXT_P(cstring_to_text(""));

    cp = palloc(sizeof(uint32) * (size_t) len);
    n = bn_utf8_decode(s, (size_t) len, cp, (size_t) len);
    if (n == (size_t) -1)
        ereport(ERROR,
                (errcode(ERRCODE_CHARACTER_NOT_IN_REPERTOIRE),
                 errmsg("input is not valid UTF-8")));

    n = bn_normalize(cp, n, p);
    n = bn_fold(cp, n, p);

    /* 4 bytes per codepoint: codepoints never grow, but gemination can copy a
     * 4-byte codepoint over a 3-byte one, so sizing by input BYTES would be
     * too small for supplementary input. */
    out = palloc((size_t) len * 4 + 4);
    nb = bn_utf8_encode(cp, n, out, (size_t) len * 4 + 4);
    if (nb == (size_t) -1)
        ereport(ERROR, (errmsg("pg_bangla_fts: output buffer too small")));

    PG_RETURN_TEXT_P(cstring_to_text_with_len(out, (int) nb));
}

/* The full pipeline for a single token, including stemming.
 *
 * Returns NULL for BOTH a stopword and an unclaimed token -- those two are
 * distinguishable from a lexeme, but NOT from each other. Use ts_lexize or
 * ts_debug when the distinction matters. */
Datum
bangla_stem_word(PG_FUNCTION_ARGS)
{
    text *in = PG_GETARG_TEXT_PP(0);
    const bn_profile *p = profile_arg(PG_GETARG_TEXT_PP(1));
    char *s = VARDATA_ANY(in);
    int len = VARSIZE_ANY_EXHDR(in);
    char *out;
    size_t nb = 0;
    bn_result r;
    bn_stopset *stops;
    bn_protectset *prot;

    require_utf8();
    if (len <= 0)
        PG_RETURN_NULL();

    /* Built per call. This function is for introspection, not a hot path; the
     * dictionary builds its sets once at init where it matters. */
    stops = palloc(sizeof(bn_stopset));
    prot = palloc(sizeof(bn_protectset));
    bn_stopset_init(stops, p);
    bn_protectset_init(prot, p);

    out = palloc((size_t) len * 4 + 4);
    r = bn_lexize_utf8(s, (size_t) len, out, (size_t) len * 4 + 4, &nb, p,
                       stops, prot);

    if (r == BN_ERR_BAD_UTF8 || r == BN_ERR_OUTPUT)
        ereport(ERROR,
                (errcode(ERRCODE_INTERNAL_ERROR),
                 errmsg("pg_bangla_fts: internal invariant failure (%d)", (int) r)));
    if (r != BN_LEXEME)
        PG_RETURN_NULL();
    PG_RETURN_TEXT_P(cstring_to_text_with_len(out, (int) nb));
}

/* Rules version, separate from the extension version. A rules change alters
 * indexed output and therefore requires REINDEX, even when the SQL-level
 * extension version is unchanged -- operators need to tell the two apart. */
Datum
bangla_rules_version(PG_FUNCTION_ARGS)
{
    PG_RETURN_TEXT_P(cstring_to_text(BN_RULES_VERSION));
}
