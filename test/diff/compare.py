#!/usr/bin/env python3
"""Differential test: bn_cli (lucene-compat) vs the frozen Lucene oracle.

Only meaningful in the lucene-compat profile. The production profiles fold
conservatively, honour a protected-word list and correct Lucene's Khio typo, so
they are BY CONSTRUCTION not byte-comparable to Lucene -- a test expecting
otherwise would be wrong-headed.
"""
import re, subprocess, sys

ROOT = __file__.rsplit('/test/', 1)[0]

def java_str(raw: str) -> str:
    # Handles BOTH literal UTF-8 and \uXXXX escapes in the Java source.
    # Encoding to latin-1 with backslashreplace turns literals into escapes,
    # so unicode_escape then decodes uniformly. Decoding literals directly
    # would double-decode them into mojibake.
    t = raw.encode('latin-1', 'backslashreplace').decode('unicode_escape')
    # Java encodes supplementary characters as SURROGATE PAIRS. unicode_escape
    # leaves them as two lone surrogates, which are not valid text; round-trip
    # through UTF-16 to recombine them into the real codepoint.
    return t.encode('utf-16', 'surrogatepass').decode('utf-16')

src = open(f'{ROOT}/test/lucene/Analyze.java', encoding='utf-8').read()
block = src[src.index('static final String[][] CASES'):src.index('static void dump')]
cases = [(m.group(1), java_str(m.group(2)))
         for m in re.finditer(r'\{"([A-Za-z_0-9]+)",\s*"((?:[^"\\]|\\.)*)"\}', block)]

oracle: dict[str, list[str]] = {}
for ln in open(f'{ROOT}/test/lucene/golden/bengali-analyzer.txt', encoding='utf-8'):
    if not ln.startswith('LUC|6_analyzer|'):
        continue
    _, _, cid, _, term, *_ = ln.rstrip('\n').split('|')
    oracle.setdefault(cid, []).append(term)

# Lucene's StandardTokenizer can ALTER a token before any filter runs -- it
# drops a leading combining mark, so ্যঃ reaches the filters as যঃ. Comparing
# bn_cli (which treats the whole line as one token) against the assembled
# analyzer for such inputs is apples-to-oranges and would report a divergence
# that is really a tokenizer difference. Detect and report those separately.
tokenized: dict[str, list[str]] = {}
for ln in open(f'{ROOT}/test/lucene/golden/bengali-analyzer.txt', encoding='utf-8'):
    if ln.startswith('LUC|1_tokenizer|'):
        _, _, cid, _, term, *_ = ln.rstrip('\n').split('|')
        tokenized.setdefault(cid, []).append(term)

comparable, altered = [], []
for c, t in cases:
    if ' ' in t:
        continue
    toks = tokenized.get(c, [])
    (comparable if toks == [t] else altered).append((c, t))
single = comparable
res = subprocess.run([f'{ROOT}/bn_cli', '--profile', 'lucene-compat'],
                     input="\n".join(t for _, t in single) + "\n",
                     capture_output=True, text=True)
if res.returncode != 0:
    sys.exit(f"bn_cli failed: {res.stderr}")
out = res.stdout.splitlines()
# zip() would silently pair fewer rows and still report agree=N. A short read
# must be a failure, not invisible.
if len(out) != len(single):
    sys.exit(f"bn_cli returned {len(out)} lines for {len(single)} inputs")
if not single:
    sys.exit("no comparable cases -- the oracle or the exclusion logic broke")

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
if altered:
    print("\nexcluded -- Lucene's tokenizer alters these before any filter runs,")
    print("so the comparison would measure tokenization, not our port:")
    for cid, txt in altered:
        print(f"  {cid:<16}{txt!r:<16}-> tokenizer gives {tokenized.get(cid)}")
sys.exit(1 if differ else 0)
