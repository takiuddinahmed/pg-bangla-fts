-- Mixed script routing, entirely via the dictionary chain.

-- Latin with a diacritic is `word`, not `asciiword`, so it reaches our
-- dictionary first. We decline it, and english_stem claims it.
SELECT alias, dictionary, lexemes FROM ts_debug('bangla', 'café') ORDER BY 1;

-- A Bangla + Latin token is declined and kept intact by `simple`.
SELECT lexemes FROM ts_debug('bangla', 'PostgreSQLবাংলা') WHERE alias = 'word';

-- Bangla + a non-Latin foreign script is also declined. The claiming predicate
-- is an allowlist, not a Latin-only blocklist.
SELECT lexemes FROM ts_debug('bangla', U&'\09AC\09BE\0982\09B2\09BE\0416')
       WHERE alias = 'word';

-- Bangla digits become a `word` token (they classify as letters). We CLAIM them
-- so the ASCII fold reaches the index -- declining instead would compute the
-- fold and throw it away, leaving ১২৩ and 123 as unrelated lexemes. Stemming is
-- skipped because there is no Bangla letter.
SELECT alias, lexemes FROM ts_debug('bangla', U&'\09E7\09E8\09E9') ORDER BY 1;

-- English and Bangla in one document, one tsvector.
SELECT to_tsvector('bangla', 'PostgreSQL databases বাংলাদেশের জন্য') AS mixed;
