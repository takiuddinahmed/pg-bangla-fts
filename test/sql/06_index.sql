-- Real table + GIN index round-trip. Everything before this operated on
-- transient tsvectors, which does not prove an index builds or scans correctly.
CREATE TABLE bn_docs (id serial PRIMARY KEY, body text,
                      tsv tsvector GENERATED ALWAYS AS (to_tsvector('bangla', body)) STORED);

INSERT INTO bn_docs (body) VALUES
  ('আমার সোনার বাংলা আমি তোমায় ভালোবাসি'),
  ('বাংলাদেশের রাজধানী ঢাকা'),
  ('দেশের মানুষের কথা'),
  (U&'\09AC\09A1\09BC \0996\09AC\09B0'),                 -- DECOMPOSED nukta
  ('PostgreSQL databases in বাংলা');

CREATE INDEX bn_docs_gin ON bn_docs USING gin (tsv);
ANALYZE bn_docs;

-- Forcing an index scan proves the GIN path, not just sequential recheck.
SET enable_seqscan = off;

SELECT id FROM bn_docs WHERE tsv @@ plainto_tsquery('bangla', 'বাংলা') ORDER BY id;

-- A precomposed query finds the decomposed-spelling document THROUGH the index.
SELECT id FROM bn_docs WHERE tsv @@ plainto_tsquery('bangla', U&'\09AC\09DC') ORDER BY id;

-- Inflected query matches the base form in the index.
SELECT id FROM bn_docs WHERE tsv @@ plainto_tsquery('bangla', 'দেশ') ORDER BY id;

RESET enable_seqscan;

-- Updates must flow through the generated column into the index.
UPDATE bn_docs SET body = 'সম্পূর্ণ নতুন বাক্য' WHERE id = 1;
SELECT id FROM bn_docs WHERE tsv @@ plainto_tsquery('bangla', 'বাংলা') ORDER BY id;

-- ts_lexize exposes the three dictionary outcomes directly.
SELECT ts_lexize('bangla_stem', 'বাংলাদেশের') AS lexeme,
       ts_lexize('bangla_stem', 'এই')          AS stopword,
       ts_lexize('bangla_stem', 'café')        AS declined;

DROP TABLE bn_docs;
