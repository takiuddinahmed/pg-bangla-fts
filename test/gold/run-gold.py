#!/usr/bin/env python3
"""Check bn_cli against the hand-authored gold set.

Rows marked `ok` are regression locks: a change in behaviour FAILS the run.
Rows marked `review` record current behaviour that no Bangla speaker has yet
adjudicated; drift is reported but does not fail, because failing on unreviewed
expectations would just train everyone to ignore this test.

That distinction is the whole point. Without it the file cannot tell a
regression apart from an open question.
"""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GOLD = ROOT / "test" / "gold" / "gold.tsv"


def lexize(words, profile):
    r = subprocess.run([str(ROOT / "bn_cli"), "--profile", profile],
                       input="\n".join(words) + "\n",
                       capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"bn_cli failed: {r.stderr}")
    out = {}
    for w, line in zip(words, r.stdout.splitlines()):
        kind, val = line.split("\t")[1], line.split("\t")[2]
        out[w] = val if kind == "LEXEME" else f"<{kind}>"
    return out


rows = []
for ln in GOLD.read_text(encoding="utf-8").splitlines():
    if ln.startswith("#") or not ln.strip():
        continue
    word, status, cons, aggr, *rest = ln.split("\t")
    rows.append((word, status, cons, aggr, rest[0] if rest else ""))

words = [r[0] for r in rows]
got_c = lexize(words, "conservative")
got_a = lexize(words, "aggressive")

locked_fail, drift, locked_ok = [], [], 0
for word, status, cons, aggr, why in rows:
    ok = got_c[word] == cons and got_a[word] == aggr
    if status == "ok":
        if ok:
            locked_ok += 1
        else:
            locked_fail.append((word, cons, got_c[word], aggr, got_a[word]))
    elif not ok:
        drift.append((word, cons, got_c[word], aggr, got_a[word]))

for word, ec, gc, ea, ga in locked_fail:
    print(f"  FAIL {word}: conservative {ec!r} -> {gc!r}, aggressive {ea!r} -> {ga!r}")
for word, ec, gc, ea, ga in drift:
    print(f"  drift (unreviewed) {word}: {ec!r} -> {gc!r} / {ea!r} -> {ga!r}")

n_review = sum(1 for r in rows if r[1] == "review")
print(f"gold: {len(rows)} cases, {locked_ok} locked ok, {len(locked_fail)} locked FAILED, "
      f"{n_review} awaiting native-speaker review, {len(drift)} unreviewed drift")
if n_review:
    print(f"      -> {n_review} rows still say `review`. Until a Bangla speaker signs "
          f"them off,\n         this suite cannot claim the linguistics are correct.")
sys.exit(1 if locked_fail else 0)
