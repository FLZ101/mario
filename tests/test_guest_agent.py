#!/usr/bin/env python3
"""Host unit and end-to-end PTY/AF_UNIX tests for `/sbin/test-agent.exe` and `GuestAgentClient`."""

from __future__ import annotations

from contextlib import redirect_stdout
import errno
from io import StringIO
import os
import pty
import selectors
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path
from unittest.mock import patch

TESTS_DIR = Path(__file__).resolve().parent
REPO_ROOT = TESTS_DIR.parent
if str(TESTS_DIR) not in sys.path:
    sys.path.insert(0, str(TESTS_DIR))
if str(REPO_ROOT / "rd") not in sys.path:
    sys.path.insert(0, str(REPO_ROOT / "rd"))

import copy_files
from guest_agent import (
    ExecResult,
    GuestAgentClient,
    GuestAgentError,
    GuestAgentRemoteError,
    GuestAgentTimeoutError,
    get_timeout_scale,
    scale_timeout,
)


AGENT_MAIN_C = REPO_ROOT / "app" / "system" / "test-agent" / "main.c"
INIT_MAIN_C = REPO_ROOT / "app" / "system" / "init" / "main.c"


class PtyUnixBridge:
    """Bridge a host PTY master fd to a listening AF_UNIX stream socket (like QEMU chardev)."""

    def __init__(self, master_fd: int, sock_path: Path) -> None:
        self.master_fd = master_fd
        self.sock_path = sock_path
        self._stop_r, self._stop_w = os.pipe()
        os.set_blocking(self.master_fd, False)
        os.set_blocking(self._stop_r, False)
        self._server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self._server.bind(os.fspath(sock_path))
        self._server.listen(1)
        self._server.setblocking(False)
        self._client: socket.socket | None = None
        self._pty_to_sock = bytearray()
        self._sock_to_pty = bytearray()
        self._thread = threading.Thread(target=self._run, daemon=True)

    def start(self) -> None:
        self._thread.start()

    def close(self) -> None:
        try:
            os.write(self._stop_w, b"x")
        except OSError:
            pass
        self._thread.join(timeout=3.0)
        if self._client is not None:
            try:
                self._client.close()
            except OSError:
                pass
            self._client = None
        try:
            self._server.close()
        except OSError:
            pass
        for fd in (self._stop_r, self._stop_w, self.master_fd):
            try:
                os.close(fd)
            except OSError:
                pass
        if self.sock_path.exists():
            self.sock_path.unlink()

    def _run(self) -> None:
        with selectors.DefaultSelector() as sel:
            sel.register(self._stop_r, selectors.EVENT_READ, "stop")
            sel.register(self._server, selectors.EVENT_READ, "accept")
            while True:
                pty_events = selectors.EVENT_READ | (
                    selectors.EVENT_WRITE if self._sock_to_pty else 0
                )
                try:
                    sel.modify(self.master_fd, pty_events, "pty")
                except KeyError:
                    try:
                        sel.register(self.master_fd, pty_events, "pty")
                    except OSError:
                        return

                if self._client is not None:
                    cli_events = selectors.EVENT_READ | (
                        selectors.EVENT_WRITE if self._pty_to_sock else 0
                    )
                    try:
                        sel.modify(self._client, cli_events, "client")
                    except KeyError:
                        sel.register(self._client, cli_events, "client")

                for key, mask in sel.select(timeout=0.05):
                    if key.data == "stop":
                        return
                    if key.data == "accept":
                        try:
                            conn, _ = self._server.accept()
                        except OSError:
                            continue
                        conn.setblocking(False)
                        if self._client is not None:
                            try:
                                sel.unregister(self._client)
                            except Exception:
                                pass
                            self._client.close()
                        self._client = conn
                    elif key.data == "pty":
                        if mask & selectors.EVENT_READ:
                            try:
                                data = os.read(self.master_fd, 4096)
                            except (BlockingIOError, OSError):
                                data = b""
                            if data:
                                self._pty_to_sock.extend(data)
                        if mask & selectors.EVENT_WRITE and self._sock_to_pty:
                            try:
                                n = os.write(self.master_fd, self._sock_to_pty[:1024])
                                del self._sock_to_pty[:n]
                            except (BlockingIOError, OSError):
                                pass
                    elif key.data == "client" and self._client is not None:
                        if mask & selectors.EVENT_READ:
                            try:
                                data = self._client.recv(4096)
                            except BlockingIOError:
                                continue
                            except OSError:
                                data = b""
                            if not data:
                                try:
                                    sel.unregister(self._client)
                                except Exception:
                                    pass
                                self._client.close()
                                self._client = None
                                continue
                            self._sock_to_pty.extend(data)
                        if mask & selectors.EVENT_WRITE and self._pty_to_sock:
                            try:
                                n = self._client.send(self._pty_to_sock)
                                del self._pty_to_sock[:n]
                            except (BlockingIOError, OSError):
                                pass


class TimeoutScalingTests(unittest.TestCase):
    def test_default_and_env_timeout_scale(self) -> None:
        with patch.dict(os.environ, {}, clear=False):
            os.environ.pop("MARIO_TEST_TIMEOUT_SCALE", None)
            self.assertEqual(get_timeout_scale(), 1.0)
            self.assertEqual(scale_timeout(10.0), 10.0)

        with patch.dict(os.environ, {"MARIO_TEST_TIMEOUT_SCALE": "2.5"}):
            self.assertEqual(get_timeout_scale(), 2.5)
            self.assertEqual(scale_timeout(4.0), 10.0)

        with patch.dict(os.environ, {"MARIO_TEST_TIMEOUT_SCALE": "0"}):
            with self.assertRaises(ValueError):
                get_timeout_scale()

        with patch.dict(os.environ, {"MARIO_TEST_TIMEOUT_SCALE": "abc"}):
            with self.assertRaises(ValueError):
                get_timeout_scale()


class PackagingAndInitSourceTests(unittest.TestCase):
    def test_copy_files_lists_and_copies_test_agent_to_sbin(self) -> None:
        buf = StringIO()
        with redirect_stdout(buf):
            copy_files.copy_rootfs_files(None, print_deps=True)
        deps = buf.getvalue().splitlines()
        self.assertTrue(
            any(line.endswith("app/system/test-agent/test-agent.exe") for line in deps),
            f"test-agent.exe missing from copy_rootfs_files deps: {deps[:10]}",
        )

        with tempfile.TemporaryDirectory() as dst_tmp:
            dst = Path(dst_tmp)
            copy_files.copy_files(
                dst,
                {"app/system/test-agent/test-agent.exe": "sbin/test-agent.exe"},
                src_root_dir=REPO_ROOT,
            )
            self.assertTrue((dst / "sbin" / "test-agent.exe").is_file())

    def test_init_cmdline_hooks_present(self) -> None:
        src = INIT_MAIN_C.read_text()
        self.assertIn("mario.test=1", src)
        self.assertIn("mario.wm=0", src)
        self.assertIn("mario.wm=diag", src)
        self.assertIn("mario.wm=keep", src)
        self.assertIn("/sbin/test-agent.exe", src)
        self.assertIn("/tmp/test-agent.log", src)
        self.assertIn('"--diagnostics"', src)


class HostCompiledAgentEndToEndTests(unittest.TestCase):
    bin_dir: tempfile.TemporaryDirectory[str]
    agent_bin: Path
    reset_harness_bin: Path

    @classmethod
    def setUpClass(cls) -> None:
        cls.bin_dir = tempfile.TemporaryDirectory(prefix="mario-agent-bin-")
        out_dir = Path(cls.bin_dir.name)
        cls.agent_bin = out_dir / "test-agent"
        subprocess.run(
            [
                "cc",
                "-std=gnu11",
                "-Wall",
                "-Werror",
                "-O2",
                os.fspath(AGENT_MAIN_C),
                "-o",
                os.fspath(cls.agent_bin),
            ],
            check=True,
        )

        # Build a small wrapper TU that stubs umount() and exercises RESET's
        # /proc scanning, mount unmounting, and /tmp cleanup safely in a sandbox.
        wrapper_c = out_dir / "reset_harness.c"
        wrapper_c.write_text(
            r"""
#include <stdio.h>
#include <stdlib.h>

static int stub_umount(const char *target)
{
    const char *log_path = getenv("TEST_UMOUNT_LOG");
    if (log_path && log_path[0]) {
        FILE *fp = fopen(log_path, "a");
        if (fp) {
            fprintf(fp, "%s\n", target);
            fclose(fp);
        }
    }
    return 0;
}

#include <sys/mount.h>
#define umount(target) stub_umount(target)
#include "agent_main.c"
"""
        )
        (out_dir / "agent_main.c").symlink_to(AGENT_MAIN_C)
        cls.reset_harness_bin = out_dir / "test-agent-reset-harness"
        subprocess.run(
            [
                "cc",
                "-std=gnu11",
                "-Wall",
                "-Werror",
                "-O2",
                os.fspath(wrapper_c),
                "-o",
                os.fspath(cls.reset_harness_bin),
            ],
            check=True,
        )

    @classmethod
    def tearDownClass(cls) -> None:
        cls.bin_dir.cleanup()

    def setUp(self) -> None:
        self.work_dir = Path(tempfile.mkdtemp(prefix="mario-agent-test-"))
        self.tmp_root = self.work_dir / "tmp"
        self.tmp_root.mkdir(parents=True, exist_ok=True)
        self.proc_root = self.work_dir / "proc"
        self.proc_root.mkdir(parents=True, exist_ok=True)
        self.sock_path = self.work_dir / "agent.sock"
        self.umount_log = self.work_dir / "umount.log"
        self.proc: subprocess.Popen[bytes] | None = None
        self.bridge: PtyUnixBridge | None = None

    def tearDown(self) -> None:
        if self.proc is not None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=3.0)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=3.0)
            if self.proc.stderr is not None:
                self.proc.stderr.close()
        if self.bridge is not None:
            self.bridge.close()
        shutil.rmtree(self.work_dir, ignore_errors=True)

    def _start_agent(
        self,
        *,
        binary: Path | None = None,
        proc_root: str | None = None,
    ) -> GuestAgentClient:
        master_fd, slave_fd = pty.openpty()
        slave_name = os.ttyname(slave_fd)
        self.bridge = PtyUnixBridge(master_fd, self.sock_path)
        self.bridge.start()

        env = os.environ.copy()
        env["TEST_AGENT_TMP_ROOT"] = os.fspath(self.tmp_root)
        env["TEST_AGENT_PROC_ROOT"] = (
            os.fspath(self.proc_root) if proc_root is None else proc_root
        )
        env["TEST_AGENT_SHELL"] = "/bin/sh"
        env["TEST_UMOUNT_LOG"] = os.fspath(self.umount_log)

        exe = self.agent_bin if binary is None else binary
        self.proc = subprocess.Popen(
            [os.fspath(exe), slave_name],
            env=env,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
            close_fds=True,
        )
        os.close(slave_fd)

        client = GuestAgentClient(self.sock_path)
        pid = client.connect(timeout=5.0)
        assert self.proc is not None
        self.assertEqual(pid, self.proc.pid)
        return client

    def test_connect_ping_and_basic_exec(self) -> None:
        with self._start_agent() as client:
            assert self.proc is not None
            self.assertEqual(client.ping(), self.proc.pid)
            res = client.exec("printf 'hello %s\\n' world; echo err >&2; exit 7")
            self.assertIsInstance(res, ExecResult)
            self.assertEqual(res.exit_code, 7)
            self.assertIn("hello world\n", res.output)
            self.assertIn("err\n", res.output)

            # Verify child environment, stdin=/dev/null, and FD_CLOEXEC on serial fd
            env_res = client.exec(
                'printf \'HOME=%s\\nTERM=%s\\nPATH=%s\\n\' "$HOME" "$TERM" "$PATH"; '
                "cat; "
                'for fd in /proc/self/fd/*; do readlink "$fd" 2>/dev/null || true; done'
            )
            self.assertEqual(env_res.exit_code, 0)
            self.assertIn("HOME=/root\n", env_res.output)
            self.assertIn("TERM=xterm-256color\n", env_res.output)
            self.assertIn(
                "PATH=/bin:/usr/bin:/bin/toybox:/usr/bin/sbase:/usr/bin/ubase\n",
                env_res.output,
            )
            self.assertNotIn("/dev/pts/", env_res.output)

    def test_exec_background_daemon_keeps_stdout_open_without_hanging(self) -> None:
        with self._start_agent() as client:
            bg_pid_file = self.tmp_root / "bg.pid"
            t0 = time.monotonic()
            res = client.exec(
                f"sleep 30 & echo $! > {bg_pid_file}; echo immediate-done",
                timeout=3.0,
            )
            elapsed = time.monotonic() - t0
            self.assertEqual(res.exit_code, 0)
            self.assertIn("immediate-done\n", res.output)
            self.assertLess(elapsed, 1.5, "EXEC hung waiting on background child pipe!")

            bg_pid = int(bg_pid_file.read_text().strip())
            try:
                os.kill(bg_pid, signal.SIGKILL)
            except ProcessLookupError:
                pass

    def test_exec_timeout_kills_process_group_and_returns_partial_output(self) -> None:
        with self._start_agent() as client:
            sub_pid_file = self.tmp_root / "sub.pid"
            with self.assertRaises(GuestAgentTimeoutError) as ctx:
                client.exec(
                    f"echo before-hang; (sleep 30) & echo $! > {sub_pid_file}; sleep 30",
                    timeout=0.25,
                )
            self.assertIn("before-hang", str(ctx.exception))

            # Both shell and its child in the same process group must be dead
            sub_pid = int(sub_pid_file.read_text().strip())
            deadline = time.monotonic() + 2.0
            while time.monotonic() < deadline:
                try:
                    os.kill(sub_pid, 0)
                    time.sleep(0.02)
                except ProcessLookupError:
                    break
            else:
                os.kill(sub_pid, signal.SIGKILL)
                self.fail("Process group member survived EXEC timeout SIGKILL")

            # Subsequent commands still work cleanly
            ok = client.exec("echo recovered")
            self.assertEqual(ok.exit_code, 0)
            self.assertEqual(ok.output, "recovered\n")

    def test_exec_signal_exit_code(self) -> None:
        with self._start_agent() as client:
            res = client.exec("kill -KILL $$")
            self.assertEqual(res.exit_code, 128 + signal.SIGKILL)

    def test_exec_output_capped_at_512kib(self) -> None:
        with self._start_agent() as client:
            res = client.exec(
                "dd if=/dev/zero bs=4096 count=200 2>/dev/null | tr '\\0' 'A'"
            )
            self.assertEqual(res.exit_code, 0)
            self.assertEqual(len(res.raw_output), 512 * 1024)
            self.assertEqual(res.raw_output, b"A" * (512 * 1024))

    def test_read_write_and_wait_file_primitives(self) -> None:
        with self._start_agent() as client:
            target = self.tmp_root / "blob.bin"
            payload = bytes(range(256)) * 4
            client.write_file(os.fspath(target), payload, mode=0o751)
            self.assertEqual(target.read_bytes(), payload)
            self.assertEqual(target.stat().st_mode & 0o777, 0o751)

            self.assertEqual(client.read_file(os.fspath(target)), payload)
            self.assertEqual(
                client.read_file(os.fspath(target), max_bytes=10), payload[:10]
            )

            with self.assertRaises(GuestAgentRemoteError) as err_ctx:
                client.read_file(os.fspath(self.tmp_root / "missing.txt"))
            self.assertEqual(err_ctx.exception.errno, errno.ENOENT)

            # Empty file write & wait_file exists/nonempty/absent
            flag_file = self.tmp_root / "flag.state"
            client.write_file(os.fspath(flag_file), b"", mode=0o600)
            client.wait_file(os.fspath(flag_file), timeout=1.0, mode="exists")
            with self.assertRaises(GuestAgentTimeoutError):
                client.wait_file(os.fspath(flag_file), timeout=0.1, mode="nonempty")

            def delayed_populate() -> None:
                time.sleep(0.08)
                flag_file.write_text("alpha\nbeta-ready\ngamma\n")
                time.sleep(0.15)
                flag_file.unlink()

            worker = threading.Thread(target=delayed_populate, daemon=True)
            worker.start()

            client.wait_file(os.fspath(flag_file), timeout=2.0, mode="nonempty")
            client.wait_file_text(
                os.fspath(flag_file), "beta-", timeout=2.0, mode="substr"
            )
            client.wait_file_text(
                os.fspath(flag_file), "beta-ready", timeout=2.0, mode="line"
            )
            with self.assertRaises(GuestAgentTimeoutError):
                client.wait_file_text(
                    os.fspath(flag_file), "beta", timeout=0.06, mode="line"
                )
            client.wait_file(os.fspath(flag_file), timeout=2.0, mode="absent")
            worker.join(timeout=1.0)

    def _populate_fake_proc(self, entries: dict[int, tuple[str, str]]) -> None:
        shutil.rmtree(self.proc_root, ignore_errors=True)
        self.proc_root.mkdir(parents=True, exist_ok=True)
        for pid, (cmdline, comm) in entries.items():
            pdir = self.proc_root / str(pid)
            pdir.mkdir()
            (pdir / "cmdline").write_text(cmdline)
            (pdir / "comm").write_text(comm + "\n")
            (pdir / "stat").write_text(f"{pid} ({comm}) S 1 {pid} {pid} 0 0\n")

    def test_reset_kills_stray_procs_unmounts_extras_and_cleans_tmp(self) -> None:
        wm_proc = subprocess.Popen(["sleep", "60"])
        desktop_proc = subprocess.Popen(["sleep", "60"])
        app_proc = subprocess.Popen(["sleep", "60"])
        kthread_proc = subprocess.Popen(["sleep", "60"])
        getty_proc = subprocess.Popen(["sleep", "60"])
        sshd_proc = subprocess.Popen(["sleep", "60"])
        try:
            self._populate_fake_proc(
                {
                    1: ("init.exe", "init.exe"),
                    wm_proc.pid: ("mario-wm", "mario-wm"),
                    desktop_proc.pid: ("mario-desktop", "mario-desktop"),
                    app_proc.pid: ("terminal", "terminal"),
                    kthread_proc.pid: ("", "[net]"),
                    getty_proc.pid: ("getty.exe", "getty.exe"),
                    sshd_proc.pid: ("sshd", "sshd"),
                }
            )
            (self.proc_root / "mounts").write_text(
                "/dev/hdc5 / ext2 rw 0 0\n"
                "proc /proc proc rw 0 0\n"
                "/dev/hdc5 /mnt/hdc5 ext2 rw 0 0\n"
                "/dev/hdc3 /mnt/test-ext2 ext2 rw 0 0\n"
                "/dev/rd0 /tmp/rd0-sub mariofs rw 0 0\n"
                "/dev/hdc2 /mnt vfat rw 0 0\n"
            )

            for keep_name in (
                ".mario-sshd-lock",
                "sshd.log",
                "ssh-keygen.log",
                "test-agent.log",
                "mario-wm.sock",
                "mario-wm.started",
                "mario-wm.ready",
                "mario-wm.frame",
                "mario-wm.log",
            ):
                (self.tmp_root / keep_name).write_text("keep")

            (self.tmp_root / "stray.txt").write_text("remove-me")
            nested = self.tmp_root / "nested" / "deep"
            nested.mkdir(parents=True)
            (nested / "item.bin").write_bytes(b"1234")

            def reap_and_sync_fake_proc(proc_obj: subprocess.Popen[bytes]) -> None:
                proc_obj.wait(timeout=5.0)
                shutil.rmtree(self.proc_root / str(proc_obj.pid), ignore_errors=True)

            reaper = threading.Thread(
                target=reap_and_sync_fake_proc, args=(app_proc,), daemon=True
            )
            reaper.start()

            with self._start_agent(binary=self.reset_harness_bin) as client:
                client.reset(keep_wm=True, timeout=5.0)
                reaper.join(timeout=2.0)

                self.assertIsNotNone(app_proc.poll(), "stray app was not killed")
                self.assertIsNone(
                    wm_proc.poll(), "mario-wm should be preserved when keep_wm=True"
                )
                self.assertIsNone(
                    desktop_proc.poll(),
                    "mario-desktop should be preserved when keep_wm=True",
                )
                self.assertIsNone(
                    kthread_proc.poll(), "kernel thread should be preserved"
                )
                self.assertIsNone(getty_proc.poll(), "getty should be preserved")
                self.assertIsNone(sshd_proc.poll(), "sshd should be preserved")

                umounted = self.umount_log.read_text().splitlines()
                self.assertEqual(
                    umounted,
                    ["/mnt", "/tmp/rd0-sub", "/mnt/test-ext2"],
                    "mounts must be unmounted in reverse order while preserving /mnt/hdc5",
                )

                self.assertFalse((self.tmp_root / "stray.txt").exists())
                self.assertFalse((self.tmp_root / "nested").exists())
                for keep_name in (
                    ".mario-sshd-lock",
                    "sshd.log",
                    "ssh-keygen.log",
                    "test-agent.log",
                    "mario-wm.sock",
                    "mario-wm.started",
                    "mario-wm.ready",
                    "mario-wm.frame",
                    "mario-wm.log",
                ):
                    self.assertTrue(
                        (self.tmp_root / keep_name).exists(),
                        f"{keep_name} should be preserved when keep_wm=True",
                    )

                # Now reset with keep_wm=False: mario-wm & mario-desktop & their /tmp files are removed
                wm_reaper = threading.Thread(
                    target=reap_and_sync_fake_proc, args=(wm_proc,), daemon=True
                )
                desktop_reaper = threading.Thread(
                    target=reap_and_sync_fake_proc, args=(desktop_proc,), daemon=True
                )
                wm_reaper.start()
                desktop_reaper.start()
                client.reset(keep_wm=False, timeout=5.0)
                wm_reaper.join(timeout=2.0)
                desktop_reaper.join(timeout=2.0)

                self.assertIsNotNone(
                    wm_proc.poll(), "mario-wm must be killed when keep_wm=False"
                )
                self.assertIsNotNone(
                    desktop_proc.poll(),
                    "mario-desktop must be killed when keep_wm=False",
                )
                self.assertIsNone(getty_proc.poll(), "getty must still be preserved")
                self.assertIsNone(sshd_proc.poll(), "sshd must still be preserved")
                for wm_file in (
                    "mario-wm.sock",
                    "mario-wm.started",
                    "mario-wm.ready",
                    "mario-wm.frame",
                    "mario-wm.log",
                ):
                    self.assertFalse(
                        (self.tmp_root / wm_file).exists(),
                        f"{wm_file} must be removed when keep_wm=False",
                    )
                for infra_file in (
                    ".mario-sshd-lock",
                    "sshd.log",
                    "ssh-keygen.log",
                    "test-agent.log",
                ):
                    self.assertTrue((self.tmp_root / infra_file).exists())
        finally:
            for p in (
                wm_proc,
                desktop_proc,
                app_proc,
                kthread_proc,
                getty_proc,
                sshd_proc,
            ):
                p.kill()
                p.wait(timeout=2.0)


class GuestAgentProtocolMockTests(unittest.TestCase):
    def test_connect_handles_delayed_ready_and_boot_noise(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            sock_path = Path(tmp) / "delayed.sock"
            srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            srv.bind(os.fspath(sock_path))
            srv.listen(1)

            def fake_server() -> None:
                try:
                    conn, _ = srv.accept()
                    with conn:
                        time.sleep(0.12)
                        conn.sendall(b"boot noise line\r\nREADY test-agent v1\n")
                        buf = b""
                        while True:
                            chunk = conn.recv(1024)
                            if not chunk:
                                break
                            buf += chunk
                            while b"\n" in buf:
                                line, buf = buf.split(b"\n", 1)
                                parts = line.decode().strip().split()
                                if (
                                    len(parts) >= 3
                                    and parts[0] == "REQ"
                                    and parts[2] == "PING"
                                ):
                                    conn.sendall(
                                        f"RES {parts[1]} OK pid=4242\n".encode()
                                    )
                                    return
                finally:
                    srv.close()

            t = threading.Thread(target=fake_server, daemon=True)
            t.start()
            with GuestAgentClient(sock_path) as client:
                pid = client.connect(timeout=3.0)
                self.assertEqual(pid, 4242)
                self.assertEqual(client.agent_pid, 4242)
            t.join(timeout=2.0)

    def test_connect_times_out_when_socket_missing(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            missing = Path(tmp) / "nonexistent.sock"
            client = GuestAgentClient(missing, timeout_scale=0.5)
            with self.assertRaises(GuestAgentTimeoutError):
                client.connect(timeout=0.1)


if __name__ == "__main__":
    unittest.main()
