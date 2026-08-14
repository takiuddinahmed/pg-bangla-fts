-- The lexize contract: stopword vs not-claimed vs lexeme.
SELECT alias, lexemes FROM ts_debug('bangla', 'আমার বাংলা') ORDER BY 1, 2;

-- A stopword yields an EMPTY lexeme array, not NULL. Returning NULL would hand
-- the stopword to the next dictionary in the chain, which would then index it.
SELECT lexemes FROM ts_debug('bangla', 'এই') WHERE alias = 'word';

-- Inflected forms collapse onto one lexeme.
SELECT to_tsvector('bangla', 'দেশ দেশের দেশে') AS desh_family;
SELECT to_tsvector('bangla', 'বই বইটি বইগুলো') AS boi_family;

-- Both spellings of the same word produce identical tsvectors.
SELECT to_tsvector('bangla', U&'\09AC\09A1\09BC')
     = to_tsvector('bangla', U&'\09AC\09DC') AS nukta_tsvectors_agree;

-- Stopword removal must leave a positional GAP, or phrase queries misbehave.
SELECT to_tsvector('bangla', 'আমার এই বাংলা') AS gap_preserved;
