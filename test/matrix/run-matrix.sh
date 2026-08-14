#!/usr/bin/env bash
# Runs probe.sql inside each PostgreSQL image and freezes one golden file per environment.
#
# Usage: ./run-matrix.sh [image ...]      (default: PG 14-18, Debian + Alpine)
#
# Requires only Docker. No host PostgreSQL, no sudo.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="$HERE/golden"
mkdir -p "$OUT"

# pg_bangla_fts supports PG 16+. PG 14 and 15 are still probed deliberately:
# they are the EVIDENCE for why the floor is 16 (they split words at ZWJ/ZWNJ
# before any dictionary can see them). Keep them in the matrix so that decision
# stays falsifiable rather than folklore.
IMAGES=("$@")
if [ ${#IMAGES[@]} -eq 0 ]; then
  IMAGES=(postgres:14 postgres:14-alpine postgres:15 postgres:15-alpine \
          postgres:16 postgres:16-alpine postgres:17 postgres:17-alpine \
          postgres:18 postgres:18-alpine)
fi

probe_one() {
  local img="$1" cname
  cname="bnfts-probe-$$-${img//[:.\/]/-}"
  echo "==> $img"

  docker run --rm -d --name "$cname" -e POSTGRES_PASSWORD=probe "$img" >/dev/null

  # Bounded readiness wait, so a broken image fails fast instead of hanging CI.
  local tries=0
  until docker exec "$cname" pg_isready -q -U postgres 2>/dev/null; do
    tries=$((tries+1))
    if [ $tries -gt 60 ]; then
      echo "    !! never became ready" >&2
      docker logs "$cname" 2>&1 | tail -20 >&2
      docker rm -f "$cname" >/dev/null 2>&1 || true
      return 1
    fi
    sleep 1
  done

  # libc identity. musl's ldd writes its banner to stderr; glibc to stdout.
  local libc_raw libc
  libc_raw="$(docker exec "$cname" sh -c 'ldd --version 2>&1 | head -1' || echo unknown)"
  case "$libc_raw" in
    *musl*)                     libc="musl"  ;;
    *GLIBC*|*GNU\ libc*|*glibc*) libc="glibc" ;;
    *)                          libc="unknown" ;;
  esac

  local body
  body="$(docker exec -i "$cname" psql -U postgres -X -q -v ON_ERROR_STOP=1 -f - < "$HERE/probe.sql")"

  docker rm -f "$cname" >/dev/null 2>&1 || true

  local major lcctype fname
  major="$(printf '%s\n' "$body"   | sed -n 's/^META|server_version|\([0-9]*\).*/\1/p' | head -1)"
  # datctype, not lc_ctype: PG 16 removed the GUC. See probe.sql.
  lcctype="$(printf '%s\n' "$body" | sed -n 's/^META|datctype|\(.*\)/\1/p' | head -1)"
  fname="$OUT/pg${major}-${libc}-${lcctype//[^A-Za-z0-9]/_}.txt"

  {
    echo "META|image|$img"
    echo "META|libc|$libc"
    echo "META|libc_version|$libc_raw"
    printf '%s\n' "$body"
  } > "$fname"

  local ntok
  ntok="$(grep -c '^TOK|' "$fname" || true)"
  # A golden file with zero tokens means the probe errored, not that the parser
  # emitted nothing. Fail loudly: silently freezing empty goldens across the
  # whole matrix would look exactly like success.
  if [ "$ntok" -eq 0 ]; then
    echo "    !! probe produced NO tokens - the SQL failed. File kept for diagnosis." >&2
    sed -n '1,12p' "$fname" >&2
    return 1
  fi
  echo "    wrote $(basename "$fname")  ($ntok tokens)"
}

rc=0
for img in "${IMAGES[@]}"; do probe_one "$img" || rc=1; done
exit $rc
