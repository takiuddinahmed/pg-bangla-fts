#!/usr/bin/env bash
# Builds and runs the Lucene differential oracle.
#
# Jars are fetched on the HOST and verified against a committed checksum, then
# compiled and run inside a JDK container. No host JDK, no Maven.
#
# Maven is deliberately not used: containers here resolve repo1.maven.org to
# IPv6 only and the default bridge has no IPv6 route, so in-container dependency
# resolution fails. Fetching on the host also lets us pin by checksum, which
# matters more than convenience - see below.
#
# Usage: ./run-lucene.sh
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# PINNED DELIBERATELY, by version AND by content hash. An unpinned oracle is not
# an oracle: if the Lucene artifact can change underneath us, a golden diff
# cannot distinguish "our C port drifted" from "upstream changed" - which is the
# only question this harness exists to answer.
LUCENE_VERSION="9.11.1"
JDK_IMAGE="eclipse-temurin:21-jdk"
BASE="https://repo1.maven.org/maven2/org/apache/lucene"

mkdir -p "$HERE/golden" "$HERE/jars"

for a in lucene-core lucene-analysis-common; do
  jar="$HERE/jars/$a-$LUCENE_VERSION.jar"
  [ -f "$jar" ] || curl -fsSL "$BASE/$a/$LUCENE_VERSION/$a-$LUCENE_VERSION.jar" -o "$jar"
done

if [ -f "$HERE/jars/SHA256SUMS" ]; then
  ( cd "$HERE/jars" && sha256sum -c SHA256SUMS --quiet ) \
    || { echo "!! jar checksum mismatch - refusing to run a compromised oracle" >&2; exit 1; }
else
  ( cd "$HERE/jars" && sha256sum ./*.jar > SHA256SUMS )
  echo "recorded jars/SHA256SUMS (first run) - commit it"
fi

CP="/w/jars/lucene-core-$LUCENE_VERSION.jar:/w/jars/lucene-analysis-common-$LUCENE_VERSION.jar"

docker run --rm -v "$HERE:/w" -w /w "$JDK_IMAGE" bash -euo pipefail -c "
    mkdir -p /tmp/out
    javac -encoding UTF-8 -cp '$CP' -d /tmp/out /w/Analyze.java
    java -Dfile.encoding=UTF-8 -cp '$CP:/tmp/out' Analyze
  " > "$HERE/golden/bengali-analyzer.txt"

n="$(grep -c '^LUC|' "$HERE/golden/bengali-analyzer.txt" || true)"
if [ "$n" -eq 0 ]; then
  echo "!! oracle produced no rows - the harness failed, not Lucene" >&2
  sed -n '1,15p' "$HERE/golden/bengali-analyzer.txt" >&2
  exit 1
fi
echo "wrote golden/bengali-analyzer.txt ($n rows)"
grep '^META|' "$HERE/golden/bengali-analyzer.txt"
