# Pinyin Engine Evaluation

This directory contains a repeatable host ranking benchmark and the Mario
cross-build/runtime probe. They never read or write personal Rime data.
`benchmark.py` gives each Rime run a fresh temporary user directory, with only
the schema selection needed for the test.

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
  tools/ime/mvp_baseline.c app/gui/libmario-ui/src/protocol.c \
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

## Mario Target Spike

The target spike cross-builds the pinned Rime source and its static
dependencies for Mario's i386 musl ABI. Build the project's C++ runtime first
with `make app`, then provide source directories laid out as
`$RIME_SOURCE_ROOT/librime` and `$RIME_SOURCE_ROOT/src/{yaml-cpp-0.8.0,leveldb-1.23,marisa-trie-0.2.6,OpenCC-ver.1.1.7}`. `BOOST_INCLUDE_DIR` must point to Boost 1.83 headers.

```sh
RIME_SOURCE_ROOT=/path/to/pinned-sources \
BOOST_INCLUDE_DIR=/path/to/boost_1_83_0 \
RIME_BUILD_ROOT=/tmp/mario-rime-target \
JOBS=2 bash tools/ime/build-rime-target.sh
```

The script rejects a non-pinned `librime` revision and produces a stripped,
statically linked `rime-probe`. It disables logging, timestamp data, shared
libraries, optional plugins, tests, and OpenCC's Darts dictionary backend. It
keeps Rime's normal modules and threading enabled. LevelDB is built without
Snappy, CRC32C, or tcmalloc. No host shared library is linked into the target.

The target package used for the runtime test contains only these prebuilt files:

- `default.yaml`
- `build/pinyin_simp.schema.yaml`
- `build/pinyin_simp.prism.bin`
- `build/pinyin_simp.table.bin`

Together they occupy 1,548,122 bytes. The target probe is 4,321,756 bytes after
stripping, for 5,869,878 bytes (5.60 MiB) total image growth before license
notices. The input schema's reverse-stroke lookup is not part of this package.
The table and compiled schema are derived from the pinned Pinyin Simplified
schema/dictionary; the packaged runtime does not need the raw dictionary or
the stroke dictionary.

Run the probe inside Mario with prebuilt shared data and a unique writable user
directory:

```sh
RIME_PROBE_SKIP_MAINTENANCE=1 \
RIME_SHARED_DIR=/usr/share/rime-data \
RIME_USER_DIR=/tmp/rime-probe-user \
/usr/bin/rime-probe --selftest
```

Do not run Rime deployment/maintenance in the target process: the target image
uses read-only prebuilt schema and dictionary data. The target self-test
checks `nihao` → `你好`, `xi'an` → `西安`, paging, backspace, selection, reset,
and the exact UTF-8 commit. It also reports initialization time, sampled
per-key latency, and the maximum sampled `VmRSS` in `/proc/self/status`.

Three fresh Mario QEMU runs of the recorded target build passed. Startup (API
setup through schema selection) measured 490–570 ms; initialization measured
30–40 ms; mean key processing was 4.2–5.0 ms with a 40–50 ms observed maximum;
sampled resident memory was 3,148 KiB in all three runs. These are QEMU samples,
not performance guarantees.
The Phase 6 guardrails are at most 8 MiB combined code/data growth, at most
8 MiB sampled RSS, at most 1 second startup, and at most 100 ms observed
per-key latency. Recheck them after application integration.

## Mario Application Adapter

The Rime engine implements the existing `gui_pinyin_engine_*` API and is the
only engine shipped in Mario. The old MVP implementation is retained under
`tools/ime/mvp_baseline.c` solely to reproduce the recorded ranking baseline;
its dictionary and license are not copied into the boot image.

Build the C runtime and C++ runtime before building Rime, then build the full
application with the pinned source and target directories:

```sh
make musl
make -C app/usr build-cxx-runtime
BOOST_INCLUDE_DIR=/path/to/boost_1_83_0 \
RIME_SOURCE_ROOT=/path/to/pinned-sources \
RIME_BUILD_ROOT=/path/to/mario-rime-target \
bash tools/ime/build-rime-target.sh
RIME_SOURCE_ROOT=/path/to/pinned-sources \
RIME_BUILD_ROOT=/path/to/mario-rime-target make app
```

When upgrading an existing MVP build, first run
`make -C app/gui/libmario-ui clean` so no MVP archive remains. The image
includes the prebuilt Rime schema, prism, dictionary table, and third-party
notices under `/usr/share/mario/rime` and `/usr/share/doc/mario-ime`; runtime
deployment and network downloads are not used. Rime's writable per-user state
lives under `$HOME/.config/mario/rime`. If initialization or schema selection
fails, the WM reports the unavailable engine and continues routing ordinary
Latin input.

Validate the packaged data and public adapter API with the focused shell tests:

```sh
make disk-image-vbe_1024x768
.venv/bin/python tests/lit_shell_test.py --smp 1 --jobs 1 \
  tests/shell/gui-pinyin.test tests/shell/rime-data-package.test
```

The package test checks the committed SHA-256 manifest and installed notices.
The adapter test uses a unique `/tmp`-backed `HOME` so Rime user data remains
isolated from the image and other tests.
