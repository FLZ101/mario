# Pinyin Engine Evaluation

This directory contains a repeatable, host-only ranking benchmark. It never
reads or writes personal Rime data. `benchmark.py` gives each Rime run a fresh
temporary user directory, with only the schema selection needed for the test.

## Pinned Evaluation Inputs

- `librime`: `492eec0fb6201fa0cf07fe0efd817398392525aa` (BSD-3-Clause in the
  pinned source tree).
- `rime-pinyin-simp`:
  `52b9c75f085479799553f2499c4f4c611d618cdf`; the schema and dictionary are
  Apache-2.0, with the dictionary derived from Android Pinyin IME.
- `rime-prelude`: `dd84abecc33f0b05469f1d744e32d2b60b3529e3`
  (LGPL-3.0-or-later).
- `rime-essay`: `e0519d0579722a0871efb68189272cba61a7350b`
  (LGPL-3.0-or-later); this supplies Rime's preset vocabulary during
  evaluation.
- `rime-data-stroke`: `65fdbbf2f9485cc907cb9a6d6b9210938a50f71e`
  (LGPL-3.0-or-later); the selected schema imports it for its reverse-lookup
  component.

The host build used Boost 1.83 (BSL-1.0), yaml-cpp 0.8 (MIT), LevelDB 1.23
(BSD-3-Clause), marisa-trie 0.2.6 (BSD-2-Clause or LGPL-2.1-or-later), OpenCC
1.1.7 (Apache-2.0), and Snappy 1.1.10 (BSD-3-Clause). This is an evaluation
manifest, not permission to bundle them: repeat the source/license audit for
the exact Mario target builds before packaging.

## Build Host Probes

Build the Mario engine probe with the project sources:

```sh
cc -std=gnu11 -Iapp/gui/libmario-ui/include \
  app/gui/libmario-ui/src/pinyin.c app/gui/libmario-ui/src/protocol.c \
  tools/ime/mario_probe.c -o /tmp/mario-pinyin-probe
```

Build Rime at the pinned revision with its host dependencies and then link the
API probe against that build. The following variables point to the source,
build, and dependency prefix:

```sh
cc -std=c11 -I"$RIME_SOURCE/src" -c tools/ime/rime_probe.c \
  -o /tmp/rime-probe.o
c++ /tmp/rime-probe.o "$RIME_BUILD/lib/librime.a" \
  -L"$RIME_PREFIX/usr/lib/x86_64-linux-gnu" \
  -Wl,-rpath-link,"$RIME_PREFIX/usr/lib/x86_64-linux-gnu" \
  -lyaml-cpp -lleveldb -lmarisa -lopencc -lpthread -lm -o /tmp/rime-probe
```

The Rime shared-data directory must contain the pinned Pinyin Simplified schema,
dictionary and its declared data dependencies. Run the fixed benchmark with:

```sh
python3 tools/ime/benchmark.py \
  --mario-probe /tmp/mario-pinyin-probe \
  --dictionary rd/assets/pinyin/pinyin-chars.tsv \
  --rime-probe /tmp/rime-probe \
  --shared-data-dir /path/to/rime/shared-data
```

Add `--enforce-gates` to fail unless Rime improves top-1 accuracy by at least 20
percentage points and places at least 90% of expected phrases in its top five.
The default reports measurements without changing the environment or failing
for a quality-gate miss.

## Host Gate Result

On 2026-12-01, this 159-entry curated suite scored the original engine at 20.8%
top-1 and 22.0% top-5. Pinned Rime scored 96.9% top-1 and 99.4% top-5, a 76.1
percentage-point top-1 improvement. This passes the Phase 5 quality threshold;
it is a fixed engineering benchmark, not a population-wide language study.
