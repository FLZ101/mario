# Mario Rime Pinyin Data

This offline package contains the prebuilt Simplified Pinyin schema, prism,
and dictionary table used by the Mario Rime adapter. It deliberately omits
Rime deployment data and reverse-stroke dictionaries; the runtime opens the
compiled files read-only.

The schema and dictionary come from `rime-pinyin-simp` revision
`52b9c75f085479799553f2499c4f4c611d618cdf`. The dictionary is derived from
Android Pinyin IME data. The compiled schema also incorporates configuration
from `rime-prelude` revision `dd84abecc33f0b05469f1d744e32d2b60b3529e3`.
See `licenses/` for the notices for the data, Rime runtime, and its statically
linked dependencies.
