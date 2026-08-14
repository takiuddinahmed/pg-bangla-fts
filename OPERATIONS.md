# Operating pg_bangla_fts

## The one rule: linguistic changes require REINDEX

PostgreSQL **cannot** detect that a text search dictionary now produces different
lexemes than it did when an index was built. Nothing errors, nothing warns. The
index stays physically valid and becomes quietly wrong: rows indexed under the
old behaviour are no longer found by queries analysed under the new one.

This hazard is inherent to PostgreSQL text search, not specific to this
extension — the same applies to changing a stopword file or a Snowball
configuration. It is stated plainly here because the failure is silent.

**Any of these requires rebuilding every dependent index:**

| Change | Why |
|---|---|
| `ALTER TEXT SEARCH DICTIONARY bangla_stem (profile = …)` | Different folding and protected-word behaviour |
| Upgrading the extension when `bangla_rules_version()` changes | The rule tables changed |
| Editing `rules/` and reinstalling | Same |
| Replacing the `.so` with a build from different rules | Same |

### Checking whether you are affected

`bangla_rules_version()` is a content hash of every input that affects indexed
output — the fold table, the suffix rules, the protected list and the stopword
list. It is **separate from the extension version** on purpose: rules can change
without the SQL-level version changing, and that still requires a reindex.

Record it alongside your indexes:

```sql
-- Before an upgrade
SELECT bangla_rules_version();     -- e.g. 15ac4df08a0ec544

-- After
SELECT bangla_rules_version();     -- differs => REINDEX required
```

### Finding dependent indexes

```sql
SELECT c.relname AS index_name, t.relname AS table_name
FROM   pg_index i
JOIN   pg_class c ON c.oid = i.indexrelid
JOIN   pg_class t ON t.oid = i.indrelid
WHERE  pg_get_indexdef(i.indexrelid) LIKE '%bangla%';
```

This finds indexes whose **definition** mentions the configuration or one of our
functions. It will **not** find an index over a plain `tsvector` column populated
by a trigger or by the application, because nothing in the catalog records which
configuration produced those values. If you populate `tsvector` columns yourself,
you must track that dependency yourself.

### Rebuilding

```sql
REINDEX INDEX CONCURRENTLY docs_tsv_idx;
```

For a **stored generated column**, the column itself holds stale lexemes and a
reindex alone is not enough — the column must be recomputed:

```sql
ALTER TABLE docs ALTER COLUMN tsv DROP EXPRESSION;   -- forces recompute on re-add
ALTER TABLE docs ALTER COLUMN tsv TYPE tsvector
      USING to_tsvector('bangla', body);
```

Plan for the rewrite: on a large table this is not cheap.

## Upgrades

Upgrade scripts follow the standard `pg_bangla_fts--<from>--<to>.sql` naming.
Every release that changes indexed output must:

1. say so prominently in its release notes;
2. change `bangla_rules_version()`, which happens automatically since it is
   derived from the rule files;
3. state explicitly whether a `REINDEX` is required.

There are no upgrade scripts yet — 1.0 is the first version.

## Coexistence during a rolling upgrade

If old and new application nodes query the same database while the extension is
being upgraded, they share **one** installed `.so`. There is no per-session
pinning: whichever version is installed analyses every query. A rules change
during a rolling deploy therefore affects all nodes at once, including those
still running old application code.

If that matters, take the reindex window rather than trying to overlap versions.

## Non-UTF-8 databases

Unsupported, and rejected at dictionary initialisation with a clear error rather
than producing wrong results. Bangla cannot be represented in the server
encodings for which this would otherwise matter.

## Operational limits

- **Token length** has no fixed cap in the dictionary path; it is bounded by
  `palloc`. The 512-byte limit in the core's UTF-8 convenience wrapper is
  deliberately bypassed by the dictionary, because a long but valid Bangla token
  must not silently stop being normalized.
- **Index size** is comparable to any other GIN text search index. The extension
  emits at most one lexeme per token and never expands a token into several.
- **Stopword and protected sets** are built once per configured dictionary, at
  first use, and cost a few kilobytes each.
