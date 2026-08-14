-- Index/query symmetry is structural: the same configuration runs over both.
SELECT to_tsvector('bangla', 'বাংলাদেশের রাজধানী') @@ plainto_tsquery('bangla', 'বাংলাদেশ')
       AS genitive_matches_base;

-- A decomposed-spelling document is found by a precomposed-spelling query.
SELECT to_tsvector('bangla', U&'\09AC\09A1\09BC') @@ plainto_tsquery('bangla', U&'\09AC\09DC')
       AS cross_encoding_match;

-- Stopwords do not prevent a match.
SELECT to_tsvector('bangla', 'এই বাংলা') @@ plainto_tsquery('bangla', 'বাংলা')
       AS stopword_ignored;

-- websearch_to_tsquery works, because nothing here is a wrapper.
SELECT to_tsvector('bangla', 'আমার সোনার বাংলা')
       @@ websearch_to_tsquery('bangla', 'বাংলা') AS websearch_works;

-- Phrase queries respect the positional gap left by a removed stopword.
-- The stopword এই consumed position 2, so the two content words are 2 apart.
-- An ADJACENT phrase must therefore NOT match -- that is the gap working, not a
-- failure -- while a distance-2 phrase must.
SELECT to_tsvector('bangla', 'আমার এই বাংলা') @@ phraseto_tsquery('bangla', 'আমার বাংলা')
       AS adjacent_must_not_match;
SELECT to_tsvector('bangla', 'আমার এই বাংলা') @@ to_tsquery('bangla', 'আমার <2> বাংলা')
       AS distance_two_must_match;
