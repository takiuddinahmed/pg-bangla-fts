/* pg_bangla_fts 1.0 */
\echo Use "CREATE EXTENSION pg_bangla_fts" to load this file. \quit

-- ---------------------------------------------------------------------------
-- Introspection functions.
--
-- The PRIMARY api is stock PostgreSQL: to_tsvector('bangla', …). These exist to
-- inspect what the pipeline does, not as the path users are expected to take.
--
-- profile is an explicit ARGUMENT, never a GUC: a session-settable value read
-- inside an IMMUTABLE indexed expression would let an index be built under one
-- profile and probed under another.
-- ---------------------------------------------------------------------------

CREATE FUNCTION bangla_normalize(text, profile text DEFAULT 'conservative')
RETURNS text AS 'MODULE_PATHNAME', 'bangla_normalize'
LANGUAGE C IMMUTABLE STRICT PARALLEL SAFE;

COMMENT ON FUNCTION bangla_normalize(text, text) IS
'Normalization and folding only, without stemming. NOT idempotent: folding is
single-pass, faithfully to Lucene, so bangla_normalize(bangla_normalize(x)) may
differ from bangla_normalize(x). See docs/findings/005.';

CREATE FUNCTION bangla_stem_word(text, profile text DEFAULT 'conservative')
RETURNS text AS 'MODULE_PATHNAME', 'bangla_stem_word'
LANGUAGE C IMMUTABLE STRICT PARALLEL SAFE;

COMMENT ON FUNCTION bangla_stem_word(text, text) IS
'The full pipeline for one token. Returns NULL for a stopword and for a token
this dictionary does not claim, so both are distinguishable from a lexeme.';

CREATE FUNCTION bangla_rules_version() RETURNS text
AS 'MODULE_PATHNAME', 'bangla_rules_version'
LANGUAGE C IMMUTABLE PARALLEL SAFE;

COMMENT ON FUNCTION bangla_rules_version() IS
'Content hash of the linguistic rules. SEPARATE from the extension version: a
rules change alters indexed output and requires REINDEX even when the extension
version is unchanged.';

-- ---------------------------------------------------------------------------
-- Dictionary
-- ---------------------------------------------------------------------------

CREATE FUNCTION bangla_dict_init(internal) RETURNS internal
AS 'MODULE_PATHNAME', 'bangla_dict_init' LANGUAGE C STRICT;

CREATE FUNCTION bangla_dict_lexize(internal, internal, internal, internal)
RETURNS internal
AS 'MODULE_PATHNAME', 'bangla_dict_lexize' LANGUAGE C STRICT;

CREATE TEXT SEARCH TEMPLATE bangla_stem_template (
    INIT   = bangla_dict_init,
    LEXIZE = bangla_dict_lexize
);

CREATE TEXT SEARCH DICTIONARY bangla_stem (
    TEMPLATE = bangla_stem_template,
    profile  = 'conservative'
);

COMMENT ON TEXT SEARCH DICTIONARY bangla_stem IS
'Bangla stemming dictionary. Returns no lexeme for a stopword, and DECLINES any
token whose letters are not exclusively Bangla so a later dictionary in the
chain can claim it.';

-- ---------------------------------------------------------------------------
-- Configuration
--
-- The chain is the whole mixed-script story. bangla_stem declines non-Bangla
-- tokens, so english_stem gets café and simple keeps PostgreSQLবাংলা intact.
-- This works because returning NULL from lexize means "not recognized, try the
-- next dictionary" -- it does NOT mean stopword.
-- ---------------------------------------------------------------------------

CREATE TEXT SEARCH CONFIGURATION bangla (COPY = simple);

ALTER TEXT SEARCH CONFIGURATION bangla
    ALTER MAPPING FOR word, hword, hword_part
    WITH bangla_stem, english_stem, simple;

ALTER TEXT SEARCH CONFIGURATION bangla
    ALTER MAPPING FOR asciiword, asciihword, hword_asciipart
    WITH english_stem;

ALTER TEXT SEARCH CONFIGURATION bangla
    ALTER MAPPING FOR numword, numhword, hword_numpart,
                      int, uint, float, version
    WITH simple;

ALTER TEXT SEARCH CONFIGURATION bangla
    ALTER MAPPING FOR url, url_path, host, email, file, sfloat
    WITH simple;

COMMENT ON TEXT SEARCH CONFIGURATION bangla IS
'Bangla full-text search. Requires PostgreSQL 16+: on 15 and older the parser
splits Bangla words at ZWJ/ZWNJ before any dictionary sees them.';
