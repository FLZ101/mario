# Mario Pinyin IME Notices

The Rime backend statically links the following pinned components:

- `librime` revision `492eec0fb6201fa0cf07fe0efd817398392525aa` (BSD-3-Clause).
- yaml-cpp 0.8.0 (MIT), LevelDB 1.23 (BSD-3-Clause), marisa-trie 0.2.6
  (BSD-2-Clause or LGPL-2.1-or-later), and OpenCC 1.1.7 (Apache-2.0).
- Boost 1.83 headers (BSL-1.0).

The packaged compiled Pinyin data is from `rime-pinyin-simp` revision
`52b9c75f085479799553f2499c4f4c611d618cdf` (Apache-2.0), with configuration
from `rime-prelude` revision `dd84abecc33f0b05469f1d744e32d2b60b3529e3`
(LGPL-3.0-or-later). Its dictionary is derived from Android Pinyin IME data.
The bundled license texts are in this directory.
