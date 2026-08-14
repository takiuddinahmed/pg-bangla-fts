#!/usr/bin/env python3
"""
pg_bangla_fts rule pipeline.

    extract   vendor/lucene/*.java  ->  rules/*.tsv        (run rarely, output committed)
    validate  rules/*.tsv           ->  pass/fail
    generate  rules/*.tsv           ->  src/core/*_table.h (output committed)
    check     regenerate into memory and diff against committed artifacts (CI)

Rules are EXTRACTED from the vendored Lucene sources rather than transcribed.
Hand-copying 105 Bengali suffixes is exactly where silent corruption enters, and
a mistake there would be invisible in review and fatal in production.

Only the SIMPLE fold rules live in data. Four normalization rules -- Khio,
Ja Phala, Ba Phalaa, Visarga -- are context-sensitive (lookahead, lookbehind,
position and length predicates, and in two cases gemination) and cannot be
expressed as a codepoint table. They are hand-written C, covered by test
vectors. See docs/findings/003-rule-shape.md.

Python is a BUILD-TIME-ONLY dependency: generated headers are committed and
shipped, so building the extension never requires Python.
"""

from __future__ import annotations

import argparse
import re
import sys
import unicodedata
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
VENDOR = ROOT / "vendor" / "lucene"
RULES = ROOT / "rules"
CORE = ROOT / "src" / "core"

# Codepoints handled by context-sensitive C, deliberately excluded from the table.
CONTEXT_SENSITIVE = {
    0x0995: "Khio (ka + hoshonto + i-kar)",
    0x09AF: "Ja Phala",
    0x09AC: "Ba Phalaa",
    0x0983: "Visarga",
}

# Conservative folds only unify spelling variants of the SAME word. Everything
# else merges distinct words to buy recall, and is therefore aggressive-only.
# This tiering is our editorial judgement, not Lucene's -- Lucene applies all of
# them unconditionally, which is what the `lucene-compat` profile reproduces.
CONSERVATIVE = {0x0981, 0x0999, 0x09A3, 0x09CE}

BENGALI_BLOCK = range(0x0980, 0x0A00)


def die(msg: str) -> None:
    print(f"error: {msg}", file=sys.stderr)
    sys.exit(1)


def cps(s: str) -> str:
    return " ".join(f"{ord(c):04X}" for c in s)


def name(cp: int) -> str:
    try:
        return unicodedata.name(chr(cp))
    except ValueError:
        return "?"


# --------------------------------------------------------------------------
# extract
# --------------------------------------------------------------------------

def extract_folds() -> list[dict]:
    """Parse the switch in BengaliNormalizer.normalize().

    Simple cases look like one of:
        case '\\u09C0':  s[i] = '\\u09BF'; break;          -> map
        case '\\u0981':  len = delete(s, i, len); i--;     -> del
        case '\\u09B6':
        case '\\u09B7':  s[i] = '\\u09B8'; break;          -> shared body, 2 rules
    """
    src = (VENDOR / "BengaliNormalizer.java").read_text(encoding="utf-8")
    body = src[src.index("switch (s[i])"):src.rindex("return len;")]

    # Split into case-groups: consecutive `case 'X':` labels then a body.
    chunks = re.split(r"(?m)^\s*(case '\\u([0-9A-Fa-f]{4})':|default:)", body)
    rules: list[dict] = []
    pending: list[int] = []

    # re.split with 2 groups yields [pre, label, hex, text, label, hex, text, ...]
    it = iter(chunks[1:])
    for label, hexcp, text in zip(it, it, it):
        if label.strip() == "default:":
            break
        cp = int(hexcp, 16)
        pending.append(cp)
        stripped = text.strip()
        if not stripped:
            continue  # fall-through label, e.g. case 09B6 followed by case 09B7

        if cp in CONTEXT_SENSITIVE:
            pending.clear()
            continue

        m_map = re.search(r"s\[i\]\s*=\s*'\\u([0-9A-Fa-f]{4})'", text)
        m_del = re.search(r"len\s*=\s*delete\(s,\s*i,\s*len\)", text)
        for c in pending:
            if m_map:
                rules.append({"action": "map", "src": c,
                              "dst": int(m_map.group(1), 16)})
            elif m_del:
                rules.append({"action": "del", "src": c, "dst": None})
            else:
                die(f"U+{c:04X}: body matched neither map nor delete:\n{text[:200]}")
        pending.clear()

    return sorted(rules, key=lambda r: r["src"])


def extract_suffixes() -> list[tuple[int, str]]:
    """Parse the cascading if-blocks in BengaliStemmer.stem().

        if (len > 9 && (endsWith(buffer, len, "...") || ...)) return len - 8;
    """
    src = (VENDOR / "BengaliStemmer.java").read_text(encoding="utf-8")
    out: list[tuple[int, str]] = []
    pat = re.compile(
        r"if\s*\(?\(?len\s*>\s*(\d+)\)?\s*&&\s*\((.*?)\)\)\s*return\s+len\s*-\s*(\d+);",
        re.S,
    )
    for m in pat.finditer(src):
        guard, blob, strip = int(m.group(1)), m.group(2), int(m.group(3))
        # Lucene's own guard is uniformly `len > strip + 1`, i.e. >=2 remain.
        if guard != strip + 1:
            die(f"unexpected guard: len > {guard} for a {strip}-char strip. "
                "Lucene's uniform `strip + 1` assumption no longer holds; "
                "docs/findings/003-rule-shape.md must be revisited.")
        for s in re.findall(r'endsWith\(buffer,\s*len,\s*"([^"]+)"\)', blob):
            out.append((strip, s))

    # Lucene 9.11.1 lists তে twice in the 2-strip group (BengaliStemmer.java
    # lines 134 and 148). It is behaviourally harmless -- the || chain
    # short-circuits, so the second test is dead code -- but carrying it into
    # our table would mean a wasted comparison per token and would make the
    # rule count a lie. Dedupe here and report it; the validator stays strict so
    # any FUTURE duplicate still fails loudly rather than being silently eaten.
    seen: set[tuple[int, str]] = set()
    deduped: list[tuple[int, str]] = []
    dropped: list[tuple[int, str]] = []
    for item in out:
        if item in seen:
            dropped.append(item)
            continue
        seen.add(item)
        deduped.append(item)
    for strip, s in dropped:
        print(f"  note: dropped duplicate suffix {s!r} from the {strip}-strip "
              f"group (redundant in upstream Lucene, behaviourally inert)")
    return deduped


def cmd_extract() -> None:
    RULES.mkdir(exist_ok=True)

    folds = extract_folds()
    lines = [
        "# pg_bangla_fts orthographic folding -- SIMPLE rules only.",
        "#",
        "# GENERATED by tools/genrules.py extract. Do not hand-edit.",
        "# Derived from vendor/lucene/BengaliNormalizer.java (Apache-2.0); see NOTICE.",
        "#",
        "# The 4 context-sensitive rules (Khio, Ja Phala, Ba Phalaa, Visarga) are NOT",
        "# here -- they need lookahead/lookbehind/position/length predicates and",
        "# gemination, and are hand-written in src/core/bn_fold.c.",
        "#",
        "# Tiering is OUR judgement, not Lucene's: Lucene applies all of these",
        "# unconditionally, which is what the lucene-compat profile reproduces.",
        "# conservative = unifies spelling variants of the same word.",
        "# aggressive   = also merges distinct words, trading precision for recall.",
        "#",
        "# action\tsrc\tdst\ttier\tcomment",
    ]
    for r in folds:
        tier = "conservative" if r["src"] in CONSERVATIVE else "aggressive"
        dst = f"{r['dst']:04X}" if r["dst"] is not None else "-"
        note = (f"{name(r['src'])} -> {name(r['dst'])}" if r["dst"] is not None
                else f"delete {name(r['src'])}")
        lines.append(f"{r['action']}\t{r['src']:04X}\t{dst}\t{tier}\t{note}")
    (RULES / "fold.tsv").write_text("\n".join(lines) + "\n", encoding="utf-8")

    sufs = extract_suffixes()
    slines = [
        "# pg_bangla_fts suffix-stripping rules.",
        "#",
        "# GENERATED by tools/genrules.py extract. Do not hand-edit.",
        "# Derived from vendor/lucene/BengaliStemmer.java (Apache-2.0); see NOTICE.",
        "#",
        "# Selection semantics (docs/findings/003-rule-shape.md §5): at most one rule",
        "# fires; groups are tried longest-strip-first; within a group first match",
        "# wins; units are CODEPOINTS, never bytes or grapheme clusters.",
        "#",
        "# The minimum-stem-length guard is a PROFILE setting, not a per-rule one:",
        "# lucene-compat keeps Lucene's 2, conservative and aggressive use 4.",
        "#",
        "# strip\tsuffix\tcodepoints",
    ]
    for strip, s in sufs:
        slines.append(f"{strip}\t{s}\t{cps(s)}")
    (RULES / "suffixes.tsv").write_text("\n".join(slines) + "\n", encoding="utf-8")

    print(f"rules/fold.tsv      {len(folds)} simple rules "
          f"({sum(1 for r in folds if r['src'] in CONSERVATIVE)} conservative, "
          f"{sum(1 for r in folds if r['src'] not in CONSERVATIVE)} aggressive)")
    print(f"                    {len(CONTEXT_SENSITIVE)} context-sensitive rules excluded "
          "(hand-written C)")
    print(f"rules/suffixes.tsv  {len(sufs)} suffixes")


# --------------------------------------------------------------------------
# load + validate
# --------------------------------------------------------------------------

def read_tsv(path: Path) -> list[list[str]]:
    if not path.exists():
        die(f"{path.relative_to(ROOT)} missing - run `genrules.py extract` first")
    rows = []
    for ln in path.read_text(encoding="utf-8").splitlines():
        if ln.startswith("#") or not ln.strip():
            continue
        rows.append(ln.split("\t"))
    return rows


def cmd_validate() -> int:
    errs: list[str] = []

    folds = read_tsv(RULES / "fold.tsv")
    seen: dict[int, int] = {}
    for i, row in enumerate(folds, 1):
        action, s, d, tier = row[0], row[1], row[2], row[3]
        cp = int(s, 16)
        if action not in ("map", "del"):
            errs.append(f"fold line {i}: unknown action {action!r}")
        if tier not in ("conservative", "aggressive"):
            errs.append(f"fold line {i}: unknown tier {tier!r}")
        if cp in seen:
            errs.append(f"fold: U+{cp:04X} defined twice (lines {seen[cp]}, {i})")
        seen[cp] = i
        if cp in CONTEXT_SENSITIVE:
            errs.append(f"fold: U+{cp:04X} is context-sensitive and must not be "
                        "in the table")
        if action == "map":
            if d == "-":
                errs.append(f"fold line {i}: map with no destination")
            elif int(d, 16) == cp:
                errs.append(f"fold line {i}: U+{cp:04X} maps to itself")
        elif d != "-":
            errs.append(f"fold line {i}: del must have destination '-'")
        if cp not in BENGALI_BLOCK:
            errs.append(f"fold line {i}: U+{cp:04X} outside the Bengali block")

    sufs = read_tsv(RULES / "suffixes.tsv")
    by_group: dict[int, list[str]] = {}
    for i, row in enumerate(sufs, 1):
        strip, suffix, declared = int(row[0]), row[1], row[2]
        # THE check that matters: declared length must equal actual CODEPOINT
        # length. A byte/codepoint confusion here corrupts every stem silently.
        if len(suffix) != strip:
            errs.append(f"suffix line {i}: {suffix!r} has {len(suffix)} codepoints "
                        f"but is declared in the {strip}-strip group")
        if cps(suffix) != declared:
            errs.append(f"suffix line {i}: codepoint column disagrees with the "
                        f"suffix text ({declared} vs {cps(suffix)})")
        by_group.setdefault(strip, []).append(suffix)

    for strip, items in by_group.items():
        dupes = {x for x in items if items.count(x) > 1}
        for d in dupes:
            errs.append(f"suffix group {strip}: {d!r} appears more than once")

    # Cross-group shadowing is NOT an error: groups are tried longest-first, so a
    # short suffix stays reachable for words that do not match a longer one.
    # Within a group all suffixes share a length, so the only possible shadowing
    # is exact duplication, already checked above.

    if errs:
        for e in errs:
            print(f"  FAIL {e}", file=sys.stderr)
        print(f"\n{len(errs)} validation error(s)", file=sys.stderr)
        return 1

    print(f"validate: OK  {len(folds)} fold rules, {len(sufs)} suffixes in "
          f"{len(by_group)} groups")
    return 0


# --------------------------------------------------------------------------
# generate
# --------------------------------------------------------------------------

BANNER = """/* GENERATED by tools/genrules.py -- DO NOT EDIT.
 *
 * Regenerate with:  python3 tools/genrules.py generate
 * Source of truth:  rules/{src}
 *
 * Derived from Apache Lucene (Apache License 2.0). This generated file remains
 * derived material and carries those obligations; see NOTICE at the repo root.
 */
"""


def gen_fold() -> str:
    rows = read_tsv(RULES / "fold.tsv")
    out = [BANNER.format(src="fold.tsv"), "#ifndef BN_FOLD_TABLE_H",
           "#define BN_FOLD_TABLE_H", "", "#include <stdint.h>", "",
           "/* dst == 0 means: delete this codepoint. */",
           "typedef struct { uint32_t src; uint32_t dst; uint8_t aggressive_only; }",
           "        bn_fold_rule;", "",
           f"#define BN_FOLD_RULE_COUNT {len(rows)}", "",
           "static const bn_fold_rule bn_fold_rules[BN_FOLD_RULE_COUNT] = {"]
    for action, s, d, tier, *rest in rows:
        dst = "0x0000" if action == "del" else f"0x{d}"
        agg = 1 if tier == "aggressive" else 0
        note = rest[0] if rest else ""
        out.append(f"    {{ 0x{s}, {dst}, {agg} }},  /* {note} */")
    out += ["};", "", "#endif /* BN_FOLD_TABLE_H */"]
    return "\n".join(out) + "\n"


def gen_stem() -> str:
    rows = read_tsv(RULES / "suffixes.tsv")
    groups: dict[int, list[str]] = {}
    for strip, suffix, _ in rows:
        groups.setdefault(int(strip), []).append(suffix)

    out = [BANNER.format(src="suffixes.tsv"), "#ifndef BN_STEM_TABLE_H",
           "#define BN_STEM_TABLE_H", "", "#include <stdint.h>", "",
           "/* Suffixes are stored as UTF-32 codepoint arrays, NOT bytes: the",
           " * selection semantics are defined in codepoints and a byte-based",
           " * comparison would silently mis-strip. */", "",
           f"#define BN_STEM_MAX_STRIP {max(groups)}", ""]

    flat: list[tuple[int, list[int]]] = []
    for strip in sorted(groups, reverse=True):
        for s in groups[strip]:
            flat.append((strip, [ord(c) for c in s]))

    out.append("typedef struct { uint8_t strip; const uint32_t *cp; } bn_stem_rule;")
    out.append("")
    for i, (strip, cparr) in enumerate(flat):
        lit = ", ".join(f"0x{c:04X}" for c in cparr)
        out.append(f"static const uint32_t bn_sfx_{i}[{strip}] = {{ {lit} }};")
    out += ["", f"#define BN_STEM_RULE_COUNT {len(flat)}", "",
            "/* Ordered longest-strip-first. Selection stops at the first match. */",
            "static const bn_stem_rule bn_stem_rules[BN_STEM_RULE_COUNT] = {"]
    for i, (strip, cparr) in enumerate(flat):
        txt = "".join(chr(c) for c in cparr)
        out.append(f"    {{ {strip}, bn_sfx_{i} }},  /* {txt} */")
    out += ["};", "", "#endif /* BN_STEM_TABLE_H */"]
    return "\n".join(out) + "\n"


def gen_stop() -> str:
    """Emit the RAW stopwords, not pre-folded ones.

    Folding is profile-dependent, so pre-folding here would mean either two
    tables or a second implementation of the fold rules in Python. A second
    implementation is the thing most likely to drift from the C one, so instead
    the set is folded once at init time by the same C code that folds documents.
    """
    words = []
    for ln in (VENDOR / "stopwords.txt").read_text(encoding="utf-8").splitlines():
        ln = ln.strip()
        if not ln or ln.startswith("#") or ln.startswith("|"):
            continue
        words.append(ln)
    # Savoy's list contains 3 exact duplicates (করে, ছিল, আছে) in 119 entries.
    # Harmless in a set, but carrying them would inflate the table and make the
    # count a lie. Dedupe, preserving first-seen order, and report.
    seen: set[str] = set()
    unique: list[str] = []
    for w in words:
        if w in seen:
            print(f"  note: dropped duplicate stopword {w!r} "
                  "(redundant in the upstream list)")
            continue
        seen.add(w)
        unique.append(w)
    words = unique

    longest = max(len(w) for w in words)
    out = [BANNER.format(src="../vendor/lucene/stopwords.txt"),
           "#ifndef BN_STOP_TABLE_H", "#define BN_STOP_TABLE_H", "",
           "#include <stdint.h>", "",
           "/* Raw, UNFOLDED stopwords as UTF-32. They are folded at init by the",
           " * same code that folds documents -- see gen_stop() for why. */", "",
           f"#define BN_STOP_COUNT {len(words)}",
           f"#define BN_STOP_MAX_CP {longest}", ""]
    for i, w in enumerate(words):
        lit = ", ".join(f"0x{ord(c):04X}" for c in w)
        out.append(f"static const uint32_t bn_stop_{i}[{len(w)}] = {{ {lit} }};")
    out += ["", "typedef struct { uint8_t len; const uint32_t *cp; } bn_stop_word;", "",
            "static const bn_stop_word bn_stop_words[BN_STOP_COUNT] = {"]
    for i, w in enumerate(words):
        out.append(f"    {{ {len(w)}, bn_stop_{i} }},  /* {w} */")
    out += ["};", "", "#endif /* BN_STOP_TABLE_H */"]
    return "\n".join(out) + "\n"


def gen_protect() -> str:
    """Hand-curated words that must never be stemmed.

    Not extracted from Lucene -- our own editorial list, mirroring Lucene's
    stemExclusionSet concept. Stored raw and folded at init, exactly like the
    stopwords, so there is one fold implementation rather than two.
    """
    words = []
    for ln in (RULES / "protected.txt").read_text(encoding="utf-8").splitlines():
        ln = ln.split("#")[0].strip()
        if ln:
            words.append(ln)
    if len(set(words)) != len(words):
        die("duplicate entries in rules/protected.txt")
    longest = max((len(w) for w in words), default=1)

    out = [BANNER.format(src="protected.txt"),
           "#ifndef BN_PROTECT_TABLE_H", "#define BN_PROTECT_TABLE_H", "",
           "#include <stdint.h>", "",
           "/* Raw, UNFOLDED. Folded at init by the same code that folds",
           " * documents -- see gen_protect() for why. */", "",
           f"#define BN_PROTECT_COUNT {len(words)}",
           f"#define BN_PROTECT_MAX_CP {longest}", ""]
    for i, w in enumerate(words):
        lit = ", ".join(f"0x{ord(c):04X}" for c in w)
        out.append(f"static const uint32_t bn_prot_{i}[{len(w)}] = {{ {lit} }};")
    out += ["", "typedef struct { uint8_t len; const uint32_t *cp; } bn_protect_word;", "",
            "static const bn_protect_word bn_protect_words[BN_PROTECT_COUNT] = {"]
    for i, w in enumerate(words):
        out.append(f"    {{ {len(w)}, bn_prot_{i} }},  /* {w} */")
    out += ["};", "", "#endif /* BN_PROTECT_TABLE_H */"]
    return "\n".join(out) + "\n"


def gen_version() -> str:
    """A content hash of every input that affects indexed output.

    Deliberately derived, not hand-maintained: a human-updated version string
    gets forgotten exactly when it matters, and the consequence here is an index
    silently built under different linguistics than it is queried with.
    """
    import hashlib
    h = hashlib.sha256()
    for name in ("fold.tsv", "suffixes.tsv", "protected.txt"):
        h.update((RULES / name).read_bytes())
    h.update((VENDOR / "stopwords.txt").read_bytes())
    digest = h.hexdigest()[:16]

    return (BANNER.format(src="fold.tsv + suffixes.tsv + protected.txt + stopwords.txt")
            + "#ifndef BN_RULES_VERSION_H\n#define BN_RULES_VERSION_H\n\n"
            + "/* Changes whenever ANY rule input changes. A change here means\n"
            + " * indexed output may differ and dependent indexes need REINDEX. */\n"
            + f'#define BN_RULES_VERSION "{digest}"\n\n'
            + "#endif /* BN_RULES_VERSION_H */\n")


ARTIFACTS = {
    "bn_fold_table.h": gen_fold,
    "bn_rules_version.h": gen_version,
    "bn_protect_table.h": gen_protect,
    "bn_stem_table.h": gen_stem,
    "bn_stop_table.h": gen_stop,
}


def cmd_generate() -> None:
    CORE.mkdir(parents=True, exist_ok=True)
    for fname, fn in ARTIFACTS.items():
        (CORE / fname).write_text(fn(), encoding="utf-8")
        print(f"wrote src/core/{fname}")


def cmd_check() -> int:
    bad = 0
    for fname, fn in ARTIFACTS.items():
        path = CORE / fname
        if not path.exists():
            print(f"  FAIL src/core/{fname} missing", file=sys.stderr)
            bad += 1
            continue
        if path.read_text(encoding="utf-8") != fn():
            print(f"  FAIL src/core/{fname} is stale - run "
                  "`python3 tools/genrules.py generate`", file=sys.stderr)
            bad += 1
    if bad:
        return 1
    print(f"check: OK  {len(ARTIFACTS)} generated artifacts match rules/")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command",
                    choices=["extract", "validate", "generate", "check", "all"])
    cmd = ap.parse_args().command

    if cmd == "extract":
        cmd_extract()
        return 0
    if cmd == "validate":
        return cmd_validate()
    if cmd == "generate":
        if cmd_validate() != 0:
            die("refusing to generate from invalid rules")
        cmd_generate()
        return 0
    if cmd == "check":
        return cmd_check()
    if cmd == "all":
        cmd_extract()
        if cmd_validate() != 0:
            return 1
        cmd_generate()
        return cmd_check()
    return 0


if __name__ == "__main__":
    sys.exit(main())
