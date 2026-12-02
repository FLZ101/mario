#!/usr/bin/env python3
"""Unit tests for check_code.py and check_kernel_locks.py."""

from __future__ import annotations

from pathlib import Path
import sys
import tempfile
import unittest

SCRIPTS_DIR = Path(__file__).resolve().parent
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

import check_code

REPO_ROOT = SCRIPTS_DIR.parents[3]


class CodeCheckTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.config = check_code.load_config(check_code.DEFAULT_CONFIG)

    def setUp(self):
        self.tempdir = tempfile.TemporaryDirectory()
        self.root = Path(self.tempdir.name)

    def tearDown(self):
        self.tempdir.cleanup()

    def write_file(self, relpath: str, content: str) -> Path:
        path = self.root / relpath
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content)
        return path

    def test_repository_baseline_is_clean(self):
        for subdir in ("src", "app", "tests"):
            findings = check_code.scan_target(
                REPO_ROOT / subdir, self.config, REPO_ROOT
            )
            self.assertEqual(findings, [], f"unexpected findings in {subdir}")

    def test_kernel_spinlock_user_copy_and_inversion(self):
        bad = self.write_file(
            "src/fs/bad.c",
            "void bad(void)\n"
            "{\n"
            "\tspin_lock_irqsave(&tasklist_lock, flags);\n"
            "\tmm_lock(task->mm);\n"
            "\tmemcpy_tofs(dst, src, 16);\n"
            "\tring_buffer_write(&rb, buf, 16, 1);\n"
            "\tmm_unlock(task->mm);\n"
            "\tspin_unlock_irqrestore(&tasklist_lock, flags);\n"
            "}\n",
        )
        messages = [
            msg for _, _, msg in check_code.scan_target(bad, self.config, self.root)
        ]
        self.assertTrue(
            any("tasklist_lock -> mm_lock inversion" in m for m in messages)
        )
        self.assertTrue(any("user-memory copy inside spinlock" in m for m in messages))
        self.assertTrue(any("ring_buffer user copy (u=1)" in m for m in messages))

    def test_kernel_early_return_does_not_mask_subsequent_spinlock_hazards(self):
        bad = self.write_file(
            "src/kernel/early_return.c",
            "int sys_demo(char *user_ptr, unsigned long *oset)\n"
            "{\n"
            "\tunsigned long flags;\n"
            "\tspin_lock_irqsave(&current->lock, flags);\n"
            "\tif (!user_ptr) {\n"
            "\t\tspin_unlock_irqrestore(&current->lock, flags);\n"
            "\t\treturn -EINVAL;\n"
            "\t}\n"
            "\tput_fs_long(1, oset);\n"
            "\t(void)get_fs_byte(user_ptr);\n"
            "\tdown(&sem);\n"
            "\tiput(inode);\n"
            "\tsleep_on(&wq, TASK_INTERRUPTIBLE, NULL);\n"
            "\tspin_unlock_irqrestore(&current->lock, flags);\n"
            "\treturn 0;\n"
            "}\n",
        )
        messages = [
            msg for _, _, msg in check_code.scan_target(bad, self.config, self.root)
        ]
        self.assertEqual(
            sum("user-memory access inside spinlock" in m for m in messages), 2
        )
        self.assertTrue(any("semaphore down() inside spinlock" in m for m in messages))
        self.assertTrue(
            any("sleepable inode cache call inside spinlock" in m for m in messages)
        )
        self.assertTrue(any("sleeping call inside spinlock" in m for m in messages))

        safe_wait = self.write_file(
            "src/kernel/safe_wait.c",
            "int wait_demo(char *user_ptr)\n"
            "{\n"
            "\tACQUIRE_LOCK(&demo_lock);\n"
            "\tif (!ready) {\n"
            "\t\tsleep_on(&demo_wq, TASK_INTERRUPTIBLE, &demo_lock);\n"
            "\t\t(void)get_fs_byte(user_ptr);\n"
            "\t\treturn 0;\n"
            "\t}\n"
            "\tRELEASE_LOCK(&demo_lock);\n"
            "\treturn 0;\n"
            "}\n",
        )
        self.assertEqual(check_code.scan_target(safe_wait, self.config, self.root), [])

    def test_kernel_time64_abi_mismatch_is_flagged(self):
        bad_hdr = self.write_file(
            "src/include/resource.h",
            "struct rusage {\n" "\tstruct timeval64 ru_utime;\n" "};\n",
        )
        findings = check_code.scan_target(bad_hdr, self.config, self.root)
        self.assertEqual(len(findings), 1)
        self.assertIn("corrupts i386 userspace ABI", findings[0][2])

        bad_sys = self.write_file(
            "src/kernel/time_bad.c",
            "int sys_clock_gettime(int clk, struct timespec64 *tp)\n"
            "{\n"
            "\treturn 0;\n"
            "}\n",
        )
        findings = check_code.scan_target(bad_sys, self.config, self.root)
        self.assertEqual(len(findings), 1)
        self.assertIn("i386 ABI mismatch", findings[0][2])

        ok_sys64 = self.write_file(
            "src/kernel/time_ok64.c",
            "int sys_clock_gettime64(int clk, struct timespec64 *tp)\n"
            "{\n"
            "\treturn 0;\n"
            "}\n",
        )
        self.assertEqual(check_code.scan_target(ok_sys64, self.config, self.root), [])

    def test_wm_keysym_keypad_enter_parity_is_flagged(self):
        bad = self.write_file(
            "app/gui/desktop/mario-wm/main.c",
            "static uint32_t wm_keysym(uint16_t scancode, uint32_t modifiers)\n"
            "{\n"
            "\tswitch (scancode) {\n"
            "\tcase 0x1c: return '\\n';\n"
            "\tdefault: return 0;\n"
            "\t}\n"
            "}\n",
        )
        findings = check_code.scan_target(bad, self.config, self.root)
        self.assertEqual(len(findings), 1)
        self.assertIn("0x11c", findings[0][2])

    def test_gui_test_invoking_gui_wm_busy_is_flagged(self):
        bad = self.write_file(
            "tests/gui/redundant-busy.test",
            "GUI-VISUAL-TEST:\n" "SERIAL: /usr/bin/test/gui-wm-busy.exe\n",
        )
        findings = check_code.scan_target(bad, self.config, self.root)
        self.assertEqual(len(findings), 1)
        self.assertIn("gui-wm-busy.exe", findings[0][2])

    def test_app_batch_upload_requires_so_sndbuf(self):
        bad = self.write_file(
            "app/usr-cxx/fltk/window.cxx",
            "class Window {\n"
            "\tgui_surface_upload upload_{};\n"
            "\tvoid negotiate() {\n"
            "\t\tupload_.batch = patch_;\n"
            "\t}\n"
            "};\n",
        )
        findings = check_code.scan_target(bad, self.config, self.root)
        self.assertEqual(len(findings), 1)
        self.assertIn("SO_SNDBUF", findings[0][2])

        good = self.write_file(
            "app/usr-cxx/fltk/good_window.cxx",
            "class Window {\n"
            "\tgui_surface_upload upload_{};\n"
            "\tbool start() {\n"
            "\t\tfd_ = connect_wm();\n"
            "\t\tint send_buffer = GUI_SURFACE_UPLOAD_BATCH_BYTES;\n"
            "\t\tbatch_ = setsockopt(fd_, SOL_SOCKET, SO_SNDBUF, &send_buffer, sizeof(send_buffer)) == 0;\n"
            "\t\tupload_.batch = patch_ && batch_;\n"
            "\t\treturn true;\n"
            "\t}\n"
            "};\n",
        )
        self.assertEqual(check_code.scan_target(good, self.config, self.root), [])

    def test_app_so_sndbuf_before_connect_is_flagged(self):
        bad = self.write_file(
            "app/usr/client/main.c",
            "int open_wm(void)\n"
            "{\n"
            "\tint fd = socket(AF_UNIX, SOCK_STREAM, 0);\n"
            "\tint sz = 65536;\n"
            "\tsetsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sz, sizeof(sz));\n"
            "\tconnect(fd, (struct sockaddr *)&addr, sizeof(addr));\n"
            "\treturn fd;\n"
            "}\n",
        )
        findings = check_code.scan_target(bad, self.config, self.root)
        self.assertEqual(len(findings), 1)
        self.assertIn("before connect()/socketpair()", findings[0][2])

    def test_wm_fork_without_detaching_stdio_is_flagged(self):
        bad = self.write_file(
            "app/gui/desktop/mario-wm/main.c",
            "static int wm_start_application(const char *path)\n"
            "{\n"
            "\tpid_t pid = fork();\n"
            "\tif (pid == 0) {\n"
            "\t\texecl(path, path, NULL);\n"
            "\t\t_exit(127);\n"
            "\t}\n"
            "\treturn 0;\n"
            "}\n",
        )
        findings = check_code.scan_target(bad, self.config, self.root)
        self.assertEqual(len(findings), 1)
        self.assertIn("wm_detach_client_stdio()", findings[0][2])

    def test_terminal_pty_stdout_echo_is_flagged(self):
        bad = self.write_file(
            "app/usr/terminal/main.c",
            "static int terminal_drain_pty(int master, terminal_vt *vt, int *updated)\n"
            "{\n"
            "\tif (write_full(STDOUT_FILENO, buffer, count) < 0)\n"
            "\t\treturn -1;\n"
            "\treturn 0;\n"
            "}\n",
        )
        findings = check_code.scan_target(bad, self.config, self.root)
        self.assertEqual(len(findings), 1)
        self.assertIn("STDOUT_FILENO", findings[0][2])

    def test_gui_test_launcher_race_before_shortcut_is_flagged(self):
        bad = self.write_file(
            "tests/gui/race.test",
            "GUI-VISUAL-TEST:\n"
            "GUI-SEND-KEY: f8\n"
            "GUI-CLICK: assets/desktop-default.png,10,747,35,14\n"
            "GUI-CLICK: assets/desktop-launcher.png,15,642,84,16\n"
            "SERIAL: while ! pgrep -x terminal >/dev/null; do sleep 1; done\n"
            "GUI-SEND-KEYS: meta_l,f\n",
        )
        findings = check_code.scan_target(bad, self.config, self.root)
        self.assertEqual(len(findings), 1)
        self.assertIn("without waiting for window/surface readiness", findings[0][2])

        fixed = self.write_file(
            "tests/gui/fixed.test",
            "GUI-VISUAL-TEST:\n"
            "GUI-SEND-KEY: f8\n"
            "GUI-CLICK: assets/desktop-default.png,10,747,35,14\n"
            "GUI-CLICK: assets/desktop-launcher.png,15,642,84,16\n"
            "SERIAL: while ! pgrep -x terminal >/dev/null; do sleep 1; done\n"
            "GUI-CHECK-RECT: anywhere 64 64 17 24 39\n"
            "GUI-SEND-KEYS: meta_l,f\n",
        )
        self.assertEqual(check_code.scan_target(fixed, self.config, self.root), [])

    def test_gui_fixed_rect_after_fullscreen_transition_is_flagged(self):
        bad = self.write_file(
            "tests/gui/resize.test",
            "GUI-VISUAL-TEST:\n"
            "GUI-CHECK-RECT: 10 10 8 8 16 83 137\n"
            "GUI-SEND-KEYS: meta_l,f\n"
            "GUI-WAIT-FRAME:\n"
            "GUI-CHECK-RECT: 656 496 8 8 16 83 137\n",
        )
        findings = check_code.scan_target(bad, self.config, self.root)
        self.assertEqual(len(findings), 1)
        self.assertEqual(findings[0][1], 5)
        self.assertIn("fixed-coordinate GUI-CHECK-RECT", findings[0][2])

        anywhere = self.write_file(
            "tests/gui/resize-anywhere.test",
            "GUI-VISUAL-TEST:\n"
            "GUI-SEND-KEYS: meta_l,f\n"
            "GUI-WAIT-FRAME:\n"
            "GUI-CHECK-RECT: anywhere 8 8 16 83 137\n",
        )
        self.assertEqual(check_code.scan_target(anywhere, self.config, self.root), [])

        exact_geometry = self.write_file(
            "tests/gui/exact-geometry.test",
            "GUI-VISUAL-TEST:\n"
            "# code-check: exact-geometry (fullscreen bounds are under test)\n"
            "GUI-SEND-KEYS: meta_l,f\n"
            "GUI-WAIT-FRAME:\n"
            "GUI-CHECK-RECT: 0 0 1024 768 68 136 102\n",
        )
        self.assertEqual(
            check_code.scan_target(exact_geometry, self.config, self.root), []
        )

        shell_comment = self.write_file(
            "tests/gui/shell-comment.test",
            "GUI-VISUAL-TEST:\n"
            "SERIAL: <<SCRIPT\n"
            "# code-check: exact-geometry (this is only shell text)\n"
            "SCRIPT\n"
            "GUI-SEND-KEYS: meta_l,f\n"
            "GUI-CHECK-RECT: 656 496 8 8 16 83 137\n",
        )
        findings = check_code.scan_target(shell_comment, self.config, self.root)
        self.assertEqual(len(findings), 1)
        self.assertIn("fixed-coordinate GUI-CHECK-RECT", findings[0][2])

    def test_gui_zero_flood_translated_to_printable_output_is_flagged(self):
        bad = self.write_file(
            "tests/gui/printable-flood.test",
            "GUI-VISUAL-TEST:\n"
            "SERIAL: <<SCRIPT\n"
            'while test "$i" -lt 96; do\n'
            "  dd if=/dev/zero bs=4096 count=16 2>/dev/null | tr '\\000' '#'\n"
            "done\n"
            "SCRIPT\n",
        )
        findings = check_code.scan_target(bad, self.config, self.root)
        self.assertEqual(len(findings), 1)
        self.assertEqual(findings[0][1], 2)
        self.assertIn("printable PTY output", findings[0][2])

        safe = self.write_file(
            "tests/gui/raw-nul-flood.test",
            "GUI-VISUAL-TEST:\n"
            "SERIAL: <<SCRIPT\n"
            'while test "$i" -lt 96; do\n'
            "  dd if=/dev/zero bs=4096 count=16 2>/dev/null\n"
            "done\n"
            "SCRIPT\n",
        )
        self.assertEqual(check_code.scan_target(safe, self.config, self.root), [])

    def test_unmounted_mnt_mutation_in_test_is_flagged(self):
        bad = self.write_file(
            "tests/gui/bad-mnt.test",
            "GUI-VISUAL-TEST:\n"
            "SERIAL: mkdir -p /mnt/work && printf 'hi' >/mnt/work/a.txt\n",
        )
        findings = check_code.scan_target(bad, self.config, self.root)
        self.assertEqual(len(findings), 1)
        self.assertIn("mutates shared /mnt", findings[0][2])

    def test_gui_input_after_fullscreen_toggle_without_mode_ready_is_flagged(self):
        bad = self.write_file(
            "tests/gui/fullscreen-input-race.test",
            "GUI-VISUAL-TEST:\n"
            "# code-check: exact-geometry (fullscreen bounds are under test)\n"
            "GUI-SEND-KEYS: meta_l,f\n"
            "GUI-WAIT-FRAME:\n"
            "GUI-TYPE: size\n",
        )
        findings = check_code.scan_target(bad, self.config, self.root)
        self.assertEqual(len(findings), 1)
        self.assertEqual(findings[0][1], 5)
        self.assertIn("mode_pending", findings[0][2])

        synced = self.write_file(
            "tests/gui/fullscreen-input-synced.test",
            "GUI-VISUAL-TEST:\n"
            "# code-check: exact-geometry (fullscreen bounds are under test)\n"
            "GUI-SEND-KEYS: meta_l,f\n"
            "GUI-WAIT-FRAME:\n"
            "GUI-CHECK-RECT: 8 748 16 16 17 24 39\n"
            "GUI-TYPE: size\n",
        )
        self.assertEqual(check_code.scan_target(synced, self.config, self.root), [])


if __name__ == "__main__":
    unittest.main()
