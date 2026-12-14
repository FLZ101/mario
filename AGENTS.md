# Repository Agent Instructions

## Code and test review

When reviewing, modifying, or reasoning about kernel code under `src/`,
userspace GUI/IPC code under `app/`, or guest test fixtures under `tests/`, read
and follow the code-check skill at:

- `.codex/skills/code-check/SKILL.md`

Pay particular attention to:

- `src/`: user-memory copies, blocking calls, ring-buffer `u=1` operations, and
  configured lock-order inversions inside spinlock/irqsave regions.
- `app/`: `gui_surface_upload.batch` requiring `SO_SNDBUF` expansion after
  `connect()`/`socketpair()`, immediate nonblocking socket flushes, and
  detaching compositor-launched client stdio from `/tmp/mario-wm.log`.
- `tests/`: waiting for window/surface readiness (not `pgrep` alone) after
  desktop-launcher or background GUI app spawns before injecting keyboard
  shortcuts/typing, and isolating writable paths under `/tmp`.

Before committing changes under `src/`, `app/`, or `tests/`, run:

```sh
python3 .codex/skills/code-check/scripts/check_code.py src app tests
```

Also rebuild the affected targets (for example `make kernel` or `make app`) and
fix any scanner findings or build failures before committing.

## Build and QEMU test workflow

Building `make app` or `make kernel` alone does not update the bootable ramdisks
or disk images used by QEMU tests and launch targets. Rebuild the image that
matches the target under test before running it:

- `make disk-image-vbe_1024x768`: required by GUI tests (`tests/lit_gui_test.py`)
  and usable for shell/TTY tests (`tests/lit_shell_test.py`,
  `tests/lit_tty_test.py`).
- `make disk-image-text`: used by `make net-test` (`tests/net/*.py`) and text
  launch targets (`make run`, `make quick-run`).
- `make disk-image-gtk`: used by `make run-gtk` and `make debug-gtk`.

Use `.venv/bin/python` (created via `make venv`) when invoking test runners
directly, and pass targeted test files to `tests/lit_shell_test.py`,
`tests/lit_tty_test.py`, or `tests/lit_gui_test.py` before running broader
suites.

## GUI and TTY tests

- For a live WM, use `GUI-QUERY` for one-shot assertions and
  `GUI-WAIT-QUERY` for bounded waits on WM-owned windows, focus, visibility,
  geometry, stack order, modes, cursor, or screen size. Prefer querying a
  specific window by stable `title=` or `id=`; an empty title is a valid exact
  selector for untitled windows, and duplicate matches must fail instead of
  selecting arbitrarily.
  `windows count=` counts ordinary WM window records, including ones not yet
  mapped. A WM query proves only WM state, not that an app consumed input or
  rendered content, so retain guest-observed and pixel assertions for those
  behaviors.
- Generally avoid hardcoded absolute screen or pane positions in GUI and TTY
  tests so minor layout or placement changes do not break unrelated assertions:
  - In `tests/gui/*.test`, do not use fixed `x,y` pointer targets or fixed-rect
    screen checks by default. Use `GUI-CLICK`, `GUI-RIGHT-CLICK`, and
    `GUI-POINT` with a rectangle on a full-screen reference screenshot to
    target controls; prefer this over standalone crop assets. Use
    `GUI-CHECK-SCREEN-RECT: ...,anywhere` (or
    `GUI-CHECK-RECT: anywhere ...`) to match visual features anywhere on
    screen rather than full-screen `GUI-CHECK-SCREEN` goldens or fixed
    coordinates.
    Reserve fixed coordinates (`GUI-MOUSE-POSITION`, `GUI-MOUSE-MOVE`, fixed
    `GUI-CHECK-RECT` / `GUI-CHECK-SCREEN-RECT`) only when the test explicitly
    covers window placement, geometry/fullscreen bounds, occlusion, cursor
    motion, taskbar layout or paging, or navigation-control hit-testing. Pair
    visual checks with guest serial/process/filesystem assertions.
    Geometry-dependent input is justified for these cases, but use image-based
    targeting where practical and keep visual checks position-independent unless
    exact geometry is the assertion.
  - Keep GUI tests simple and limited to essential user-visible behavior. Use
    the live guest filesystem and running applications; do not create synthetic
    files, directories, processes, or windows just to make a test deterministic.
    Prefer at least one genuine, human-readable screenshot per GUI test when
    practical. Capture the app running normally and assert stable, meaningful
    regions rather than incidental live file listings or diagnostic/test-pattern
    windows.
  - In `tests/tty/*.test`, prefer position-independent `TTY-CHECK`,
    `TTY-CHECK-NOT`, `TTY-CHECK-REGEX`, and `TTY-CHECK-NOT-REGEX` checks over
    full-grid `TTY-CHECK-PANEL` snapshots or row/column-locked patterns unless
    exact pane layout or border alignment is itself under test.
- Keep guest test runtime bounded while preserving essential coverage:
  - Do not re-run monolithic unit-test binaries (for example
    `/usr/bin/test/gui-wm-busy.exe`, which is already covered in
    `tests/shell/gui-wm-busy.test`) inside `tests/gui/*.test` fixtures just to
    check a subset of lines; keep in-process unit sweeps in `tests/shell/*.test`
    and reserve `tests/gui/*.test` for live compositor/application behavior.
  - Avoid high-trip-count identical loops in live QEMU GUI/TTY fixtures when
    state reuse and resource reclamation are under test; 3–4 iterations are
    sufficient to cover initial state, repeated transitions, and FD/PTY/surface
    reclamation, while high-iteration churn belongs in fast native unit binaries.
  - When testing multi-item or multi-page UI containers (such as taskbar pages,
    menus, or lists), create the full target item count to exercise capacity and
    layout, but interact with boundary and representative slots (first, page
    transitions, last) rather than clicking and serial-polling every item.
  - Keep cache/performance smoke tests to 1 cold run + 1 warm run unless a
    specific multi-pass eviction invariant is being asserted.
- When a non-GUI test genuinely requires writable fixtures, isolate them under
  unique paths in `/tmp` rather than mutating shared directories such as `/mnt`.

## Commits

Never skip git hooks when committing. Do not use `--no-verify`, `--no-gpg-sign`,
or any other option that bypasses `pre-commit` or `commit-msg` hooks. If a hook
fails, fix the reported issue and commit again without disabling the hook.
