# Interactive GNU Bash (`/usr/bin/bash`) Port and GTK Login Shell Plan

## Goal

Cross-compile GNU Bash for interactive use on Mario (i386/musl static ELF32),
package it at `/usr/bin/bash` in both standard and GTK rootfs images, and
configure users in the GTK image (`hd1-gtk.img` / `hd3-gtk.img`, launched via
`make run-gtk` and `make debug-gtk`) to use `/usr/bin/bash` as their login and
interactive shell while keeping standard/test images (`hd1.img` / `hd3.img`)
defaulting to `/bin/oksh`.

```text
Standard image (hd3.img — make run / make test):
  /bin/oksh         <- stage-2 initrc, test harness, and /etc/passwd default
  /bin/sh           -> oksh (POSIX shell for libc system()/popen(), tmux, vim :!, sshd)
  /usr/bin/bash     <- packaged and runnable on demand + covered by shell/TTY tests

GTK image (hd3-gtk.img — make run-gtk / make debug-gtk):
  /etc/passwd       -> root:x:0:0:root:/root:/usr/bin/bash
  /etc/shells       -> /bin/sh, /bin/oksh, /usr/bin/bash
  getty             -> resolves pw_shell (/usr/bin/bash -l, fallback /bin/oksh -l)
  /usr/bin/terminal -> resolves $SHELL / pw_shell (/usr/bin/bash in GTK, /bin/oksh in standard)
  sshd / tmux / vim -> read pw_shell / $SHELL (/usr/bin/bash in GTK)
  init / initrc     -> stay on /bin/oksh for deterministic early-boot scripting
```

---

## Scope, Concrete Findings & Design Decisions

1. **Upstream Version & Interactive Feature Set**:
   - Pin **GNU Bash 5.2.37** (`https://mirrors.kernel.org/gnu/bash/bash-5.2.37.tar.gz`,
     SHA-256 `9599b22ecd1d5787ad7d3b7bf0c59f312b3396d1e281175dd1f8a4014da621ff`),
     which uses mature C99/C11 prototypes compatible with both GCC 13 and
     Fedora 45 / Ubuntu 26.04 compilers in CI.
   - Enable interactive features: Readline (`emacs` and `vi` editing modes),
     command/filename/programmable completion, persistent command history
     (`~/.bash_history`), UTF-8 multibyte prompt/line width calculation
     (`C.UTF-8` + Sarasa Gothic SC / emoji in `terminal`), `SIGWINCH` terminal
     reflow, directory stack (`pushd`/`popd`/`dirs`), job control (`Ctrl-Z`,
     `jobs`, `fg`, `bg`), aliases, arrays, brace expansion, extended globs,
     `[[ ... ]]`, `$(( ... ))`, and `PROMPT_COMMAND`.
   - Disable features unsupported on Mario's static musl userland: `dlopen`
     loadable builtins (`--disable-loadable-builtins`), NLS message catalogs
     (`--disable-nls`), `/dev/tcp` & `/dev/udp` net-redirections, `/dev/fd`
     process substitution (`bash_cv_dev_fd=absent`), and dynamic linking.

2. **Bundled Readline (Multibyte Enabled) vs Shared `app/usr/readline.mk`**:
   - `app/usr/build-readline.sh` currently builds `readline-8.3` with
     `--enable-multibyte=no` for SQLite and Python.
   - Build Bash against its **own bundled Readline** (`--without-installed-readline`,
     linked against `NCURSES_INSTALL_DIR`'s `libncurses.a`) with multibyte
     support enabled (`ac_cv_func_wcwidth=yes`, `bash_cv_wcwidth_broken=no`) so
     interactive UTF-8/CJK Pinyin IME input in `terminal` tracks cursor columns
     accurately without disturbing existing Python/SQLite builds.

3. **Concrete Kernel Compatibility Fixes Required for Interactive Bash (M2)**:
   Codebase inspection identified four specific kernel/VFS behaviors in `src/`
   that affect interactive Bash, job control, and script execution:
   - **Stop-status encoding in `sys_waitpid()` (`src/kernel/exit.c:520`)**:
     - Currently `do_signal()` sets `current->exit_code = signr` (e.g. `20` for
       `SIGTSTP`), and `sys_waitpid()` copies `status = p->exit_code` raw (`20`).
       In musl (`include/sys/wait.h`), `20` decodes as `WIFSIGNALED(20) == true`
       (`WTERMSIG == 20`, killed!) instead of `WIFSTOPPED` (`(signr << 8) | 0x7f`).
     - Also, `sys_waitpid()` currently returns `TASK_STOPPED` children even when
       `WUNTRACED` is **not** set in `option`!
     - Fix in `src/kernel/exit.c:520`: gate stopped-child reporting on
       `option & WUNTRACED`, and encode the reported status as
       `(p->exit_code << 8) | 0x7f` so `WIFSTOPPED(status)` and `WSTOPSIG(status)`
       match Linux/musl ABI.
   - **Waking `TASK_STOPPED` tasks on `SIGCONT` / `SIGKILL` (`src/kernel/exit.c:20`)**:
     - `send_sig()` sets `p->state = TASK_RUNNING` under `p->lock` when `sig` is
       `SIGCONT` or `SIGKILL`, but never enqueues `p` onto a CPU runqueue! And
       `kill_proc()` / `__kill_pg()` call `send_sig()` without calling
       `wake_up_signalled_process(p)` (unlike `signal_process()`). Even if
       called, `wake_task()` saw `p->state == TASK_RUNNING` and only repaired
       `!task_on_runqueue(p)` when invoked.
     - Fix: call `wake_up_signalled_process(p)` after `send_sig()` in
       `kill_proc()`, `__kill_pg()`, `kill_sl()`, and `sys_kill(-1)` (note lock
       nesting: `tasklist_lock -> scheduler_lock -> p->lock`, matching
       `signal_process()` at `src/kernel/exit.c:195`), so `fg` / `bg` / `kill -CONT`
       immediately re-enqueues stopped tasks on SMP and UP.
   - **Non-ELF `#!` script `execve` errno (`src/fs/exec.c:175`)**:
     - `prep_exec()` currently returns `-EINVAL` when `check_elf_header(&ehdr)`
       rejects a non-ELF file. Both Bash (`shell_execve()`) and POSIX shells
       only fall back to userland `#!` / shell-script interpretation when
       `execve()` fails with **`ENOEXEC`** (returning `EINVAL` causes `./script.sh`
       to fail with `Invalid argument`).
     - Fix: return `-ENOEXEC` when `!CHECK_EHDR_MAGIC(ehdr.e_ident)` (or short
       read smaller than `Elf32_Ehdr`), keeping `-EINVAL` for malformed ELF headers.
   - **`/bin/sh` symlink in rootfs (`rd/copy_files.py`)**:
     - Currently `/bin` only contains `/bin/oksh` and `/bin/toybox/` (there is
       no `/bin/sh`!). Yet musl's `system()` and `popen()`, `tmux` (`run-shell`,
       `if-shell`, `pipe-pane`), `vim` (`:!` fallback), `sshd` (`_PATH_BSHELL`),
       and `#!/bin/sh` scripts all hardcode `/bin/sh`.
     - Add `/bin/sh -> oksh` in `rd/copy_files.py` (which also carries into `rd0`
       initrd because `/bin` is copied into `rd0`).

4. **Packaging Path, `PATH` Precedence & Code-Check Exclusions**:
   - Install the stripped static binary at `/usr/bin/bash` (and license at
     `/usr/share/doc/bash/COPYING`) in `rd/copy_files.py` so both `ramdisk0_rootfs`
     (`hd3.img`) and `ramdisk0_rootfs-gtk` (`hd3-gtk.img`) include `/usr/bin/bash`.
   - `/etc/profile` and `terminal` set `PATH=/bin:/usr/bin:/bin/toybox`, so
     `/usr/bin/bash` naturally shadows `/bin/toybox/bash -> toybox` without
     disturbing toybox's fallback applets on initrd-only boots.
   - Add `bash` to `app_exclude_dir_patterns` in
     `.codex/skills/code-check/config/default.json` (`^app/usr/(?:...|bash)-`)
     so `check_code.py` does not scan extracted upstream GNU Bash sources.

5. **GTK Launch Targets & User Shell Scope**:
   - Keep `rd/_ramdisk0/etc/passwd` as `root:x:0:0:root:/root:/bin/oksh` so all
     existing shell, TTY, GUI, and SSH tests on `hd3.img` keep their exact boot
     prompt (`/ # `), process names (`pgrep -x oksh`, `btop`, `top`, `tmux`),
     and startup timing.
   - Add `rd/_ramdisk0-gtk/etc/passwd` with `root:x:0:0:root:/root:/usr/bin/bash`.
   - Fix `quick-run-gtk` / `quick-debug-gtk` consistency (`Makefile:158` and
     `Makefile.run.mk:50`):
     - Currently `run-gtk` and `debug-gtk` depend on `disk-image-gtk` and pass
       `USR_DISK=hd3-gtk.img`, whereas `quick-run-gtk` and `quick-debug-gtk`
       accidentally depend on `disk-image-text` and mount `USR_DISK=hd3.img`
       (the non-GTK rootfs!).
     - Point `quick-run-gtk` and `quick-debug-gtk` at `disk-image-gtk`,
       `RDX=../rd/rdx-gtk`, and `USR_DISK=hd3-gtk.img` so every `*-gtk` launch
       target boots the GTK rootfs with `/usr/bin/bash`.
   - Session launcher updates (honoring `pw_shell` with `/bin/oksh` fallback):
     - `app/system/getty/main.c`:
       - Look up `getpwuid(0)` (fallback `getpwnam("root")`), validate
         `pw->pw_shell` (`pw_shell[0] == '/' && access(pw_shell, X_OK) == 0`),
         and fall back to `"/bin/oksh"` (e.g. on `root=/dev/rd0` ramdisk-only
         boots where `/usr` is empty).
       - Export `HOME`, `USER`, `LOGNAME`, and `SHELL` from `pw` before `RunL`.
       - Keep `getty`'s cwd at `/` before `RunL((char *)shell, "-l", NULL)` so
         standard `/bin/oksh -l` boots still print `/ # ` as expected by
         `lit_shell_test.py` and `lit_tty_test.py`.
     - `app/usr/terminal/main.c` (`terminal_spawn_pty`):
       - Note `mario-wm` spawns `terminal` from `init`, which only has
         `HOME=/root` in `envp_init` (no `SHELL`, `USER`, `LOGNAME`, or
         `TERMINFO`).
       - Export `TERMINFO=/usr/share/terminfo` (so non-login interactive Bash
         and ncurses apps in `terminal` always find terminfo even without `-l`),
         plus `HOME`, `USER`, and `LOGNAME` from `getpwuid(getuid())` when unset (`overwrite = 0`).
       - For `--command <cmd>` (`command != NULL`): **keep**
         `execl("/bin/oksh", "oksh", "-c", command, NULL)` unchanged so
         `mario-wm` launcher commands and `tests/gui/*.test` retain exact
         `oksh -c` behavior.
       - For interactive `terminal` (`command == NULL`): resolve shell via
         `$SHELL` (if executable) -> `pw->pw_shell` (if executable) ->
         `"/bin/oksh"`, `setenv("SHELL", shell, 1)`, and `execl(shell, base, NULL)`.
     - `sshd` (`session.c:1532`) and `tmux` (`tmux.c:90`) already inspect
       `pw->pw_shell` / `$SHELL` with `/bin/sh` fallback, so SSH logins and
       `tmux` panes in GTK automatically start `/usr/bin/bash`.
     - `app/system/init/main.c` (`run_initrc`) and `/sbin/initrd.exe` stay on
       `/bin/oksh` / C syscalls.

6. **Interactive Shell Startup & Readline Configuration**:
   - Startup chain across all interactive entrypoints in GTK:
     - **Login shells** (`getty` `bash -l`, `sshd`, `tmux` default login shell):
       read `/root/.bash_profile` -> sources `/etc/profile` -> sources
       `/etc/bashrc` and `~/.bashrc`.
     - **Non-login interactive shells** (`terminal`, typing `bash` inside a
       shell, `:shell` in `vim`): read `/root/.bashrc` -> sources `/etc/bashrc`.
     - **Non-interactive shells** (`bash -c ...`, `bash script.sh`): skip
       rcfiles; `/etc/bashrc` also guards with `case $- in *i*) ;; *) return ;; esac`.
   - **Login working directory**:
     - Standard `oksh` boots stay in `/` (preserving `BOOT_PROMPT = "/ # "` for
       all `lit_*_test.py` suites).
     - On GTK login shells (`getty` / `sshd`), `/root/.bash_profile` can either
       keep cwd or `cd "$HOME"` when starting at `/`? Check: `sshd` already
       `chdir(pw->pw_dir)` (`/root`) on SSH login; `terminal` inherits `mario-wm`'s
       cwd (`/`). Keeping cwd untouched in `.bash_profile` avoids surprising
       `bash -l` invocations in subdirectories while `cd` with no args always
       jumps to `/root`.
   - **`/etc/inputrc`**:
     - `set input-meta on`, `set output-meta on`, `set convert-meta off`,
       `set bell-style none`, `set enable-bracketed-paste off` (avoids stray
       `\e[?2004h` sequences confusing simple PTY/serial tools while keeping
       paste clean in `terminal` and `tmux`), plus standard Home/End/Delete and
       Ctrl-arrow bindings.

---

## Open Choices (With Recommended Defaults)

Everything needed to implement is clear; the following defaults are assumed
unless you prefer otherwise:

1. **`/bin/sh` target**: Symlink `/bin/sh -> oksh` (fast, lightweight POSIX
   shell in `/bin`, available even on initrd-only `root=/dev/rd0` boots) rather
   than pointing `/bin/sh` at `/usr/bin/bash`.
2. **GTK interactive `PS1` & working directory**:
   - `/etc/bashrc` sets `PS1='\u@\h:\w\$ '` (with ANSI green/blue color on
     `xterm*` / `screen*` / `linux`) for interactive Bash, while `/etc/profile`
     retains `PS1='\W \$ '` for `oksh`.
   - Do not force `cd ~` inside `.bash_profile` / `.bashrc` so `bash -l` or
     subshells preserve the caller's working directory (`sshd` already starts
     in `/root`; `mario-wm` starts in `/` or we can `chdir(home)` in
     `terminal_spawn_pty` only if `cwd` is unset — keeping existing `terminal`
     cwd `/` preserves GUI test expectations).
3. **Job control**: Enable `--enable-job-control` in Bash together with the
   small 20-line kernel fix in `src/kernel/exit.c` (`WUNTRACED` + `(sig << 8) | 0x7f`
   stop status + `wake_up_signalled_process` on `SIGCONT`), so `Ctrl-Z`, `jobs`,
   `fg`, and `bg` genuinely work in interactive Bash!

---

## Milestones

| Milestone | Scope | Verification Gate |
| --- | --- | --- |
| M1 — Kernel job-control & `#!` exec fixes | `src/kernel/exit.c` (`WUNTRACED`, `0x7f` stop status, `SIGCONT` wakeup), `src/fs/exec.c` (`-ENOEXEC` for non-ELF), unit test in `app/test/` | Kernel builds cleanly; `code-check` passes; `waitpid(WUNTRACED)`/`SIGSTOP`/`SIGCONT` and `#!` exec errno tests pass on `SMP=1` & `SMP=16` |
| M2 — Cross-build GNU Bash 5.2.37 | `app/usr/bash.mk`, `app/usr/build-bash.sh`, optional `app/usr/bash.patch`, `app/usr/Makefile`, `app/usr/.gitignore`, `code-check` exclude | `make app` produces static i386 ELF32 `app/usr/bash-5.2.37-install/bin/bash` with no `INTERP`/`NEEDED` |
| M3 — Rootfs packaging & interactive rc files | `rd/copy_files.py` (`/usr/bin/bash`, `/bin/sh -> oksh`, `COPYING`), `rd/_ramdisk0/etc/{shells,bashrc,inputrc,profile}`, `rd/_ramdisk0/root/{.bash_profile,.bashrc}` | `/usr/bin/bash` & `/bin/sh` staged in `ramdisk0_rootfs` and `ramdisk0_rootfs-gtk`; `which bash` -> `/usr/bin/bash` |
| M4 — GTK user shell & session launchers | `rd/_ramdisk0-gtk/etc/passwd`, `app/system/getty/main.c`, `app/usr/terminal/main.c`, `Makefile` / `Makefile.run.mk` (`quick-run-gtk`) | GTK `getty`, `terminal`, `tmux`, and `sshd` launch `/usr/bin/bash`; standard image stays on `/bin/oksh` |
| M5 — Automated tests & regression sweep | `tests/shell/bash.test`, `tests/tty/bash-interactive.test`, `tests/test_mkdisk.py`, `code-check`, full `make test` | Focused Bash shell + Readline TTY + GTK rootfs tests pass; full `make test` passes on `SMP=1` and `SMP=16` |

---

## Detailed Milestone Breakdown

### M1 — Kernel Job-Control (`waitpid` / `SIGCONT`) & `#!` `ENOEXEC` Fixes

1. `src/kernel/exit.c`:
   - In `sys_waitpid()` (`TASK_STOPPED` branch):
     - Require `(option & WUNTRACED)` before reporting a stopped child (`if (!p->exit_code || !(option & WUNTRACED)) continue;`).
     - Format user status as `(p->exit_code << 8) | 0x7f` instead of raw `p->exit_code`.
   - In `kill_proc()`, `__kill_pg()`, `kill_sl()`, and `sys_kill(-1)`:
     - When `send_sig(...) == 0`, call `wake_up_signalled_process(p)` while
       holding `tasklist_lock` (`tasklist_lock -> scheduler_lock -> p->lock` is
       already the established order in `signal_process()` and `do_group_exit()`)
       so tasks transitioned from `TASK_STOPPED` to `TASK_RUNNING` by `SIGCONT`
       or `SIGKILL` are re-enqueued onto a CPU runqueue immediately.
2. `src/fs/exec.c`:
   - In `prep_exec()`: if reading `Elf32_Ehdr` fails or `!CHECK_EHDR_MAGIC(ehdr.e_ident)`,
     return `-ENOEXEC` instead of `-EIO`/`-EINVAL` so Bash (`shell_execve`),
     `oksh`, and `musl` `execvp` can execute `+x` shell scripts and `#!`
     interpreters. Keep `-EINVAL` for invalid ELF class/machine/type/phdrs.
3. Add a compact C regression test (or extend process/signal test) covering:
   - `SIGSTOP` -> `waitpid(pid, &st, 0)` does not return early when `WNOHANG` is
     set without `WUNTRACED`, while `waitpid(pid, &st, WUNTRACED)` returns
     `WIFSTOPPED(st) && WSTOPSIG(st) == SIGSTOP`.
   - `kill(pid, SIGCONT)` resumes the stopped child to completion.
   - `execve()` on a `0755` `#!/usr/bin/bash` text file returns `-1` with
     `errno == ENOEXEC`.

### M2 — Cross-Build GNU Bash 5.2.37 in `app/usr/`

1. Add `app/usr/bash.mk` and `app/usr/build-bash.sh` following `app/usr/AGENTS.md`:
   - Download `https://mirrors.kernel.org/gnu/bash/bash-5.2.37.tar.gz` and check
     SHA-256 `9599b22ecd1d5787ad7d3b7bf0c59f312b3396d1e281175dd1f8a4014da621ff`.
   - Depend on `build-ncurses` (`NCURSES_INSTALL_DIR`).
   - Add `/bash-*` to `app/usr/.gitignore` and `bash` to
     `app_exclude_dir_patterns` in `.codex/skills/code-check/config/default.json`.
2. In `app/usr/build-bash.sh`:
   - Build out-of-tree in `$source_dir/mario`.
   - Set host generator compiler `CC_FOR_BUILD=gcc`, `CFLAGS_FOR_BUILD="-O2"` so
     `mksignames`, `mkbuiltins`, and `psize.aux` run natively on the build host.
   - Pass `CC="$CC"`, `LD="$CC"`, `AR=ar`, `RANLIB=ranlib`, and `make LD="$CC"`
     so inherited `MAKEFLAGS` (`LD=util/mario-musl-ld`) cannot override the
     compiler driver during linking.
   - Cross-compile cache overrides:
     - `ac_cv_func_wcwidth=yes`
     - `bash_cv_wcwidth_broken=no`
     - `bash_cv_getcwd_malloc=yes`
     - `bash_cv_func_sigsetjmp=present`
     - `bash_cv_printf_a_format=yes`
     - `bash_cv_job_control_missing=present`
     - `bash_cv_sys_named_pipes=present`
     - `bash_cv_dev_fd=absent`
     - `bash_cv_termcap_lib=libncurses`
   - Configure with `--host=i686-linux-musl --prefix=/usr --enable-static-link`
     `--without-bash-malloc --without-installed-readline --enable-readline`
     `--enable-history --enable-bang-history --enable-progcomp --enable-multibyte`
     `--enable-job-control --disable-nls --disable-loadable-builtins`
     `--disable-net-redirections`.
   - Link against `-L${NCURSES_INSTALL_DIR}/lib -lncurses`.
   - Install binary to `$BASH_INSTALL_DIR/bin/bash`.

### M3 — Rootfs Packaging & Interactive Configuration Files

1. `rd/copy_files.py`:
   - Stage `"app/usr/bash-5.2.37-install/bin/bash": "usr/bin/bash"` and
     `"app/usr/bash-5.2.37/COPYING": "usr/share/doc/bash/COPYING"`.
   - Create symlink `_force_symlink("oksh", root / "bin" / "sh")` so `/bin/sh`
     exists on both initrd (`rd0`) and ext2 rootfs (`hdc5`).
2. Startup & Readline config files under `rd/_ramdisk0/`:
   - `etc/shells`: `/bin/sh`, `/bin/oksh`, `/usr/bin/bash`.
   - `etc/profile`: keep POSIX-clean for `oksh -l` (`PS1='\W \$ '`), and source
     `/etc/bashrc` when `[ -n "${BASH_VERSION:-}" ] && [ -r /etc/bashrc ]`.
   - `etc/bashrc`: interactive-only (`case $- in *i*) ;; *) return ;; esac`),
     `TERMINFO=/usr/share/terminfo`, `HISTFILE`, `HISTSIZE=1000`,
     `HISTFILESIZE=2000`, `HISTCONTROL=ignoreboth`, `shopt -s checkwinsize histappend`,
     colorized `PS1` on `xterm*`/`screen*`/`linux`, `ll`/`la` aliases.
   - `root/.bash_profile`: sources `/etc/profile` and `~/.bashrc`.
   - `root/.bashrc`: sources `/etc/bashrc`.
   - `etc/inputrc`: UTF-8 clean 8-bit Readline settings (`input-meta on`,
     `output-meta on`, `convert-meta off`, `bell-style none`,
     `enable-bracketed-paste off`) and Home/End/Delete/Ctrl-arrow keybindings.

### M4 — GTK User Shell & Session Launchers

1. `rd/_ramdisk0-gtk/etc/passwd`:
   - Set `root:x:0:0:root:/root:/usr/bin/bash` (while `rd/_ramdisk0/etc/passwd`
     remains `root:x:0:0:root:/root:/bin/oksh`).
2. `app/system/getty/main.c`:
   - Resolve `root` entry via `getpwuid(0)` / `getpwnam("root")`.
   - Pick `pw->pw_shell` if absolute and `access(..., X_OK) == 0`, else `"/bin/oksh"`.
   - Export `HOME`, `USER`, `LOGNAME`, and `SHELL`, keep cwd `/`, and call
     `RunL((char *)shell, "-l", NULL)`.
3. `app/usr/terminal/main.c` (`terminal_spawn_pty`):
   - Set default `TERMINFO=/usr/share/terminfo` plus `HOME`, `USER`, `LOGNAME`
     (with `overwrite = 0`).
   - Keep `command != NULL` (`--command`) on `/bin/oksh -c`.
   - For `command == NULL`, resolve `$SHELL` -> `pw->pw_shell` -> `"/bin/oksh"`
     (requiring leading `/` and `X_OK`), export `SHELL`, and `execl` the
     resolved shell.
4. `Makefile` & `Makefile.run.mk` / `qemu/Makefile`:
   - Wire `quick-run-gtk` and `quick-debug-gtk` to `disk-image-gtk`,
     `RDX=../rd/rdx-gtk`, and `USR_DISK=hd3-gtk.img`.

### M5 — Automated Tests & Full Verification

1. `tests/shell/bash.test`:
   - `which bash` -> `/usr/bin/bash`, `/bin/sh -c` sanity, `BASH_VERSION`,
     arrays & associative arrays, brace/parameter/arithmetic expansion,
     `[[ ... =~ ... ]]`, functions/`local`, heredocs & `<<<`, `>>` append,
     pipelines/`PIPESTATUS`, `#!` script execution, and background/job-control
     `SIGSTOP` + `fg`/`bg` script check.
2. `tests/tty/bash-interactive.test`:
   - Interactive PTY session running `/usr/bin/bash -i`: prompt rendering,
     Readline cursor movement/word kill (`Ctrl-A`, `Ctrl-E`, `Ctrl-W`), history
     Up-arrow recall, Tab completion on a unique `/tmp` path, UTF-8 multibyte
     editing, `Ctrl-Z` + `fg` job resume on a real TTY, and `exit`.
3. `tests/test_mkdisk.py` (or rootfs staging unit test):
   - Verify `ramdisk0_rootfs/etc/passwd` has `/bin/oksh`,
     `ramdisk0_rootfs-gtk/etc/passwd` has `/usr/bin/bash`, and both stage
     executable `usr/bin/bash` and `bin/sh -> oksh`.
4. Run `code-check`, build standard + text + GTK disk images, verify GTK boot
   spawns `/usr/bin/bash` on serial/SSH/terminal, and run `make test` on
   `SMP=1` and `SMP=16`.
