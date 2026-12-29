#!/usr/bin/env python3
"""Build lang/hsu_en.txt from the TR("key", "English") calls in app/.

Also checks that every key always has the same English text, and (with
--check) that every other lang/hsu_<code>.txt only uses known keys and
keeps each entry's printf placeholders in the same order as English.

Usage:
    python tools/gen_translations_en.py            # write hsu_en.txt
    python tools/gen_translations_en.py --check    # also lint the other languages
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SRC_DIRS = [ROOT / "app" / "src", ROOT / "app" / "include", ROOT / "app"]
OUT_DIR = ROOT / "lang"   # shipped as translations/ next to the EBOOT
LANGS = ["ja", "en", "fr", "es", "de", "it", "nl", "pt", "ru", "ko", "ch1", "ch2"]

# TR( "key" , <one or more adjacent C string literals> )
STR = r'(?:R"\((?:.|\n)*?\)"|"(?:[^"\\\n]|\\.)*")'   # raw R"(...)" or normal literal
TR_RE = re.compile(r'\bTR\s*\(\s*(' + STR + r')\s*,\s*((?:' + STR + r'\s*)+)\)', re.S)
PH_RE = re.compile(r'%(?:%|[-+ #0]*(?:\d+|\*)?(?:\.(?:\d+|\*))?(?:hh|h|ll|l|j|z|t|L)?[diouxXeEfFgGaAcspn])')


def c_unescape(lit: str) -> str:
    """Decode one C string literal body (no quotes) to text (UTF-8 aware)."""
    out = bytearray()
    i = 0
    b = lit.encode("utf-8")
    while i < len(b):
        c = b[i]
        if c != 0x5C:  # backslash
            out.append(c)
            i += 1
            continue
        i += 1
        e = chr(b[i])
        simple = {"n": 10, "t": 9, "r": 13, '"': 34, "'": 39, "\\": 92, "a": 7}
        if e in "uU":
            n = 4 if e == "u" else 8
            out += chr(int(b[i + 1:i + 1 + n], 16)).encode("utf-8")
            i += 1 + n
        elif e == "x":
            j = i + 1
            while j < len(b) and chr(b[j]) in "0123456789abcdefABCDEF":
                j += 1
            out.append(int(b[i + 1:j], 16) & 0xFF)
            i = j
        elif e in "01234567":
            j = i
            while j < len(b) and j < i + 3 and chr(b[j]) in "01234567":
                j += 1
            out.append(int(b[i:j], 8) & 0xFF)
            i = j
        elif e in simple:
            out.append(simple[e])
            i += 1
        else:
            out.append(b[i])
            i += 1
    return out.decode("utf-8", errors="replace")


def literals_to_text(blob: str) -> str:
    out = []
    for m in re.findall(STR, blob):
        out.append(m[3:-2] if m.startswith('R"(') else c_unescape(m[1:-1]))
    return "".join(out)


def file_escape(s: str) -> str:
    return s.replace("\\", "\\\\").replace("\n", "\\n").replace("|", "\\|")


def collect():
    entries = {}   # key -> (english, first location)
    conflicts = []
    seen_files = set()
    for d in SRC_DIRS:
        for p in sorted(list(d.glob("*.h")) + list(d.glob("*.cpp"))):
            if p in seen_files or p.name == "kfe_app_i18n.h":
                continue
            seen_files.add(p)
            text = p.read_text(encoding="utf-8", errors="replace")
            for m in TR_RE.finditer(text):
                key = c_unescape(m.group(1)[1:-1])
                eng = literals_to_text(m.group(2))
                line = text.count("\n", 0, m.start()) + 1
                loc = f"{p.relative_to(ROOT).as_posix()}:{line}"
                if key in entries and entries[key][0] != eng:
                    conflicts.append((key, entries[key], (eng, loc)))
                entries.setdefault(key, (eng, loc))
    return entries, conflicts


def unparsed_calls():
    """TR( call sites the regex could not read (would silently miss a key)."""
    bad = []
    for d in SRC_DIRS:
        for p in sorted(list(d.glob("*.h")) + list(d.glob("*.cpp"))):
            if p.name == "kfe_app_i18n.h":
                continue
            text = p.read_text(encoding="utf-8", errors="replace")
            ok = {m.start() for m in TR_RE.finditer(text)}
            for m in re.finditer(r'\bTR\s*\(', text):
                if m.start() not in ok:
                    bad.append(f"{p.relative_to(ROOT).as_posix()}:{text.count(chr(10), 0, m.start()) + 1}")
    return bad


SCALE_RE = re.compile(r"(?<!\\)\|\s*([0-9]*\.?[0-9]+)\s*$")


def parse_lang_file(path: pathlib.Path):
    """key -> (text, line, size multiplier). A trailing "|0.9" is the multiplier."""
    out = {}
    for n, raw in enumerate(path.read_text(encoding="utf-8-sig").splitlines(), 1):
        s = raw.strip()
        if not s or s.startswith("#") or "=" not in raw:
            continue
        k, v = raw.split("=", 1)
        scale = 1.0
        m = SCALE_RE.search(v)
        if m:
            scale = float(m.group(1))
            v = v[:m.start()].rstrip()
        v = v.replace("\\n", "\n").replace("\\|", "|").replace("\\\\", "\\")
        out[k.strip()] = (v, n, scale)
    return out


def main():
    entries, conflicts = collect()
    ok = True
    for loc in unparsed_calls():
        ok = False
        print(f"UNPARSED TR() call at {loc}")
    for key, (e1, l1), (e2, l2) in conflicts:
        ok = False
        print(f"CONFLICT {key}:\n  {l1}: {e1!r}\n  {l2}: {e2!r}")

    OUT_DIR.mkdir(exist_ok=True)
    lines = [
        "# Homebrew Sorter Ultimate - English UI text (also the template for translations)",
        "# Generated by tools/gen_translations_en.py from the TR() calls in app/.",
        "# Format: key=text   (\\n = line break; keep %s/%d placeholders in the same order)",
        "# Text too long to fit? End the line with |<size>, e.g. key=text|0.9 (90% size, 0.5-1.5).",
        "# A missing or blank entry shows the built-in English text.",
        "",
    ]
    for key in sorted(entries):
        lines.append(f"{key}={file_escape(entries[key][0])}")
    (OUT_DIR / "hsu_en.txt").write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\r\n")
    print(f"hsu_en.txt: {len(entries)} keys")

    if "--check" in sys.argv:
        for code in LANGS:
            if code == "en":
                continue
            p = OUT_DIR / f"hsu_{code}.txt"
            if not p.exists():
                print(f"MISSING {p.name}")
                ok = False
                continue
            tr = parse_lang_file(p)
            missing = sorted(set(entries) - set(tr))
            unknown = sorted(set(tr) - set(entries))
            def ph(s):
                return [x for x in PH_RE.findall(s) if x != "%%"]
            badph = [k for k in tr if k in entries and ph(tr[k][0]) != ph(entries[k][0])]
            badscale = [k for k in tr if not (0.5 <= tr[k][2] <= 1.5)]
            scaled = [f"{k}|{tr[k][2]:g}" for k in sorted(tr) if tr[k][2] != 1.0]
            if missing or unknown or badph or badscale:
                ok = False
            print(f"{p.name}: {len(tr)} keys, missing {len(missing)}, unknown {len(unknown)}, bad placeholders {len(badph)}")
            for k in missing[:20]:
                print(f"   missing: {k}")
            for k in unknown[:20]:
                print(f"   unknown: {k} (line {tr[k][1]})")
            for k in badscale:
                print(f"   size out of range 0.5-1.5: {k} (line {tr[k][1]})")
            if scaled:
                print(f"   resized: {', '.join(scaled)}")
            for k in badph:
                print(f"   placeholders: {k} (line {tr[k][1]}): {entries[k][0]!r} vs {tr[k][0]!r}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
