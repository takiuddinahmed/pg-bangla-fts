#!/usr/bin/env python3
"""Differential test: bn_cli (lucene-compat) vs the frozen Lucene oracle.

Only meaningful in the lucene-compat profile. The production profiles fold
conservatively and guard stems at 4, so they are BY CONSTRUCTION not
byte-comparable to Lucene -- a test expecting otherwise would be wrong-headed.
"""
import re, subprocess, sys

ROOT = __file__.rsplit('/test/', 1)[0]

def java_str(raw: str) -> str:
    # Handles BOTH literal UTF-8 and \uXXXX escapes in the Java source.
    # Encoding to latin-1 with backslashreplace turns literals into escapes,
    # so unicode_escape then decodes uniformly. Decoding literals directly
    # would double-decode them into mojibake.
    return raw.encode('latin-1', 'backslashreplace').decode('unicode_escape')

src = open(f'{ROOT}/test/lucene/Analyze.java', encoding='utf-8').read()
block = src[src.index('static final String[][] CASES'):src.index('static void dump')]
cases = [(m.group(1), java_str(m.group(2)))
         for m in re.finditer(r'\{"([a-z_0-9]+)",\s*"((?:[^"\\]|\\.)*)"\}', block)]

oracle: dict[str, list[str]] = {}
for ln in open(f'{ROOT}/test/lucene/golden/bengali-analyzer.txt', encoding='utf-8'):
    if not ln.startswith('LUC|6_analyzer|'):
        continue
    _, _, cid, _, term, *_ = ln.rstrip('\n').split('|')
    oracle.setdefault(cid, []).append(term)

single = [(c, t) for c, t in cases if ' ' not in t]
res = subprocess.run([f'{ROOT}/bn_cli', '--profile', 'lucene-compat'],
                     input="\n".join(t for _, t in single) + "\n",
                     capture_output=True, text=True)
if res.returncode != 0:
    sys.exit(f"bn_cli failed: {res.stderr}")
out = res.stdout.splitlines()

print(f"{'case':<18}{'input':<14}{'lucene':<14}{'bn_cli':<14}verdict")
print("-" * 74)
agree = differ = 0
for (cid, txt), line in zip(single, out):
    _, kind, got = line.split('\t')
    exp = (oracle.get(cid) or ['<EMPTY>'])[0]
    if exp == '<EMPTY>':
        ok, shown = kind == 'STOPWORD', kind
    else:
        ok, shown = (kind == 'LEXEME' and got == exp), (got if kind == 'LEXEME' else kind)
    agree += ok
    differ += not ok
    print(f"{cid:<18}{txt:<14}{exp:<14}{shown:<14}{'ok' if ok else 'DIFFER'}")
print("-" * 74)
print(f"agree={agree}  differ={differ}")
sys.exit(1 if differ else 0)
