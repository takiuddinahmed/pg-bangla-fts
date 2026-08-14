-- pg_bangla_fts parser probe.
-- Establishes what PostgreSQL's default parser ACTUALLY does with Bangla,
-- inside a real database, under this environment's LC_CTYPE.
--
-- A standalone glibc isw*() probe is only supporting evidence: PostgreSQL
-- classification follows the DATABASE's LC_CTYPE, not the shell's. This file
-- is the authoritative measurement.
--
-- Codepoints use U&'...' escapes rather than literal characters so the file
-- cannot be corrupted by editor, terminal or transport encoding issues.
--
-- Output grammar (machine-diffable, no decoration):
--   META|<key>|<value>
--   TOK|<case_id>|<ordinal>|<token_type_alias>|<token_text>|<octet_length>

\pset format unaligned
\pset fieldsep '|'
\pset tuples_only on
\pset footer off

SELECT 'META|server_version|'  || current_setting('server_version');
SELECT 'META|server_encoding|' || current_setting('server_encoding');

-- Locale metadata comes from pg_database, NOT from GUCs: PostgreSQL 16 removed
-- lc_ctype/lc_collate as readable parameters, so current_setting() errors there.
-- The column set also differs by major (PG 14 has no datlocprovider; PG 18
-- renamed daticulocale -> datlocale), so project whatever columns this server
-- actually has rather than naming them and breaking on the next release.
SELECT 'META|' || e.k || '|' || e.v
FROM (SELECT to_jsonb(d) AS j FROM pg_database d WHERE d.datname = current_database()) s,
     LATERAL jsonb_each_text(s.j) AS e(k, v)
WHERE e.k IN ('datcollate','datctype','datlocprovider','daticulocale','datlocale')
ORDER BY e.k COLLATE "C";

WITH cases(id, txt) AS (VALUES
  -- ZWJ inside a word: র‍্যাব (RAB). Predicted to split.
  ('zwj_rya',       U&'\09B0\200D\09CD\09AF\09BE\09AC'),
  -- ZWNJ between two letters: ক ZWNJ খ. Predicted to split.
  ('zwnj_pair',     U&'\0995\200C\0996'),
  -- বড় written DECOMPOSED (ব + ড + nukta). Predicted to split at the nukta.
  ('nukta_decomp',  U&'\09AC\09A1\09BC'),
  -- বড় written PRECOMPOSED (ব + ড়). Predicted to stay one token.
  ('nukta_precomp', U&'\09AC\09DC'),
  -- Bangla digits ১২৩. Predicted to become a word token, not a number.
  ('bn_digits',     U&'\09E7\09E8\09E9'),
  -- ২০২৪সাল - Bangla digits fused to a Bangla word.
  ('bn_digit_word', U&'\09E8\09E6\09E8\09EA\09B8\09BE\09B2'),
  -- ১২.৫ - does the decimal point behave numerically?
  ('bn_decimal',    U&'\09E7\09E8.\09EB'),
  -- আমি।তুমি - danda as a separator.
  ('danda',         U&'\0986\09AE\09BF\0964\09A4\09C1\09AE\09BF'),
  -- চাঁদ - chandrabindu, predicted word-internal.
  ('chandrabindu',  U&'\099A\09BE\0981\09A6'),
  -- PGবাংলা - Latin and Bangla fused in one token.
  ('mixed_latin_bn',U&'\0050\0047\09AC\09BE\0982\09B2\09BE'),
  -- cafe-with-acute - Latin with a non-ASCII letter. Should be `word`, not `asciiword`.
  ('latin_accent',  U&'\0063\0061\0066\00E9'),
  -- আমার - plain Bangla control case.
  ('plain_bangla',  U&'\0986\09AE\09BE\09B0'),
  -- Two plain Bangla words separated by a space - position sanity check.
  ('two_words',     U&'\0986\09AE\09BE\09B0 \09AC\09BE\0982\09B2\09BE')
)
SELECT 'TOK|' || c.id
     || '|' || t.ord
     || '|' || tt.alias
     || '|' || t.token
     || '|' || octet_length(t.token)
FROM cases c
CROSS JOIN LATERAL ts_parse('default', c.txt) WITH ORDINALITY AS t(tokid, token, ord)
JOIN ts_token_type('default') tt ON tt.tokid = t.tokid
-- COLLATE "C" is required: without it the sort follows the database collation,
-- so glibc and musl order the rows differently and every cross-libc diff shows
-- spurious changes. Golden files must differ only when BEHAVIOUR differs.
ORDER BY c.id COLLATE "C", t.ord;

-- The decisive question for the whole extension: are the two legal encodings of
-- the same Bangla word equal as lexemes without any normalization? If this is
-- ever true, the normalizer's core justification disappears.
SELECT 'EQ|nukta_encodings_equal|'
    || (to_tsvector('simple', U&'\09AC\09A1\09BC') = to_tsvector('simple', U&'\09AC\09DC'))::text;
