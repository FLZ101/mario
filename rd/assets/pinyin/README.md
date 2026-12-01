# Pinyin character data

`pinyin-chars.tsv` is a compact reverse map generated from the 8,105 common
Chinese characters in `mozillazg/pinyin-data`'s `kMandarin_8105.txt` at commit
`056e333e26926c3f532519264ec32a6c71aafed2`. Tone marks are removed, `ü` is
represented as `v`, and characters are grouped by reading. The upstream data
is distributed under the MIT license reproduced in `LICENSE-pinyin-data.txt`.
The generated map is retained only for reproducing the retired MVP ranking
baseline; it is not installed in Mario images. Regenerate it with
`python3 tools/generate-pinyin-chars.py SOURCE TARGET`.

Each UTF-8 line has a lowercase ASCII Pinyin key, a tab, and the characters with
that reading. The runtime treats this as a read-only candidate fallback; Mario's
phrase entries provide preferred word-level candidates and common-character
ranking.
