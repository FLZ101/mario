# Mario Pinyin Input Method Plan

## Goal

Add a system-level Chinese Pinyin input method that works consistently in Mario
desktop applications and the Mario terminal. The first release targets
Simplified Chinese with full Pinyin on a QWERTY keyboard, offline operation, and
a small, auditable runtime footprint.

## Initial Scope

- Support composition, candidate selection, commit, and cancellation.
- Deliver committed UTF-8 text to native GUI applications and terminal programs.
- Keep composition isolated to the focused window and reset it on focus/input
  state changes.
- Bundle all required engine data in the boot image; do not require network
  access.
- Defer Traditional Chinese, fuzzy Pinyin, tone input, personalized learning,
  voice input, and non-graphical text VTs until the basic path is reliable.

## Current Constraints

- `mario-wm` translates keyboard scancodes to keysyms and routes input to the
  focused client. Its current mapping is primarily US QWERTY.
- `GUI_PROTOCOL_INPUT_EVENT` carries one keysym, not an arbitrary UTF-8 text
  commit or composition update.
- FLTK receives printable key events through its text-event path; it needs a
  UTF-8 commit path that does not pretend a multi-byte phrase is one keypress.
- The terminal currently writes ASCII keysyms to the PTY and ignores
  non-ASCII keysyms. Committed Pinyin output therefore needs a separate UTF-8
  path to the PTY.
- The kernel already provides the physical key events needed for this feature;
  keep Pinyin composition and candidate logic in userspace.

## Recommended Architecture

1. **Engine library:** Keep Pinyin parsing and candidate lookup independent of
   the WM. First run a portability, dependency, license, and image-size spike
   on a reusable engine such as `libime`. If it does not fit Mario's toolchain
   or footprint, implement a small standalone engine using a licensed bundled
   dictionary. Do not begin by porting a complete Linux input-method framework.
2. **WM integration:** Initially let `mario-wm` own the active composition
   session and send printable key input to the engine before forwarding it to
   the client. Preserve normal shortcuts and non-printable key handling. Keep
   composition state scoped to the current input owner and clear it on focus
   changes, input resets, and mode changes.
3. **Text protocol:** Add a capability-gated protocol message for committed
   UTF-8 text. Keep key events for navigation and shortcuts. Design the message
   with explicit byte length, bounded payload size, and validation; append new
   protocol message types rather than changing existing wire layouts.
4. **Client delivery:** Update FLTK to dispatch committed UTF-8 text to the
   focused widget through its normal text-input event path. Update the terminal
   to queue the exact UTF-8 bytes to its PTY, preserving its existing key
   mappings for arrows, control keys, and other non-text input.
5. **Candidate UI:** Draw preedit and candidates as a small compositor overlay
   so terminal and GUI clients use the same presentation. Initially anchor it
   to the focused window; add a client-provided caret rectangle later if
   accurate inline positioning is needed.
6. **Configuration:** Add a desktop-level enable/toggle setting and a
   configurable activation shortcut, defaulting to `Ctrl+Space` unless it
   conflicts with existing Mario behavior. Display the active input mode in the
   desktop UI. Keep dictionary/user data paths explicit and writable only where
   needed.

## Implementation Phases

### Phase 0: Engine and footprint spike

- Confirm the first-release scope and Pinyin interaction rules.
- Build a minimal engine probe with Mario's toolchain; record dependencies,
  static image-size impact, runtime memory, dictionary license, and load time.
- Compare the reusable-engine result with a small custom trie/dictionary
  approach. Select one before implementing the WM integration.
- **Exit criteria:** documented engine choice, licensed data source, size/memory
  budget, and a tiny host-side proof that `nihao` produces ranked candidates.

### Phase 1: UTF-8 text-input contract

- Define the new committed-text protocol message and capability negotiation.
- Add protocol validation and host-side tests for empty, malformed, oversized,
  and valid UTF-8 payloads.
- Add FLTK text-commit dispatch and terminal-to-PTY UTF-8 queuing without
  changing existing key event behavior.
- **Exit criteria:** an integration test can commit a known Chinese phrase into
  a GUI text field and a terminal PTY, with the expected UTF-8 bytes.

### Phase 2: Pinyin engine MVP

- Implement the engine API for key input, backspace, reset, candidate retrieval,
  candidate paging, and commit.
- Support lowercase full Pinyin, incomplete syllables, and apostrophe-based
  syllable boundaries (for example, distinguishing `xian` from `xi'an`).
- Return a bounded, ordered candidate list using the selected dictionary and
  available frequency data. Keep user learning out of the first release.
- **Exit criteria:** deterministic unit tests cover parsing, segmentation,
  lookup, ranking, pagination, cancellation, and UTF-8 output.

### Phase 3: WM composition and candidate UI

- Add Pinyin mode state and route printable keys to the engine only when the
  mode is enabled.
- Define initial key behavior: `Space` selects the first candidate, number keys
  select visible candidates, arrows/page keys navigate, `Enter` commits, and
  `Escape` cancels. `Backspace` edits the current composition.
- Render the preedit string and candidate list in an overlay; redraw and remove
  it correctly on input, commit, cancel, focus loss, and resize.
- Ensure reserved desktop shortcuts continue to work and composition never
  appears in another window after focus changes.
- **Exit criteria:** GUI screenshot tests cover preedit, candidates, page
  changes, commit, cancellation, resize, and focus transitions.

### Phase 4: Configuration, image, and release validation

- Add default desktop configuration and document how to enable or toggle the
  method. Keep the engine/dictionary load failure non-fatal and report a useful
  diagnostic.
- Include the selected engine and dictionary in the correct boot image; verify
  the final image remains within the project's storage and memory budgets.
- Run targeted tests for both GUI text fields and terminal applications, then
  the broader GUI suite. Test shell/Vim/tmux text entry through the terminal.
- **Exit criteria:** targeted tests pass against the rebuilt image, committed
  Chinese text is byte-correct, and existing keyboard/shortcut tests remain
  green.

## Test Matrix

- **Engine unit tests:** valid and invalid syllables, incomplete input,
  apostrophe boundaries, backspace, candidate order, paging, reset, and
  Simplified Chinese UTF-8 output.
- **Protocol tests:** capability fallback for older clients, payload length
  limits, malformed UTF-8 rejection, and no partial commit on rejection.
- **GUI tests:** composition display, candidate selection, commit/cancel,
  window focus changes, input reset, and window resize.
- **Terminal tests:** committed phrase reaches the PTY as exact UTF-8 and is
  displayed correctly by the shell, Vim, and tmux.
- **Regression tests:** ordinary Latin typing, control shortcuts, terminal
  navigation keys, and existing GUI key handling are unchanged.
- Keep writable fixtures under unique `/tmp` paths and pair screenshots with
  serial, process, or filesystem assertions.

## Deferred Follow-up

- Caret-position reporting for candidate-window placement.
- Traditional Chinese conversion, fuzzy Pinyin, tone marks, and punctuation
  modes.
- Per-user phrase learning and editable dictionaries, after storage semantics
  and privacy expectations are defined.
- Pinyin support in non-graphical text VTs, which needs a separate input path.
