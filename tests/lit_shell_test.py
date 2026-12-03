r"""A very small lit-style runner for Mario shell behavior tests.

Test files use a tiny subset of lit syntax:

    REBUILD-KERNEL: selftest-kmalloc
    EXPECT-HALT: Assertion 'block->magic == KMALLOC_MAGIC_ALLOC' failed
    RUN: echo hello > /root/lit.txt
    RUN: cat /root/lit.txt
    CHECK: hello
    CHECK-NOT: goodbye
    CHECK-REGEX: hello\s+world
    REQUIRES-SMP: >=4
    SKIP: <reason>
    RUN: wc -l <<'EOF'
    one
    two
    EOF
    EXIT:

Run:

    python3 tests/lit_shell_test.py tests/shell

REBUILD-KERNEL must be the first execution directive; SKIP metadata may precede
it. It exclusively rebuilds and
boots a supported self-test kernel, then restores the normal kernel before a
following test can boot.  It isolates artifacts; ordinary CHECK directives
still determine whether the following test is correct.

SKIP requires a nonempty reason and reports the fixture as skipped without
booting QEMU or rebuilding artifacts. Use --run-skipped to run it explicitly;
environment and REQUIRES-SMP restrictions still apply.
"""

import argparse
import contextlib
import os
import re
import subprocess
import sys
import tempfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor, as_completed

try:
    import pexpect
except ImportError:
    print("pexpect is required: pip install pexpect", file=sys.stderr)
    sys.exit(2)

from guest_agent import GuestAgentClient, GuestAgentError, GuestAgentTimeoutError
from pexpect_utils import make_pexpect_raw, send_line, send_text
from lit_kernel import (
    HD1_TEXT_IMAGE,
    NORMAL_KERNEL_EXE,
    kernel_artifacts,
    rebuild_kernel_batch,
    validate_rebuild_kernel,
)
from lit_skip import parse_skip_reason


ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QEMU = os.environ.get("QEMU", "qemu-system-i386")
KERNEL = os.path.join(ROOT, "src", "kernel", "kernel.exe")
INITRD = os.path.join(ROOT, "rd", "rdx")
HD1_IMAGE = os.path.join(ROOT, "qemu", "hd1-text.img")
HD2_IMAGE = os.path.join(ROOT, "qemu", "hd2.img")
HD3_IMAGE = os.path.join(ROOT, "qemu", "hd3.img")

POOLABLE_SHELL_ACTIONS = frozenset(
    {"run", "check", "check-not", "check-regex", "set-timeout", "sleep"}
)
ISOLATED_SHELL_TESTS = frozenset(
    {
        "dmesg.test",
        "fb-no-vbe.test",
        "fltk-filemanager-copy.test",
        "harddisk.direct.test",
        "harddisk.gpt.test",
        "switch-root.test",
    }
)
AGENT_SEND_CHUNK_SIZE = 32
SCRIPT_WRITE_CHUNK_BYTES = 1024
STEP_MARKER_PREFIX = "__MARIO_LIT_STEP_"
STEP_MARKER_SUFFIX = "__"
POOLED_SCRIPT_PATH = "/tmp/.mario_lit_script.sh"
_POOL_CLEANUP_SCRIPT = (
    "/bin/toybox/grep -q ' /proc ' /proc/mounts 2>/dev/null || "
    "/bin/toybox/mount -t proc proc /proc 2>/dev/null || true; "
    "/bin/toybox/grep -q ' /sys ' /proc/mounts 2>/dev/null || "
    "/bin/toybox/mount -t sysfs sysfs /sys 2>/dev/null || true; "
    "/bin/toybox/grep -q ' /sys/kernel/debug ' /proc/mounts 2>/dev/null || "
    "/bin/toybox/mount -t debugfs debugfs /sys/kernel/debug 2>/dev/null || true; "
    "/bin/toybox/rm -rf "
    "/root/fs-test /root/sbase-test /root/mkfifo-test /root/mknod-test "
    "/root/readelf-test /root/umask-test /root/blkid-head.img "
    "/root/redirect.txt /root/err.txt /root/both.txt 2>/dev/null || true"
)
_POOL_CONTEXT = threading.local()
_REBUILD_BUILD_LOCK = threading.Lock()


def prompt_pattern(literal):
    ansi = r"\x1b(?:\[[0-9;?]*[A-Za-z]|[=>])"
    optional_ansi = r"(?:" + ansi + r")*"
    body = "".join(re.escape(ch) + optional_ansi for ch in literal)
    return r"(?m)^\r*" + optional_ansi + body


BOOT_PROMPT = prompt_pattern("/ # ")
PROMPT = prompt_pattern("MARIO_TEST_PROMPT> ")
DEFAULT_TIMEOUT = 60


def parse_smp_requirement(spec):
    if not spec:
        return (">=", 2, ">=2")
    match = re.match(r"^\s*(>=|<=|!=|==|>|<|=)?\s*(\d+)\s*$", spec)
    if not match:
        raise ValueError(f"invalid REQUIRES-SMP value: {spec!r}")
    op = match.group(1) or "=="
    if op == "=":
        op = "=="
    return op, int(match.group(2)), spec.strip()


def smp_requirement_matches(requirement, smp):
    op, wanted, _spec = requirement
    if op == ">=":
        return smp >= wanted
    if op == "<=":
        return smp <= wanted
    if op == "!=":
        return smp != wanted
    if op == ">":
        return smp > wanted
    if op == "<":
        return smp < wanted
    return smp == wanted


HEREDOC = re.compile(r"<<-?\s*(?:'([^']+)'|\"([^\"]+)\"|([A-Za-z_][A-Za-z0-9_]*))")


def _heredoc_delimiter(command):
    match = HEREDOC.search(command)
    if not match:
        return None
    return next(group for group in match.groups() if group is not None)


class PexpectTimeout(TimeoutError):
    pass


class RealtimeOutput:
    def __init__(self, stream):
        self.stream = stream

    def write(self, data):
        self.stream.write(data)
        self.stream.flush()

    def flush(self):
        self.stream.flush()


def _pexpect_expect(child, pattern, timeout, description):
    try:
        return child.expect(pattern, timeout=timeout)
    except pexpect.exceptions.TIMEOUT:
        last = re.sub(r"\r+\n", "\n", str(getattr(child, "before", ""))[-500:])
        raise PexpectTimeout(
            f"{description} timed out after {timeout:g}s\nLast output: {last!r}"
        ) from None


class LitTest:
    def __init__(self, path):
        self.path = path
        self.skip_reason = None
        self.requires_smp = None
        self.rebuild_kernel = None
        self.expect_halt = None
        self.runs = []
        self.actions = []

    def parse(self):
        heredoc_delimiter = None
        heredoc_command = None
        heredoc_lines = []
        # A rebuild replaces the shared kernel, so it must be requested before
        # any directive that could otherwise lead to a QEMU boot.
        saw_instruction = False

        with open(self.path, encoding="utf-8") as f:
            for line in f:
                line = line.rstrip("\n")

                if heredoc_delimiter is not None:
                    if line.strip() == heredoc_delimiter:
                        command = "\n".join(
                            [heredoc_command] + heredoc_lines + [heredoc_delimiter]
                        )
                        self.runs.append(command)
                        self.actions.append(("run", command))
                        heredoc_delimiter = None
                        heredoc_command = None
                        heredoc_lines = []
                    else:
                        heredoc_lines.append(line)
                    continue

                body = line[1:] if line.startswith("#") else line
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
                    target = body[len("REBUILD-KERNEL:") :].strip()
                    self.rebuild_kernel = validate_rebuild_kernel(target, self.path)
                    saw_instruction = True
                elif body.startswith("EXPECT-HALT:"):
                    saw_instruction = True
                    if self.actions:
                        raise ValueError(
                            f"{self.path}: EXPECT-HALT must precede test actions"
                        )
                    reason = body[len("EXPECT-HALT:") :].strip()
                    if not reason:
                        raise ValueError(f"{self.path}: empty EXPECT-HALT value")
                    if self.expect_halt is not None:
                        raise ValueError(f"{self.path}: duplicate EXPECT-HALT")
                    self.expect_halt = reason
                elif body.startswith("RUN:"):
                    saw_instruction = True
                    command = body[len("RUN:") :]
                    if command.startswith(" "):
                        command = command[1:]
                    delimiter = _heredoc_delimiter(command)
                    if delimiter:
                        heredoc_delimiter = delimiter
                        heredoc_command = command
                        heredoc_lines = []
                    else:
                        self.runs.append(command)
                        self.actions.append(("run", command))
                elif body.startswith("SEND-RAW:"):
                    saw_instruction = True
                    data = (
                        body[len("SEND-RAW:") :]
                        .strip()
                        .encode()
                        .decode("unicode_escape")
                    )
                    self.actions.append(("send-raw", data))
                elif body.startswith("SEND:"):
                    saw_instruction = True
                    data = body[len("SEND:") :].strip()
                    self.actions.append(("send", data))
                elif body.startswith("EXPECT:"):
                    saw_instruction = True
                    needle = body[len("EXPECT:") :].strip()
                    self.actions.append(("expect", needle))
                elif body.startswith("SLEEP:"):
                    saw_instruction = True
                    seconds = float(body[len("SLEEP:") :].strip())
                    self.actions.append(("sleep", seconds))
                elif body.startswith("TIMEOUT:"):
                    saw_instruction = True
                    seconds = float(body[len("TIMEOUT:") :].strip())
                    if seconds <= 0:
                        raise ValueError(f"{self.path}: TIMEOUT must be positive")
                    self.actions.append(("set-timeout", seconds))
                elif body.startswith("PUSH-PROMPT:"):
                    saw_instruction = True
                    prompt = body[len("PUSH-PROMPT:") :].strip()
                    if not prompt:
                        raise ValueError(f"{self.path}: empty PUSH-PROMPT value")
                    self.actions.append(("push-prompt", prompt))
                elif body.startswith("POP-PROMPT:"):
                    saw_instruction = True
                    self.actions.append(("pop-prompt", None))
                elif body.startswith("REQUIRES-SMP:"):
                    saw_instruction = True
                    spec = body[len("REQUIRES-SMP:") :].strip()
                    self.requires_smp = parse_smp_requirement(spec)
                elif body.startswith("EXIT:"):
                    break
                elif body.startswith("CHECK-REGEX:"):
                    saw_instruction = True
                    self.actions.append(
                        ("check-regex", body[len("CHECK-REGEX:") :].strip())
                    )
                elif body.startswith("CHECK-NOT:"):
                    saw_instruction = True
                    self.actions.append(
                        ("check-not", body[len("CHECK-NOT:") :].strip())
                    )
                elif body.startswith("CHECK:"):
                    saw_instruction = True
                    self.actions.append(("check", body[len("CHECK:") :].strip()))

        if heredoc_delimiter is not None:
            raise ValueError(f"{self.path}: unterminated heredoc {heredoc_delimiter!r}")

        if self.expect_halt is not None:
            disallowed = {
                "run",
                "send",
                "send-raw",
                "expect",
                "sleep",
                "set-timeout",
                "push-prompt",
                "pop-prompt",
            }
            if any(action in disallowed for action, _value in self.actions):
                raise ValueError(
                    f"{self.path}: EXPECT-HALT tests may only use CHECK directives"
                )

        return self


def require_files(require_kernel):
    required = [INITRD]
    if require_kernel:
        required.insert(0, KERNEL)
    missing = [path for path in required if not os.path.exists(path)]
    if missing:
        print("Missing build outputs:", ", ".join(missing), file=sys.stderr)
        sys.exit(2)


def qemu_command(
    qemu,
    smp,
    *,
    cpu="qemu32,+rdrand",
    cmdline: str | None = "root=/dev/hdc5",
    kernel_path=None,
    hd1_image=None,
    serial="stdio",
    extra_args=None,
):
    resolved_kernel = KERNEL if kernel_path is None else os.fspath(kernel_path)
    resolved_hd1 = HD1_IMAGE if hd1_image is None else os.fspath(hd1_image)
    cmd = [
        qemu,
        "-cpu",
        cpu,
        "-smp",
        str(smp),
        "-m",
        "256M",
        "-kernel",
        resolved_kernel,
        "-initrd",
        INITRD,
        *(["-append", cmdline] if cmdline else []),
        "-display",
        "none",
        *(["-serial", serial] if serial is not None else []),
        "-no-reboot",
        "-no-shutdown",
        "-nic",
        "none",
    ]
    if extra_args:
        cmd += list(extra_args)
    cmd += [
        "-snapshot",
        "-drive",
        f"id=mario-test-hd1,file={resolved_hd1},format=raw,if=none",
        "-drive",
        f"id=mario-test-hd2,file={HD2_IMAGE},format=raw,if=none",
        "-drive",
        f"id=mario-test-hd3,file={HD3_IMAGE},format=raw,if=none",
        "-device",
        "ahci,id=mario-test-ahci",
        "-device",
        "ide-hd,drive=mario-test-hd1,bus=mario-test-ahci.0",
        "-device",
        "ide-hd,drive=mario-test-hd2,bus=mario-test-ahci.1",
        "-device",
        "ide-hd,drive=mario-test-hd3,bus=mario-test-ahci.2",
    ]

    return cmd


def _resolve_boot_artifacts(test, artifacts):
    kernel_path = KERNEL
    hd1_path = HD1_IMAGE
    if isinstance(artifacts, tuple) and len(artifacts) == 2:
        resolved_kernel, resolved_hd1 = artifacts
        if test.rebuild_kernel is not None:
            kernel_path = os.fspath(resolved_kernel)
            if os.path.abspath(HD1_IMAGE) == os.fspath(HD1_TEXT_IMAGE):
                hd1_path = os.fspath(resolved_hd1)
        else:
            if os.path.abspath(KERNEL) == os.fspath(NORMAL_KERNEL_EXE):
                kernel_path = os.fspath(resolved_kernel)
            if os.path.abspath(HD1_IMAGE) == os.fspath(HD1_TEXT_IMAGE):
                hd1_path = os.fspath(resolved_hd1)
    return kernel_path, hd1_path


def is_poolable_shell_test(test, realtime=False):
    if realtime:
        return False
    if test.rebuild_kernel is not None or test.expect_halt is not None:
        return False
    if os.path.basename(test.path) in ISOLATED_SHELL_TESTS:
        return False
    if any("switch_root" in command for command in test.runs):
        return False
    return all(action in POOLABLE_SHELL_ACTIONS for action, _ in test.actions)


def _evaluate_checks(actions, step_outputs=None):
    output = []
    failures = []
    last_success_end = 0
    report_start = 0
    saw_failure = False
    step_index = 0

    def captured_text():
        chunks = [re.sub(r"\r+\n", "\n", chunk).rstrip("\r\n") for chunk in output]
        return "\n".join(chunks)

    for action, value in actions:
        if action == "run":
            step_out = step_outputs[step_index] if step_outputs is not None else ""
            step_index += 1
            if step_out:
                output.append(f"{value}\n{step_out}")
            else:
                output.append(value)
        elif action in ("sleep", "set-timeout"):
            continue
        elif action == "check":
            text = captured_text()
            if value in text:
                last_success_end = len(text)
            else:
                if not saw_failure:
                    report_start = last_success_end
                    saw_failure = True
                failures.append(f"CHECK: {value!r}")
        elif action == "check-not":
            text = captured_text()
            if value not in text:
                last_success_end = len(text)
            else:
                if not saw_failure:
                    report_start = last_success_end
                    saw_failure = True
                failures.append(f"CHECK-NOT: {value!r}")
        elif action == "check-regex":
            text = captured_text()
            try:
                matched = re.search(value, text) is not None
            except re.error as exc:
                if not saw_failure:
                    report_start = last_success_end
                    saw_failure = True
                failures.append(f"CHECK-REGEX: {value!r} (invalid regex: {exc})")
                continue
            if matched:
                last_success_end = len(text)
            else:
                if not saw_failure:
                    report_start = last_success_end
                    saw_failure = True
                failures.append(f"CHECK-REGEX: {value!r}")

    return failures, captured_text(), report_start


def _build_pooled_script(actions):
    lines = [
        "export PATH=/bin:/usr/bin:/bin/toybox "
        "USER=root LOGNAME=root HOME=/root SHELL=/bin/oksh "
        "TERM=xterm TERMINFO=/usr/share/terminfo "
        "LANG=C.UTF-8 PYTHONDONTWRITEBYTECODE=1",
        "cd /",
    ]
    run_count = 0
    timeout = DEFAULT_TIMEOUT
    total_timeout = 0.0
    for action, value in actions:
        if action == "set-timeout":
            timeout = float(value)
        elif action == "sleep":
            seconds = float(value)
            lines.append(f"/bin/toybox/sleep {seconds:g}")
            total_timeout += seconds + 5.0
        elif action == "run":
            lines.append(
                f"/bin/toybox/printf '\\n{STEP_MARKER_PREFIX}{run_count}"
                f"{STEP_MARKER_SUFFIX}\\n'"
            )
            lines.append(value)
            run_count += 1
            total_timeout += timeout
    lines.append(
        f"/bin/toybox/printf '\\n{STEP_MARKER_PREFIX}{run_count}"
        f"{STEP_MARKER_SUFFIX}\\n'"
    )
    script = "\n".join(lines) + "\n"
    exec_timeout = max(float(timeout), min(600.0, max(30.0, total_timeout)))
    return script, run_count, exec_timeout


def _split_pooled_output(raw_text, run_count):
    normalized = re.sub(r"\r+\n", "\n", raw_text)
    step_outputs = []
    cursor = 0
    for index in range(run_count):
        start_marker = f"{STEP_MARKER_PREFIX}{index}{STEP_MARKER_SUFFIX}\n"
        end_marker = f"\n{STEP_MARKER_PREFIX}{index + 1}{STEP_MARKER_SUFFIX}\n"
        start_pos = normalized.find(start_marker, cursor)
        if start_pos == -1:
            step_outputs.append(normalized[cursor:])
            cursor = len(normalized)
            continue
        content_start = start_pos + len(start_marker)
        end_pos = normalized.find(end_marker, content_start)
        if end_pos == -1:
            step_outputs.append(normalized[content_start:])
            cursor = len(normalized)
        else:
            step_outputs.append(normalized[content_start:end_pos])
            cursor = end_pos + 1
    return step_outputs


class PooledShellSession:
    def __init__(self, qemu, smp, kernel_path=None, hd1_image=None):
        self.qemu = qemu
        self.smp = smp
        self.kernel_path = kernel_path
        self.hd1_image = hd1_image
        self.tempdir = None
        self.agent_sock = None
        self.qemu_log_path = None
        self.qemu_log_file = None
        self.proc = None
        self.agent = None
        self.dirty = False

    def ensure_started(self):
        if (
            self.proc is not None
            and self.proc.poll() is None
            and self.agent is not None
        ):
            if self.dirty:
                try:
                    self.reset_between_tests()
                    return
                except Exception:
                    self.close()
            else:
                return
        self.close()
        self._start()

    def _start(self):
        self.tempdir = tempfile.TemporaryDirectory(prefix="mario-shell-pool-")
        workdir = self.tempdir.name
        self.agent_sock = os.path.join(workdir, "agent.sock")
        self.qemu_log_path = os.path.join(workdir, "qemu.log")
        cmd = qemu_command(
            self.qemu,
            self.smp,
            cmdline="root=/dev/hdc5 mario.test=1",
            kernel_path=self.kernel_path,
            hd1_image=self.hd1_image,
            serial="null",
            extra_args=[
                "-chardev",
                f"socket,id=mario-agent,path={self.agent_sock},server=on,wait=off",
                "-serial",
                "chardev:mario-agent",
            ],
        )
        self.qemu_log_file = open(self.qemu_log_path, "w", encoding="utf-8")
        self.proc = subprocess.Popen(
            cmd,
            cwd=ROOT,
            stdout=self.qemu_log_file,
            stderr=subprocess.STDOUT,
            text=True,
        )
        self.agent = GuestAgentClient(
            self.agent_sock, send_chunk_size=AGENT_SEND_CHUNK_SIZE
        )
        try:
            self.agent.connect(timeout=30.0)
        except Exception:
            self.close()
            raise
        self.dirty = False

    def reset_between_tests(self):
        if self.agent is None:
            raise GuestAgentError("pooled guest agent is not connected")
        self.agent.exec(_POOL_CLEANUP_SCRIPT, timeout=10.0)
        self.agent.reset(keep_wm=False, timeout=15.0)
        self.dirty = False

    def _upload_script(self, script):
        data = script.encode("utf-8")
        if len(data) <= SCRIPT_WRITE_CHUNK_BYTES:
            self.agent.write_file(POOLED_SCRIPT_PATH, data, mode=0o700, timeout=15.0)
            return
        first_chunk = data[:SCRIPT_WRITE_CHUNK_BYTES]
        self.agent.write_file(POOLED_SCRIPT_PATH, first_chunk, mode=0o700, timeout=15.0)
        for offset in range(
            SCRIPT_WRITE_CHUNK_BYTES, len(data), SCRIPT_WRITE_CHUNK_BYTES
        ):
            chunk = data[offset : offset + SCRIPT_WRITE_CHUNK_BYTES]
            chunk_path = f"{POOLED_SCRIPT_PATH}.part"
            self.agent.write_file(chunk_path, chunk, mode=0o600, timeout=15.0)
            res = self.agent.exec(
                f"/bin/toybox/cat {chunk_path} >> {POOLED_SCRIPT_PATH} && "
                f"/bin/toybox/rm -f {chunk_path}",
                timeout=10.0,
            )
            if res.exit_code != 0:
                raise GuestAgentError(
                    f"failed appending pooled script chunk: {res.output}"
                )

    def run_test(self, test):
        self.ensure_started()
        script, run_count, exec_timeout = _build_pooled_script(test.actions)
        if run_count == 0:
            for action, value in test.actions:
                if action == "sleep":
                    time.sleep(float(value))
            return _evaluate_checks(test.actions, [])

        self.dirty = True
        try:
            self._upload_script(script)
            result = self.agent.exec(
                f"/bin/oksh {POOLED_SCRIPT_PATH} </dev/ttyS0",
                timeout=exec_timeout,
            )
        except GuestAgentTimeoutError as exc:
            self.close()
            raise PexpectTimeout(str(exc)) from None
        except GuestAgentError:
            self.close()
            raise

        step_outputs = _split_pooled_output(result.output, run_count)
        return _evaluate_checks(test.actions, step_outputs)

    def close(self):
        if self.agent is not None:
            try:
                self.agent.close()
            except Exception:
                pass
            self.agent = None
        if self.proc is not None:
            if self.proc.poll() is None:
                self.proc.terminate()
                try:
                    self.proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    self.proc.kill()
                    self.proc.wait()
            self.proc = None
        if self.qemu_log_file is not None:
            try:
                self.qemu_log_file.close()
            except OSError:
                pass
            self.qemu_log_file = None
        if self.tempdir is not None:
            self.tempdir.cleanup()
            self.tempdir = None
        self.dirty = False


class ShellWorkerPool:
    def __init__(self, qemu, smp):
        self.qemu = qemu
        self.smp = smp
        self._local = threading.local()
        self._lock = threading.Lock()
        self._sessions = []

    def session_for_current_thread(self, kernel_path=None, hd1_image=None):
        session = getattr(self._local, "session", None)
        if (
            session is None
            or session.kernel_path != kernel_path
            or session.hd1_image != hd1_image
        ):
            if session is not None:
                session.close()
            session = PooledShellSession(
                self.qemu,
                self.smp,
                kernel_path=kernel_path,
                hd1_image=hd1_image,
            )
            self._local.session = session
            with self._lock:
                self._sessions.append(session)
        return session

    def close(self):
        with self._lock:
            sessions = list(self._sessions)
            self._sessions.clear()
        for session in sessions:
            session.close()

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc, tb):
        self.close()


def start_qemu(
    qemu,
    realtime=False,
    smp=1,
    expect_halt=None,
    *,
    kernel_path=None,
    hd1_image=None,
):
    cmd = qemu_command(qemu, smp, kernel_path=kernel_path, hd1_image=hd1_image)
    child = pexpect.spawn(cmd[0], cmd[1:], encoding="latin-1", timeout=30)
    make_pexpect_raw(child)
    if realtime:
        child.logfile_read = RealtimeOutput(sys.stdout)
    if expect_halt is not None:
        output = []
        _pexpect_expect(child, "=== MARIO FATAL HANG ===", 30, "wait for fatal halt")
        output.append(child.before + child.after)
        _pexpect_expect(child, re.escape(expect_halt), 10, "wait for fatal halt reason")
        output.append(child.before + child.after)
        _pexpect_expect(child, "halted", 10, "wait for fatal halt completion")
        output.append(child.before + child.after)
        return child, output
    _pexpect_expect(child, BOOT_PROMPT, 30, "wait for boot prompt")
    send_line(child, "PS1='MARIO_TEST_PROMPT> '")
    _pexpect_expect(child, PROMPT, 10, "wait for MARIO_TEST_PROMPT")
    return child, []


def run_lit_test(test, qemu, realtime=False, smp=1, elapsed_out=None):
    # Start a fresh QEMU for this test so an SMP configuration from one case
    # cannot leak into the next case.
    with (
        _REBUILD_BUILD_LOCK
        if test.rebuild_kernel is not None
        else contextlib.nullcontext()
    ):
        artifacts_ctx = kernel_artifacts(test.rebuild_kernel)
        artifacts = artifacts_ctx.__enter__()
    try:
        # Time only the QEMU run inside kernel_artifacts() so lock waits and
        # REBUILD-KERNEL build/restore steps are excluded from [elapsed].
        kernel_path, hd1_path = _resolve_boot_artifacts(test, artifacts)
        started = time.monotonic()
        try:
            if (
                kernel_path == KERNEL
                and hd1_path == HD1_IMAGE
                and getattr(_POOL_CONTEXT, "pool", None) is None
            ):
                return _run_lit_test_locked(test, qemu, realtime, smp)
            return _run_lit_test_locked(
                test,
                qemu,
                realtime,
                smp,
                kernel_path=kernel_path,
                hd1_image=hd1_path,
            )
        finally:
            if elapsed_out is not None:
                elapsed_out.append(time.monotonic() - started)
    finally:
        artifacts_ctx.__exit__(*sys.exc_info())


def _run_lit_test_locked(
    test,
    qemu,
    realtime,
    smp,
    *,
    kernel_path=None,
    hd1_image=None,
):
    pool = getattr(_POOL_CONTEXT, "pool", None)
    if pool is not None and is_poolable_shell_test(test, realtime=realtime):
        session = pool.session_for_current_thread(
            kernel_path=kernel_path, hd1_image=hd1_image
        )
        return session.run_test(test)

    child, output = start_qemu(
        qemu,
        realtime,
        smp,
        test.expect_halt,
        kernel_path=kernel_path,
        hd1_image=hd1_image,
    )
    prompts = [PROMPT]
    timeout = DEFAULT_TIMEOUT
    failures = []
    last_success_end = 0
    report_start = 0
    saw_failure = False

    def captured_text():
        chunks = [re.sub(r"\r+\n", "\n", chunk).rstrip("\r\n") for chunk in output]
        return "\n".join(chunks)

    try:
        for action, value in test.actions:
            if action == "run":
                send_line(child, value)
                _pexpect_expect(child, prompts[-1], timeout, f"RUN {value!r}")
                output.append(child.before)
            elif action == "send":
                send_line(child, value)
                output.append(child.before)
            elif action == "send-raw":
                send_text(child, value)
                output.append(child.before)
            elif action == "expect":
                if value:
                    _pexpect_expect(
                        child, re.escape(value), timeout, f"EXPECT {value!r}"
                    )
                    output.append(child.before + child.after)
                else:
                    _pexpect_expect(child, prompts[-1], timeout, "EXPECT prompt")
                    output.append(child.before)
            elif action == "sleep":
                time.sleep(value)
            elif action == "set-timeout":
                timeout = value
            elif action == "push-prompt":
                prompts.append(prompt_pattern(value))
            elif action == "pop-prompt":
                if len(prompts) > 1:
                    prompts.pop()
            elif action == "check":
                text = captured_text()
                if value in text:
                    last_success_end = len(text)
                else:
                    if not saw_failure:
                        report_start = last_success_end
                        saw_failure = True
                    failures.append(f"CHECK: {value!r}")
            elif action == "check-not":
                text = captured_text()
                if value not in text:
                    last_success_end = len(text)
                else:
                    if not saw_failure:
                        report_start = last_success_end
                        saw_failure = True
                    failures.append(f"CHECK-NOT: {value!r}")
            elif action == "check-regex":
                text = captured_text()
                try:
                    matched = re.search(value, text) is not None
                except re.error as exc:
                    if not saw_failure:
                        report_start = last_success_end
                        saw_failure = True
                    failures.append(f"CHECK-REGEX: {value!r} (invalid regex: {exc})")
                    continue
                if matched:
                    last_success_end = len(text)
                else:
                    if not saw_failure:
                        report_start = last_success_end
                        saw_failure = True
                    failures.append(f"CHECK-REGEX: {value!r}")
    finally:
        if test.expect_halt is None:
            send_line(child, "halt")
        child.close(force=True)

    return failures, captured_text(), report_start


def skipped_reason(test, missing_hd_images, smp, run_skipped=False):
    if test.skip_reason is not None and not run_skipped:
        return test.skip_reason
    if missing_hd_images:
        return f"missing {', '.join(missing_hd_images)}"
    if test.requires_smp is not None and not smp_requirement_matches(
        test.requires_smp, smp
    ):
        _op, _wanted, spec = test.requires_smp
        return f"requires SMP {spec}"
    return None


def run_one(test, qemu, smp, realtime):
    name = os.path.relpath(test.path, ROOT)
    # Measure guest runtime inside kernel_artifacts() rather than lock wait /
    # REBUILD-KERNEL build time, and freeze elapsed before future completion.
    elapsed_box = []
    started = time.monotonic()
    try:
        failures, text, report_start = run_lit_test(
            test, qemu, realtime=realtime, smp=smp, elapsed_out=elapsed_box
        )
        elapsed = elapsed_box[0] if elapsed_box else time.monotonic() - started
    except PexpectTimeout as exc:
        elapsed = elapsed_box[0] if elapsed_box else time.monotonic() - started
        return name, elapsed, None, exc, None, None
    except Exception as exc:
        elapsed = elapsed_box[0] if elapsed_box else time.monotonic() - started
        return name, elapsed, None, exc, None, None
    return name, elapsed, failures, None, text, report_start


def report_one(name, elapsed, failures, error, text, report_start, verbose):
    if error is not None:
        print(f"FAIL: {name} [{elapsed:.2f}s]", flush=True)
        print(error, flush=True)
        return True

    if failures:
        print(f"FAIL: {name} [{elapsed:.2f}s]", flush=True)
        for message in failures:
            print(message, flush=True)
        if not verbose and text is not None:
            context = text[report_start:].lstrip("\n")
            if context:
                print("\noutput since last success:\n")
                for line in context.splitlines():
                    print(line)
                print()
            else:
                print("(no output since last success)")
        return True

    if verbose:
        print(f"== {name} ==", flush=True)
        print()
    print(f"PASS: {name} [{elapsed:.2f}s]", flush=True)
    return False


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "paths",
        nargs="+",
        metavar="path",
        help="test files or directories containing .test files",
    )
    parser.add_argument("--qemu", default=QEMU)
    parser.add_argument("--test", help="run only this test file")
    parser.add_argument("--list", action="store_true", help="list discovered tests")
    parser.add_argument(
        "--run-skipped", action="store_true", help="run fixtures with an explicit SKIP"
    )
    parser.add_argument(
        "--smp",
        type=int,
        default=1,
        help="number of QEMU CPUs to expose (default: 1)",
    )
    parser.add_argument(
        "-v",
        "--verbose",
        action="store_true",
        help="stream QEMU output while the test runs",
    )
    parser.add_argument(
        "-j",
        "--jobs",
        type=int,
        default=1,
        help="run up to N tests concurrently (default: 1)",
    )
    args = parser.parse_args()
    if args.smp < 1:
        parser.error("--smp must be at least 1")
    if args.jobs < 1:
        parser.error("--jobs must be at least 1")

    test_paths = []
    for path in args.paths:
        if os.path.isdir(path):
            for root, _dirs, files in os.walk(path):
                for name in files:
                    if name.endswith(".test"):
                        test_paths.append(os.path.join(root, name))
        elif os.path.isfile(path):
            test_paths.append(path)
        else:
            parser.error(f"path does not exist: {path}")

    test_paths = sorted(set(os.path.abspath(p) for p in test_paths))
    if args.test:
        test_paths = [
            p for p in test_paths if os.path.basename(p) == os.path.basename(args.test)
        ]

    if args.list:
        for p in test_paths:
            print(os.path.relpath(p, ROOT))
        sys.exit(0)

    tests = [LitTest(p).parse() for p in test_paths]

    if not tests:
        print(f"No .test files found in: {' '.join(args.paths)}", file=sys.stderr)
        sys.exit(2)

    missing_hd_images = [
        path for path in (HD1_IMAGE, HD2_IMAGE, HD3_IMAGE) if not os.path.exists(path)
    ]

    failed = False
    runnable = []
    for test in tests:
        name = os.path.relpath(test.path, ROOT)
        reason = skipped_reason(test, missing_hd_images, args.smp, args.run_skipped)
        if reason is not None:
            print(f"SKIP: {name} [{reason}]", flush=True)
            continue
        runnable.append(test)

    if runnable:
        require_files(any(test.rebuild_kernel is None for test in runnable))

    # Parallel QEMU output would interleave, so only stream in serial mode.
    realtime = args.verbose and args.jobs == 1

    def execute(test, pool=None):
        previous_pool = getattr(_POOL_CONTEXT, "pool", None)
        _POOL_CONTEXT.pool = pool
        try:
            return run_one(test, args.qemu, args.smp, realtime)
        finally:
            _POOL_CONTEXT.pool = previous_pool

    ordinary = [test for test in runnable if test.rebuild_kernel is None]
    rebuilds = [test for test in runnable if test.rebuild_kernel is not None]

    def _schedule_priority(test):
        base = os.path.basename(test.path)
        max_timeout = max(
            (float(value) for action, value in test.actions if action == "set-timeout"),
            default=float(DEFAULT_TIMEOUT),
        )
        heavy = (
            "stress" in base
            or "perf" in base
            or "reclaim" in base
            or "filemanager" in base
            or base.startswith("python")
        )
        return (
            -max_timeout,
            0 if heavy else 1,
            0 if not is_poolable_shell_test(test, realtime=realtime) else 1,
            test.path,
        )

    if ordinary:
        scheduled = (
            sorted(ordinary, key=_schedule_priority) if args.jobs > 1 else ordinary
        )
        with ShellWorkerPool(args.qemu, args.smp) as shell_pool:
            if args.jobs == 1:
                for test in scheduled:
                    result = execute(test, shell_pool)
                    failed = report_one(*result, args.verbose) or failed
            else:
                with ThreadPoolExecutor(max_workers=args.jobs) as pool:
                    futures = [
                        pool.submit(execute, test, shell_pool) for test in scheduled
                    ]
                    for future in as_completed(futures):
                        failed = report_one(*future.result(), args.verbose) or failed

    if rebuilds:
        with rebuild_kernel_batch():
            if args.jobs == 1 or len(rebuilds) == 1:
                for test in rebuilds:
                    failed = report_one(*execute(test), args.verbose) or failed
            else:
                with ThreadPoolExecutor(
                    max_workers=min(args.jobs, len(rebuilds))
                ) as pool:
                    futures = [pool.submit(execute, test) for test in rebuilds]
                    for future in as_completed(futures):
                        failed = report_one(*future.result(), args.verbose) or failed

    if failed:
        sys.exit(1)


if __name__ == "__main__":
    main()
