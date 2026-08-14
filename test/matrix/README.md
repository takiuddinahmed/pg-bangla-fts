# Parser behaviour matrix

Measures what PostgreSQL's `default` text-search parser actually does with Bangla, inside real
databases, across PostgreSQL majors and libc implementations.

## Why this exists

Character classification predictions made from `iswalpha`/`iswpunct` on the host **do not
reliably predict `ts_parse` behaviour**. Three of the original design's predictions were wrong,
and one of them — "the decomposed nukta splits words" — had been called the strongest argument
for a whole architectural approach. See `docs/findings/2026-08-15-parser-matrix.md`.

Anything this project claims about tokenization must be established here, not inferred.

## Running

```bash
./run-matrix.sh                  # all 10 environments (PG 14-18 x glibc/musl)
./run-matrix.sh postgres:18      # a single environment
```

Requires only Docker. No host PostgreSQL, no `sudo`. First run pulls several GB of images.

Container startup is occasionally flaky; a probe that produces zero tokens **fails loudly**
rather than freezing an empty golden file, because ten silently-empty goldens look exactly like
success. Just re-run the affected image.

## Output grammar

One file per environment in `golden/`, named `pg<major>-<libc>-<datctype>.txt`.

```
META|<key>|<value>
TOK|<case_id>|<ordinal>|<token_type_alias>|<token_text>|<octet_length>
EQ|<assertion>|<true|false>
```

`META` records PG version, libc identity and version, server encoding, and the `pg_database`
locale columns that exist on that major. Locale metadata comes from `pg_database`, not from
GUCs — PostgreSQL 16 removed `lc_ctype`/`lc_collate` as readable parameters, and the column set
differs by major (PG 14 has no `datlocprovider`; PG 18 renamed `daticulocale` → `datlocale`), so
the probe projects whatever columns exist rather than naming them.

## Two rules for this harness

**Sort `COLLATE "C"`, always.** `ORDER BY` on text follows the database collation, so glibc and
musl order rows differently and every cross-libc diff shows spurious changes. A comparison
harness that is itself locale-sensitive manufactures findings that are not real — this actually
happened here before the fix.

**Golden files are evidence.** Regenerate them deliberately and read the diff, never casually.
A change in these files means PostgreSQL, a libc, or the probe changed — each of which is a
finding that may invalidate design decisions downstream.

## Why PG 14 and 15 are still probed

The extension supports PG 16+. PG 14 and 15 stay in the default image list because they are the
*evidence* for that floor: they split words at ZWJ/ZWNJ before any dictionary can see them,
which is precisely why the floor is 16. Keeping them measured keeps the decision falsifiable
instead of turning it into folklore.

## Adding an environment

Append an image to `IMAGES` in `run-matrix.sh`, or pass it as an argument. Adding a locale
dimension requires passing `POSTGRES_INITDB_ARGS="--locale=<x>"` to `docker run` — currently
every official image initdb's with `en_US.utf8`, so that dimension is unexercised.
