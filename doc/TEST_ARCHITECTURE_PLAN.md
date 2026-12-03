# Test Architecture Redesign Plan

## Goal

Redesign Mario's integration and visual test architecture across `tests/shell/`,
`tests/tty/`, `tests/gui/`, and `tests/net/` so that:

1. **Cross-machine, cross-OS, and cross-QEMU-version runs are deterministic**:
   eliminate shared disk/kernel artifact clobbering, serial TTY prompt-scraping
   races, compositor VT-switch/hangup races, host-clock-sensitive QMP gestures,
   and unsynchronized pixel polling.
2. **End-to-end test execution is dramatically faster**: replace 177+ cold QEMU
   boots, `3.0`s GRUB delays, `1.0`s unconditional visual settle sleeps, and
   `sleep 1` shell loops with warm worker-pooled QEMU sessions, a dedicated raw
   guest RPC agent on `/dev/ttyS1` (COM2), and synchronous compositor idle
   barriers (`WM_SYNC`).

```text
Current architecture (slow & flaky across hosts/QEMU versions):
  [Makefile] -> shared mutable qemu/hd1.img + clean-kernel/flock mutation
  [177+ cold QEMU boots] -> 3s boot delay + GRUB + initrd + switch_root + WM start/kill
  [Control plane] -> pexpect scraping interactive /bin/oksh prompts on /dev/ttyS0
  [GUI sync]      -> 1.0s fixed SCREEN_SETTLE_DELAY + /tmp/mario-wm.frame (+1) + RGB pixel peeks

Target architecture (fast, isolated, deterministic):
  [Immutable artifacts]
    qemu/hd1-vbe.img  (VBE 1024x768)   qemu/hd1-text.img (text console)   qemu/hd1-gtk.img (GTK)
    build/selftest-<name>/kernel.exe + hd1-selftest-<name>.img (zero clean-kernel / zero global mutation)

  [Dedicated guest RPC channel on /dev/ttyS1 (COM2, raw termios)]
    Host GuestAgentClient <== length/line-framed JSON-RPC ==> /sbin/test-agent.exe (when mario.test=1)
    - clean exec (argv/script, env, cwd, exit_code, stdout/stderr, process-group reaper)
    - native wait_file / wait_text / fs_reset (/tmp scratch & leftover app cleanup)
    - /dev/ttyS0 stays untouched for real console, fatal-halt, and interactive TTY/pty tests

  [Deterministic compositor sync & introspection]
    Host / test-agent <== AF_UNIX /tmp/mario-wm.sock ==> mario-wm control query (GUI_PROTOCOL_SYNC_QUERY)
    - drains /dev/gui + /dev/psaux, ordinary client pending transitions, shell window-list snapshots,
      mario-desktop panel commit, and /dev/fb0 scanout flush before replying with structured WM state
    - fixes mario-wm POLLPRI vs /dev/gui VT-switch ordering and POLLHUP full message drain

  [Warm QEMU Worker Pool]
    - Shell worker pool: 1 booted VM per worker (LIT_JOBS) runs dozens of stateless fixtures via RPC
    - GUI worker pool: reusable VMs keyed by (mouse_mode, wm_mode) reset apps + /tmp in <50 ms
    - Isolated cold VMs reserved only for EXPECT-HALT, REBUILD-KERNEL, switch-root, and mount-table mutations
```

---

## Root-Cause Analysis of Current Flakiness & Slowness

### 1. Shared Mutable Disk & Kernel Artifacts
- **`qemu/hd1.img` clobbered across targets**: `make disk-image-vbe_1024x768` and
  `make disk-image-text` (invoked automatically by `make net-test` and `make run`)
  both overwrite `qemu/hd1.img`. Running `make net-test` or `make disk-image-text`
  leaves `hd1.img` without a VBE mode, causing GUI tests to hang waiting for
  `/tmp/mario-wm.started`.
- **In-place `REBUILD-KERNEL:` global mutation**: The 8 `selftest-*` targets run
  `clean-kernel`, overwrite `src/kernel/kernel.exe` and `qemu/hd1.img` under host
  `flock`, and then `clean-kernel` + rebuild the normal kernel afterward—adding
  minutes of serial rebuild latency and breaking concurrent manual runs.

### 2. Serial Prompt Scraping Over `/dev/ttyS0`
- `lit_shell_test.py`, `lit_tty_test.py`, and `lit_gui_test.py` drive guest setup
  by typing shell lines into an interactive `/bin/oksh` login session on
  `/dev/ttyS0` and regex-matching `MARIO_GUI_PROMPT> `.
- Interactive line editing (`80`-column horizontal scroll redraws `< \x08\x08...`),
  kernel `printk` interleaving, background child output, and heredoc echo splits
  cause intermittent timeout/parse failures under CPU contention (`gui-drawing-performance.test`).

### 3. Real Compositor & Timing Races in `mario-wm` and GUI Tests
- **VT-switch input drop (`gui-cleanup.test`)**: In `app/gui/desktop/mario-wm/main.c`,
  `pollfds[1]` (`/dev/fb0` `POLLPRI`) is processed before `pollfds[0]` (`/dev/gui`
  `POLLIN`). When `GUI-SEND-KEYS: meta_l,w` is followed immediately by
  `GUI-SEND-KEY: f1`, the key chord is queued into `/dev/gui` while graphics is
  active, then `F1` switches to text mode in IRQ context. Processing `POLLPRI`
  first sets `server.state.graphics = 0`, causing `wm_emit_input()` to drop
  `meta_l,w`.
- **Premature `POLLHUP` disconnect before `SHELL_SURFACE_COMMIT` (`gui-cleanup.test`)**:
  `mario-desktop` logs `"mario-desktop: private connection ready"` immediately
  after writing `SHELL_SURFACE_COMMIT`. If killed right away, `mario-wm` sees
  `POLLIN | POLLHUP`, drains only a single 8-message quantum, and disconnects the
  client while `SHELL_SURFACE_COMMIT` is still unread (`server.shell_ready == 0`),
  aborting shell replacement.
- **Host wall-clock double-click race (`wm-title-state.test`)**: `WM_TITLE_DOUBLE_CLICK_MS`
  (`500` ms) measures guest `CLOCK_MONOTONIC` across separate host QMP roundtrips
  and synchronous software composition frames; on loaded TCG hosts, two separate
  QMP clicks easily exceed `500` ms, or hit before the pointer position has
  propagated through `psaux`/`vmmouse`.
- **Quantum-split taskbar snapshot race (`wm-many-windows.test`)**: `mario-wm`
  streams window-list updates to `mario-desktop` in `WM_SHELL_SNAPSHOT_QUANTUM`
  (8-window) batches. Checking a static `MENU` button crop matches on Page 0
  before `mario-desktop` finishes receiving all 40 windows and advancing to Page 6,
  so subsequent taskbar slot clicks hit the wrong window.
- **Unconditional host sleeps & cold-boot tax**:
  - `BOOT_MENU_DELAY = 3.0`s on every GUI VM even though `menu.lst.vbe_1024x768`
    already sets `timeout 0`.
  - `SCREEN_SETTLE_DELAY = 1.0`s before visual checks after unsynced input, plus
    `KEY_DELAY = 0.05`s per key/button event.
  - `52` of `90` GUI fixtures wait for `init`'s `mario-wm` to start, kill it, and
    immediately spawn another `mario-wm`.
  - `177+` cold QEMU startups pay BIOS + GRUB + kernel + initrd + `switch_root`
    overhead per micro-test.

---

## Architectural Design

### Pillar 1: Disjoint, Immutable Disk & Selftest Kernel Artifacts

1. **Explicit Boot-Disk Variants (`qemu/Makefile`, `qemu/make-hd1.py`, `Makefile*`)**:
   - Replace ambiguous `qemu/hd1.img` with explicit, non-overlapping images:
     - `qemu/hd1-vbe.img` (`menu.lst.vbe_1024x768`, `mario.test=1` entry or default VBE boot)
     - `qemu/hd1-vbe-1080p.img` (`menu.lst.vbe_1920x1080`)
     - `qemu/hd1-text.img` (`menu.lst.text`)
     - `qemu/hd1-gtk.img` (`menu.lst`, `rdx-gtk`)
   - Keep `make disk-image` building both `hd1-vbe.img` and `hd1-text.img` (plus
     shared `hd2.img` and `hd3.img`). `make net-test` and `make run` use
     `hd1-text.img`; `lit_gui_test.py` uses `hd1-vbe.img`. Neither target can ever
     clobber the other.
2. **Out-of-Tree Per-Selftest Kernel Builds (`src/Makefile`, `Makefile.build.mk`, `tests/lit_kernel.py`)**:
   - Support `O=<builddir>` (or `BUILD_DIR`) in `src/Makefile` so each `selftest-*`
     compiles its objects and `kernel.exe` under `build/selftest-<name>/` without
     running `clean-kernel` or touching `src/kernel/kernel.exe`.
   - Shell selftests (`selftest-kmalloc`, `selftest-page`, `selftest-stack`,
     `selftest-ubsan`) boot `-kernel build/selftest-<name>/kernel/kernel.exe`
     directly with zero disk rebuild.
   - Framebuffer selftests (`selftest-fb-*`, `selftest-fbcon-start-failure`) build
     `qemu/tmp/hd1-<target>.img` from `build/<target>/kernel/kernel.exe` without
     touching `hd1-vbe.img`.
   - Result: `lit_kernel.py` no longer needs global exclusive locks, `clean-kernel`,
     or normal-kernel restoration; selftests can build once and run in parallel.

### Pillar 2: Dedicated Guest Test Agent on `/dev/ttyS1` (COM2)

1. **Boot & Transport (`src/fs/char/serial.c`, `app/system/init/main.c`, `app/system/test-agent/main.c`)**:
   - Mario's kernel already initializes `/dev/ttyS0`..`/dev/ttyS3` (`COM1`..`COM4`).
   - Add `/sbin/test-agent.exe` packaged into `rd0` / rootfs.
   - In `app/system/init/main.c`, check `/proc/cmdline` for `mario.test=1`:
     - When `mario.test=1` is present, skip spawning `getty` on `/dev/ttyS1` and
       instead supervise `/sbin/test-agent.exe /dev/ttyS1`.
     - Also honor optional `mario.wm=0` (do not auto-start `mario-wm` for raw
       `/dev/fb0` / `psaux` / `gui-seat` tests) and `mario.wm=diag` (start
       `mario-wm --diagnostics` directly from `init` so diagnostic tests never
       kill and restart `mario-wm`).
   - QEMU test runners attach a second serial chardev (`-chardev socket,id=agent,path=...,server=on,wait=off -serial stdio -serial chardev:agent` or vice-versa keeping `COM1` = `/dev/ttyS0` and `COM2` = `/dev/ttyS1`).
2. **Framing & Operations**:
   - `/sbin/test-agent.exe` configures `/dev/ttyS1` with `cfmakeraw` (`~ICANON`,
     `~ECHO`, `~ISIG`, `~OPOST`) and speaks single-line JSON messages (`\n`-delimited,
     payload strings hex/base64-safe or JSON-escaped) with monotonic `id`s:
     - `ping`: readiness handshake returning `pid`, `uptime_ms`, `smp`, `fb_available`.
     - `exec`: run `/bin/oksh -c <cmd>` (or direct `argv`) in a dedicated session /
       process group (`setsid()`), capturing `stdout`/`stderr` via pipes up to a
       bounded limit, enforcing timeout with `kill(-pgid, SIGKILL)`, and returning
       `{exit_code, output, elapsed_ms}`. Supports async background spawns cleanly
       because pipes close or detach explicitly when requested (`wait_output=false`
       or redirected to `/tmp/...`).
     - `wait_file`: native C poll (`access()` / `stat()` every `10` ms) for path
       existence/absence or non-empty size—zero shell forks!
     - `wait_file_text`: native C poll (`10` ms interval) until a guest file contains
       a substring or exact line—replaces `while ! grep -q ...; do sleep 0.1; done`.
     - `read_file` / `write_file`: fast binary-safe guest file transfer without
       heredocs.
     - `reset_session`: between pooled tests on the same VM, kill non-system
       processes (everything except PID 1 `init`, kernel threads, `getty`,
       `test-agent`, and active `mario-wm`/`mario-desktop` when preserved), reap
       children, clean `/tmp` scratch files (preserving `/tmp/mario-wm.*` when keeping
       the WM session), reset `/root/.config/mario` overrides if touched, and verify
       PTY/FD baseline cleanliness.
     - `wm_sync` / `wm_state`: invoke the local compositor sync/query RPC (Pillar 3)
       and return structured window/taskbar state in `<2` ms.

### Pillar 3: Compositor Bug Fixes, `WM_SYNC` Barrier & State Introspection

1. **Fix `mario-wm` Event-Loop Races (`app/gui/desktop/mario-wm/main.c`)**:
   - **VT-switch input ordering**: When `server.state.graphics` is currently `1`
     and `pollfds[1].revents & POLLPRI` fires (`1 -> 0` transition), drain pending
     `/dev/gui` and `/dev/psaux` events *before* switching `server.state.graphics = 0`
     and resetting input owner; when `server.state.graphics` is `0` (`0 -> 1`
     transition), process `POLLPRI` first and then read `/dev/gui` + `/dev/psaux`.
   - **Full input drain on `POLLHUP`**: When a client socket reports `POLLIN | POLLHUP`,
     loop `recv()` + `gui_protocol_input_drain()` until the socket returns `0`/`EAGAIN`
     and all complete buffered frames (including `GUI_PROTOCOL_SHELL_SURFACE_COMMIT`)
     are processed before calling `wm_disconnect_client()`.
   - **Deterministic double-click window**: Batch double-clicks in QMP (`input-send-event`
     or sub-`10` ms host pacing after pointer-sync) and raise `WM_TITLE_DOUBLE_CLICK_MS`
     from `500U` to `750U` so TCG scheduling jitter cannot split an intentional
     double-click while unit tests in `gui-wm-busy` continue testing exact fake-clock
     thresholds.
2. **Compositor `WM_SYNC` & Diagnostics Control Query (`protocol.h`, `mario-wm`, `mario-desktop`)**:
   - Add a lightweight control request `GUI_PROTOCOL_SYNC_REQUEST` /
     `GUI_PROTOCOL_SYNC_REPLY` on `/tmp/mario-wm.sock` (usable by `wmctl` /
     `test-agent` after `GUI_PROTOCOL_HELLO`):
   - **Quiescence condition (`wm_is_quiescent`)**: `mario-wm` defers sending
     `GUI_PROTOCOL_SYNC_REPLY` until an event-loop pass completes where:
     1. `/dev/gui` and `/dev/psaux` nonblocking reads have drained to `EAGAIN`,
        and `!server.state.motion_pending`.
     2. Every connected client has `client->drain_input == 0` and no unread
        complete protocol frames in `client->input`, and all outbound `client->output`
        queues are flushed.
     3. No mapped ordinary window has `transition_pending`, `mode_pending`, or
        `state_pending` (with a bounded `1500` ms server-side safety fallback so a
        deliberately hung/stopped test client never wedges `WM_SYNC`).
     4. If `server.shell_pid > 0`: `server.shell_ready == 1`, `server.list_pending == 0`,
        `!shell_client->snapshot_pending`, and `mario-desktop` has acknowledged/committed
        the latest window-list generation (`GUI_PROTOCOL_SHELL_SURFACE_COMMIT` carries
        or acknowledges the processed list serial / taskbar page & slot count).
     5. `server.state.damage.count == 0` and `!server.state.scanout_busy` (latest
        frame is composed and flushed to `/dev/fb0`).
   - **Structured reply payload**: returns `frame_number`, `graphics_active`,
     `shell_ready`, `window_count`, `focused_window_id`, `taskbar_page`,
     `taskbar_pages`, `taskbar_slot_count`, and per-window summaries (up to visible
     query cap: `id`, `x`, `y`, `w`, `h`, `focused`, `maximized`, `minimized`,
     `fullscreen`, `title`).
   - Impact on `lit_gui_test.py`:
     - Replace `SCREEN_SETTLE_DELAY = 1.0`s after input with an immediate `wm_sync`
       call (~`2`–`15` ms!). Only fall back to polling when raw `/dev/fb0` tests run
       without `mario-wm` (`mario.wm=0`).
     - `GUI-WAIT-FRAME:` becomes `wm_sync` when `mario-wm` is active, guaranteeing
       not just "+1 arbitrary frame", but full input -> client -> taskbar -> scanout
       settlement.

### Pillar 4: Warm VM Session Pooling & Fast Runner Execution

1. **Shell Suite (`tests/lit_shell_test.py`)**:
   - Classify each `.test` fixture automatically at parse time:
     - **Poolable (`~60+` of `78` tests)**: uses `RUN:` / `CHECK*` / `TIMEOUT:` /
       `SLEEP:` without `REBUILD-KERNEL:`, `EXPECT-HALT:`, `switch_root`, or
       uncleaned root mounts; runs over `GuestAgentClient` (`ttyS1`) inside a
       long-lived worker VM (`1` VM per `--jobs` worker). Between fixtures,
       `reset_session` cleans `/tmp`, unmounts any stray `/mnt/*` test mounts, and
       kills stray background processes in `<20` ms.
     - **Interactive serial (`oksh-1`, `python-0`, `python-1`, `python.trace`)** and
       **Isolated (`switch-root`, `EXPECT-HALT`, `REBUILD-KERNEL`)**: keep dedicated
       VMs (booting pre-staged out-of-tree selftest kernels without global locks).
2. **GUI Suite (`tests/lit_gui_test.py`)**:
   - Eliminate `BOOT_MENU_DELAY = 3.0`s (`menu.lst.vbe_1024x768` already has
     `timeout 0`).
   - Eliminate `SCREEN_SETTLE_DELAY = 1.0`s by calling `agent.wm_sync()` before
     visual assertions and pointer target lookups, and polling `dump_screen` with
     `25` ms backoff only if needed.
   - Reduce `KEY_DELAY` from `50` ms to `5`–`10` ms and batch QMP click/key/position
     sequences where safe; route `SERIAL:`, `SERIAL-SCRIPT:`, and `SERIAL-WAIT-FILE:`
     through `GuestAgentClient` on `/dev/ttyS1` so zero commands ever contend with
     TTY line-editing or `80`-col echo on `/dev/ttyS0`.
   - Boot-mode profiles via kernel cmdline (`mario.test=1` + `mario.wm=keep|diag|0`):
     - Diagnostic fixtures boot directly into `mario-wm --diagnostics` (or reuse a
       warm `(mouse_mode, wm_mode)` worker VM), saving `52` WM start+kill cycles.
     - Warm GUI VM worker pool resets ordinary GUI clients, `/tmp` test files, VT8
       foreground state, and pointer coordinates `(0, 0)` between compatible
       fixtures; fixtures that intentionally kill `mario-wm` or test boot/halt run
       isolated or respawn cleanly.
3. **TTY & Net Suites (`tests/lit_tty_test.py`, `tests/lit_net_test.py`)**:
   - `lit_tty_test.py`: remove redundant `SLEEP:` padding where `TTY-CHECK` polling
     already synchronizes on tmux pane content; reuse a warm VM + tmux pane across
     compatible TTY fixtures, resetting the guest PTY/shell cleanly between tests.
   - `lit_net_test.py` & `tests/net/*.py`: point all runners at `qemu/hd1-text.img`
     so `net-test` can run concurrently with or right before `gui-test` without
     ever touching `hd1-vbe.img`, and drive guest commands via `GuestAgentClient`
     where applicable to remove `pexpect` prompt waits.

### Pillar 5: Stabilizing Known Flaky Fixtures & Right-Sizing Slow Tests

- `tests/gui/wm-title-state.test`: ensure pointer sync before clicks, batch
  double-click button transitions cleanly without host stall gaps, and synchronize
  via `wm_sync`.
- `tests/gui/wm-many-windows.test`: synchronize on full shell window-list/taskbar
  convergence (`wm_sync` waiting for `list_pending == 0 && !snapshot_pending` +
  `mario-desktop` panel commit) before clicking taskbar navigation/slots.
- `tests/gui/gui-cleanup.test`: fixed at the root cause by `mario-wm` `POLLPRI`
  input drain ordering and `POLLHUP` full message drain, plus replacing `1`s sleep
  loops with fast `10`–`50` ms probes.
- `tests/gui/gui-drawing-performance.test`: `SERIAL:` loops run over raw `ttyS1`
  agent RPC (immune to `oksh` `ttyS0` line-redraw timeouts) and `wm_sync` ensures
  `mode_pending` fullscreen completion before typing `size`.

---

## Milestones & Implementation Plan

### Milestone 1: Disjoint Disk Images & Lockless Out-of-Tree Selftest Kernels
- Update `qemu/make-hd1.py`, `qemu/Makefile`, `Makefile.image.mk`, `Makefile.run.mk`,
  `Makefile`, and `.github/workflows/ci.yml` to produce explicit `hd1-vbe.img`,
  `hd1-vbe-1080p.img`, `hd1-text.img`, and `hd1-gtk.img` (keeping backward-compatible
  targets `disk-image-vbe_1024x768`, `disk-image-text`, `disk-image-gtk`, `disk-image`).
- Update `src/Makefile` and `Makefile.build.mk` so `selftest-*` builds into
  `build/<target>/` without running `clean-kernel` or mutating `src/kernel/kernel.exe`.
- Update `tests/lit_kernel.py`, `tests/test_mkdisk.py`, and `tests/test_lit_skip.py`
  to boot isolated selftest kernel/image paths without global `clean-kernel` rebuilds.

### Milestone 2: Guest Test Agent (`/sbin/test-agent.exe` on `/dev/ttyS1`) & Init Hooks
- Implement `app/system/test-agent/main.c` (`ping`, `exec`, `wait_file`,
  `wait_file_text`, `read_file`, `write_file`, `reset_session`, `wm_sync`) over raw
  `/dev/ttyS1` and package it in `rd/copy_files.py`.
- Update `app/system/init/main.c` to parse `/proc/cmdline` flags (`mario.test=1`,
  `mario.wm=0|diag|keep`): launch `test-agent` on `/dev/ttyS1` instead of `getty`,
  and configure initial `mario-wm` startup mode without start-then-kill waste.
- Add shared Python client `tests/guest_agent.py` + host unit tests (`tests/test_guest_agent.py`).

### Milestone 3: `mario-wm` Race Fixes & Synchronous `WM_SYNC` / State IPC
- Fix `POLLPRI` (`1 -> 0` VT switch) vs `/dev/gui` + `/dev/psaux` drain order and
  `POLLHUP` full input-buffer drain before `wm_disconnect_client()` in
  `app/gui/desktop/mario-wm/main.c`.
- Add `GUI_PROTOCOL_SYNC_REQUEST` / `GUI_PROTOCOL_SYNC_REPLY` (and shell taskbar
  convergence tracking between `mario-wm` and `mario-desktop`) in
  `app/gui/libmario-ui/include/gui/protocol.h`, `mario-wm`, and `mario-desktop`,
  with unit coverage in `app/test/gui-protocol` and `app/test/gui-wm-busy`.

### Milestone 4: Fast Pooled Shell, TTY, and Net Test Runners
- Upgrade `tests/lit_shell_test.py` to use `GuestAgentClient` and a per-worker warm
  QEMU VM pool for stateless/mountable fixtures while isolating `EXPECT-HALT`,
  `switch-root`, and raw `ttyS0` interactive prompt tests.
- Upgrade `tests/lit_tty_test.py` and `tests/net/*.py` to use `hd1-text.img`,
  warm session reuse where safe, and faster readiness polling.

### Milestone 5: Fast, Deterministic GUI Test Runner & Flaky Fixture Stabilization
- Upgrade `tests/lit_gui_test.py` to:
  - boot `hd1-vbe.img` with `BOOT_MENU_DELAY = 0`,
  - execute `SERIAL:` / `SERIAL-WAIT-FILE:` over `GuestAgentClient` (`ttyS1`),
  - synchronize input/visual steps via `wm_sync` instead of `1.0`s `SCREEN_SETTLE_DELAY`,
  - batch multi-edge pointer gestures and reuse warm GUI VMs across compatible
    fixtures (`(mouse_mode, wm_mode)`).
- Audit and tighten `wm-title-state.test`, `wm-many-windows.test`,
  `gui-cleanup.test`, `gui-drawing-performance.test`, and remaining `sleep 1`
  fixtures; update `.codex/skills/code-check` and `AGENTS.md` if any directives/paths
  change.
- Run `code-check`, host unit suites, and full QEMU `SMP=1` and `SMP=16` suites to
  verify stability and measure wall-clock speedup.
