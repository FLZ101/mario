# WM Query Interface Plan

## Goal

Add window-manager queries and bounded WM-state waits to GUI fixtures where the
behavior under test depends on WM-owned state. Keep the existing keyboard,
mouse, frame-wait, and visual directives for those operations, plus screenshots
and guest-observed results for rendering and application behavior.

The current inventory contains 91 `tests/gui/*.test` fixtures. The work starts
by classifying all 91; it does not assume every fixture can or should query the
WM. Framebuffer-only tests and expected-WM-down startup cases cannot use a live
WM query during those phases.

## Scope and Non-Goals

- Keep the `mario-wm` query path bounded and read-only, package its guest query
  CLI, and expose it through `GUI-QUERY` and `GUI-WAIT-QUERY` fixture
  directives.
- Keep GUI input and visual checks on their existing directives. The runner
  continues to use QMP for real keyboard/mouse events and screenshots; it does
  not inject synthetic input through the WM query protocol.
- Add at least one relevant query assertion to every fixture phase that has a
  live WM and tests a WM-managed app, window, cursor, or screen property.
- Assert state transitions with queries in fixtures whose subject is focus,
  visibility, ordering, geometry, window mode, cursor, or window lifecycle.
- Retain image assertions for drawing, text, colors, clipping, decoration,
  desktop wallpaper, application output, and compositor rendering.
- Do not add WM queries to tests operating only on framebuffer/console devices,
  or to phases explicitly asserting that the WM failed to start or is down.
- Do not expose arbitrary client widget state through the WM protocol. Taskbar
  contents, menus, editor contents, and other client-rendered UI remain visual
  or guest-application assertions unless their owner exposes a separate
  testable contract.

The working tree already contains an incomplete protocol, CLI, runner, and
parser implementation. Audit and build on that work; do not overwrite or revert
other worktree changes.

## Proposed Contract

### WM protocol and CLI

- Keep the operation read-only and available to a short-lived query client.
  The client requests one snapshot, receives a complete response, then closes;
  it cannot create windows or send normal window-management actions.
- The current prototype's snapshot shape is the starting point: screen size,
  cursor position/shape, and ordinary windows with ID, title, geometry, stack
  order, and mapped/visible/focused/minimized/maximized/fullscreen and pending
  transition flags. Window counts include ordinary app window records even
  before their first surface is mapped; system surfaces are excluded. Empty
  titles are valid exact selectors, but duplicate-title matches remain errors
  unless absence is explicitly requested.
- Preserve a bounded, framed response and reject malformed, oversized, partial,
  or inconsistent snapshots. Validate the query client's role and lifecycle,
  protocol version behavior, disconnect cleanup, and all CLI error paths.
- Have the CLI emit one stable machine-readable snapshot and fail nonzero on
  connection or protocol errors. Selectors must be deterministic: a window
  predicate matches exactly one object unless it explicitly requests absence;
  duplicate titles must not silently select an arbitrary window.
- Before migrating large-window tests, measure the cost of sending the full
  snapshot for every wait poll. If it is too costly, add a bounded server-side
  selector or predicate request based on measured needs; do not add unbounded
  streaming or a general-purpose command channel.

### Fixture directives and ordering

- `GUI-QUERY` and `GUI-WAIT-QUERY` provide one-shot WM assertions and bounded
  WM-state waits. Existing standalone directives continue to handle frame
  waits, keyboard/mouse input, image-targeted pointer actions, and screen/pixel
  assertions.
- `SERIAL` is still used for guest setup, application-level evidence, and tests
  of lower-level input-device or protocol behavior. It is not an alternate path
  for ordinary desktop interaction or WM-state assertions.

- Keep one-shot query assertions distinct from bounded query waits. A wait has
  one overall deadline, a documented polling strategy, and diagnostics with
  the requested predicate plus the last valid snapshot or last transport error.
- Use object-specific CLI requests (`windows`, `cursor`, `screen`, or `window`
  with `id=` and/or `title=`) instead of transferring every window on each wait
  poll. This keeps repeated queries bounded when many windows are open.
- Use a query wait after asynchronous launch or input when the next action
  depends on WM-observed readiness, focus, geometry, or window mode. A one-shot
  query is not an input-delivery barrier.
- A WM query proves WM state only. It does not prove that an app consumed a key,
  completed a draw, or processed a callback; retain serial/file markers or
  rendered assertions for those behaviors.
- Avoid one query per screenshot or per low-level input step. Query transitions
  that matter to the test's contract and keep unrelated visual checks independent.

## Phased Work

### Phase 1: Worktree audit and fixture ledger

- Review the complete current diff, including the interrupted build's generated
  outputs. Preserve unrelated changes and identify which partial query changes
  are valid, incomplete, or need correction.
- Enumerate the 91 fixtures in `tests/gui/` in a checked-in migration ledger.
  For each, record whether a WM is live, the WM-owned state it tests, current
  indirect readiness/state checks, query assertions to add, visual assertions to
  retain, and any reason a query is inapplicable.
- Classify mixed fixtures by phase, not just by filename: a framebuffer test may
  enter graphics while the WM is down and later start it; query only during the
  live-WM phase.
- Finalize the smallest snapshot fields and predicate grammar against this
  ledger before broad fixture edits.

### Phase 2: Complete and test the protocol/CLI

- Audit snapshot construction for consistency while the WM event loop handles
  requests, response ordering, title bounds, total output bounds, and queue
  failure behavior. Ensure each response is either complete or clearly failed.
- Audit query-only client state transitions, protocol compatibility, invalid
  requests, disconnects, and restrictions against sending further actions.
- Audit the CLI's socket setup, framed reads/writes, JSON escaping, output
  limits, and error paths; add the necessary protocol and lifecycle comments.
- Add focused tests for valid snapshots, duplicate and absent selectors,
  malformed frames, wrong message order, oversized snapshots, truncated
  responses, and query-client cleanup.
- Add a live-WM smoke fixture that exercises the packaged CLI and runner from
  the guest, including a positive query and a bounded wait. Confirm it fails
  clearly when the CLI or WM response is missing.

### Phase 3: Complete and measure runner support

- Test directive parsing for supported objects and properties, duplicate or
  invalid fields, quoted titles, numeric bounds, booleans, and exact selector
  semantics.
- Test snapshot validation and predicate matching against malformed and
  incomplete JSON, duplicate titles, absent windows, and unknown fields.
- Test that query waits honor one end-to-end deadline even if a serial command
  or guest query stalls; diagnostics must retain the last useful result.
- Measure query latency and output size with 1, typical, and stress-level window
  counts. Set safe response limits and choose host polling versus guest-side
  predicate polling based on that measurement.
- Verify a query after QMP input observes the eventual state through a bounded
  wait, rather than assuming QMP command completion ordered the guest event
  before the query request.

### Phase 4: Pilot migration

Migrate a small set that exercises distinct state and load paths before touching
the remaining fixtures:

- `wm-window-state.test` and `wm-title-state.test`: identity, focus, and
  minimized/restored or title-state transitions.
- `wm-fullscreen.test` and `wm-absolute-pointer.test`: mode/geometry and cursor
  state, while retaining pixel checks for actual composition and pointer
  rendering.
- `wm-many-windows.test`: count, representative window identity/state, and
  query cost at high window counts; retain only visual checks that prove the
  taskbar or composited result.
- `fltk-demo.test` or `gui-cleanup.test`: real application readiness and window
  teardown, while keeping guest-observed callback/resource assertions.

Use the pilot to settle the query shape, timeout behavior, diagnostic quality,
and runtime cost. Do not start mass migration until these fixtures pass and the
full-snapshot polling cost is acceptable or addressed.

### Phase 5: Migrate the full fixture set

Use the ledger to migrate all applicable fixtures in reviewable groups:

1. Startup, launcher, application readiness, and cleanup: wait for the intended
   window to be mapped/visible before injecting dependent input; assert closure
   or disappearance independently of process and resource cleanup.
2. Window state and interaction: focus, stacking, occlusion, minimize/restore,
   maximize, fullscreen, resize, move, and recovery. Assert queried geometry or
   flags when those are the contract; retain visual checks for rendered pixels.
3. Cursor and pointer: query global cursor position/shape when cursor state is
   under test; keep pixel checks when sprite rendering or hit-testing is under
   test.
4. Application workflows: use window readiness/focus queries before dependent
   input, but keep application-specific serial/file markers and screenshots to
   prove input was consumed and content rendered.
5. Capacity and multi-window workflows: use window counts and stable IDs or
   titles for boundary objects; avoid polling and serial-querying every item in
   large taskbar sweeps.
6. Framebuffer/console and expected-WM-down phases: leave at the device, serial,
   and pixel layers, documenting them as deliberate query exceptions.

After each group, update the ledger and run its focused fixtures. Do not remove
visual checks merely because a matching query exists; retain at least one
meaningful screenshot where practical and preserve the behavior that made the
fixture valuable.

### Phase 6: Full validation

- Run GUI parser and matcher unit tests, protocol tests, and the live query smoke
  fixture.
- Run `python3 .codex/skills/code-check/scripts/check_code.py src app tests`.
- Rebuild affected app targets and `make disk-image-vbe_1024x768` before QEMU
  GUI testing.
- Run all migrated GUI fixtures, then repeat representative race-sensitive
  cases at `SMP=16` (including lifecycle, fullscreen, and many-window paths) to
  check readiness and transition stability.
- Compare the final fixture ledger with the 91-file inventory. Every live-WM
  fixture must either contain a relevant query assertion or have a specific,
  reviewed reason for not doing so.

## Exit Criteria

- The protocol and CLI are read-only, bounded, and covered for normal, malformed,
  truncated, oversized, and disconnect paths.
- Existing GUI input and visual directives remain supported alongside the
  additive WM query and wait directives.
- Every applicable live-WM fixture uses query state for the WM-owned behavior
  it tests; the remaining exceptions are enumerated in the ledger.
- Query waits are bounded end to end, ordered as state predicates rather than
  assumed QMP barriers, and report actionable last-state diagnostics.
- Pixel and guest-observed assertions remain for rendering and application
  behavior; WM queries have not been used to claim that those layers succeeded.
- The scanner, required builds, focused tests, and complete GUI suite pass, or
  any unavailable/failing gate is recorded with its cause.
