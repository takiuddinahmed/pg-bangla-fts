-- All three profiles through the dictionary, and dictionary reconfiguration.

-- Two dictionaries with different profiles must not cross-contaminate their
-- cached stopword/protected sets.
CREATE TEXT SEARCH DICTIONARY bangla_aggr (
    TEMPLATE = bangla_stem_template, profile = 'aggressive');
CREATE TEXT SEARCH DICTIONARY bangla_luc (
    TEMPLATE = bangla_stem_template, profile = 'lucene-compat');

SELECT ts_lexize('bangla_stem', 'ক্ষমা') AS conservative,
       ts_lexize('bangla_aggr', 'ক্ষমা') AS aggressive,
       ts_lexize('bangla_luc',  'ক্ষমা') AS lucene_compat;

-- lucene-compat must NOT honour the protected list: বাংলা is protected in the
-- production profiles and must still be stemmed here.
SELECT ts_lexize('bangla_stem', 'বাংলা') AS protected_kept,
       ts_lexize('bangla_luc',  'বাংলা') AS lucene_stems_it;

-- lucene-compat must NOT claim by script: café is declined by production
-- profiles but claimed by lucene-compat, which has no such concept.
SELECT ts_lexize('bangla_stem', 'café') AS declined,
       ts_lexize('bangla_luc',  'café') AS lucene_claims_it;

-- Invalid options must fail loudly at DDL time.
CREATE TEXT SEARCH DICTIONARY bangla_bad (
    TEMPLATE = bangla_stem_template, profile = 'nonsense');
CREATE TEXT SEARCH DICTIONARY bangla_bad (
    TEMPLATE = bangla_stem_template, nosuchoption = 'x');

-- ALTER must take effect, i.e. the cached dictionary is invalidated.
ALTER TEXT SEARCH DICTIONARY bangla_aggr (profile = 'conservative');
SELECT ts_lexize('bangla_aggr', 'ক্ষমা') AS after_alter_now_conservative;

-- A long token: far past the 512-byte limit of the UTF-8 convenience wrapper,
-- which the dictionary deliberately bypasses. Before that fix, a valid long
-- Bangla word silently stopped being normalized or stemmed.
SELECT ts_lexize('bangla_stem', repeat(U&'\09AC\09BE', 400)) IS NOT NULL
       AS long_token_still_processed;

SELECT length(bangla_normalize(repeat(U&'\09E7', 1000))) AS long_normalize;

DROP TEXT SEARCH DICTIONARY bangla_aggr;
DROP TEXT SEARCH DICTIONARY bangla_luc;
