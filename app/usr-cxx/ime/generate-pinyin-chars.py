#!/usr/bin/env python3

import re
import sys
import unicodedata
from collections import defaultdict
from pathlib import Path


SOURCE_ENTRY = re.compile(r"^U\+([0-9A-F]+):\s+(\S+)\s+#\s+(\S+)")


def normalize(reading):
    decomposed = unicodedata.normalize("NFD", reading.lower())
    plain = []
    index = 0
    while index < len(decomposed):
        char = decomposed[index]
        if unicodedata.category(char) == "Mn":
            index += 1
            continue
        has_diaeresis = False
        next_index = index + 1
        while (
            next_index < len(decomposed)
            and unicodedata.category(decomposed[next_index]) == "Mn"
        ):
            has_diaeresis |= decomposed[next_index] == "\u0308"
            next_index += 1
        plain.append("v" if char == "u" and has_diaeresis else char)
        index += 1
    return "".join(plain)


def generate(source_path, target_path):
    characters = defaultdict(list)
    with source_path.open(encoding="utf-8") as source:
        for line in source:
            match = SOURCE_ENTRY.match(line)
            if not match:
                continue
            codepoint, reading, character = match.groups()
            pinyin = normalize(reading)
            if pinyin.isascii() and pinyin.isalpha():
                characters[pinyin].append((int(codepoint, 16), character))

    with target_path.open("w", encoding="utf-8", newline="\n") as target:
        for pinyin in sorted(characters):
            ranked = sorted(characters[pinyin])
            target.write(pinyin + "\t" + "".join(char for _, char in ranked) + "\n")


def main():
    if len(sys.argv) != 3:
        raise SystemExit(f"usage: {sys.argv[0]} SOURCE TARGET")
    generate(Path(sys.argv[1]), Path(sys.argv[2]))


if __name__ == "__main__":
    main()
