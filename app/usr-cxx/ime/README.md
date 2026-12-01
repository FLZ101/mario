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
  app/usr-cxx/ime/mvp_baseline.c app/gui/libmario-ui/src/protocol.c \
  app/usr-cxx/ime/mario_probe.c -o /tmp/mario-pinyin-probe
```

Build Rime at the pinned revision with its host dependencies and then link the
API probe against that build. The following variables point to the source,
build, and dependency prefix:

```sh
cc -std=c11 -I"$RIME_SOURCE/src" -c app/usr-cxx/ime/rime_probe.c \
  -o /tmp/rime-probe.o
c++ /tmp/rime-probe.o "$RIME_BUILD/lib/librime.a" \
  -L"$RIME_PREFIX/usr/lib/x86_64-linux-gnu" \
  -Wl,-rpath-link,"$RIME_PREFIX/usr/lib/x86_64-linux-gnu" \
  -lyaml-cpp -lleveldb -lmarisa -lopencc -lpthread -lm -o /tmp/rime-probe
```

The Rime shared-data directory must contain the pinned Pinyin Simplified schema,
dictionary and its declared data dependencies. The retired MVP baseline uses a
generated map from `mozillazg/pinyin-data`'s `kMandarin_8105.txt` at commit
`056e333e26926c3f532519264ec32a6c71aafed2` (MIT). That generated map is no
longer vendored or packaged; create it outside the repository when reproducing
the historical benchmark:

```sh
python3 app/usr-cxx/ime/generate-pinyin-chars.py \
  /path/to/kMandarin_8105.txt /tmp/pinyin-chars.tsv
python3 app/usr-cxx/ime/benchmark.py \
  --mario-probe /tmp/mario-pinyin-probe \
  --dictionary /tmp/pinyin-chars.tsv \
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

The target build cross-builds pinned Rime sources and static dependencies for
Mario's i386 musl ABI. Keep the pinned source trees in
`app/usr-cxx/rime-sources` and Boost 1.83 headers in
`app/usr-cxx/boost-1.83.0`. The normal `make app` flow builds the C++ runtime,
Rime libraries, and GUI clients in dependency order.

```sh
make -C app/usr-cxx build-rime
```

Run `make -C app/usr build-cxx-runtime` first when invoking the Rime target
directly. Build outputs go to `app/usr-cxx/rime-build`. The source, dependency,
and build directories are ignored by Git; the target build uses these local
paths rather than `/tmp`.

`app/usr-cxx/rime.mk` tracks the static library outputs and toolchain
dependency. Its builder verifies the pinned revisions of librime, yaml-cpp,
LevelDB, marisa-trie, and OpenCC, then produces a stripped, statically linked
`rime-probe`. It disables logging, timestamp data, shared libraries, optional
plugins, tests, and OpenCC's Darts dictionary backend. It keeps Rime's normal
modules and threading enabled. LevelDB is built without Snappy, CRC32C, or
tcmalloc. No host shared library is linked into the target. The OpenCC 1.1.7
build uses bundled RapidJSON that triggers a const-member diagnostic with GCC
15, so the target build applies `-fpermissive` only to OpenCC.

The target probe is a historical API/performance smoke test and is not included
in the boot image. Production startup uses the deploy API from the already
linked target `librime` to compile the packaged source schema and dictionary
into `$HOME/.config/mario/rime/build`. The runtime package does not contain
precompiled prism, table, or schema files and does not invoke a host deployer.
It remains fully offline; first startup needs a writable home directory.

The probe's recorded QEMU self-test used precompiled data in a shared directory
and does not test the current first-run deployment path. Current runtime
generation is exercised through `gui_pinyin_engine_create` by
`tests/shell/gui-pinyin.test`.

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
`app/usr-cxx/ime/mvp_baseline.c` solely to reproduce the recorded ranking
baseline; its dictionary and license are not copied into the boot image.

Build the full application with the pinned source and target directories:

```sh
make app
```

When upgrading an existing MVP build, first run
`make -C app/gui/libmario-ui clean` so no MVP archive remains. The image
includes the raw schema, dictionary, required presets, and third-party notices
under `/usr/share/mario/rime` and `/usr/share/doc/mario-ime`. On first startup,
the WM uses the deployment API in its linked `librime` to generate the prism,
table, and compiled schema under `$HOME/.config/mario/rime/build`; later
startups reuse them. This does not rebuild Rime or require network access at
runtime. If initialization or schema deployment fails, the WM reports the
unavailable engine and continues routing ordinary Latin input.

Validate the packaged data and public adapter API with the focused shell tests:

```sh
make disk-image-vbe_1024x768
.venv/bin/python tests/lit_shell_test.py --smp 1 --jobs 1 \
  tests/shell/gui-pinyin.test tests/shell/rime-data-package.test
```

The package test checks the raw-source SHA-256 manifest, confirms compiled data
is absent from the image, and checks installed notices. The adapter test uses a
unique `/tmp`-backed `HOME`, verifies runtime generation, and keeps Rime user
data isolated from the image and other tests.
