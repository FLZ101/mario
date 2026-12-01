# Mario Pinyin Input Method Plan

## Status and Goal

Implement a system-level Pinyin input method that works in Mario GUI
applications and the Mario terminal. The first release targets offline
Simplified Chinese, full Pinyin on a US QWERTY layout, and a small, auditable
runtime footprint. The MVP uses an in-tree, project-maintained phrase table,
a compact MIT-licensed per-character reading map, and a standalone C engine; it
adds no external engine dependency or third-party phrase corpus.

The original custom-engine MVP completed through Phase 4 on November 30, 2026.
Its QEMU measurement reported a 26,614-byte reading map, 146,268 bytes of
engine memory, and 10,000 µs initialization. Those single-sample figures
describe the MVP, not Rime.

The MVP works end-to-end, but its hand-ranked phrase and character lists give
poor everyday candidate ordering. The Phase 5 host quality gate, Phase 6 Mario
target runtime gate, and Phase 7–8 integration gates pass for pinned Rime
sources. Phase 9 moves Rime to the only shipped runtime engine while preserving
the MVP solely as a host benchmark baseline. Keep the existing WM candidate UI,
text-commit protocol, and client delivery in place.

## Resolved Design Choices

- The feature is enabled by default, but starts in Latin mode. `Super+Space`
  toggles Chinese composition for the desktop session; the mode is not persisted
  across WM restarts. This avoids changing ordinary typing unexpectedly and
  does not take terminal `Ctrl+Space` away from applications.
- When no candidate matches, `Space` commits the raw Pinyin and then inserts one
  space. Punctuation commits raw Pinyin and passes the punctuation through once.
  `Enter` commits raw Pinyin and is consumed, so it cannot also submit a shell
  command.
- Show a WM-owned, window-anchored candidate panel at the focused content
  area's upper-left corner, clamped to the screen. It shows the preedit,
  numbered candidates, and the current page; caret positioning remains deferred.
- The original MVP bundles its phrase table and read-only reading data. Keep
  the established limits of 64 input bytes, 9 visible candidates, and 1024
  committed UTF-8 bytes. The old 128 KiB dictionary, 256 KiB heap, and 25 ms
  startup budgets are MVP measurements, not assumed Rime limits; record Rime's
  real data, memory, image-size, and latency costs before setting new caps.

## MVP Contract

- Support lowercase full Pinyin, preedit editing, candidate selection, commit,
  and cancellation. Do not require tone marks or personalized learning.
- Keep the input-method enabled state at desktop scope, but bind each active
  composition to the currently focused window. A focus change clears preedit
  without silently sending it to the next window.
- Do not log composition text or committed text. Bundle the raw engine schema
  and dictionary in the boot image and compile Rime data into writable
  per-user state at first startup; do not require network access.
- Use `Super+Space` for the MVP activation shortcut. It does not conflict with
  the reserved `Super+W` / `Super+F` shortcuts or terminal `Ctrl+Space`; make
  the binding configurable.
- Defer Traditional Chinese conversion, fuzzy Pinyin, tone input, voice input,
  learning, editable dictionaries, and non-graphical text VTs.

### Key Behavior While Composing

- `a`–`z` extend the Pinyin preedit; `Backspace` removes its last input
  character. Invalid or incomplete input remains editable and produces no
  commit by itself.
- An apostrophe between Pinyin letters is a syllable separator (for example,
  `xi'an`); outside a composition it is ordinary punctuation.
- `Space` selects the highlighted candidate (the first candidate initially).
  `Up`/`Down` move the highlight and `PageUp`/`PageDown` change candidate
  pages. Number keys select visible candidates only when a candidate list is
  active; otherwise the number is passed through after resolving preedit.
- `Enter` commits the highlighted candidate and is consumed; it must not also
  submit a terminal command. If there are no candidates, commit the raw Pinyin
  first, requiring another `Enter` to submit. `Escape` cancels preedit without
  committing it.
- If `Space` or punctuation arrives with no candidates, commit the raw Pinyin
  first. Punctuation then passes through exactly once. With no active preedit,
  ordinary keys go to the focused client unchanged.
- Reserved WM shortcuts take precedence and are never added to Pinyin. A
  non-focus-changing shortcut or mode toggle commits the highlighted candidate
  when available, otherwise cancels incomplete preedit, then forwards the
  shortcut exactly once. A focus change always cancels preedit.

## Current Constraints

- `mario-wm` receives physical key events, maps scancodes to keysyms, owns focus,
  and routes input to the focused client. The current mapping is primarily US
  QWERTY.
- `GUI_PROTOCOL_INPUT_EVENT` carries one keysym, not an arbitrary UTF-8 text
  commit. Do not change its existing wire layout to add text.
- FLTK receives printable key events through its text-event path. A committed
  multi-byte phrase needs a distinct text-commit path, not a fabricated
  multi-character keysym.
- The terminal maps keysyms to terminal/PTY bytes and currently has no separate
  UTF-8 commit path. Add one without changing existing arrow, control-key, or
  modifier mappings.
- The terminal and GUI renderer already handle UTF-8 display, but the candidate
  overlay must resolve CJK glyphs through the configured font fallbacks.
- Keep engine and candidate logic in userspace; no kernel changes are expected.

## Recommended Architecture

1. **Engine boundary:** Define a small engine API for key input, backspace,
   reset, candidate retrieval, paging, and commit. Keep parsing, dictionary
   lookup, and ranking independent of the WM, protocol, and UI so the engine
   can be unit-tested and replaced without changing those layers.
2. **Engine selection:** Evaluate Rime (`librime`) with its Simplified Pinyin
   schema as the preferred quality upgrade. Integrate the engine and required
   schema/data only; do not port Rime's desktop front end or another input
   method framework. Pin every source revision and audit the license of the
   engine, each dependency, schema, and dictionary independently. Treat the
   original standalone C engine as a temporary fallback until Rime passes the
   target-build and candidate-quality gates.
3. **Input ownership:** Keep the initial composition session in `mario-wm`,
   where keys and focus are already managed. Link it to the isolated engine
   boundary; do not place Pinyin parsing or dictionary logic in the protocol
   layer. This avoids a new daemon and gives the WM one authoritative focused
   window. Revisit a separate input-method process only if the WM integration
   proves too coupled or future methods need independent lifecycle management.
4. **Text-commit protocol:** Append a new message type and capability for
   committed UTF-8 text. Include the target window ID, explicit byte length, and
   bounded payload; validate UTF-8 and reject empty, malformed, oversized, or
   control-containing commits atomically. Keep composition/preedit in the WM
   overlay for the MVP. Preserve all existing wire layouts.
5. **Compatibility:** Clients advertise text-commit support. If the focused
   client does not support it, leave its keys unmodified and do not consume
   Pinyin input; never fall back to sending UTF-8 bytes as key events. Ensure
   disconnect, focus loss, and input reset clear the active preedit.
6. **Client delivery:** FLTK dispatches committed text to the focused widget
   through its text-input path. The terminal queues the exact UTF-8 bytes to
   its PTY using the existing nonblocking/partial-write handling. Do not route
   text through the terminal's keysym-to-control-byte mapper.
7. **Candidate UI:** Render preedit and candidates in a WM-owned overlay so
   GUI and terminal clients share presentation. Initially anchor it to the
   focused window, keep it on-screen, and use the CJK font fallback. The
   protocol has no caret rectangle, so precise caret placement is deferred.
8. **Configuration and data:** Add a desktop-level enable setting, activation
   shortcut, candidate count, and engine/dictionary selection only where
   justified. Keep bundled data read-only. Engine or dictionary load failure
   must leave ordinary keyboard input working and report a useful diagnostic
   without logging typed text.

## Implementation Phases

### Phase 0: Behavior, shortcut, and engine spike

- Inventory reserved WM shortcuts and terminal control-key behavior; choose the
  activation chord and finalize the composing-key contract above.
- The engine choice is standalone C because Mario's target runtime is a small
  statically linked userspace and the MVP needs no online or personalized data.
  Keep phrase entries in-tree; use a compact, attributed reading map rather than
  importing a third-party phrase corpus.
- Build a host-side probe using representative inputs such as `nihao`,
  `zhongguo`, and `xi'an`; record binary/data size, initialization time, and
  peak allocation against the limits above.
- **Exit criteria:** finalized key behavior, an auditable in-tree phrase table,
  measured footprint within the stated budgets, and deterministic UTF-8
  candidates from the host-side probe.

### Phase 1: Text-commit contract and client paths

- Specify the appended protocol message, capability negotiation, maximum
  payload, UTF-8/control validation, and no-partial-commit behavior.
- Add protocol tests for supported and unsupported clients, valid text,
  malformed UTF-8, embedded NUL/control bytes, empty input, and oversized input.
- Implement FLTK widget delivery and terminal PTY queuing using a fake text
  provider; preserve all existing key-event behavior.
- **Exit criteria:** a test provider commits a known Chinese phrase into a GUI
  text field and a PTY, and both receive exactly the expected UTF-8 bytes.

### Phase 2: Pinyin engine MVP

- Implement lowercase full-Pinyin parsing, incomplete input, backspace, reset,
  candidate retrieval, stable ranking, paging, and commit.
- Support apostrophe syllable boundaries (for example, distinguish `xian` from
  `xi'an`). Do not add fuzzy matching or learning until the base behavior is
  stable.
- **Exit criteria:** deterministic unit tests cover valid/invalid syllables,
  segmentation, candidate order, pagination, cancellation, and UTF-8 output;
  the engine has no UI, protocol, or filesystem side effects beyond loading its
  selected read-only data.

### Phase 3: WM composition and candidate UI

- Feed printable keys to the engine only when the IME is enabled and the
  focused client advertises text-commit support. Keep global shortcuts and
  non-text keys routed according to the agreed behavior contract.
- Implement the candidate key behavior, preedit overlay, commit, and cancel.
  Clear preedit on focus change, input reset, client exit, or mode transition.
- Verify overlay redraw/removal on every state transition, resize, and focus
  change; clamp its bounds to the screen and confirm CJK glyph fallback.
- **Exit criteria:** screenshot and guest-state checks cover composition,
  candidates, paging, commit, cancel, resize, focus change, unsupported-client
  fallback, and unchanged WM shortcuts.

### Phase 4: Configuration, image, and release validation

- Add documented desktop defaults and a reliable way to enable/disable the IME.
  Keep missing or invalid engine data non-fatal and ordinary typing available.
- Include only selected engine/data in the target boot image; measure final
  image and runtime footprint against the Phase 0 budget.
- Run targeted GUI and terminal tests against the rebuilt image, then relevant
  GUI, TTY, shell, Vim, and tmux regressions.
- **Exit criteria:** exact committed UTF-8 bytes reach GUI widgets and terminal
  applications; current shortcuts and Latin typing are unchanged; tests pass
  against the rebuilt image; licensing and configuration are documented.

## Rime Backend Upgrade Plan

This plan starts after the original end-to-end MVP. Do not change the IME wire
protocol or candidate UI merely to accommodate the new backend. If Rime cannot
meet the portability or quality gates, stop at the spike and compare another
licensed engine rather than silently expanding the product scope.

### Phase 5 Host Gate Result (2026-12-01)

- The host probe builds against `librime` commit
  `492eec0fb6201fa0cf07fe0efd817398392525aa` and the pinned Simplified Pinyin
  schema/data listed in `app/usr-cxx/ime/README.md`.
- A clean-user-data run of the 159-entry fixed benchmark scored the existing
  engine at 20.8% top-1 and 22.0% top-5. Rime scored 96.9% top-1 and 99.4%
  top-5, a 76.1 percentage-point top-1 improvement. The host gate passes; this
  curated corpus is an engineering benchmark, not a population-wide language
  study.
- The API probe verifies full Pinyin input, `xi'an` syllable separation,
  candidate paging and highlighting, reset, backspace, selection, and UTF-8
  commit retrieval. Each quality run uses a temporary Rime user directory.
- **Next:** Phase 6 passed on Mario. Do not replace the existing engine until
  the adapter, packaged data, and integration pass their later gates.

### Phase 5: Feasibility and Quality Gate

- Pin reviewed revisions of `librime`, the Simplified Pinyin schema, dictionary
  data, and all required dependencies. Record each upstream source and license
  in an attribution manifest; do not copy proprietary engine binaries or
  dictionaries.
- Build a minimal host probe that accepts the same input operations as the
  Mario engine and prints ordered UTF-8 candidates. Confirm that the selected
  schema supports full Pinyin, apostrophe-separated syllables, candidate
  enumeration/selection, reset, and commit retrieval through the engine API.
- Create a fixed benchmark of at least 100 common Simplified Chinese words and
  phrases, including ambiguous syllable boundaries, multi-character phrases,
  and Mario UI/terminal vocabulary. Keep test cases free of personal data and
  run with a clean user-data directory so learned history cannot hide ranking
  regressions.
- Record the current engine's top-1 and top-5 results, then measure Rime on the
  same inputs. Proposed go/no-go target: improve top-1 accuracy by at least 20
  percentage points and reach at least 90% top-5 coverage. Revisit these targets
  only if the benchmark proves unrepresentative, and record the reason.
- **Exit criteria:** pinned sources and licenses are clear; the probe builds on
  the host; Rime meets the quality target; and its dependency/data footprint is
  small enough to attempt a Mario target build.

### Phase 6: Mario Toolchain and Runtime Spike

- Cross-build the smallest viable `librime` configuration and only its required
  dependencies with Mario's static musl toolchain. Identify and remove optional
  features that are not needed for offline Simplified Pinyin; do not introduce
  host shared-library or runtime-download dependencies.
- Test engine initialization, UTF-8 candidate conversion, backspace/reset,
  candidate paging/selection, and shutdown in a target executable. Verify the
  binary runs under Mario's actual ABI rather than inferring compatibility from
  a successful host build.
- Measure clean initialization time, per-keystroke latency, peak resident
  memory, generated data size, and final image growth on the target. Set explicit
  budgets from these measurements before proceeding.
- **Exit criteria:** the probe runs on the target, all required libraries are
  statically linked or included deliberately, and measured resource costs fit
  the agreed budgets.

### Phase 6 Target Gate Result (2026-12-01)

- `app/usr-cxx/rime.mk` and `app/usr-cxx/build-rime.sh` build pinned `librime`
  and static dependencies with Mario's i386 musl toolchain as part of the C++
  application build. The target ELF is statically linked; optional logging,
  timestamps, external plugins, test targets, and shared libraries are
  disabled. Rime's normal modules and threading remain enabled; LevelDB's
  Snappy, CRC32C, and tcmalloc integrations are disabled.
- At this spike stage the target probe used prebuilt, read-only Rime data and
  did not exercise deployment. The later Mario adapter now invokes librime's
  deploy API to create per-user compiled data from packaged raw inputs. The
  packaged schema still omits stroke dictionary data, which is not needed for
  Pinyin composition.
- The minimal data set is 1,546,757 bytes. The stripped static probe is
  4,321,756 bytes, for 5,868,513 bytes (5.60 MiB) total code/data growth before
  notices. Three fresh QEMU runs of this exact build passed the target API
  self-test.
- Across those runs, API setup through schema selection took 490–570 ms,
  initialization took 30–40 ms, average key processing took 4.2–5.0 ms, the
  observed maximum key latency was 40–50 ms, and the maximum sampled resident
  memory was 3,148 KiB. Timing is tick-resolution QEMU data, not a guarantee.
- Phase 6 guardrails for the integrated backend are at most 8 MiB code/data
  growth, at most 8 MiB sampled RSS, at most 1 second startup, and at most
  100 ms observed per-key latency. Re-measure after integration.
- **Exit criteria:** passed for the target probe and minimal prebuilt data.
  Product integration remains gated on Phases 7–9.

### Phase 7: Backend Adapter and Data Packaging

- Implement the Rime adapter behind the existing `gui_pinyin_engine_*` API so
  the WM and tests do not depend on Rime types. Preserve input limits, paging,
  selection, reset, and UTF-8 candidate ownership/lifetime semantics.
- Keep one isolated Rime session per active composition. Use a clean,
  deterministic configuration for tests; put any writable user data under the
  user's configuration directory, never in the root ramdisk or shared test
  paths. Leave synchronization and online updates out of scope.
- Bundle only the selected schema, dictionaries, and runtime resources in the
  image. Add explicit entries to the image packaging manifest and install all
  required license/notice files. Missing or corrupt data must fail closed to
  Latin typing with a diagnostic that never includes typed text.
- Retain the old engine behind the adapter temporarily to make fallback and
  regression comparisons possible. Remove its phrase table and character data
  only after Rime passes all gates and the image no longer needs them.
- **Exit criteria:** the existing host engine tests run against the adapter;
  package contents are deterministic and offline; licensing is documented; and
  failure to load Rime never breaks ordinary keyboard input.

#### Phase 7 Result (2026-12-01)

- The Rime adapter implements the existing engine API and remains opt-in with
  `PINYIN_BACKEND=rime`; this was the migration state before Phase 9.
- At this migration stage the image packaged prebuilt Pinyin schema, prism,
  and table plus their SHA-256 manifest and third-party notices. This was
  replaced by raw inputs and first-run per-user deployment in the Phase 9
  runtime-generation update; tests use unique `/tmp` homes.
- A clean full application build with Rime succeeded. The adapter API and data
  package shell tests passed, as did screenshot-backed IME clamp, FLTK/terminal
  client, and terminal-cursor-blink GUI tests.
- Integration exposed that librime can leave file descriptors open. The WM now
  closes inherited descriptors in child processes, preserving only its shell
  protocol descriptor, so the desktop keeps its private-fd invariant.
- **Exit criteria:** passed for the opt-in Rime backend. Phase 8 GUI/terminal
  behavior validation and Phase 9 release gates remain outstanding.

### Phase 8: WM, GUI, and Terminal Integration

- Keep the existing WM-owned composition state, activation shortcut,
  focus-change cancellation, candidate overlay, text-commit protocol, FLTK
  delivery, and terminal PTY delivery unchanged unless a concrete incompatibility
  is found.
- Map Rime candidate updates into the current nine-item page. Ensure Space,
  number keys, arrows, page navigation, Enter, Escape, punctuation, and
  incomplete-input behavior remain consistent with the established contract.
- Test that composition is cleared on focus loss, client exit, reset, and mode
  changes; candidate-window repositioning and blink/redraw behavior must not
  depend on the terminal cursor or cause stale overlays.
- **Exit criteria:** existing IME GUI tests pass with Rime; screenshots show
  correctly ranked candidates; GUI widgets and terminal clients receive exact
  committed UTF-8 bytes; and ordinary Latin input and shortcuts are unchanged.

#### Phase 8 Result (2026-12-01)

- The WM advertises a versioned text-cursor capability. FLTK input widgets and
  the terminal report caret bounds; the candidate panel follows that anchor,
  uses a compact single-line layout, and clamps to the visible screen edges.
- Terminal cursor reporting is independent of blink visibility, preventing the
  candidate panel from tracking the terminal's blinking cursor. The oksh line
  editor now measures UTF-8 code points by display width for left/right and
  backspace movement.
- Screenshot-backed GUI tests pass for candidate clamping, terminal cursor
  blinking, FLTK and terminal commits, and rapid left/right motion around a
  composed wide character. The FLTK GUI directive parser tests also pass.
- **Exit criteria:** passed for focused Rime GUI/terminal integration. The full
  release matrix remains gated on Phase 9.

### Phase 9: Release Validation and Retiring the MVP Engine

- Rebuild the relevant Mario image before QEMU testing. Run focused engine and
  IME tests first, then GUI, terminal, Vim, and tmux input regressions.
- Run the repository code-check scanner for any `app/` or `tests/` changes and
  rebuild affected targets. Keep writable test state under unique `/tmp`
  directories and use screenshots together with exact committed-text checks.
- Compare the fixed candidate benchmark and resource measurements against the
  Phase 5/6 baselines. Document any remaining ranking limitations and all
  bundled licenses/notices.
- Remove the custom engine only after the Rime implementation passes quality,
  target-runtime, packaging, and regression gates. Do not delete the original
  engine/data earlier in the migration.
- **Exit criteria:** Rime is the default backend, the final image is fully
  offline and reproducible, candidate quality meets the agreed benchmark, all
  licensing notices are present, and existing IME behavior/regressions pass.

#### Phase 9 Result (2026-12-01)

- Rime is the sole application backend. The old C engine now lives only in
  `app/usr-cxx/ime/mvp_baseline.c` for reproducible comparison; its character
  map and license are not installed in images.
- The raw Rime schema, dictionary, and preset files are checksum-verified and
  shipped offline. At first startup the WM uses its already-linked librime
  deploy API to compile data under the user's config directory; generated
  files are not packed into the image. Third-party notices ship with the image.
  A missing schema or deployment failure disables Chinese composition but
  leaves Latin typing available.
- The 159-entry host benchmark reproduces the recorded results: Rime reaches
  96.9% top-1 and 99.4% top-5 versus the MVP's 20.8% and 22.0%, exceeding the
  release quality thresholds.
- The Rime-linked WM adds 4,224,950 bytes (4.03 MiB) of ELF text/data/BSS over
  the MVP build. The current image carries raw deployment inputs instead of
  the previous 1,546,757-byte compiled-data package. The screenshot-backed IME
  test enforces an 8 MiB WM RSS ceiling and passes.
- A clean full application build, kernel build, and matching VBE/text images
  completed. `make test-all` passed the complete SMP 1 and SMP 16 matrix,
  including the Rime package, GUI screenshots, terminal, Vim, and tmux tests.
  The repository code-check scanner passed for `src/`, `app/`, and `tests/`.
- **Exit criteria:** passed for the previous precompiled-data package. Runtime
  deployment from raw sources is covered by the focused adapter and package
  tests; rerun the full regression matrix after image integration.

## Test Matrix

- **Engine:** valid/invalid and incomplete syllables, apostrophe boundaries,
  backspace, deterministic ranking, paging, reset, cancel, and UTF-8 output.
- **Ranking:** run the fixed 100+ phrase corpus with clean Rime user data; verify
  top-1 improvement and top-5 coverage against the recorded custom-engine
  baseline. Pin engine/schema/data revisions so candidate order is reproducible.
- **Protocol:** capability negotiation, unsupported-client pass-through, exact
  length, valid UTF-8, malformed UTF-8, control/NUL rejection, size limit, and
  atomic rejection with no partial text.
- **Focus and lifecycle:** focus change during preedit, input reset, client exit,
  resize, mode toggle, and repeated activation without stale candidates.
- **GUI:** compose and commit into a text field; verify candidate screenshot and
  the field's exact committed text independently.
- **Terminal:** commit exact UTF-8 into a shell prompt and a test program; verify
  rendered text in shell, Vim, and tmux without changing control/navigation
  keys or accidentally submitting a command during candidate selection.
- **Regression:** ordinary Latin input, punctuation, shortcuts, unsupported
  clients, and existing GUI/terminal key handling remain unchanged.
- Keep writable fixtures under unique `/tmp` paths and pair screenshots with
  serial, process, or filesystem assertions.

## Risks and Deferred Work

- **Rime dependency and data footprint:** cross-build and measure before
  committing to the backend; reduce to required offline components, or stop if
  the target resource budget is exceeded.
- **Licensing:** audit the engine, each linked dependency, schema, and dictionary
  separately; ship all required attribution and license notices and do not use
  scraped proprietary dictionaries.
- **WM complexity:** isolate engine code and keep the first UI small. Reassess
  ownership if composition logic begins to complicate focus or event routing.
- **Terminal input semantics:** write commits through a dedicated bounded queue
  and handle partial writes; never conflate text with keysyms or terminal
  control sequences.
- **Caret positioning:** add client caret-rectangle reporting only after the
  window-anchored overlay is proven useful and the protocol need is clear.
- Defer Traditional Chinese conversion, fuzzy Pinyin, tone marks, punctuation
  modes, per-user learning/editable dictionaries, voice input, and support for
  non-graphical text VTs until the MVP is reliable.
