# Test Suite Simplification and Speedup Plan

## Goal

Substantially reduce end-to-end test execution time and maintenance complexity
across `tests/gui/`, `tests/shell/`, `tests/tty/`, and `tests/net/` without
losing essential user-visible or kernel/compositor regression coverage, while
bringing older fixtures into compliance with the repository's `AGENTS.md` test
guidelines.

## Current Bottleneck Analysis

### 1. Fixed Host-Side Delays and Per-Input Serial Probes (`tests/lit_gui_test.py`)

- **Unconditional `SCREEN_SETTLE_DELAY = 1.0`s on every visual check**:
  `tests/lit_gui_test.py` sleeps `1.0`s before *every* `GUI-CHECK-SCREEN`,
  `GUI-CHECK-RECT`, `GUI-CHECK-RECTS`, `GUI-CHECK-SCREEN-RECT`,
  `GUI-CHECK-DIFFERENT`, and `GUI-CHECK-MATCH`. Across `638` `GUI-CHECK-*`
  directives in `tests/gui/*.test`, that injects **638 seconds (~10.6 minutes)**
  of pure unconditional host sleep even when the expected pixels are already on
  screen.
- **Eager frame-counter serial roundtrips (`track_frames`)**:
  Whenever a fixture contains *any* `GUI-WAIT-FRAME:` or `GUI-MOUSE-CLICK:`,
  `track_frames` is enabled for the entire file. Every `GUI-MOUSE-MOVE`,
  `GUI-MOUSE-POSITION`, `GUI-MOUSE-BUTTON`, `GUI-MOUSE-WHEEL`, `GUI-SEND-KEY`,
  `GUI-SEND-KEYS`, and `GUI-TYPE` then sends a serial shell probe to read
  `/tmp/mario-wm.frame` before injecting QMP input—even when the next directive
  is *not* `GUI-WAIT-FRAME:`. Relative PS/2 pointer chains (`358`
  `GUI-MOUSE-MOVE:` directives) pay 5–9 serial roundtrips just to move the
  cursor across the screen.

### 2. Redundant QEMU Boots, WM Restarts, and Rime Rebuilds

- **Killing init's dormant `mario-wm` only to restart `mario-wm`**:
  Only `10` of `102` GUI fixtures opt into `INIT-WM: keep`. In the other `92`
  fixtures, `stop_init_window_manager()` polls with `sleep 1` until
  `/tmp/mario-wm.started` appears, sends `SIGTERM`, polls with `sleep 1` until
  it exits, and then `50` of those fixtures immediately launch an unmodified
  production `/usr/bin/mario-wm` again.
- **Repeated cold Rime dictionary compilation**:
  `9` `wm-pinyin-ime-*.test` fixtures mount `/dev/hdc3` and set `HOME=` to an
  empty directory, forcing `mario-wm` / `librime` to compile
  `pinyin_simp.{schema.yaml,prism.bin,table.bin}` from scratch in `8` fixtures
  where Rime table generation is not under test (only
  `tests/gui/wm-pinyin-ime-indicator.test` tests user-dir Rime generation).
- **46 micro-fixtures in `tests/shell/*.test` (<= 8 non-comment lines)**:
  Nearly half of the `105` shell fixtures boot a dedicated QEMU VM, mount root,
  `switch_root` into `/dev/hdc5`, run a single sub-second C/C++ unit binary or
  trivial applet check, and halt (`7` `cxx-*.test`, `8` `gui-*.test` unit
  binaries, `6` `fltk-*.test`, `7` `pthread*.test`, `12` `toybox.*.test`).
- **Sequential `net-test` execution**:
  `Makefile.run.mk` runs all `7` `tests/net/*.py` QEMU suites strictly
  serially even though user-net QEMU instances can run concurrently or share a
  booted guest session for userland tool checks.

### 3. Over-Iterated Multi-Cycle and Synthetic GUI Stress Fixtures

- **`tests/gui/wm-many-windows.test` (`511` lines, ~355s)**:
  Uses `177` relative `GUI-MOUSE-MOVE:` steps, `89` clicks, and `95`
  `GUI-CHECK-*` barriers to sweep intermediate taskbar pages across four
  separate phases (`initial`, `growth`, `recovered`, `post-large`).
- **`tests/gui/gui-stress.test` (`290` lines) & `tests/gui/wm-capacity-stress.test` (`255` lines)**:
  Repeat 3+ near-identical move/resize/VT-switch/fullscreen/close cycles using
  multi-step relative PS/2 moves with `GUI-WAIT-FRAME:` after every `127`px
  chunk, heavily duplicating coverage already exercised in milliseconds by
  `tests/shell/gui-wm-busy.test`.
- **`tests/gui/gui-drawing-performance.test` (`140` lines)**:
  Sequentially spawns `16` real `terminal` processes with `sleep 1` readiness
  loops (`16`+ seconds of spawn overhead) when `16`-window compositor damage
  scaling is already unit-tested in `gui-wm-busy.exe` and `4`–`6` live
  terminals suffice to verify peer isolation.
- **`tests/gui/wm-window-lifecycle.test` (`37` lines, `TIMEOUT: 180`)**:
  Sequentially creates `40` sibling windows, kills/restarts `mario-desktop`,
  mutates them, and then creates `40` independent client connections in a live
  QEMU GUI session.
- **`tests/gui/terminal-tmux-fullscreen.test` (`242` lines)**:
  Duplicates interactive `vim` and `nano` file-editing flows already covered by
  `tests/gui/terminal-tmux-apps.test`, on top of three fullscreen reflow cycles.
- **Coarse `sleep 1` polling (`461` occurrences in `tests/gui/*.test`)**:
  Shell loops polling logs/files at `1`s granularity add `0.5`–`1.0`s of idle
  latency per wait step.

---

## Phased Execution Plan

### Phase 1: Harness Fast-Paths in `tests/lit_gui_test.py` (Zero Coverage Loss)

1. **Poll-first visual matching instead of unconditional `1.0`s pre-sleep**:
   - For positive assertions (`GUI-CHECK-RECT`, `GUI-CHECK-RECTS`,
     `GUI-CHECK-SCREEN`, `GUI-CHECK-SCREEN-RECT`), capture and test immediately
     (or after a short `0.05`s yield) and retry up to `VISUAL_CHECK_TIMEOUT`
     (`5.0`s) on mismatch.
   - Retain `SCREEN_SETTLE_DELAY` (`1.0`s) *only* for stability/negative checks
     (`GUI-CHECK-DIFFERENT`, `GUI-CHECK-MATCH`) where checking too early could
     observe a pre-transition frame and pass spuriously.
2. **Lazy frame-counter snapshots**:
   - In `_run_test_locked()`, inspect the next action before calling
     `snapshot_guest_frame_counter()`. Only probe `/tmp/mario-wm.frame` before
     an input directive when the immediately following directive is
     `GUI-WAIT-FRAME:` (and inside `send_mouse_click`), eliminating hundreds of
     serial roundtrips on intermediate `GUI-MOUSE-MOVE:` and `GUI-SEND-KEY:`
     actions.
3. **Sub-second polling in `stop_init_window_manager()`**:
   - Change `sleep 1` to `sleep 0.1` in `stop_init_window_manager()` so
     non-`INIT-WM: keep` fixtures stop losing `1`–`2`s before the test starts.
4. **Update harness unit tests**:
   - Add/adjust unit coverage in `tests/test_lit_gui_parser.py` (and runner
     helpers) to verify lazy `frame_baseline` tracking still rejects
     `GUI-WAIT-FRAME:` without a preceding input directive.

**Expected impact**: ~40–55% wall-clock reduction across the entire `gui-test`
suite without touching a single `.test` assertion.

---

### Phase 2: Simplify the Slowest Individual GUI Fixtures

1. **`tests/gui/wm-many-windows.test` (~355s -> target <45s)**:
   - Switch from `177` relative `GUI-MOUSE-MOVE:` steps to `GUI-MOUSE-POSITION:`
     (taskbar layout/paging hit-testing is an explicit `AGENTS.md` exception
     for absolute coordinates).
   - Keep each distinct behavioral transition once instead of sweeping all
     intermediate pages four times:
     - `initial` (18 windows, Pages `0..2`): verify Page 0 (`term1`, `term2`,
       `win0`), `>` to Page 1, `>` to Page 2 (disabled `NEXT`), `Alt+Tab` +
       `Super+W` close.
     - `growth` (44 windows): verify busy-peer survival + last-page growth
       focus (`win40`) without stepping backward and forward through all 6
       pages.
     - `recovered` (>64 KiB 300-window shell restart): verify replacement
       `mario-desktop` lands on Page 42 (`Welcome2`/`Display2`), `<` to Page 41
       (`large245`), click unobscured `win0` to jump to Page 0, verify `term1`
       and `term2` input recovery, and reclaim the 256 large windows.
     - `post-large`: verify descriptor/PTY reclamation, boundary clamp on
       disabled `<`, and clean exit of `term1`/`term2`.
2. **`tests/gui/gui-stress.test` (`290` lines -> ~90 lines)**:
   - Replace the 3 identical manual move/resize/VT-switch/close cycles with 1
     representative end-to-end visual cycle using image/absolute targeting
     (`GUI-CLICK` / `GUI-MOUSE-POSITION`) rather than `59` chunked
     `GUI-MOUSE-MOVE:` + `GUI-WAIT-FRAME:` directives, plus a fast 2nd close
     check if needed for descriptor/PTY baseline verification.
3. **`tests/gui/wm-capacity-stress.test` (`255` lines -> ~90 lines)**:
   - Keep 1 live multi-terminal fullscreen + VT-switch + reclamation cycle in
     QEMU GUI; rely on `tests/shell/gui-wm-busy.test` for the 16-cycle
     compositor metadata/surface accounting stress loop.
4. **`tests/gui/gui-drawing-performance.test` (`140` lines -> ~70 lines)**:
   - Reduce live background terminals from `16` to `4` (enough to prove
     unfocused peers receive no spurious input and survive fullscreen toggles)
     and poll readiness with `sleep 0.1`. Keep the 16-window compositor damage
     bound test in `gui-wm-busy.test`.
5. **`tests/gui/wm-window-lifecycle.test` (`TIMEOUT: 180` -> `TIMEOUT: 60`)**:
   - Right-size `--window-lifecycle` window/connection counts (e.g., `12`
     instead of `40 + 40`) or run pure protocol serial/cross-peer rejection
     stages in `tests/shell/` while keeping a concise visual tiled-window +
     shell-snapshot check in `tests/gui/`.
6. **`tests/gui/terminal-tmux-fullscreen.test` (`242` lines -> ~110 lines)**:
   - Focus strictly on fullscreen enter -> pane geometry/separator check ->
     restore -> re-enter -> clean teardown. Leave interactive `vim` and `nano`
     text editing assertions in `tests/gui/terminal-tmux-apps.test` where they
     already live.
7. **Batch adjacent `GUI-CHECK-RECT` lines into `GUI-CHECK-RECTS` and replace
   `sleep 1` loops with `sleep 0.1`** in modified fixtures.

---

### Phase 3: Eliminate Unnecessary WM Restarts, Rime Rebuilds, and Duplicate GUI Boots

1. **Adopt `INIT-WM: keep` across standard production-WM fixtures**:
   - Convert the ~50 GUI tests that currently kill init's `mario-wm` and launch
     plain `/usr/bin/mario-wm` with default config (`fltk-*.test`,
     `imageviewer-*.test`, `terminal-input.test`, `terminal-keys.test`,
     `terminal-pty.test`, `terminal-render.test`, `terminal-tmux.test`,
     `font-utf8-*.test`, etc.) to `INIT-WM: keep`.
2. **Pre-seed Rime build artifacts in `wm-pinyin-ime-*.test`**:
   - Keep cold Rime compilation testing in
     `tests/gui/wm-pinyin-ime-indicator.test`.
   - In the remaining `8` `wm-pinyin-ime-*.test` fixtures, either use `/root`
     directly (when user config isn't mutated) or copy prebuilt Rime artifacts
     into the temporary `HOME` under `/tmp` instead of mounting `/dev/hdc3` and
     rebuilding `pinyin_simp.prism.bin` / `pinyin_simp.table.bin` eight times.
3. **Consolidate fragmented single-check GUI fixtures**:
   - **Desktop config (`6` files -> `2` files)**: Merge
     `desktop-appearance.test` + `desktop-appearance-config.test`, and merge
     `desktop-wallpaper.test` + `desktop-wallpaper-config.test` +
     `desktop-wallpaper-real.test` + `desktop-wallpaper-appearance.test` (which
     currently boot 6 VMs and restart `mario-wm` 10+ times).
   - **Synthetic `gui-wm-client.exe` protocol checks (`7` tiny files -> `1`–`2`
     files)**: Combine `wm-surface.test`, `wm-commit.test`, `wm-partial.test`,
     `wm-quota.test`, `wm-launch.test`, `wm-shortcuts.test`, and
     `wm-text-commit-capabilities.test` into a single `wm-protocol-client.test`
     session instead of booting QEMU + `mario-wm` 7 separate times.
   - **Titlebar / taskbar window state (`3` tiny files -> `1` file)**: Combine
     `wm-title-maximize.test`, `wm-title-double-click.test`, and
     `wm-taskbar-restore.test` (and replace `sleep 60`/`sleep 120` dummy
     terminal commands or clean them up promptly).

---

### Phase 4: Consolidate Micro-Fixtures in `tests/shell/` and Parallelize `net-test`

1. **Group micro unit-binary shell tests (~35–40 QEMU boots eliminated)**:
   - `tests/shell/cxx-*.test` (`7` files -> `tests/shell/cxx-stdlib.test`): run
     `cxx-algorithms.exe`, `cxx-concurrency.exe`, `cxx-demo.exe`,
     `cxx-exceptions.exe`, `cxx-numerics.exe`, `cxx-strings.exe`, and
     `cxx-utilities.exe` sequentially in one booted VM.
   - `tests/shell/gui-*.test` (`8` fast unit files -> `tests/shell/gui-unit.test`):
     group `gui-event-loop.exe`, `gui-font.exe`, `gui-image.exe`,
     `gui-image-assets`, `gui-input-normalize.exe`, `gui-protocol.exe`,
     `gui-surface.exe`, and `gui-text.exe` (keep `gui-wm-busy.test` and
     `gui-pinyin.test` separate since they are heavier).
   - `tests/shell/fltk-*.test` (`4` fast unit files -> `tests/shell/fltk-unit.test`):
     group `fltk-render.exe`, `fltk-upload.exe`,
     `fltk-system-monitor-model.exe`, and `fltk-system-monitor-signals.test`.
   - `tests/shell/pthread.*.stress.test` (`6` `REQUIRES-SMP: >=8` files -> `1`–`2`
     files): run `create-join`, `detached`, `many`, and `nested` in one `SMP>=8`
     boot, and `parallel` variants in a second boot.
   - Fold tiny 3–15 line `toybox.*.test` (`count`, `id`, `tty`, `pgrep`,
     `pkill`, `ps`, `timeout`) and `sbase.yes.test` into `toybox.test` /
     `sbase.test` (isolating scratch paths under `/tmp` per `AGENTS.md`).
2. **Right-size filesystem mmap/stress loops**:
   - Review `ext2.mmap.stress.test`, `vfat.mmap.stress.test`, and
     `mariofs.mmap.stress.test` (`203` lines each) to trim redundant page-count
     iterations while keeping boundary, sparse/shared writeback, and truncate
     invariants intact.
3. **Parallelize `net-test` (`Makefile.run.mk`)**:
   - Run independent `tests/net/*.py` scripts in parallel (respecting
     `LIT_JOBS`) or merge guest userland network client checks (`python_net.py`,
     `https.py`, `tools.py`) into a shared booted VM fixture.

---

## Guardrails & Verification Checklist

Every phase must adhere to `AGENTS.md` and `.codex/skills/code-check/SKILL.md`:

- **Position-independent GUI checks**: Prefer `GUI-CLICK`, `GUI-RIGHT-CLICK`,
  `GUI-POINT` with crops on full-screen reference screenshots and
  `GUI-CHECK-SCREEN-RECT: ...,anywhere` / `GUI-CHECK-RECT: anywhere ...`,
  reserving fixed coordinates strictly for window placement, geometry/fullscreen
  bounds, occlusion, cursor motion, taskbar layout/paging, or navigation
  hit-testing (annotated with `# code-check: exact-geometry (...)` when needed).
- **Real Readiness Barriers**: Always wait on window/surface readiness logs or
  files before injecting keyboard input; never rely on `pgrep` alone or raw
  `sleep` for synchronization.
- **Writable `/tmp` Isolation**: Any consolidated shell or GUI test that writes
  scratch files must use a unique directory under `/tmp` rather than `/mnt` or
  `/root` unless specifically testing home/mount behavior.
- **Validation per batch**:
  1. Record before/after elapsed times from `lit_gui_test.py`,
     `lit_shell_test.py`, and `lit_tty_test.py`.
  2. Run host unit tests:
     ```sh
     .venv/bin/python tests/test_lit_gui_parser.py
     .venv/bin/python tests/test_lit_skip.py
     python3 .codex/skills/code-check/scripts/test_check_code.py
     ```
  3. Run the static scanner:
     ```sh
     python3 .codex/skills/code-check/scripts/check_code.py src app tests
     ```
  4. Verify modified QEMU tests under both `--smp 1` and `--smp 4` (and
     `--smp 8` for `pthread` fixtures).
