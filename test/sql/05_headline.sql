-- ts_headline works because source text is never rewritten. Under the design
-- this replaced, normalization rewrote a copy and destroyed byte offsets.
SELECT ts_headline('bangla', 'আমার সোনার বাংলা আমি তোমায় ভালোবাসি',
                   plainto_tsquery('bangla', 'বাংলা')) AS headline;

-- The sharp case: a document spelled with a DECOMPOSED nukta, highlighted from
-- a PRECOMPOSED query. The indexed lexeme differs from the source spelling, so
-- the highlighter must still locate the original bytes.
SELECT ts_headline('bangla', U&'\0986\09AE\09BE\09B0 \09AC\09A1\09BC \09AC\0987',
                   plainto_tsquery('bangla', U&'\09AC\09DC')) AS decomposed_headline;

-- Ranking is stock.
SELECT round(ts_rank(to_tsvector('bangla', 'বাংলা বাংলা বাংলা'),
                     plainto_tsquery('bangla', 'বাংলা'))::numeric, 4) > 0 AS rank_positive;
