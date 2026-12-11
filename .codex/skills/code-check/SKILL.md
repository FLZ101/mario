---
name: code-check
description: Review and scan kernel C (`src/`), userspace GUI/IPC code (`app/`), and guest test fixtures (`tests/`) for spinlock/user-copy/lock-order hazards, VFS/ext2 concurrency and i386 syscall ABI pitfalls, AF_UNIX surface-upload socket invariants, compositor stdio/IME/scancode pitfalls, and GUI/root-switch test hazards.
---

# Mario Code Check

Use this skill when reviewing or modifying kernel code under `src/`, userspace
GUI/compositor clients under `app/`, or guest shell/TTY/GUI fixtures under
`tests/`.

## Scanner entrypoints

Run the unified checker across `src`, `app`, and `tests` (default):

```sh
python3 .codex/skills/code-check/scripts/check_code.py
```

Or target specific directories or files:

```sh
python3 .codex/skills/code-check/scripts/check_code.py src
python3 .codex/skills/code-check/scripts/check_code.py app tests
```

The standalone kernel lock scanner `scripts/check_kernel_locks.py` remains
available for custom JSON rule files (`--config`), and `scripts/test_check_code.py`
provides host-side unit tests for all scanner rules.

Default project rules live in:

```text
.codex/skills/code-check/config/default.json
```

## What to find

### 1. Kernel concurrency & locking (`src/`)

Find paths that can sleep while a non-sleepable lock is held or while local
interrupts are disabled, and configured lock-order inversions:

- `spin_lock_irqsave()` runs `cli` before acquiring the lock. If the holder
  then sleeps, it may never receive the wakeup IPI and may never resume.
- `memcpy_tofs`, `memcpy_fromfs`, `memcpy_fs`, `(get|put)_(fs|user)_(byte|word|long|long_long)`
  touch user memory and can demand-page fault (`verify_area()` does not prevent
  later faults). Never dereference a user pointer directly in C either.
- `ring_buffer_read(..., 1)` and `ring_buffer_write(..., 1)` copy user memory.
  The `0` variants copy kernel memory.
- Semaphore `down(...)`, inode cache `iget`/`iput`/`__iget`, `schedule()`, and
  `sleep_on(..., NULL)` / `sleep_on_(un)?interruptible(...)` sleep and must
  never execute inside spinlock regions.
- `sleep_on()` releases only the lock passed to it, not an outer spinlock.
- Early-return branches (`if (...) { spin_unlock_irqrestore(...); return -EFAULT; }`)
  only release the lock on the exiting path; code after the branch still holds
  the spinlock (`check_kernel_locks.py` models scopes and early exits).
- `tasklist_lock` and `mm_lock` are mutually non-nestable (`forbidden_pairs`);
  prefer atomic counters maintained under `mm_lock` when reading under
  `tasklist_lock`.
- **i386 vs `time64` UAPI ABI**: Non-`*64` kernel structs in `src/include/*.h`
  (e.g., `struct rusage`) and non-`*64` syscalls (`sys_getrusage`,
  `sys_utimensat`, `sys_nanosleep`, `sys_select`) must use 32-bit `struct timeval`,
  `struct timespec`, or `struct itimerval` — never `struct timeval64` /
  `struct timespec64` / `struct itimerval64`, which corrupts caller stack memory.
- **VFS & ext2 SMP concurrency**:
  - Defer block truncation and on-disk inode freeing of unlinked open files to
    `s_op->delete_inode` on final `iput()` (`i_count == 0 && i_nlink == 0`), and
    unhash the dying inode under `inode_lock` (`I_Deleting`) *before* dropping
    `inode_lock` to sleep so concurrent `iget()` cannot observe a reused `i_ino`.
  - Serialize shared inode-table block read-modify-write in `ext2_read_inode` /
    `ext2_write_inode` with `sb->s_sem`, hold `dir->i_sem` across VFS `lookup`
    and `readdir`, and reject `rmdir` / `rename`-overwrite on mount roots or
    mountpoints (`inode == sb->s_mounted || inode->i_mount`) with `-EBUSY`.

### 2. GUI / compositor / AF_UNIX client code (`app/`)

- **`gui_surface_upload.batch` requires `SO_SNDBUF` expansion**: AF_UNIX stream
  sockets default to a 4 KiB (`PAGE_SIZE`) ring buffer. Enabling 16 KiB/64 KiB
  `gui_surface_upload` batching without expanding `SO_SNDBUF` (e.g., to
  `GUI_SURFACE_UPLOAD_BATCH_BYTES`) fragments every chunk across ~4 `POLLOUT`
  rounds and causes interactive timeouts under load. Gate `.batch` on a
  successful `setsockopt(fd, SOL_SOCKET, SO_SNDBUF, ...)`.
- **Call `setsockopt(..., SO_SNDBUF, ...)` after `connect()` or `socketpair()`**:
  `sys_setsockopt` in `src/fs/socket.c` returns `-ENOTCONN` when `socket->pair`
  is still `NULL`.
- **Flush nonblocking client sockets before `poll()` wait**: After queueing
  handshake/control messages or window damage in `flush()`, drain immediately
  onto the nonblocking socket and re-check toolkit idle callbacks (`Fl::idle`)
  before sleeping until the next timer deadline.
- **Compositor child stdio & root-ramdisk protection**: Ordinary client spawn
  helpers (`wm_start_*`, excluding `wm_start_shell`) in `mario-wm` must call
  `wm_detach_client_stdio()`, and `terminal_drain_pty()` must never mirror raw
  PTY bytes to `STDOUT_FILENO`, or sustained output (e.g., `btop`) will fill
  `/tmp/mario-wm.log` on the 5 MiB root ramdisk (`ENOSPC`).
- **Extended Set-1 scancodes & Pinyin IME key semantics**:
  - `mario_gui_key_event.scancode` encodes extended PS/2 Set-1 keys with bit 8
    (`0x100`). Whenever `wm_keysym()` maps main Enter (`0x1c`), also map Keypad
    Enter (`0x11c`) to `'\n'`.
  - In `mario-wm` Pinyin IME, `Enter` commits raw Pinyin preedit (`use_raw = 1`,
    including `'` syllable separators) and is consumed without forwarding `\n`;
    `Space` and visible `1..9` commit the selected candidate (`use_raw = 0`);
    out-of-range digits and punctuation commit the selected candidate when
    `candidate_count > 0` and fall back to raw preedit only when
    `candidate_count == 0`.

### 3. GUI, TTY, and shell test fixtures (`tests/`)

- **Wait for window/surface readiness before keyboard input**: After launching a
  GUI app asynchronously via desktop launcher (`GUI-CLICK` on a launcher asset)
  or background `SERIAL: ... &`, `pgrep` can succeed while the client is still
  loading fonts and `mario-desktop` still owns focus. Always wait for a visual
  window check (`GUI-CHECK-RECT: anywhere ...`, `GUI-CHECK-SCREEN-RECT: ...,anywhere`,
  taskbar active button) or explicit `window ready` log/file before sending
  `GUI-SEND-KEY`, `GUI-SEND-KEYS` (such as `meta_l,f` / `meta_l,w`), or
  `GUI-TYPE`. Note that checking menu dismissal alone (`GUI-CHECK-RECT` on the
  launcher popup column) does not prove the launched client created its window.
  Likewise, after `GUI-SEND-KEYS: meta_l,f` (fullscreen toggle), `GUI-WAIT-FRAME:`
  alone can be satisfied by an unrelated `mario-desktop` taskbar frame while the
  client's `mode_pending` surface is still uploading (`terminal` defers resize
  uploads by 100 ms via `app_gui_surface_defer`, and `mario-wm` drops client
  key events while `mode_pending` is set). Wait for a fullscreen/restored visual
  check or guest geometry/surface readiness before sending `GUI-TYPE` or client
  keys.
- **Wait for guest-observed input transitions before dependent input**: QMP
  command completion only means the input was queued/sent, not that the guest
  processed it. When a later action depends on an earlier one (for example,
  changing focus before releasing a held mouse button, or clicking a field
  before typing), wait for a visual state or guest log/file marker proving the
  transition occurred. `GUI-WAIT-FRAME:` alone may only observe an unrelated
  compositor frame and does not prove the target client consumed the event.
- **Isolate writable paths under `/tmp`**: Never mutate shared `/mnt` in a test
  unless that fixture explicitly mounts a test filesystem onto `/mnt`.
- **Assert terminal and PTY cleanup independently**: In GUI lifecycle tests,
  verify that the PTY pool returns to baseline and that the specific terminal
  process exits; PTY release can happen before terminal teardown completes.
  Identify the terminal from the launched child’s `PPid` instead of a broad
  `pgrep terminal`. Keep unusually long `SERIAL:` command lines out of inline
  shell chains; use a helper script or heredoc where needed, since long serial
  input can wrap or be truncated. `SERIAL:` actions use the same interactive
  guest shell, so top-level shell state persists between actions.
- **Position-independent assertions**: Follow `AGENTS.md` by using
  `GUI-CLICK`, `GUI-RIGHT-CLICK`, and `GUI-POINT` with rectangles on full-screen
  reference screenshots (preferred over standalone crop assets), and `anywhere`
  rect checks rather than fixed coordinates or full-screen goldens unless
  window geometry, placement, occlusion, cursor motion, taskbar layout/paging,
  or navigation-control hit-testing is itself under test. For these exceptions,
  keep image-based targeting and position-independent visual checks where
  practical unless exact geometry is the assertion. The scanner flags fixed
  `GUI-CHECK-RECT` assertions after a fullscreen toggle because terminal
  reflow can move the pixels being checked. For tests whose subject is exact
  geometry, add a comment such as
  `# code-check: exact-geometry (fullscreen bounds are under test)`.
- **Keep PTY stress payloads cheap to render**: GUI terminal stress fixtures
  should not translate large `/dev/zero` NUL streams into printable characters.
  That forces millions of cell updates and can time out the test; send raw NUL
  bytes when stressing PTY throughput without testing visible glyph rendering.
- **Do not run `gui-wm-busy.exe` inside `tests/gui/*.test`**: Full compositor
  unit sweeps belong in `tests/shell/gui-wm-busy.test`; invoking
  `gui-wm-busy.exe` inside individual GUI tests adds ~55s of redundant runtime
  per fixture.
- **Bound live QEMU cycles and sample boundary UI slots**:
  - Keep repeated live GUI/TTY lifecycle loops (move/resize/VT-switch/fullscreen/
    close/reopen) to 3–4 iterations to verify state reuse and resource
    reclamation; put high-iteration churn in fast native unit binaries.
  - When exercising large window/item counts or paged taskbars/lists, populate
    the full count for capacity/layout coverage, then assert boundary and
    page-transition slots (first, page step, last) rather than clicking and
    serial-polling every slot.
  - Limit cold/warm cache smoke benchmarks in guest tests to 2 passes (1 cold +
    1 warm) unless multi-pass eviction is specifically under test.
- **Post-`switch_root` disk rootfs (`/dev/hdc5`) conventions**:
  - Normal boots run `/init` from initrd, mount ext2 `/dev/hdc5`, and
    `switch_root` into it. Any custom QEMU runner passing `-append` (e.g.,
    `lit_shell_test.py`, `lit_tty_test.py`, `hda_test.py`) must preserve
    `root=/dev/hdc5` unless explicitly testing ramdisk-only fallback.
  - MarioFS-specific tests (`mariofs*.test`) must mount `/dev/rd0` onto a
    unique `/tmp/...` mountpoint instead of assuming `/` is MarioFS.

## Workflow

1. Run the mechanical scanner across modified domains:

   ```sh
   python3 .codex/skills/code-check/scripts/check_code.py src app tests
   ```

2. For kernel changes under `src/`, also inspect every `spin_lock_irqsave`,
   `spin_lock`, or `ACQUIRE_LOCK` region for nested blocking calls (`sleep_on`,
   `schedule`) and stage user-memory copies in a kernel buffer outside the lock.

3. For GUI client or toolkit changes under `app/`, verify nonblocking socket
   writes, `SO_SNDBUF` ordering after `connect()`, and event-loop timeout
   handling when draw callbacks arm idle work.

4. Rebuild the matching bootable disk image (`make disk-image-vbe_1024x768`,
   `make disk-image-text`, or `make disk-image-gtk`) before running QEMU tests.

## Manual searches

```sh
rg -n "spin_lock_irqsave|spin_lock\(|ACQUIRE_LOCK|mm_lock\(" src
rg -n "memcpy_(tofs|fromfs|fs)|(get|put)_(fs|user)_(byte|word|long|long_long)|verify_area" src
rg -n "\bsleep_on\b|\bschedule\b|\bdown\s*\(|\biget\s*\(|\biput\s*\(" src
rg -n "ring_buffer_(read|write)\([^;]*,\s*1\s*\)" src
rg -n "tasklist_lock|mm_lock\(|mm_unlock\(" src
rg -n "timeval64|timespec64|itimerval64" src
rg -n "gui_surface_upload|SO_SNDBUF|wm_detach_client_stdio|0x11c" app
rg -n "desktop-launcher|GUI-SEND-KEYS|gui-wm-busy" tests/gui
```

## Fix pattern for configured lock inversions

For a configured invalid pair such as `tasklist_lock -> mm_lock`, avoid the
second lock. Prefer atomic counters that are maintained under the second lock
and read without it:

```c
spin_lock_irqsave(&tasklist_lock, flags);
task = proc_find_task_locked(pid);
if (task && task->mm) {
    vm_pages = atomic_read(&task->mm->vm_pages);
    rss_pages = atomic_read(&task->mm->resident_pages);
}
spin_unlock_irqrestore(&tasklist_lock, flags);
```

## Fix pattern for user-copy under spinlocks

For AF_UNIX/pipe-style transfers, keep the ring-buffer update `u=0` under the
lock and stage user bytes around the lock.

```c
/* Write path: copy from user before taking the lock. */
staging = kmalloc(stage);
if (!staging)
    return -ENOMEM;
memcpy_fromfs(staging, user_buf, stage);

spin_lock_irqsave(&pair->lock, flags);
n = ring_buffer_write(&peer->receive, staging, stage, 0);
spin_unlock_irqrestore(&pair->lock, flags);
kfree(staging);

/* Read path: copy into staging under the lock, then out after unlock. */
spin_lock_irqsave(&pair->lock, flags);
n = ring_buffer_read(&socket->receive, staging, stage, 0);
spin_unlock_irqrestore(&pair->lock, flags);
memcpy_tofs(user_buf, staging, n);
kfree(staging);
```

## Boundaries

Do not flag `u=0` kernel copies. Do not flag user-memory access that provably
occurs outside all spinlock regions. Do not flag unit-test fake upload sinks
under `app/test/` that exercise `gui_surface_upload` in memory without sockets.
Do not rewrite unrelated code unless the review or scanner identifies an actual
hazard.
