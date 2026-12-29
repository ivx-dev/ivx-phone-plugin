#!/usr/bin/env python3
"""The letters by which Nina's part compares names: apps/PhonePlugin/impl/NamesTable.hh, from Python's unicodedata.

    scripts/names_table.py > apps/PhonePlugin/impl/NamesTable.hh

Each letter of Latin, Greek and Cyrillic that is not its own plain form (a capital, a letter with a mark, two letters in
one) with its lower case, taken apart: the plain letters, each mark after its letter as a combining character. The presenter
links no Unicode library (neither ICU nor Qt), so it has this table of its own. Apache-2.0.
"""
import unicodedata

RANGES = [(0xA0, 0x24F), (0x370, 0x52F), (0x1E00, 0x1EFF)]   # Latin with its supplements, Greek and Cyrillic, Vietnamese

# Letters that Unicode does not take apart. The mark after them (a stroke, or the grapheme joiner, which shows nothing) is
# dropped with the marks, and keeps the letter apart from the plain one where the marks count.
JOINER = "\u034f"
OWN = {
    "ß": "s" + JOINER + "s", "æ": "a" + JOINER + "e", "œ": "o" + JOINER + "e", "þ": "t" + JOINER + "h", "ı": "i" + JOINER,
    "ŋ": "n" + JOINER, "ð": "d" + JOINER, "ø": "o\u0338", "ł": "l\u0335", "đ": "d\u0335", "ħ": "h\u0335", "ŧ": "t\u0335",
    "ẞ": "s" + JOINER + "s",
}


def taken_apart(c):
    if c == "\u00a0":
        return " "
    out = ""
    for x in unicodedata.normalize("NFKD", c):
        if x in OWN:
            out += OWN[x]
            continue
        low = x.lower()
        out += OWN.get(low) or unicodedata.normalize("NFKD", x.casefold())
    return out


def main():
    rows = []
    for first, last in RANGES:
        for n in range(first, last + 1):
            c = chr(n)
            if not (unicodedata.category(c).startswith("L") or n == 0xA0):
                continue
            to = taken_apart(c)
            if to != c:
                # Octal: three digits at most, so the letter after an escape is no part of it
                text = "".join(chr(b) if 0x20 <= b < 0x7F else f"\\{b:03o}" for b in to.encode())
                rows.append(f'{{0x{n:04X}, "{text}"}},')
    print("// Made by scripts/names_table.py from Unicode " + unicodedata.unidata_version + "; not changed by hand. Apache-2.0.")
    print("// Letters in lower case and taken apart, by code point: see the script.")
    print("#pragma once\n\nnamespace phone::names {\n")
    print("struct Letter { char32_t letter; const char* apart; };")
    print("constexpr Letter kLetters[] = {")
    line = "   "
    for r in rows:
        if len(line) + 1 + len(r) > 120:
            print(line)
            line = "   "
        line += " " + r
    print(line)
    print("};\n\n}  // namespace phone::names")


if __name__ == "__main__":
    main()
