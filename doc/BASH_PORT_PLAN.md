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
  /bin/oksh         <- stage-1/initrc scripts, test harness, and /etc/passwd default
  /usr/bin/bash     <- packaged and runnable on demand + covered by shell/TTY tests

GTK image (hd3-gtk.img — make run-gtk / make debug-gtk):
  /etc/passwd       -> root:x:0:0:root:/root:/usr/bin/bash
  /etc/shells       -> /bin/oksh, /usr/bin/bash
  getty             -> resolves pw_shell (/usr/bin/bash -l, fallback /bin/oksh)
  /usr/bin/terminal -> resolves $SHELL / pw_shell (/usr/bin/bash in GTK, /bin/oksh in standard)
  sshd / tmux / vim -> already read pw_shell / $SHELL (/usr/bin/bash in GTK)
  init / initrc     -> stay on /bin/oksh for deterministic early-boot scripting
```

---

## Scope and Design Decisions

1. **Upstream Version & Interactive Feature Set**:
   - Pin **GNU Bash 5.2.37** (`https://mirrors.kernel.org/gnu/bash/bash-5.2.37.tar.gz`,
     SHA-256 `9599b22ecd1d5787ad7d3b7bf0c59f312b3396d1e281175dd1f8a4014da621ff`),
     which uses mature C99/C11 prototypes compatible with both GCC 13 and
     Fedora 45 / Ubuntu 26.04 compilers in CI.
   - Enable interactive features: Readline (`emacs` and `vi` editing modes),
     command/filename/programmable completion, persistent command history
     (`~/.bash_history`), UTF-8 multibyte prompt/line width calculation
     (`C.UTF-8` + Sarasa Gothic SC / emoji in `terminal`), `SIGWINCH` terminal
     reflow, directory stack (`pushd`/`popd`/`dirs`), aliases, arrays, brace
     expansion, extended globs, `[[ ... ]]`, `$(( ... ))`, and `PROMPT_COMMAND`.
   - Disable features unsupported on Mario's static musl userland: `dlopen`
     loadable builtins (`--disable-loadable-builtins`), NLS message catalogs
     (`--disable-nls`), `/dev/tcp` & `/dev/udp` net-redirections, and dynamic
     linking.

2. **Bundled Readline (Multibyte Enabled) vs Shared `app/usr/readline.mk`**:
   - `app/usr/build-readline.sh` currently builds `readline-8.3` with
     `--enable-multibyte=no` for SQLite and Python.
   - Build Bash against its **own bundled Readline** (`--without-installed-readline`,
     linked against `NCURSES_INSTALL_DIR`'s `libncurses.a`) with multibyte
     support enabled (`ac_cv_func_wcwidth=yes`, `bash_cv_wcwidth_broken=no`) so
     interactive UTF-8/CJK Pinyin IME input in the GUI terminal tracks cursor
     columns accurately without disturbing existing Python/SQLite builds.

3. **Kernel vs Userspace Boundary for Job Control & Redirections**:
   - Audit whether interactive Bash hits missing syscalls on Mario:
     - `musl`'s `getpgrp()` already calls `SYS_getpgid(0)` (implemented in
       `src/kernel/sys.c:74`), `dup2`/`fcntl(F_DUPFD*)`/`pipe2` are implemented,
       and TTY `TIOCGPGRP`/`TIOCSPGRP`/`TIOCSCTTY` are implemented in
       `src/fs/char/tty.c`.
     - Check `sys_waitpid()` (`src/kernel/exit.c:486`): verify `WUNTRACED`
       handling (`TASK_STOPPED` is currently reported unconditionally even when
       `WUNTRACED` is omitted — fix `if (!(option & WUNTRACED)) continue;` if
       needed so non-job-control waits do not reap stopped children
       unexpectedly) and `SIGCONT` wakeup semantics if `--enable-job-control` is
       enabled. If kernel job-control edge cases remain out of scope, configure
       Bash cleanly or fix the minimal kernel `waitpid`/`SIGCONT` gap in a
       dedicated milestone.
     - Disable `/dev/fd` process substitution (`bash_cv_dev_fd=absent`):
       `/proc/self/fd/<n>` currently resolves via `proc_follow_link` rather than
       pipe re-open semantics, so `bash_cv_dev_fd=absent` avoids broken `<(...)`
       assumptions.

4. **Packaging Path & `PATH` Precedence**:
   - Install the stripped static binary at `/usr/bin/bash` (and license at
     `/usr/share/doc/bash/COPYING`) in `rd/copy_files.py` so both `ramdisk0_rootfs`
     (`hd3.img`) and `ramdisk0_rootfs-gtk` (`hd3-gtk.img`) include `/usr/bin/bash`.
   - `/etc/profile` sets `PATH=/bin:/usr/bin:/bin/toybox`, so `/usr/bin/bash`
     naturally shadows the `/bin/toybox/bash -> toybox` symlink without removing
     toybox's fallback applets on initrd-only boots.
   - Keep `rd0` / `rd0-gtk` initrd staging unchanged (`rd/make-rd0.py` excludes
     `/usr/*` from the 5 MiB MarioFS initrd, so `/usr/bin/bash` lives on the
     640 MiB ext2 `/dev/hdc5` root partition where ~266 MiB is currently used).

5. **User Shell Selection Scoped to the GTK Image**:
   - Keep `rd/_ramdisk0/etc/passwd` as `root:x:0:0:root:/root:/bin/oksh` so all
     existing shell, TTY, GUI, and SSH tests on `hd3.img` keep their exact boot
     prompt (`/ # `), process names (`pgrep -x oksh`, `btop`, `top`, `tmux`),
     and startup timing.
   - Add `rd/_ramdisk0-gtk/etc/passwd` with `root:x:0:0:root:/root:/usr/bin/bash`
     and `rd/_ramdisk0/etc/shells` listing `/bin/oksh` and `/usr/bin/bash`.
   - Update interactive session launchers that currently hardcode `/bin/oksh` so
     they honor the user's configured `pw_shell` from `/etc/passwd` (with
     fallback to `/bin/oksh` if `pw_shell` is missing or not executable, e.g. on
     `root=/dev/rd0` ramdisk-only boots where `/usr` is empty):
     - `app/system/getty/main.c`: look up `getpwuid(0)` (or `root`), set
       `HOME`/`USER`/`LOGNAME`/`SHELL` (keeping cwd `/` on standard `/bin/oksh`
       boots or only changing cwd when launching interactive login shells if
       desired — note `lit_shell_test.py` and `lit_tty_test.py` expect the
       standard boot prompt `/ # ` at cwd `/`, so `getty` must preserve cwd `/`
       or only `cd ~` in `~/.bash_profile` on GTK if desired), and exec
       `pw_shell` with `-l` (falling back to `/bin/oksh -l`).
     - `app/usr/terminal/main.c` (`terminal_spawn_pty`):
       - Interactive launch (`command == NULL`): resolve shell via `$SHELL` (if
         executable) -> `getpwuid(getuid())->pw_shell` (if executable) ->
         `/bin/oksh`, export `SHELL=<resolved>`, and `execl(resolved, ..., NULL)`.
       - Programmatic `--command <cmd>` (`command != NULL`): **keep**
         `execl("/bin/oksh", "oksh", "-c", command, NULL)` unchanged so
         `mario-wm` launcher commands and `tests/gui/*.test` fixtures retain
         exact `oksh -c` semantics.
     - `sshd` (`app/usr/openssh-10.6p2/session.c`) and `tmux`
       (`app/usr/tmux-3.8/tmux.c`) already read `pw->pw_shell` / `$SHELL` (with
       `tmux`'s `checkshell()` verifying leading `/` and `access(X_OK)`), so GTK
       SSH logins and `tmux` panes automatically launch `/usr/bin/bash`.
     - `app/system/init/main.c` (`run_initrc`) and `/sbin/initrd.exe` stay on
       `/bin/oksh` / C syscalls so early boot never depends on Bash.

6. **Interactive Shell Configuration Files**:
   - Keep `/etc/profile` POSIX-compatible so both `oksh -l` and `bash --login`
     can source it cleanly; guard Bash-specific interactive customization behind
     `[ -n "${BASH_VERSION:-}" ]` or `/etc/bashrc` + `/root/.bashrc` /
     `/root/.bash_profile` + `/etc/inputrc`.
   - Ship sensible interactive defaults:
     - `/etc/bashrc`: interactive guard (`case $- in *i*) ;; *) return ;; esac`),
       `HISTSIZE=1000`, `HISTFILESIZE=2000`, `HISTCONTROL=ignoreboth`,
       `shopt -s checkwinsize histappend`, colored `PS1` when `$TERM` supports
       ANSI colors (`xterm*`, `screen*`, `linux`), and common aliases (`ll`,
       `la`) without breaking non-interactive `bash -c`.
     - `/root/.bash_profile`: sources `/etc/profile` and `~/.bashrc`.
     - `/root/.bashrc`: sources `/etc/bashrc`.
     - `/etc/inputrc`: UTF-8 clean input/output (`set input-meta on`,
       `set output-meta on`, `set convert-meta off`, `set bell-style none`, plus
       standard Home/End/Delete/PageUp/PageDown escape bindings matching
       `terminal` and QEMU serial/curses consoles).

---

## Milestones

| Milestone | Scope | Verification Gate |
| --- | --- | --- |
| M1 — Cross-build GNU Bash | `app/usr/bash.mk`, `app/usr/build-bash.sh`, optional `app/usr/bash.patch`, `app/usr/Makefile`, `.gitignore` | `make app` produces static i386 ELF32 `app/usr/bash-5.2.37-install/bin/bash` with no `INTERP`/`NEEDED` |
| M2 — Kernel/runtime compatibility check | Verify scripts (`#!` via Bash/libc or kernel `execve`), `waitpid`/`WUNTRACED`, signals, pipes, `SIGWINCH`, UTF-8 Readline | Focused shell/PTY smoke runs cleanly on `SMP=1` and `SMP=16` |
| M3 — Rootfs packaging & interactive rc files | `rd/copy_files.py`, `rd/_ramdisk0/etc/{shells,bashrc,inputrc,profile}`, `rd/_ramdisk0/root/{.bash_profile,.bashrc}` | `/usr/bin/bash` present in `ramdisk0_rootfs` & `ramdisk0_rootfs-gtk`; `which bash` -> `/usr/bin/bash` |
| M4 — GTK user shell & session launchers | `rd/_ramdisk0-gtk/etc/passwd`, `app/system/getty/main.c`, `app/usr/terminal/main.c` | GTK getty, `terminal`, `tmux`, and `sshd` start `/usr/bin/bash`; standard image stays on `/bin/oksh` |
| M5 — Automated tests & regression sweep | `tests/shell/bash.test`, `tests/tty/bash-interactive.test`, GTK passwd/image check, `code-check`, full `make test` | New Bash shell + interactive Readline TTY tests pass; `make test` passes on `SMP=1` and `SMP=16` |

---

## Detailed Plan

### M1 — Cross-Build GNU Bash in `app/usr/`

1. Add `app/usr/bash.mk` and `app/usr/build-bash.sh` following `app/usr/AGENTS.md`
   and the existing `wget.mk` / `build-openssh.sh` conventions:
   - Archive: `bash-5.2.37.tar.gz` from `https://mirrors.kernel.org/gnu/bash/bash-5.2.37.tar.gz`
     verified with SHA-256 `9599b22ecd1d5787ad7d3b7bf0c59f312b3396d1e281175dd1f8a4014da621ff`.
   - Build dependency order in `app/usr/Makefile`: `build-bash` depends on
     `build-ncurses` (`$(NCURSES_INSTALL_DIR)/lib/libncurses.a`).
   - Add `/bash-*` to `app/usr/.gitignore`.
2. Handle GNU Bash cross-compile quirks cleanly in `app/usr/build-bash.sh`:
   - Build out-of-tree in `$source_dir/mario` (or clean source tree) so rebuilds
     are hermetic.
   - Pass explicit host compiler for Bash's build-time generators (`mksignames`,
     `mkbuiltins`, `psize.aux`):
     `CC_FOR_BUILD="gcc"` (host native compiler, not `mario-musl-cc`) and
     `CFLAGS_FOR_BUILD="-O2"`.
   - Pass target compiler and linker explicitly (`CC="$CC"`, `LD="$CC"`,
     `AR=ar`, `RANLIB=ranlib`) and override `LD="$CC"` on the `make` command line
     (same `MAKEFLAGS` pitfall documented in `app/usr/build-openssh.sh` so GNU
     make does not inherit `LD=util/mario-musl-ld`).
   - Pass cross-compile `bash_cv_*` cache variables so configure does not fall
     back to pessimistic cross-compile defaults:
     - `bash_cv_getcwd_malloc=yes`
     - `bash_cv_func_sigsetjmp=present`
     - `bash_cv_printf_a_format=yes`
     - `bash_cv_job_control_missing=present` (or `missing` if M2 disables job control)
     - `bash_cv_sys_named_pipes=present`
     - `bash_cv_dev_fd=absent`
     - `bash_cv_wcwidth_broken=no`
     - `ac_cv_func_wcwidth=yes`
   - Configure flags:
     ```sh
     --build="$(sh "$source_dir/support/config.guess")" \
     --host=i686-linux-musl \
     --prefix=/usr \
     --without-bash-malloc \
     --without-installed-readline \
     --enable-readline \
     --enable-history \
     --enable-bang-history \
     --enable-progcomp \
     --enable-alias \
     --enable-arith-for-command \
     --enable-array-variables \
     --enable-brace-expansion \
     --enable-casemod-attributes \
     --enable-casemod-expansions \
     --enable-command-timing \
     --enable-cond-command \
     --enable-cond-regexp \
     --enable-directory-stack \
     --enable-dparen-arithmetic \
     --enable-extended-glob \
     --enable-help-builtin \
     --enable-multibyte \
     --enable-prompt-string-decoding \
     --disable-nls \
     --disable-net-redirections \
     --enable-static-link
     ```
   - Link against `-L${NCURSES_INSTALL_DIR}/lib` with
     `CPPFLAGS="-I${NCURSES_INSTALL_DIR}/include -I${NCURSES_INSTALL_DIR}/include/ncursesw"`
     and `LOCAL_LIBS="-lncurses"` / `TERMCAP_LIB="-lncurses"` so Readline uses
     the terminfo database at `/usr/share/terminfo`.
   - Install binary to `$BASH_INSTALL_DIR/bin/bash` (preserving debug info in
     `app/usr/` like other recipes; `rd/copy_files.py` strips ELF binaries when
     staging into rootfs).

### M2 — Kernel & Runtime Compatibility Verification

1. **Executable script (`#!` shebang) handling**:
   - Note `src/fs/exec.c` (`check_elf_header`) currently returns `-EINVAL` (not
     `-ENOEXEC`) for non-ELF files and does not parse `#!` in kernel space.
   - Verify how Bash handles executing `#!` scripts when `execve()` returns
     `EINVAL` vs `ENOEXEC`:
     - Bash's `shell_execve()` in `execute_cmd.c` falls back to parsing `#!`
       interpreters in userspace when `execve()` fails with `ENOEXEC`! Because
       `src/fs/exec.c:176` returns `-EINVAL` when `check_elf_header(&ehdr)`
       fails, `execve("./script.sh")` returns `EINVAL` instead of `ENOEXEC`,
       which prevents both `musl` `execvp` and `bash` `shell_execve` from
       running `#!` scripts directly.
     - Check whether changing non-ELF magic rejection in `src/fs/exec.c` to
       return `-ENOEXEC` (standard POSIX/Linux behavior when `ehdr` lacks
       `\x7fELF`) is safe for existing tests (`tests/shell/*.test`), and cover
       `#!` script execution in `tests/shell/bash.test`.
2. **`waitpid` / job control & TTY signals**:
   - Test foreground pipelines (`ls | head`, `yes | head -n 1`), `Ctrl-C`
     (`SIGINT`), `SIGWINCH` resize in PTYs, and interactive subshells.
   - Audit `sys_waitpid()` in `src/kernel/exit.c:525`: right now `TASK_STOPPED`
     children are returned even when `(option & WUNTRACED) == 0`. Verify if
     `--enable-job-control` (`Ctrl-Z` / `fg` / `bg` / `jobs`) works cleanly
     once `WUNTRACED` and `SIGCONT` (`TASK_STOPPED -> TASK_RUNNING`) are
     verified, or disable job control if deeper TTY session work would expand
     scope unnecessarily. Document and test whichever behavior ships.
3. **File descriptors & redirections**:
   - Verify `>>` append redirection on ext2 and `/tmp`, heredocs (`<<EOF` and
     `<<'EOF'`), here-strings (`<<<`), command substitution `$(...)`, and
     redirection duplication (`2>&1`, `exec 3>...`). (Note Bash 5.1+ uses pipes
     for small heredocs and `/tmp/sh-thd*` for larger ones; `/tmp` is `01777`
     on `/dev/hdc5`.)

### M3 — Rootfs Packaging & Interactive Configuration Files

1. Stage `/usr/bin/bash` and license in `rd/copy_files.py`:
   - `"app/usr/bash-5.2.37-install/bin/bash": "usr/bin/bash"`
   - `"app/usr/bash-5.2.37/COPYING": "usr/share/doc/bash/COPYING"`
2. Add shell list and interactive startup files under `rd/_ramdisk0/`:
   - `rd/_ramdisk0/etc/shells`:
     ```text
     /bin/oksh
     /usr/bin/bash
     ```
   - `rd/_ramdisk0/etc/profile`:
     - Keep completely compatible with `oksh` and `bash` (retaining
       `PS1='\W \$ '` so `oksh -l` on standard images still prints `/ # ` at `/`
       as expected by `lit_shell_test.py` and `lit_tty_test.py`).
     - If `[ -n "${BASH_VERSION:-}" ] && [ -r /etc/bashrc ]`, source
       `/etc/bashrc`.
   - `rd/_ramdisk0/etc/bashrc`:
     - Return early when non-interactive (`case $- in *i*) ;; *) return ;; esac`).
     - Set `HISTFILE="${HOME:-/root}/.bash_history"`, `HISTSIZE=1000`,
       `HISTFILESIZE=2000`, `HISTCONTROL=ignoreboth`.
     - Enable `shopt -s checkwinsize histappend`.
     - Set `PS1='\u@\h:\w\$ '` (or colorized variant on `xterm*`/`screen*`/`linux`).
   - `rd/_ramdisk0/root/.bash_profile` and `rd/_ramdisk0/root/.bashrc`:
     - `.bash_profile` sources `/etc/profile` (which chains `/etc/bashrc`) or
       `~/.bashrc` so login shells (`getty`, `sshd`, `tmux` login panes) and
       non-login interactive shells (`terminal`, subshells `bash`) get identical
       interactive settings.
   - `rd/_ramdisk0/etc/inputrc`:
     - Configure Readline for clean 8-bit UTF-8 I/O (`input-meta on`,
       `output-meta on`, `convert-meta off`, `bell-style none`), plus ANSI
       cursor/navigation key sequences (`\e[A`/`\e[B`/`\e[C`/`\e[D`, Home/End,
       Delete, Ctrl-Left/Right).
3. Verify rootfs size budget:
   - Stripped static `bash` + Readline + ncurses is ~1.2–1.8 MiB, easily fitting
     within the 640 MiB `/dev/hdc5` ext2 partition (~266 MiB currently used) and
     adding 0 bytes to the 5 MiB `rd0` / `rd0-gtk` initrd.

### M4 — Configure `/usr/bin/bash` as User Shell in GTK Image

1. **GTK overlay `/etc/passwd`**:
   - Create `rd/_ramdisk0-gtk/etc/passwd`:
     ```text
     root:x:0:0:root:/root:/usr/bin/bash
     ```
   - Leave `rd/_ramdisk0/etc/passwd` untouched (`root:x:0:0:root:/root:/bin/oksh`).
   - Because `rd/make-rd0.py:build_gtk_rd0()` overlays `rd/_ramdisk0-gtk` onto
     `ramdisk0_rootfs-gtk` and hashes `rd/_ramdisk0-gtk` in `gtk_stamp_digest()`,
     `make disk-image-gtk` automatically rebuilds `hd3-gtk.img` with the updated
     `/etc/passwd`.
2. **Update `app/system/getty/main.c` to honor `/etc/passwd`**:
   - Query `struct passwd *pw = getpwuid(0);` (falling back to `getpwnam("root")`).
   - Resolve `shell = (pw && pw->pw_shell && pw->pw_shell[0] == '/' && access(pw->pw_shell, X_OK) == 0) ? pw->pw_shell : "/bin/oksh"`.
   - Export `USER`, `LOGNAME`, `HOME`, and `SHELL` from `pw` (defaulting to
     `root`, `/root`, and `shell`).
   - Keep working directory `/` on standard `/bin/oksh` boots so `PS1='\W \$ '`
     continues to emit `/ # ` as expected by `tests/lit_shell_test.py` and
     `tests/lit_tty_test.py` (`BOOT_PROMPT = "/ # "`).
   - Invoke `RunL((char *)shell, "-l", NULL)` (preserving getty's fork/wait
     loop and fallback to `/bin/oksh -l` if `pw_shell` is missing, e.g. on
     `root=/dev/rd0` ramdisk-only boots).
3. **Update `app/usr/terminal/main.c` (`terminal_spawn_pty`) for interactive shells**:
   - When `command != NULL` (`terminal --command ...`): keep
     `execl("/bin/oksh", "oksh", "-c", command, NULL)` unchanged so `mario-wm`
     desktop/file-manager launches and GUI test scripts behave identically in
     all images.
   - When `command == NULL` (interactive GUI terminal):
     - Resolve shell in order:
       1. `getenv("SHELL")` if non-empty, starts with `/`, and `access(..., X_OK) == 0`
       2. `getpwuid(getuid())->pw_shell` if non-empty, starts with `/`, and `access(..., X_OK) == 0`
       3. `"/bin/oksh"` fallback
     - Set `setenv("SHELL", shell, 1)` (and `HOME` / `USER` / `LOGNAME` if unset).
     - `execl(shell, shell_basename, NULL)` (falling back to `/bin/oksh` on exec
       failure).
   - Result:
     - In **standard image** (`hd3.img`, `tests/gui/*.test`): `pw_shell` is
       `/bin/oksh`, so interactive `terminal` still spawns `oksh` — zero GUI
       test breakage.
     - In **GTK image** (`hd3-gtk.img`, `make run-gtk`): `pw_shell` is
       `/usr/bin/bash`, so launching Terminal from the desktop menu, opening new
       `tmux` windows/panes, logging in on VTs/serial via `getty`, and SSHing in
       via `ssh -p <port> root@localhost` all start interactive `/usr/bin/bash`.

### M5 — Verification, Tests & Documentation

1. **Automated guest tests**:
   - `tests/shell/bash.test`: non-interactive and scripted Bash verification on
     the standard image invoking `/usr/bin/bash`:
     - `BASH_VERSION` check and `which bash` resolving to `/usr/bin/bash`
     - arrays (indexed & associative `declare -A`), brace expansion `{1..5}`,
       `[[ ... =~ ... ]]`, `$(( ... ))`, parameter slicing `${var:1:3}`,
       functions/`local`, `source`, heredocs, here-strings `<<<`, pipelines,
       `>>` append, exit statuses/`PIPESTATUS`, and `#!` script execution (if
       enabled in M2).
   - `tests/tty/bash-interactive.test`: interactive Readline + PTY verification
     under `lit_tty_test.py`:
     - Launches `/usr/bin/bash --rcfile /etc/bashrc -i` in a PTY
     - Exercises Readline line editing (`Ctrl-A`, `Ctrl-E`, `Ctrl-W`, history
       Up-arrow recall), Tab filename/command completion, `SIGWINCH` / `COLUMNS`
       update, UTF-8 multibyte input editing, and clean `exit`.
   - Image-builder unit test (`tests/test_mkdisk.py` or `tests/test_make_rd0.py`):
     - Assert `ramdisk0_rootfs/etc/passwd` keeps `/bin/oksh`,
       `ramdisk0_rootfs-gtk/etc/passwd` sets `/usr/bin/bash`, and
       `usr/bin/bash` exists and is executable in both staged root trees.
   - GTK image verification:
     - Build `make disk-image-gtk` and verify `getty`, `terminal`, `tmux`, and
       `sshd` resolve `/usr/bin/bash`.
2. **Code-check & full test gates**:
   - Run `python3 .codex/skills/code-check/scripts/check_code.py src app tests`.
   - Rebuild `make kernel app`, `make disk-image-vbe_1024x768`, `make disk-image-text`,
     and `make disk-image-gtk`.
   - Run targeted suites first (`bash.test`, `bash-interactive.test`,
     `gui-terminal.test`, `tmux-1.test`), then `make test` across `SMP=1` and
     `SMP=16`.
