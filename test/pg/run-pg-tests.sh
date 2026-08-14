#!/usr/bin/env bash
# Build the extension and run pg_regress, inside a container.
#
# There is no PostgreSQL server toolchain on the host and no sudo, so this is the
# only way the extension gets built. `docker build` needs --network host because
# containers here resolve to IPv6 only and the default bridge has no IPv6 route,
# so apt cannot reach the archive; the test RUN needs no network at all, and must
# not use --network host or it collides with whatever already holds port 5432.
#
# The tree is COPIED into a container-local workspace rather than built in the
# bind mount: pg_regress runs as `postgres` and cannot write into a directory
# owned by the host user.
#
# The inner script is fed on STDIN via a quoted heredoc rather than `-c '...'`.
# It contains single quotes (PostgreSQL config strings), which would otherwise
# terminate the outer quoting -- that cost two debugging rounds.
#
# Usage: ./run-pg-tests.sh [major ...]     (default: 16 17 18)
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"

MAJORS=("$@")
[ ${#MAJORS[@]} -eq 0 ] && MAJORS=(16 17 18)

mkdir -p "$ROOT/test/results"
rc=0

for M in "${MAJORS[@]}"; do
  echo "=============== PostgreSQL $M ==============="
  img="pg-bangla-fts-build:$M"
  mkdir -p "$ROOT/test/results/pg$M"
  docker build --network host --quiet --build-arg "PGMAJOR=$M" -t "$img" "$HERE" >/dev/null

  docker run --rm -i \
      -v "$ROOT:/src:ro" \
      -v "$ROOT/test/results/pg$M:/out" \
      "$img" bash -euo pipefail -s <<'INNER' || rc=1
cp -a /src /build
cd /build

make -f Makefile.pgxs clean >/dev/null 2>&1 || true
make -f Makefile.pgxs
make -f Makefile.pgxs install >/dev/null

export PGDATA=/var/lib/pgdata
rm -rf "$PGDATA"
mkdir -p "$PGDATA" /var/run/postgresql
# Scoped ownership only -- an earlier version chowned all of /tmp.
chown -R postgres /build "$PGDATA" /var/run/postgresql

su postgres -c "initdb -D $PGDATA -E UTF8 --locale=C.UTF-8 >/dev/null"

# Unix sockets only, so this cannot collide with a server bound to 5432.
echo "listen_addresses = ''" >> "$PGDATA/postgresql.conf"

if ! su postgres -c "pg_ctl -D $PGDATA -l $PGDATA/pg.log -w start >/dev/null"; then
    echo "--- server failed to start ---"
    cat "$PGDATA/pg.log"
    exit 1
fi

set +e
su postgres -c "cd /build && make -f Makefile.pgxs installcheck"
status=$?
set -e

# Copy results out either way. A failing run is exactly when the actual output
# is most worth having.
cp -f /build/test/results/*.out /out/ 2>/dev/null || true
cp -f /build/regression.diffs /out/ 2>/dev/null || true

if [ $status -ne 0 ]; then
    echo "--- regression.diffs ---"
    head -100 /build/regression.diffs 2>/dev/null || echo "(none)"
fi

su postgres -c "pg_ctl -D $PGDATA -w stop >/dev/null" 2>/dev/null || true
exit $status
INNER
done

exit $rc
