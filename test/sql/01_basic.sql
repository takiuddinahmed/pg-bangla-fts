-- Introspection functions and the rules-version contract.
CREATE EXTENSION pg_bangla_fts;

-- Both legal encodings of বড় must normalize to the same thing. This is the
-- single most important guarantee in the extension.
SELECT bangla_normalize(U&'\09AC\09A1\09BC') = bangla_normalize(U&'\09AC\09DC')
       AS nukta_encodings_agree;

-- Joiners are removed, and removed BEFORE composition, so a nukta separated
-- from its base by a ZWNJ still composes.
SELECT bangla_normalize(U&'\09A2\200C\09BC') = bangla_normalize(U&'\09DD')
       AS joiner_separated_nukta_composes;

-- Bangla digits fold to ASCII.
SELECT bangla_normalize(U&'\09E7\09E8\09E9') AS bangla_digits;

-- Stemming: a stopword and an unclaimed token are both NULL, and are
-- distinguishable from a real lexeme.
SELECT bangla_stem_word('এই') IS NULL AS stopword_is_null,
       bangla_stem_word('café') IS NULL AS latin_is_null,
       bangla_stem_word('বাংলা') AS protected_word;

-- Profile is an argument, and an unknown one must raise rather than silently
-- fall back to a default.
SELECT bangla_stem_word('ক্ষমা', 'conservative') AS conservative,
       bangla_stem_word('ক্ষমা', 'aggressive')   AS aggressive;
SELECT bangla_stem_word('বাংলা', 'nonsense');

-- Rules version is a stable 16-hex-digit content hash.
SELECT bangla_rules_version() ~ '^[0-9a-f]{16}$' AS rules_version_wellformed;
