r"""Run Mario full-screen terminal tests through a host tmux pane.

Test files use a small lit-style directive set:

    REBUILD-KERNEL: selftest-kmalloc
    EXPECT-HALT: Assertion 'block->magic == KMALLOC_MAGIC_ALLOC' failed
    TTY-SEND: vim /etc/welcome.txt
    TTY-SEND-RAW: gg0
    TTY-SEND-KEY: C-b
    TTY-CHECK: welcome
    TTY-CHECK-NOT: error
    TTY-CHECK-REGEX: [0-9]+ files
    TTY-CHECK-NOT-REGEX: panic
    TTY-DUMP-PANEL: result.txt
    TTY-CHECK-PANEL: expected.txt
    SLEEP: 1
    TIMEOUT: 30
    REQUIRES-SMP: >=4
    SKIP: <reason>
    EXIT:

QEMU exposes serial0 through a Unix socket.  A dedicated tmux server runs the
local tty_serial_bridge.py client in an 80x25 pane.  This makes tmux's rendered
pane grid the visual/text oracle instead of a VGA screendump.

REBUILD-KERNEL must be the first execution directive; SKIP metadata may precede
it. It exclusively rebuilds and
boots a supported self-test kernel, then restores the normal kernel before a
following test can boot.  It isolates artifacts; ordinary TTY-CHECK directives
still determine whether the following test is correct.

SKIP requires a nonempty reason and reports the fixture as skipped without
booting QEMU or rebuilding artifacts. Use --run-skipped to run it explicitly;
REQUIRES-SMP restrictions still apply.
"""

from __future__ import annotations

import argparse
import contextlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor, as_completed
from dataclasses import dataclass, field
from pathlib import Path

from guest_agent import GuestAgentClient, GuestAgentError
from lit_kernel import (
    HD1_TEXT_IMAGE,
    NORMAL_KERNEL_EXE,
    kernel_artifacts,
    rebuild_kernel_batch,
    validate_rebuild_kernel,
)
from lit_skip import parse_skip_reason

ROOT = Path(__file__).resolve().parent.parent
QEMU = os.environ.get("QEMU", "qemu-system-i386")
KERNEL = ROOT / "src/kernel/kernel.exe"
INITRD = ROOT / "rd/rdx"
DEFAULT_HD_IMAGES = (
    HD1_TEXT_IMAGE,
    ROOT / "qemu/hd2.img",
    ROOT / "qemu/hd3.img",
)
HD_IMAGES = list(DEFAULT_HD_IMAGES)
BRIDGE = ROOT / "tests/tty_serial_bridge.py"

DEFAULT_TIMEOUT = 60.0
PANEL_WIDTH = 80
PANEL_HEIGHT = 25
PROMPT = "MARIO_TTY_PROMPT>"
TTY_SEND_CHUNK_SIZE = 200
TTY_SEND_CHUNK_DELAY = 0.02
AGENT_SEND_CHUNK_SIZE = 128
_TTY_POOL_CONTEXT = threading.local()
_REBUILD_BUILD_LOCK = threading.Lock()


class TtyTestError(RuntimeError):
    pass


class TtyTestTimeout(TtyTestError):
    pass


def parse_smp_requirement(spec: str):
    if not spec:
        return ">=", 2, ">=2"
    match = re.match(r"^\s*(>=|<=|!=|==|>|<|=)?\s*(\d+)\s*$", spec)
    if not match:
        raise ValueError(f"invalid REQUIRES-SMP value: {spec!r}")
    operator = match.group(1) or "=="
    if operator == "=":
        operator = "=="
    return operator, int(match.group(2)), spec.strip()


def smp_requirement_matches(requirement, smp: int) -> bool:
    operator, wanted, _spec = requirement
    if operator == ">=":
        return smp >= wanted
    if operator == "<=":
        return smp <= wanted
    if operator == "!=":
        return smp != wanted
    if operator == ">":
        return smp > wanted
    if operator == "<":
        return smp < wanted
    return smp == wanted


def decode_raw(value: str) -> str:
    return value.encode("utf-8").decode("unicode_escape")


def normalize_panel(text: str) -> str:
    lines = [line.rstrip() for line in text.replace("\r\n", "\n").split("\n")]
    while lines and not lines[-1]:
        lines.pop()
    return "\n".join(lines) + ("\n" if lines else "")


def resolve_test_path(test: Path, value: str) -> Path:
    path = Path(value)
    return path if path.is_absolute() else test.parent / path


@dataclass
class TtyLitTest:
    path: Path
    skip_reason: str | None = None
    requires_smp: tuple | None = None
    rebuild_kernel: str | None = None
    expect_halt: str | None = None
    actions: list[tuple[str, object]] = field(default_factory=list)

    def parse(self) -> "TtyLitTest":
        # Keep a rebuild request ahead of every terminal interaction and QEMU
        # startup-related directive.
        saw_instruction = False
        with self.path.open(encoding="utf-8") as source:
            for raw_line in source:
                line = raw_line.rstrip("\n")
                body = line[1:] if line.startswith("#") else line
                if body.startswith("EXIT:"):
                    break
                if not body.startswith("REBUILD-KERNEL:") and body.startswith(
                    ("TTY-", "SLEEP:", "TIMEOUT:", "REQUIRES-SMP:", "EXPECT-HALT:")
                ):
                    saw_instruction = True
                if body.startswith("SKIP:"):
                    self.skip_reason = parse_skip_reason(
                        self.path, body.split(":", 1)[1], self.skip_reason
                    )
                elif body.startswith("REBUILD-KERNEL:"):
                    if self.rebuild_kernel is not None:
                        raise ValueError(f"{self.path}: duplicate REBUILD-KERNEL")
                    if saw_instruction:
                        raise ValueError(
                            f"{self.path}: REBUILD-KERNEL must be the first directive"
                        )
                    self.rebuild_kernel = validate_rebuild_kernel(
                        body.split(":", 1)[1].strip(), self.path
                    )
                    saw_instruction = True
                elif body.startswith("EXPECT-HALT:"):
                    if self.actions:
                        raise ValueError(
                            f"{self.path}: EXPECT-HALT must precede test actions"
                        )
                    if self.expect_halt is not None:
                        raise ValueError(f"{self.path}: duplicate EXPECT-HALT")
                    self.expect_halt = body.split(":", 1)[1].strip()
                    if not self.expect_halt:
                        raise ValueError(f"{self.path}: empty EXPECT-HALT value")
                elif body.startswith("TTY-SEND-RAW:"):
                    self.actions.append(
                        ("send_raw", decode_raw(body.split(":", 1)[1].strip()))
                    )
                elif body.startswith("TTY-SEND-KEY:"):
                    self.actions.append(("send_key", body.split(":", 1)[1].strip()))
                elif body.startswith("TTY-SEND:"):
                    self.actions.append(("send", body.split(":", 1)[1].strip()))
                elif body.startswith("TTY-CHECK-NOT-REGEX:"):
                    self.actions.append(
                        ("check_not_regex", body.split(":", 1)[1].strip())
                    )
                elif body.startswith("TTY-CHECK-REGEX:"):
                    self.actions.append(("check_regex", body.split(":", 1)[1].strip()))
                elif body.startswith("TTY-CHECK-NOT:"):
                    self.actions.append(("check_not", body.split(":", 1)[1].strip()))
                elif body.startswith("TTY-CHECK:"):
                    self.actions.append(("check", body.split(":", 1)[1].strip()))
                elif body.startswith("TTY-DUMP-PANEL:"):
                    self.actions.append(("dump_panel", body.split(":", 1)[1].strip()))
                elif body.startswith("TTY-CHECK-PANEL:"):
                    self.actions.append(("check_panel", body.split(":", 1)[1].strip()))
                elif body.startswith("SLEEP:"):
                    self.actions.append(("sleep", float(body.split(":", 1)[1].strip())))
                elif body.startswith("TIMEOUT:"):
                    seconds = float(body.split(":", 1)[1].strip())
                    if seconds <= 0:
                        raise ValueError(f"{self.path}: TIMEOUT must be positive")
                    self.actions.append(("timeout", seconds))
                elif body.startswith("REQUIRES-SMP:"):
                    self.requires_smp = parse_smp_requirement(
                        body.split(":", 1)[1].strip()
                    )
        if self.expect_halt is not None:
            disallowed = {"send", "send_raw", "send_key", "sleep", "timeout"}
            if any(action in disallowed for action, _value in self.actions):
                raise ValueError(
                    f"{self.path}: EXPECT-HALT tests may only use TTY-CHECK directives"
                )
        return self


class TmuxSerialSession:
    def __init__(
        self,
        qemu: str,
        smp: int,
        index: int,
        *,
        network=("-nic", "none"),
        kernel_path: Path | None = None,
        hd1_path: Path | None = None,
        with_agent: bool = False,
    ):
        self.qemu = qemu
        self.smp = smp
        self.index = index
        self.network = network
        self.kernel_path = kernel_path
        self.hd1_path = hd1_path
        self.with_agent = with_agent
        self.tempdir = tempfile.TemporaryDirectory(prefix="mario-tty-")
        self.workdir = Path(self.tempdir.name)
        self.serial_socket = self.workdir / "serial.sock"
        self.agent_socket = self.workdir / "agent.sock"
        self.qemu_log = self.workdir / "qemu.log"
        token = f"mario-tty-{os.getpid()}-{index}"
        self.tmux_socket = token
        self.tmux_session = token
        self.qemu_process: subprocess.Popen | None = None
        self.qemu_log_file = None
        self.agent: GuestAgentClient | None = None
        self.dirty = False

    @property
    def tmux_target(self) -> str:
        return f"{self.tmux_session}:0.0"

    def _tmux(self, *args: str, check: bool = True, capture: bool = False) -> str:
        command = ["tmux", "-L", self.tmux_socket, *args]
        completed = subprocess.run(
            command,
            check=check,
            text=True,
            stdout=subprocess.PIPE if capture else subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        )
        return completed.stdout if capture else ""

    def _wait(self, predicate, timeout: float, description: str) -> str:
        deadline = time.monotonic() + timeout
        last = ""
        while time.monotonic() < deadline:
            last = self.capture_panel()
            if predicate(last):
                return last
            if self.qemu_process is not None and self.qemu_process.poll() is not None:
                raise TtyTestError(
                    f"QEMU exited while waiting for {description}\n{self.qemu_diagnostics()}"
                )
            time.sleep(0.02)
        raise TtyTestTimeout(
            f"{description} timed out after {timeout:g}s\nLast panel:\n{last[-1000:]}\n"
            f"{self.qemu_diagnostics()}"
        )

    def start(self, expect_halt: str | None = None) -> None:
        if shutil.which("tmux") is None:
            raise TtyTestError("tmux is required for tty integration tests")
        if not BRIDGE.is_file():
            raise TtyTestError(f"missing serial bridge: {BRIDGE}")

        resolved_kernel = KERNEL if self.kernel_path is None else self.kernel_path
        cmdline = "root=/dev/hdc5 mario.test=1" if self.with_agent else "root=/dev/hdc5"
        serial_args = [
            "-chardev",
            f"socket,id=mario-tty-serial0,path={self.serial_socket},server=on,wait=on",
            "-serial",
            "chardev:mario-tty-serial0",
        ]
        if self.with_agent:
            serial_args += [
                "-chardev",
                f"socket,id=mario-tty-agent,path={self.agent_socket},server=on,wait=off",
                "-serial",
                "chardev:mario-tty-agent",
            ]

        command = [
            self.qemu,
            "-smp",
            str(self.smp),
            "-m",
            "256M",
            "-kernel",
            str(resolved_kernel),
            "-initrd",
            str(INITRD),
            "-append",
            cmdline,
            "-display",
            "none",
            *serial_args,
            "-monitor",
            "none",
            "-no-reboot",
            "-no-shutdown",
            "-snapshot",
            *self.network,
        ]
        images = list(HD_IMAGES)
        if self.hd1_path is not None and images:
            images[0] = self.hd1_path
        for index, image in enumerate(images, start=1):
            command += [
                "-drive",
                f"id=mario-tty-hd{index},file={image},format=raw,if=none",
            ]
        command += ["-device", "ahci,id=mario-tty-ahci"]
        for index in range(1, len(images) + 1):
            command += [
                "-device",
                f"ide-hd,drive=mario-tty-hd{index},bus=mario-tty-ahci.{index - 1}",
            ]

        self.qemu_log_file = self.qemu_log.open("w", encoding="utf-8")
        self.qemu_process = subprocess.Popen(
            command,
            cwd=ROOT,
            stdout=self.qemu_log_file,
            stderr=subprocess.STDOUT,
            text=True,
        )

        deadline = time.monotonic() + DEFAULT_TIMEOUT
        while not self.serial_socket.exists():
            if self.qemu_process.poll() is not None:
                raise TtyTestError(
                    f"QEMU did not create its serial socket\n{self.qemu_diagnostics()}"
                )
            if time.monotonic() >= deadline:
                raise TtyTestTimeout(f"timed out waiting for {self.serial_socket}")
            time.sleep(0.01)

        self._tmux(
            "-f",
            "/dev/null",
            "new-session",
            "-d",
            "-x",
            str(PANEL_WIDTH),
            "-y",
            str(PANEL_HEIGHT),
            "-s",
            self.tmux_session,
            sys.executable,
            str(BRIDGE),
            str(self.serial_socket),
        )
        if expect_halt is not None:
            self._wait(
                lambda panel: "=== MARIO FATAL HANG ===" in panel,
                DEFAULT_TIMEOUT,
                "fatal halt",
            )
            self._wait(
                lambda panel: expect_halt in panel,
                10,
                "fatal halt reason",
            )
            self._wait(lambda panel: "halted" in panel, 10, "fatal halt completion")
            return
        if self.with_agent:
            self.agent = GuestAgentClient(
                self.agent_socket, send_chunk_size=AGENT_SEND_CHUNK_SIZE
            )
            self.agent.connect(timeout=DEFAULT_TIMEOUT)
        self._wait(lambda panel: "/ #" in panel, DEFAULT_TIMEOUT, "boot prompt")
        self.send("export TERM=screen; PS1='MARIO_TTY_PROMPT> '; clear")
        self._wait(lambda panel: PROMPT in panel, 10, "tty test prompt")
        self.dirty = False

    def reset_for_reuse(self) -> None:
        if (
            self.qemu_process is None
            or self.qemu_process.poll() is not None
            or self.agent is None
        ):
            raise TtyTestError("pooled TTY session is not alive")
        self.agent.reset(keep_wm=False, timeout=15.0)
        self.agent.exec(
            "/bin/toybox/stty sane </dev/ttyS0 2>/dev/null || true", timeout=5.0
        )
        self.send_key("C-c")
        time.sleep(0.02)
        self.send(
            "cd /; export TERM=screen; PS1='MARIO_TTY_PROMPT> '; "
            "printf '\\033[?1049l\\033[0m\\033c'"
        )
        self._wait(lambda panel: PROMPT in panel, 10.0, "reset tty test prompt")
        self._tmux("clear-history", "-t", self.tmux_target, check=False)
        self.dirty = False

    def send(self, text: str) -> None:
        for offset in range(0, len(text), TTY_SEND_CHUNK_SIZE):
            self._tmux(
                "send-keys",
                "-t",
                self.tmux_target,
                "-l",
                text[offset : offset + TTY_SEND_CHUNK_SIZE],
            )
            if offset + TTY_SEND_CHUNK_SIZE < len(text):
                time.sleep(TTY_SEND_CHUNK_DELAY)
        self._tmux("send-keys", "-t", self.tmux_target, "Enter")

    def send_raw(self, text: str) -> None:
        for byte in text.encode("utf-8"):
            self._tmux("send-keys", "-t", self.tmux_target, "-H", f"{byte:02x}")

    def send_key(self, key: str) -> None:
        aliases = {
            "ctrl-b": "C-b",
            "ctrl-c": "C-c",
            "ctrl-d": "C-d",
            "esc": "Escape",
            "escape": "Escape",
            "enter": "Enter",
        }
        self._tmux("send-keys", "-t", self.tmux_target, aliases.get(key.lower(), key))

    def capture_panel(self) -> str:
        try:
            panel = self._tmux(
                "capture-pane", "-p", "-t", self.tmux_target, capture=True
            )
        except subprocess.CalledProcessError:
            return ""
        return normalize_panel(panel)

    def wait_contains(self, needle: str, timeout: float) -> str:
        return self._wait(lambda panel: needle in panel, timeout, repr(needle))

    def wait_not_contains(self, needle: str, timeout: float) -> str:
        return self._wait(
            lambda panel: needle not in panel, timeout, f"absence of {needle!r}"
        )

    def wait_regex(self, pattern: str, timeout: float, want_match: bool) -> str:
        try:
            expression = re.compile(pattern)
        except re.error as error:
            raise TtyTestError(f"invalid regex {pattern!r}: {error}") from error
        description = (
            f"regex {pattern!r}" if want_match else f"absence of regex {pattern!r}"
        )
        return self._wait(
            lambda panel: bool(expression.search(panel)) == want_match,
            timeout,
            description,
        )

    def qemu_diagnostics(self) -> str:
        if not self.qemu_log.exists():
            return ""
        try:
            contents = self.qemu_log.read_text(encoding="utf-8", errors="replace")
        except OSError:
            return ""
        return f"QEMU log:\n{contents[-1000:]}" if contents else ""

    def close(self) -> None:
        if self.agent is not None:
            try:
                self.agent.close()
            except GuestAgentError:
                pass
            self.agent = None
        try:
            self._tmux("kill-session", "-t", self.tmux_session, check=False)
        finally:
            if self.qemu_process is not None and self.qemu_process.poll() is None:
                self.qemu_process.terminate()
                try:
                    self.qemu_process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    self.qemu_process.kill()
                    self.qemu_process.wait()
            if self.qemu_log_file is not None:
                self.qemu_log_file.close()
            self.tempdir.cleanup()


def _resolve_tty_artifacts(
    test: TtyLitTest, artifacts
) -> tuple[Path | None, Path | None]:
    if not isinstance(artifacts, tuple) or len(artifacts) != 2:
        return None, None
    resolved_kernel, resolved_hd1 = artifacts
    kernel_override: Path | None = None
    hd1_override: Path | None = None
    if test.rebuild_kernel is not None:
        kernel_override = Path(resolved_kernel)
        if HD_IMAGES and Path(HD_IMAGES[0]) == HD1_TEXT_IMAGE:
            hd1_override = Path(resolved_hd1)
    else:
        if Path(KERNEL) == NORMAL_KERNEL_EXE:
            kernel_override = Path(resolved_kernel)
        if HD_IMAGES and Path(HD_IMAGES[0]) == HD1_TEXT_IMAGE:
            hd1_override = Path(resolved_hd1)
    return kernel_override, hd1_override


def _execute_tty_actions(
    test: TtyLitTest, session: TmuxSerialSession
) -> tuple[list[str], str]:
    timeout = DEFAULT_TIMEOUT
    failures: list[str] = []
    for action, value in test.actions:
        if action == "send":
            session.send(str(value))
        elif action == "send_raw":
            session.send_raw(str(value))
        elif action == "send_key":
            session.send_key(str(value))
        elif action == "check":
            try:
                session.wait_contains(str(value), timeout)
            except TtyTestError as error:
                failures.append(f"TTY-CHECK: {value!r}\n{error}")
        elif action == "check_not":
            try:
                session.wait_not_contains(str(value), timeout)
            except TtyTestError as error:
                failures.append(f"TTY-CHECK-NOT: {value!r}\n{error}")
        elif action == "check_regex":
            try:
                session.wait_regex(str(value), timeout, True)
            except TtyTestError as error:
                failures.append(f"TTY-CHECK-REGEX: {value!r}\n{error}")
        elif action == "check_not_regex":
            try:
                session.wait_regex(str(value), timeout, False)
            except TtyTestError as error:
                failures.append(f"TTY-CHECK-NOT-REGEX: {value!r}\n{error}")
        elif action == "dump_panel":
            resolve_test_path(test.path, str(value)).write_text(
                session.capture_panel(), encoding="utf-8"
            )
        elif action == "check_panel":
            expected_path = resolve_test_path(test.path, str(value))
            expected = normalize_panel(expected_path.read_text(encoding="utf-8"))
            actual = session.capture_panel()
            if actual != expected:
                failures.append(
                    f"TTY-CHECK-PANEL: {value!r}\nExpected:\n{expected}\nActual:\n{actual}"
                )
        elif action == "sleep":
            time.sleep(float(value))
        elif action == "timeout":
            timeout = float(value)
    return failures, session.capture_panel()


class TtyWorkerPool:
    def __init__(self, qemu: str, smp: int):
        self.qemu = qemu
        self.smp = smp
        self._local = threading.local()
        self._lock = threading.Lock()
        self._sessions: list[TmuxSerialSession] = []
        self._next_id = 0

    def _new_session(
        self, kernel_path: Path | None, hd1_path: Path | None
    ) -> TmuxSerialSession:
        with self._lock:
            worker_id = self._next_id
            self._next_id += 1
        session = TmuxSerialSession(
            self.qemu,
            self.smp,
            f"pool-{worker_id}",
            kernel_path=kernel_path,
            hd1_path=hd1_path,
            with_agent=True,
        )
        with self._lock:
            self._sessions.append(session)
        return session

    def acquire(
        self, kernel_path: Path | None, hd1_path: Path | None
    ) -> TmuxSerialSession:
        session: TmuxSerialSession | None = getattr(self._local, "session", None)
        if (
            session is not None
            and session.qemu_process is not None
            and session.qemu_process.poll() is None
            and session.kernel_path == kernel_path
            and session.hd1_path == hd1_path
        ):
            if session.dirty:
                try:
                    session.reset_for_reuse()
                    return session
                except Exception:
                    self.discard_current()
            else:
                return session
        else:
            self.discard_current()

        session = self._new_session(kernel_path, hd1_path)
        try:
            session.start(None)
        except Exception:
            session.close()
            with self._lock:
                if session in self._sessions:
                    self._sessions.remove(session)
            raise
        self._local.session = session
        return session

    def discard_current(self) -> None:
        session: TmuxSerialSession | None = getattr(self._local, "session", None)
        if session is None:
            return
        self._local.session = None
        with self._lock:
            if session in self._sessions:
                self._sessions.remove(session)
        session.close()

    def close(self) -> None:
        with self._lock:
            sessions = list(self._sessions)
            self._sessions.clear()
        for session in sessions:
            session.close()

    def __enter__(self) -> "TtyWorkerPool":
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()


def run_test(test: TtyLitTest, qemu: str, smp: int, index: int, **session_options):
    # Start timing inside kernel_artifacts() so exclusive/shared lock waits and
    # REBUILD-KERNEL build/restore steps are excluded from fixture duration.
    with (
        _REBUILD_BUILD_LOCK
        if test.rebuild_kernel is not None
        else contextlib.nullcontext()
    ):
        artifacts_ctx = kernel_artifacts(test.rebuild_kernel)
        artifacts = artifacts_ctx.__enter__()
    try:
        kernel_override, hd1_override = _resolve_tty_artifacts(test, artifacts)
        pool: TtyWorkerPool | None = getattr(_TTY_POOL_CONTEXT, "pool", None)
        if (
            pool is not None
            and not session_options
            and test.rebuild_kernel is None
            and test.expect_halt is None
        ):
            started = time.monotonic()
            failures: list[str] = []
            report_panel = ""
            diagnostics = ""
            session: TmuxSerialSession | None = None
            try:
                session = pool.acquire(kernel_override, hd1_override)
                session.dirty = True
                failures, report_panel = _execute_tty_actions(test, session)
                if failures:
                    diagnostics = session.qemu_diagnostics()
            except Exception as error:
                failures.append(str(error))
                if session is not None:
                    report_panel = session.capture_panel()
                    diagnostics = session.qemu_diagnostics()
                pool.discard_current()
            elapsed = time.monotonic() - started
            return elapsed, failures, report_panel, diagnostics

        started = time.monotonic()
        extra_opts = dict(session_options)
        if kernel_override is not None or hd1_override is not None:
            extra_opts.setdefault("kernel_path", kernel_override)
            extra_opts.setdefault("hd1_path", hd1_override)
        session = TmuxSerialSession(qemu, smp, index, **extra_opts)
        failures: list[str] = []
        report_panel = ""
        try:
            session.start(test.expect_halt)
            failures, report_panel = _execute_tty_actions(test, session)
        except Exception as error:
            failures.append(str(error))
            report_panel = session.capture_panel()
        finally:
            diagnostics = session.qemu_diagnostics()
            session.close()
        elapsed = time.monotonic() - started
    finally:
        artifacts_ctx.__exit__(*sys.exc_info())
    return elapsed, failures, report_panel, diagnostics


def discover(paths: list[str]) -> list[TtyLitTest]:
    tests: list[TtyLitTest] = []
    for raw_path in paths:
        path = Path(raw_path).resolve()
        if path.is_dir():
            tests.extend(
                TtyLitTest(candidate).parse()
                for candidate in sorted(path.rglob("*.test"))
            )
        elif path.suffix == ".test":
            tests.append(TtyLitTest(path).parse())
        else:
            raise ValueError(f"not a .test file or directory: {path}")
    return tests


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", nargs="*", default=[str(ROOT / "tests/tty")])
    parser.add_argument("--test", help="run one test path")
    parser.add_argument("--list", action="store_true", help="list discovered tests")
    parser.add_argument("--qemu", default=QEMU)
    parser.add_argument("--smp", type=int, default=1)
    parser.add_argument("--jobs", "-j", type=int, default=1)
    parser.add_argument(
        "--run-skipped", action="store_true", help="run fixtures with an explicit SKIP"
    )
    args = parser.parse_args()

    if args.smp < 1:
        parser.error("--smp must be positive")
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if args.test:
        args.paths = [args.test]

    tests = discover(args.paths)
    if args.list:
        for test in tests:
            print(test.path.relative_to(ROOT))
        return 0

    runnable = []
    skipped = []
    for test in tests:
        if test.skip_reason is not None and not args.run_skipped:
            skipped.append((test, test.skip_reason))
        elif test.requires_smp is not None and not smp_requirement_matches(
            test.requires_smp, args.smp
        ):
            skipped.append((test, f"requires SMP {test.requires_smp[2]}"))
        else:
            runnable.append(test)

    for test, reason in skipped:
        print(f"SKIP: {os.path.relpath(test.path, ROOT)} [{reason}]", flush=True)

    failed = 0

    def report_tty_result(
        test: TtyLitTest,
        elapsed: float,
        failures: list[str],
        panel: str,
        diagnostics: str,
    ) -> None:
        nonlocal failed
        name = test.path.relative_to(ROOT)
        if failures:
            failed += 1
            print(f"FAIL: {name} [{elapsed:.2f}s]")
            for failure in failures:
                print(failure)
            if panel:
                print(f"Last panel:\n{panel}")
            if diagnostics:
                print(diagnostics)
        else:
            print(f"PASS: {name} [{elapsed:.2f}s]")

    # Run ordinary shared-kernel fixtures across all worker threads first, then
    # execute exclusive REBUILD-KERNEL fixtures in one trailing batch so
    # workers never park on LOCK_EX and normal artifacts are restored once.
    indexed = list(enumerate(runnable))
    ordinary = [item for item in indexed if item[1].rebuild_kernel is None]
    rebuilds = [item for item in indexed if item[1].rebuild_kernel is not None]

    def execute_tty(test: TtyLitTest, index: int, pool: TtyWorkerPool | None = None):
        previous_pool = getattr(_TTY_POOL_CONTEXT, "pool", None)
        _TTY_POOL_CONTEXT.pool = pool
        try:
            return run_test(test, args.qemu, args.smp, index)
        finally:
            _TTY_POOL_CONTEXT.pool = previous_pool

    if ordinary:
        with TtyWorkerPool(args.qemu, args.smp) as tty_pool:
            with ThreadPoolExecutor(max_workers=args.jobs) as executor:
                futures = {
                    executor.submit(execute_tty, test, index, tty_pool): (
                        test,
                        time.monotonic(),
                    )
                    for index, test in ordinary
                }
                for future in as_completed(futures):
                    test, submitted = futures[future]
                    name = test.path.relative_to(ROOT)
                    try:
                        elapsed, failures, panel, diagnostics = future.result()
                    except Exception as error:
                        failed += 1
                        print(
                            f"FAIL: {name} [{time.monotonic() - submitted:.2f}s]\n{error}"
                        )
                        continue
                    report_tty_result(test, elapsed, failures, panel, diagnostics)

    if rebuilds:
        with rebuild_kernel_batch():
            if args.jobs == 1 or len(rebuilds) == 1:
                for index, test in rebuilds:
                    name = test.path.relative_to(ROOT)
                    submitted = time.monotonic()
                    try:
                        elapsed, failures, panel, diagnostics = execute_tty(test, index)
                    except Exception as error:
                        failed += 1
                        print(
                            f"FAIL: {name} [{time.monotonic() - submitted:.2f}s]\n{error}"
                        )
                        continue
                    report_tty_result(test, elapsed, failures, panel, diagnostics)
            else:
                with ThreadPoolExecutor(
                    max_workers=min(args.jobs, len(rebuilds))
                ) as executor:
                    futures = {
                        executor.submit(execute_tty, test, index): (
                            test,
                            time.monotonic(),
                        )
                        for index, test in rebuilds
                    }
                    for future in as_completed(futures):
                        test, submitted = futures[future]
                        name = test.path.relative_to(ROOT)
                        try:
                            elapsed, failures, panel, diagnostics = future.result()
                        except Exception as error:
                            failed += 1
                            print(
                                f"FAIL: {name} [{time.monotonic() - submitted:.2f}s]\n{error}"
                            )
                            continue
                        report_tty_result(test, elapsed, failures, panel, diagnostics)

    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
