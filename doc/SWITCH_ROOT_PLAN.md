# Ramdisk Bootstrap to Hard-Disk Root (`switch_root`) Plan

## Goal

Boot Mario with the MarioFS ramdisk (`rd0`) mounted as the initial root
filesystem (`/`), run Linux-style early userspace (`/sbin/initrd.exe`) to parse
`root=<dev>` from `/proc/cmdline`, switch root via `/sbin/switch_root` +
`pivot_root(2)` onto the unified ext2 hard-disk partition (`/dev/hdc5`), and
unmount the initial ramdisk once the real `/sbin/init.exe` starts:

```text
bootloader / QEMU (GRUB4DOS, chainloaded boot.bin, or -kernel kernel.exe -initrd rdx)
  (kernel cmdline: "root=/dev/hdc5 rootfstype=ext2"; or "root=/dev/rd0" for ramdisk-only)
  -> kernel mounts /dev/rd0 (mariofs) as initial /
  -> kernel spawns PID 1 (/sbin/initrd.exe on rd0, or rdinit=<path>)
  -> stage-1 /sbin/initrd.exe:
       0. mounts /proc, reads root= / rootfstype= / init= from /proc/cmdline,
          unmounts /proc (if root=/dev/rd0, execs /sbin/init.exe directly on rd0)
       1. mounts /dev/hdc5 (ext2 unified / + /usr) at /newroot
       2. mkdir("/newroot/oldroot", 0755)
       3. execs /sbin/switch_root -c /dev/console /newroot /sbin/init.exe
            - chdir("/newroot") && pivot_root(".", "oldroot") && chdir("/")
            - reopens /dev/console on fds 0, 1, 2 from the new root
            - execv("/sbin/init.exe", ...) onto the ext2 binary
  -> stage-2 /sbin/init.exe (on /dev/hdc5):
       1. umount("/oldroot") (if mounted) to detach rd0 cleanly once rd0 VMAs are gone
       2. mounts /proc, /sys, /sys/kernel/debug
       3. runs /etc/initrc (starts network/sshd; /usr is already present on /)
       4. starts mario-wm (if framebuffer is present) and gettys
```

## Confirmed Design Decisions

1. **Linux-Style `initrd` + `root=` Boot Mode (Default `/dev/hdc5`)**:
   Bootloaders and QEMU pass `root=/dev/hdc5` (default when `root=` is omitted,
   such as under chainloaded `boot.bin`), while passing `root=/dev/rd0` keeps
   the initial MarioFS ramdisk (`rd0`) as `/` for standalone/rescue ramdisk
   boots, and `root=<other_dev>` (with optional `rootfstype=`, `init=`,
   `rdinit=`) selects an alternate root block device.
2. **Unified Partition Layout**: `/` and `/usr` are **merged onto `/dev/hdc5`**
   (GPT partition 5 on `hd3.img` / `hd3-gtk.img`, formatted as ext2 with static
   `/dev` nodes from `rd/device_list`). Partitions `hdc1`..`hdc4` remain
   untouched for FAT32, ext2, GPT, filemanager, and IME test fixtures.

## Current Baseline

- **Kernel boot & root mount**:
  - `src/fs/block/blkdev.c:25` hardcodes `ROOT_DEV = MKDEV(RD_MAJOR, 0)`
    (`/dev/rd0`).
  - `src/fs/super_block.c:98` (`mount_root()`) mounts `ROOT_DEV` at `/`, sets
    `sb->s_covered = NULL`, adds two extra references (`iref(i)` twice on top of
    `read_super`'s `sb->s_mounted` ref), and assigns `current->fs->pwd = i` and
    `current->fs->root = i` on `init_task`.
  - `src/kernel/mario.c:60` hardcodes `execve("/sbin/init.exe", argv_init, envp_init)`
    for PID 1 before starting `[fbcon]` and `[net]` kernel threads.
- **VFS syscalls & `/proc/mounts`**:
  - `SYS_pivot_root` (`src/kernel/entry.S:662`, syscall 217) is currently
    `sys_not_exist`.
  - `sys_chroot()` (`src/fs/open.c:233`) only updates `current->fs->root`; it
    does not move mountpoints or allow unmounting the previous root.
  - `sys_umount()` (`src/fs/super_block.c:297`) treats `dev == ROOT_DEV` as a
    no-op and requires `sb->s_covered != NULL`.
  - `proc_mount_source()` (`src/fs/proc.c:308`) unconditionally prints
    `"mariofs"` whenever `!sb->s_covered`, even if `/` is backed by an AHCI
    partition.
- **Disk & ramdisk images**:
  - `rd/make-rd0.py` builds a 5 MiB `rd0` (`ramdisk0`) and splits `/usr`
    (~262 MiB) into `ramdisk0_usr` / `ramdisk0_usr-gtk`.
  - `qemu/make-hd3.py` formats GPT partitions `hdc1`..`hdc4` (used across
    FAT32, ext2, GPT, filemanager, and IME tests) and puts `ramdisk0_usr` on
    `hdc5` (512 MiB ext2), which `rd/_ramdisk0/etc/initrc` mounts at `/usr`.
  - Static `/dev` nodes are currently created only inside MarioFS ramdisks via
    `rd/tools/rd-make.c` + `rd/device_list`; ext2 partitions populated by
    `qemu/mkdisk.py` do not yet get `/dev` nodes.
- **Existing test expectations**:
  - `tests/shell/proc.test`, `tests/shell/toybox.df.test`,
    `tests/shell/mariofs.*.test`, and `tests/shell/fltk-filemanager-*.test`
    assume `/` and `/tmp` are `mariofs` unless booted with `switch_root=` or
    updated alongside a default flip.

## Scope and Design Choices

### In Scope

1. Kernel command-line capture (`saved_command_line`) exposed via
   `/proc/cmdline`, plus `rdinit=` support in `src/kernel/mario.c` (spawning
   `/sbin/initrd.exe` on `rd0` as PID 1 when present, falling back to
   `/sbin/init.exe`).
2. Full `sys_pivot_root(new_root, put_old)` support in the VFS, plus clean
   unmounting of the pivoted-away initial ramdisk root (`/oldroot`).
3. Accurate root device reporting in `/proc/mounts` when `/` is on a hard-disk
   partition.
4. Populating a unified `/` + `/usr` ext2 root partition on `/dev/hdc5` of
   `hd3.img` / `hd3-gtk.img`, including static `/dev` device nodes from
   `rd/device_list` and strict SSH directory/key permissions.
5. Linux-style early userspace tools (`app/system/initrd` -> `/sbin/initrd.exe`
   and `app/system/switch_root` -> `/sbin/switch_root.exe` + `/sbin/switch_root`
   symlink) plus `/oldroot` unmount cleanup in `/sbin/init.exe`, while keeping
   `rd0` compact and self-contained as both stage-1 initrd and standalone
   `root=/dev/rd0` rootfs.
6. Updating MarioFS/mount guest tests to mount `/dev/rd0` (now free after
   `switch_root`) where MarioFS-specific semantics are tested, plus adding
   dedicated `pivot_root` and `switch_root` tests.

### Out of Scope (Initial Implementation)

- `devtmpfs`, `tmpfs`, bind mounts, or `MS_MOVE` mount-tree surgery (`pivot_root`
  is cleaner and directly matches Mario's `s_covered` / `i_mount` VFS model).
- Network rootfs or compressed initramfs archives.

## Detailed Design

### Milestone 1: Kernel Command Line & `/proc` Root Reporting

**Files**:

- `src/kernel/mario.c`
- `src/include/fs/proc.h` (or `src/include/misc.h`)
- `src/fs/proc.c`

**Changes**:

1. **Save Multiboot command line**:
   - In `mario()` (`src/kernel/mario.c`), copy `(const char *)__vir(m->cmdline)`
     when `m->flags & MB_FLAG_CMDLINE` into a fixed static kernel buffer
     (`saved_command_line[256]`) before memory/userspace initialization.
2. **Parse boot options**:
   - Parse `rdinit=<path>` on the kernel command line (defaulting to
     `"/sbin/initrd.exe"`, with automatic fallback to `"/sbin/init.exe"` if
     `initrd.exe` is absent).
   - Expose the full raw command line via `/proc/cmdline`.
3. **Add `/proc/cmdline`**:
   - Add `PROC_INO_CMDLINE` in `src/fs/proc.c` (`proc_readdir`, `proc_lookup`,
     `proc_file_content`) returning `saved_command_line` followed by `\n`.
4. **Fix `/proc/mounts` root source**:
   - Update `proc_mount_source()` in `src/fs/proc.c:308`:
     - Keep `"mariofs"` when `!sb->s_covered && MAJOR(sb->s_dev) == RD_MAJOR`
       so `root=/dev/rd0` ramdisk boots retain `"mariofs"`.
     - Otherwise format `/dev/<blkdev>` via `proc_blkdev_name()` even when
       `!sb->s_covered`, so an ext2 root on `/dev/hdc5` reports
       `/dev/hdc5 / ext2 rw 0 0`.

### Milestone 2: `sys_pivot_root` and Unmounting Old Root

**Files**:

- `src/include/syscall.h` (already defines `SYS_pivot_root` = 217)
- `src/kernel/entry.S`
- `src/include/fs/fs.h`
- `src/fs/super_block.c`
- `src/fs/inode.c`

**Changes**:

1. **Syscall wiring**:
   - Replace `.long sys_not_exist /* SYS_pivot_root */` in `src/kernel/entry.S:662`
     with `.long sys_pivot_root`.
2. **Validation under `sb_sem` in `sys_pivot_root(const char *new_root, const char *put_old)`**:
   - Copy `new_root` and `put_old` kernel strings with `getname()` before taking
     any spinlocks.
   - Resolve `new_i` (`namei(new_root, &new_i, 1)`) and `put_i`
     (`namei(put_old, &put_i, 1)`).
   - Verify both are directories (`S_ISDIR`).
   - Verify `current->fs->root` is the current global root superblock's
     `old_sb->s_mounted` (`old_sb->s_covered == NULL`).
   - Verify `new_i` is the root of a distinct mounted filesystem:
     `new_sb = new_i->i_sb`, `new_sb != old_sb`, `new_sb->s_mounted == new_i`,
     and `new_sb->s_covered != NULL`.
   - Verify `put_i` lives on `new_sb` (`put_i->i_sb == new_sb`), is not
     `new_i` itself, and is not already a mountpoint (`put_i->i_mount == NULL`).
3. **Mount-tree rewiring**:
   - Pre-allocate updated mountpoint strings (`"/"` and canonical `put_old`
     path, e.g. `"/oldroot"`) with `kmalloc()` before mutating state so
     `-ENOMEM` rolls back cleanly.
   - Detach `new_sb` from `old_covered = new_sb->s_covered`:
     - `old_covered->i_mount = NULL;`
     - `iput(old_covered);`
     - `new_sb->s_covered = NULL;`
   - Attach `old_sb` onto `put_i`:
     - `put_i->i_mount = old_sb->s_mounted;`
     - `old_sb->s_covered = put_i;` (consumes `namei`'s reference on `put_i`,
       matching `do_mount()`).
   - Balance root inode reference counts:
     - `mount_root()` originally gave `old_sb->s_mounted` 3 references (`iget` +
       2x `iref` for `init_task.fs->pwd` and `init_task.fs->root`). When task
       `fs->root` / `fs->pwd` references are moved from `old_root` to
       `new_root` across `init_task` and all live tasks, each swap transfers one
       reference from `old_root` to
       `new_root`, leaving `old_sb->s_mounted` with `i_count == 1` once all
       tasks have switched—matching what `do_umount_sb()` and `fs_may_umount()`
       expect for a normal mounted superblock.
   - Update `ROOT_DEV = new_sb->s_dev`, `new_sb->s_mountpoint = "/"`, and
     `old_sb->s_mountpoint = "/oldroot"`.
   - Drop `namei`'s lookup reference on `new_i` (`iput(new_i)`).
4. **Task `fs_struct` root/pwd migration (SMP & lock-order safe)**:
   - Inspect `init_task` plus `for_each_task(p)` under
     `spin_lock_irqsave(&tasklist_lock, flags)`.
   - Because multiple threads (`CLONE_FS`) can share a single `struct fs_struct`
     and `iput()` can sleep on `i_sem` / `write_inode()`, **never call `iput()`
     inside `tasklist_lock`**:
     - Pre-allocate a deduplication array of `struct fs_struct *` and
       pre-acquire generous references on `new_i` before acquiring
       `tasklist_lock`.
     - Under `tasklist_lock`, deduplicate `p->fs`, replace every `fs->root` and
       `fs->pwd` equal to `old_root` with `new_i`, and count `swapped`.
     - After releasing `tasklist_lock`, return unused `new_i` references via
       `iput(new_i)` and release `swapped` references from `old_root` via
       `iput(old_root)`.
5. **Unmounting `/oldroot`**:
   - In `sys_umount()` (`src/fs/super_block.c:297`), `ROOT_DEV` now equals
     `new_sb->s_dev`, while `old_sb->s_covered` is `put_i` (`!= NULL`).
   - Unmounting `/oldroot` (or `/dev/rd0`) therefore flows through
     `do_umount_sb(old_sb)`:
     - Returns `-EBUSY` if any open fd, active executable `vm_file` mapping, or
       process `cwd`/`root` still references `old_sb`.
     - Succeeds cleanly once stage-2 `init.exe` has `execve()`d off the new
       root and closed old console descriptors.
   - Keep `/dev/rd0` intact as a usable MarioFS ramdisk block device after
     unmounting `/oldroot`, allowing MarioFS tests and userspace tools to mount
     `/dev/rd0` on demand.

### Milestone 3: Hard-Disk Root Partition & Static `/dev` Population

**Files**:

- `rd/make-rd0.py`
- `rd/copy_files.py`
- `rd/Makefile`
- `qemu/mkdisk.py`
- `qemu/make-hd3.py`
- `qemu/Makefile`

**Partition Layout (`hd3.img` / `hd3-gtk.img`)**:

- Keep `hdc1`..`hdc4` (test partitions) unchanged.
- Expand GPT partition 5 (`/dev/hdc5`, 640 MiB ext2, `linux-filesystem` GUID;
  total `hd3` disk size `320 + 640` MiB) and populate it from the unified
  `rd/ramdisk0_rootfs` (or `rd/ramdisk0_rootfs-gtk` for `hd3-gtk.img`):
  - Contains merged `/` + `/usr` (`/sbin`, `/bin`, `/usr`, `/etc` including SSH
    host keys and GTK overlays, `/root`, `/tmp` `01777`, `/var`, `/mnt`,
    `/proc`, `/sys`, `/newroot`, `/oldroot`) plus static `/dev` nodes from
    `rd/device_list`.
- Keep `rd0` (`rd/ramdisk0` -> `rd0` / `rd0-gtk`, 5 MiB MarioFS) containing the
  non-`/usr` base rootfs (~1.8 MiB) + `/dev` so it serves as both stage-1
  initrd and standalone `switch_root=none` rootfs.

**Static `/dev` Support in `qemu/mkdisk.py`**:

- Extend `mkdisk.Partition` with an optional `device_list: Optional[Path] = None`
  attribute (included in `expand_deps()`).
- Add a parser for `rd/device_list` (`NAME TYPE MAJOR MINOR`, supporting
  top-level `/dev/<name>` and `/dev/pts/<N>`) in `qemu/mkdisk.py`.
- During `_populate_filesystem()` on mounted ext2 partitions when `device_list`
  is set:
  - Create `/dev` (`0755`) and `/dev/pts` (`0755`).
  - Create each character/block node via `_root_cmd(["mknod", "-m", mode, ...])`
    (or a single batched root helper invocation so creating ~150 device nodes
    does not spawn 150 `sudo` processes).
  - Ensure `/tmp` preserves sticky mode `01777` and `/root/.ssh` (when present)
    keeps `0700` / `0600` root ownership.

### Milestone 4: Linux-Style `initrd` + `switch_root` + Stage-2 `init`

**Files**:

- `app/system/initrd/main.c`
- `app/system/switch_root/main.c`
- `app/system/init/main.c`
- `rd/_ramdisk0/etc/initrc`
- `rd/copy_files.py`
- `rd/make-rd0.py`

**Stage-1 -> `switch_root` -> Stage-2 Flow**:

1. Ensure `/newroot` and `/oldroot` directories and `/sbin/switch_root -> switch_root.exe`
   symlink exist in rootfs staging (`rd/copy_files.py`).
2. **Stage-1 `app/system/initrd/main.c` (`/sbin/initrd.exe` on `rd0`, PID 1)**:
   - Open `/dev/console` on fds `0, 1, 2`.
   - Temporarily mount `proc` at `/proc`, read `/proc/cmdline`, and `umount("/proc")`:
     - `root=<dev>`: defaults to `"/dev/hdc5"` if omitted.
     - `rootfstype=<fs>`: defaults to `"ext2"`.
     - `init=<path>`: defaults to `"/sbin/init.exe"`.
   - If `root` is `"/dev/rd0"` (or `"ramdisk"` / `"none"`): `execv(init_path, ...)`
     directly on `rd0`.
   - Otherwise mount `root` (`rootfstype`) at `/newroot`, ensure `/newroot/oldroot`
     exists, and `execv("/sbin/switch_root", {"switch_root", "-c", "/dev/console", "/newroot", init_path, ...})`.
3. **`app/system/switch_root/main.c` (`/sbin/switch_root` / `/sbin/switch_root.exe`)**:
   - Usage: `switch_root [-c console] newroot init [args...]` (requires PID 1).
   - Verifies `newroot` is a distinct mounted filesystem from `/`, ensures
     `oldroot` exists inside `newroot`, runs `chdir(newroot)`,
     `syscall(SYS_pivot_root, ".", "oldroot")`, and `chdir("/")`.
   - Reopens `-c console` (default `/dev/console`) from the new root onto fds
     `0, 1, 2` so `rd0`'s `/dev/console` inode reference is released.
   - Calls `execv(init, init_argv)` onto the hard-disk `init.exe`.
4. **Stage-2 `app/system/init/main.c` (`/sbin/init.exe`)**:
   - Opens `/dev/console` on `0, 1, 2` (if not already open) and checks PID 1.
   - Calls `umount("/oldroot")`: since `execve` already tore down PID 1's `rd0`
     ELF `vm_file` mappings, `rd0` unmounts cleanly when pivoted, and harmlessly
     returns `-EINVAL`/`-ENOENT` when booted with `root=/dev/rd0`.
   - Proceeds with normal startup (`mount /proc`, `/sys`, `/sys/kernel/debug`,
     `/etc/initrc`, `mario-wm`, `do_getty()`).
5. In `rd/_ramdisk0/etc/initrc`:
   - Guard `/usr` setup so switched-root boots (where `/usr/bin` is already
     present on `/`) do not try to remount `/dev/hdc5`, while `root=/dev/rd0`
     ramdisk boots can mount `/dev/hdc5` at `/mnt/hdc5` and expose `/usr` via
     symlink (or skip when `/dev/hdc5` is absent).

### Milestone 5: Bootloader Menus & Build/Run Targets

**Files**:

- `qemu/Makefile`
- `qemu/grub4dos-0.4.6a/menu.lst`
- `Makefile.run.mk`
- `Makefile`

**Changes**:

1. Add `KERNEL_CMDLINE ?=` support to `qemu/Makefile` (`$(if $(KERNEL_CMDLINE),-append "$(KERNEL_CMDLINE)")`
   defaulting to `root=/dev/hdc5` on `QUICK_QEMU_FLAGS`), and pass
   `root=/dev/hdc5` in `qemu/grub4dos-0.4.6a/menu.lst*` and QEMU test runners.
2. Add a ramdisk-only (`root=/dev/rd0`) menu entry in
   `qemu/grub4dos-0.4.6a/menu.lst` alongside the default `root=/dev/hdc5` entries.

## Validation & Test Plan

1. **Static Concurrency & Style Check**:
   ```sh
   python3 .codex/skills/code-check/scripts/check_code.py src app tests
   ```
   Specifically verify `sys_pivot_root()` performs zero user-memory copies and
   zero sleeping calls (`iput`, `kmalloc`, `down`) while holding `tasklist_lock`
   or `inode_lock`.

2. **Host Image-Builder Unit Tests**:
   ```sh
   .venv/bin/python tests/test_mkdisk.py
   ```
   - Test `device_list` parsing and batched device-node creation in `mkdisk.py`.
   - Test `hd3` / `hd3-gtk` partition 5 unified rootfs staging and `--deps` output.

3. **VFS `pivot_root` & `switch_root` Shell Tests (`tests/shell/switch-root.test`)**:
   - Rebuild disk image (`make disk-image-vbe_1024x768`) and run:
     ```sh
     .venv/bin/python tests/lit_shell_test.py tests/shell/switch-root.test
     ```
   - Verify `/proc/mounts` reports `/dev/hdc5 / ext2 rw 0 0`, `/oldroot` is
     unmounted, `/dev/rd0` can be mounted cleanly on a `/tmp` scratch directory,
     and `pivot_root` validates arguments (`ENOENT`, `ENOTDIR`, `EINVAL`,
     `EBUSY`).

4. **MarioFS & Regression Suites**:
   - Update MarioFS-specific tests (`proc.test`, `toybox.df.test`,
     `mariofs-reclaim.test`, `mariofs.directory.test`, `mariofs.mmap.test`,
     `mariofs.mmap.stress.test`, `mariofs.perf.test`, `pread-pwrite.test`,
     `fltk-filemanager-copy.test`, `fltk-filemanager-model.test`) so MarioFS
     assertions run against a mounted MarioFS ramdisk (`/dev/rd0`) while `/`
     is ext2 on `/dev/hdc5`.
   - Verify `root=/dev/rd0` ramdisk-root boot and persistence across a
     non-`-snapshot` reboot, plus targeted shell, TTY, network, and GUI tests.
