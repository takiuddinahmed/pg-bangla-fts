/* PostgreSQL text search dictionary for Bangla.
 *
 * This is the ONLY file that may include postgres.h. Everything linguistic
 * lives in src/core/, which knows nothing about PostgreSQL -- that split is
 * what lets the core be tested and fuzzed without a database.
 *
 * THE LEXIZE CONTRACT, verified in src/backend/tsearch/ts_parse.c:
 *
 *   NULL return
 *       "dictionary doesn't know this lexeme" -> Postgres tries the NEXT
 *       dictionary in the configuration's chain. This is how a non-Bangla
 *       token reaches english_stem/simple intact.
 *
 *   non-NULL array whose FIRST entry has lexeme == NULL
 *       token recognized, yields no lexemes. THIS is a stopword.
 *
 * Returning NULL for a stopword would be a bug: a later dictionary in the chain
 * would then index the stopword. The two are easy to conflate and the design
 * originally did.
 */

#include "postgres.h"

#include "commands/defrem.h"
#include "tsearch/ts_locale.h"
#include "tsearch/ts_public.h"
#include "utils/builtins.h"

#include "bn_core.h"

PG_MODULE_MAGIC;

typedef struct {
    const bn_profile *profile;
    bn_stopset stops;
    bn_protectset prot;
} BanglaDict;

PG_FUNCTION_INFO_V1(bangla_dict_init);
PG_FUNCTION_INFO_V1(bangla_dict_lexize);

Datum
bangla_dict_init(PG_FUNCTION_ARGS)
{
    List *options = (List *) PG_GETARG_POINTER(0);
    BanglaDict *d;
    const char *pname = "conservative";
    ListCell *l;

    /* Allocated in the dictionary's own long-lived context, which is what
     * PostgreSQL makes current for an init call. One set per configured
     * dictionary instance -- never a process-global shared set. */
    d = (BanglaDict *) palloc0(sizeof(BanglaDict));

    foreach (l, options) {
        DefElem *defel = (DefElem *) lfirst(l);

        if (pg_strcasecmp(defel->defname, "profile") == 0) {
            pname = defGetString(defel);
        } else {
            /* Loud, at DDL time, where a human is watching. Never at query
             * time -- see the comment on lexize below. */
            ereport(ERROR,
                    (errcode(ERRCODE_INVALID_PARAMETER_VALUE),
                     errmsg("unrecognized bangla_stem parameter: \"%s\"",
                            defel->defname)));
        }
    }

    d->profile = bn_profile_by_name(pname);
    if (d->profile == NULL)
        ereport(ERROR,
                (errcode(ERRCODE_INVALID_PARAMETER_VALUE),
                 errmsg("unrecognized bangla_stem profile: \"%s\"", pname),
                 errhint("Valid profiles are \"conservative\", \"aggressive\" "
                         "and \"lucene-compat\". lucene-compat exists only to "
                         "verify the port against Apache Lucene and is not "
                         "intended for production use.")));

    if (GetDatabaseEncoding() != PG_UTF8)
        ereport(ERROR,
                (errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
                 errmsg("pg_bangla_fts requires a UTF-8 database encoding"),
                 errdetail("Current encoding is %s.",
                           GetDatabaseEncodingName())));

    bn_stopset_init(&d->stops, d->profile);
    bn_protectset_init(&d->prot, d->profile);

    PG_RETURN_POINTER(d);
}

Datum
bangla_dict_lexize(PG_FUNCTION_ARGS)
{
    BanglaDict *d = (BanglaDict *) PG_GETARG_POINTER(0);
    char *in = (char *) PG_GETARG_POINTER(1);
    int32 len = PG_GETARG_INT32(2);
    TSLexeme *res;
    char *buf;
    size_t outlen = 0;
    bn_result r;

    if (len <= 0)
        PG_RETURN_POINTER(NULL);

    /* Worst case 4 bytes per codepoint, and codepoints never grow (core
     * invariant), so this cannot be too small even when gemination copies a
     * 4-byte codepoint over a 3-byte one. */
    buf = palloc((size_t) len * 4 + 4);

    r = bn_lexize_utf8(in, (size_t) len, buf, (size_t) len * 4 + 4, &outlen,
                       d->profile, &d->stops, &d->prot);

    switch (r) {
        case BN_LEXEME:
            /* One lexeme plus the NULL terminator the contract requires. */
            res = palloc0(sizeof(TSLexeme) * 2);
            res[0].lexeme = pnstrdup(buf, outlen);
            res[0].nvariant = 0;
            res[0].flags = 0;
            PG_RETURN_POINTER(res);

        case BN_STOPWORD:
            /* Recognized, no lexemes. A single entry whose lexeme is NULL --
             * NOT a NULL array, which would hand the stopword to the next
             * dictionary and index it. */
            res = palloc0(sizeof(TSLexeme));
            PG_RETURN_POINTER(res);

        case BN_NOT_CLAIMED:
            /* Not Bangla. Decline so english_stem/simple can have it. */
            PG_RETURN_POINTER(NULL);

        case BN_ERR_BAD_UTF8:
        case BN_ERR_TOO_LONG:
        case BN_ERR_OUTPUT:
        default:
            /* Operational failure, kept distinct from "not Bangla" in the core
             * precisely so this decision is explicit. We decline rather than
             * raise: a malformed or pathological token must never be able to
             * abort a six-hour index build. Declining lets `simple` index the
             * token verbatim, so nothing is silently lost from the index. */
            PG_RETURN_POINTER(NULL);
    }
}
