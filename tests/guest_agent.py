"""Host client for `/sbin/test-agent.exe` over QEMU's AF_UNIX serial socket."""

from __future__ import annotations

import errno
import os
import selectors
import socket
import time
from dataclasses import dataclass


DEFAULT_MAX_READ_BYTES = 262144
DEFAULT_SEND_CHUNK_SIZE = 512
DEFAULT_SEND_CHUNK_PACE_SEC = 0.002


class GuestAgentError(RuntimeError):
    """Base error raised by GuestAgentClient."""


class GuestAgentTimeoutError(GuestAgentError, TimeoutError):
    """Raised when a guest agent operation or handshake times out."""


class GuestAgentRemoteError(GuestAgentError):
    """Raised when the guest agent replies with `RES <id> ERR <errno>`."""

    def __init__(self, err_num: int, operation: str = "") -> None:
        self.errno = err_num
        msg = os.strerror(err_num) if err_num > 0 else f"errno {err_num}"
        prefix = f"{operation}: " if operation else ""
        super().__init__(f"{prefix}guest agent error ({err_num}: {msg})")


@dataclass(frozen=True)
class WmSyncState:
    frame_number: int
    window_count: int
    focused_window_id: int
    graphics_active: bool
    shell_ready: bool
    taskbar_page: int
    taskbar_pages: int
    taskbar_slot_count: int
    timed_out: bool


@dataclass(frozen=True)
class ExecResult:
    exit_code: int
    output: str
    raw_output: bytes = b""

    def __init__(
        self,
        exit_code: int,
        output: str | bytes,
        raw_output: bytes | None = None,
    ) -> None:
        if isinstance(output, bytes):
            raw = output if raw_output is None else raw_output
            text = output.decode("utf-8", errors="replace")
        else:
            text = output
            raw = text.encode("utf-8") if raw_output is None else raw_output
        object.__setattr__(self, "exit_code", int(exit_code))
        object.__setattr__(self, "output", text)
        object.__setattr__(self, "raw_output", raw)


def get_timeout_scale() -> float:
    raw = os.environ.get("MARIO_TEST_TIMEOUT_SCALE", "1.0").strip()
    if not raw:
        return 1.0
    try:
        scale = float(raw)
    except ValueError as exc:
        raise ValueError(
            f"invalid MARIO_TEST_TIMEOUT_SCALE={raw!r}: expected positive float"
        ) from exc
    if scale <= 0:
        raise ValueError(f"invalid MARIO_TEST_TIMEOUT_SCALE={raw!r}: must be > 0")
    return scale


def scale_timeout(timeout: float, scale: float | None = None) -> float:
    factor = get_timeout_scale() if scale is None else scale
    return max(0.0, float(timeout) * factor)


def _encode_hex(data: bytes) -> str:
    return "-" if not data else data.hex()


def _decode_hex(token: str) -> bytes:
    if token == "-" or token == "":
        return b""
    try:
        return bytes.fromhex(token)
    except ValueError as exc:
        raise GuestAgentError(
            f"invalid hex payload from guest agent: {token[:64]!r}"
        ) from exc


class GuestAgentClient:
    """Synchronous client speaking the line-framed hex RPC protocol on ttyS1."""

    def __init__(
        self,
        socket_path: str | os.PathLike[str],
        *,
        timeout_scale: float | None = None,
        send_chunk_size: int = DEFAULT_SEND_CHUNK_SIZE,
    ) -> None:
        self.socket_path = os.fspath(socket_path)
        self._timeout_scale = timeout_scale
        self.send_chunk_size = max(1, int(send_chunk_size))
        self.sock: socket.socket | None = None
        self._rx_buf = bytearray()
        self._next_id = 1
        self.agent_pid: int | None = None

    def __enter__(self) -> GuestAgentClient:
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()

    def _scaled(self, timeout: float) -> float:
        return scale_timeout(timeout, self._timeout_scale)

    def close(self) -> None:
        if self.sock is not None:
            try:
                self.sock.close()
            except OSError:
                pass
            self.sock = None
        self._rx_buf.clear()

    def connect(self, timeout: float = 30.0) -> int:
        """Connect to the AF_UNIX serial chardev socket and verify PING handshake."""
        self.close()
        scaled = self._scaled(timeout)
        deadline = time.monotonic() + scaled
        last_err: Exception | None = None

        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                detail = f" ({last_err})" if last_err is not None else ""
                raise GuestAgentTimeoutError(
                    f"timed out after {scaled:.2f}s connecting to guest agent socket "
                    f"{self.socket_path}{detail}"
                )
            sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            try:
                sock.settimeout(max(0.01, min(remaining, 1.0)))
                sock.connect(self.socket_path)
                sock.setblocking(False)
                self.sock = sock
                break
            except OSError as exc:
                last_err = exc
                sock.close()
                time.sleep(min(0.02, max(0.001, deadline - time.monotonic())))

        # Wait briefly for the passive `READY test-agent v1` banner first so we do
        # not stuff COM2's UART RX FIFO during BIOS/kernel boot before ttyS1 opens,
        # then verify responsiveness with PING (and retry if we attached to an
        # already-running agent whose READY banner was emitted earlier).
        passive_deadline = time.monotonic() + min(
            0.25, max(0.01, deadline - time.monotonic())
        )
        saw_input = False
        while time.monotonic() < passive_deadline:
            try:
                first_line = self._read_line_until(
                    passive_deadline, description="guest agent banner"
                )
            except (GuestAgentTimeoutError, GuestAgentError):
                break
            saw_input = True
            if first_line.startswith("READY "):
                break
            parsed_first = self._parse_response_line(first_line)
            if parsed_first is not None and parsed_first[1] == "OK":
                self.agent_pid = self._parse_pid_kv(parsed_first[2])
                return self.agent_pid if self.agent_pid is not None else 0

        send_next_ping = saw_input or bool(self._rx_buf)
        next_ping_at = time.monotonic() + (0.0 if send_next_ping else 0.5)
        last_req_id = 0

        while True:
            now = time.monotonic()
            remaining = deadline - now
            if remaining <= 0:
                self.close()
                raise GuestAgentTimeoutError(
                    f"timed out after {scaled:.2f}s waiting for guest agent PING on "
                    f"{self.socket_path}"
                )
            if now >= next_ping_at:
                last_req_id = self._alloc_id()
                try:
                    self._send_raw_line(
                        f"REQ {last_req_id} PING\n", min(remaining, 1.0)
                    )
                except GuestAgentError:
                    time.sleep(min(0.05, max(0.0, deadline - time.monotonic())))
                    continue
                next_ping_at = time.monotonic() + 0.5

            probe_deadline = min(deadline, next_ping_at)
            while time.monotonic() < probe_deadline:
                try:
                    line = self._read_line_until(probe_deadline)
                except GuestAgentTimeoutError:
                    break
                except GuestAgentError:
                    self.close()
                    raise GuestAgentTimeoutError(
                        f"guest agent socket disconnected while waiting for PING on "
                        f"{self.socket_path}"
                    ) from None
                if line.startswith("READY "):
                    next_ping_at = 0.0
                    break
                parsed = self._parse_response_line(line)
                if parsed is None:
                    continue
                res_id, status, rest = parsed
                if last_req_id and res_id > last_req_id:
                    continue
                if status == "OK":
                    self.agent_pid = self._parse_pid_kv(rest)
                    return self.agent_pid if self.agent_pid is not None else 0

    def ping(self, timeout: float = 5.0) -> int:
        scaled = self._scaled(timeout)
        deadline = time.monotonic() + scaled
        status, rest = self._request("PING", [], deadline, "PING")
        if status != "OK":
            raise GuestAgentError(f"unexpected PING response: {status} {rest}")
        pid = self._parse_pid_kv(rest)
        if pid is not None:
            self.agent_pid = pid
            return pid
        return 0

    def exec(self, script: str, timeout: float = 60.0) -> ExecResult:
        if "\x00" in script:
            raise ValueError("exec script must not contain NUL bytes")
        scaled = self._scaled(timeout)
        timeout_ms = max(1, int(round(scaled * 1000.0)))
        # Allow transport slack beyond the guest-enforced EXEC deadline so the
        # guest agent can kill the child and transmit `RES <id> TIMEOUT <hex>`.
        deadline = time.monotonic() + scaled + max(2.0, min(10.0, scaled * 0.25))
        hex_script = _encode_hex(script.encode("utf-8"))
        status, rest = self._request(
            "EXEC", [str(timeout_ms), hex_script], deadline, "EXEC"
        )
        if status == "TIMEOUT":
            partial = _decode_hex(rest.strip())
            preview = partial.decode("utf-8", errors="replace")
            raise GuestAgentTimeoutError(
                f"EXEC timed out after {scaled:.2f}s; partial output: {preview[-500:]!r}"
            )
        if status != "EXIT":
            raise GuestAgentError(f"unexpected EXEC response: {status} {rest}")
        parts = rest.split(" ", 1)
        try:
            exit_code = int(parts[0])
        except (ValueError, IndexError) as exc:
            raise GuestAgentError(f"malformed EXEC exit status: {rest!r}") from exc
        hex_out = parts[1].strip() if len(parts) > 1 else ""
        raw_output = _decode_hex(hex_out)
        return ExecResult(
            exit_code=exit_code,
            output=raw_output.decode("utf-8", errors="replace"),
            raw_output=raw_output,
        )

    def wait_file(self, path: str, timeout: float = 30.0, mode: str = "exists") -> None:
        if mode not in ("exists", "absent", "nonempty"):
            raise ValueError(f"unsupported wait_file mode: {mode!r}")
        if not path or "\x00" in path:
            raise ValueError("path must be a non-empty string without NUL bytes")
        scaled = self._scaled(timeout)
        timeout_ms = max(0, int(round(scaled * 1000.0)))
        deadline = time.monotonic() + scaled + max(2.0, min(10.0, scaled * 0.25))
        status, rest = self._request(
            "WAIT_FILE",
            [str(timeout_ms), mode, _encode_hex(path.encode("utf-8"))],
            deadline,
            f"WAIT_FILE({path}, {mode})",
        )
        if status == "TIMEOUT":
            raise GuestAgentTimeoutError(
                f"wait_file({path!r}, mode={mode!r}) timed out after {scaled:.2f}s"
            )
        if status != "OK":
            raise GuestAgentError(f"unexpected WAIT_FILE response: {status} {rest}")

    def wait_file_text(
        self,
        path: str,
        needle: str | bytes,
        timeout: float = 30.0,
        mode: str = "substr",
    ) -> None:
        if mode not in ("substr", "line"):
            raise ValueError(f"unsupported wait_file_text mode: {mode!r}")
        if not path or "\x00" in path:
            raise ValueError("path must be a non-empty string without NUL bytes")
        needle_bytes = (
            needle.encode("utf-8") if isinstance(needle, str) else bytes(needle)
        )
        scaled = self._scaled(timeout)
        timeout_ms = max(0, int(round(scaled * 1000.0)))
        deadline = time.monotonic() + scaled + max(2.0, min(10.0, scaled * 0.25))
        status, rest = self._request(
            "WAIT_FILE_TEXT",
            [
                str(timeout_ms),
                mode,
                _encode_hex(path.encode("utf-8")),
                _encode_hex(needle_bytes),
            ],
            deadline,
            f"WAIT_FILE_TEXT({path}, {mode})",
        )
        if status == "TIMEOUT":
            raise GuestAgentTimeoutError(
                f"wait_file_text({path!r}, {needle!r}, mode={mode!r}) "
                f"timed out after {scaled:.2f}s"
            )
        if status != "OK":
            raise GuestAgentError(
                f"unexpected WAIT_FILE_TEXT response: {status} {rest}"
            )

    def read_file(
        self,
        path: str,
        max_bytes: int = DEFAULT_MAX_READ_BYTES,
        timeout: float = 15.0,
    ) -> bytes:
        if not path or "\x00" in path:
            raise ValueError("path must be a non-empty string without NUL bytes")
        if max_bytes < 0:
            raise ValueError("max_bytes must be >= 0")
        scaled = self._scaled(timeout)
        deadline = time.monotonic() + scaled
        status, rest = self._request(
            "READ_FILE",
            [str(int(max_bytes)), _encode_hex(path.encode("utf-8"))],
            deadline,
            f"READ_FILE({path})",
        )
        if status != "OK":
            raise GuestAgentError(f"unexpected READ_FILE response: {status} {rest}")
        return _decode_hex(rest.strip())

    def write_file(
        self,
        path: str,
        data: bytes | str,
        mode: int = 0o644,
        timeout: float = 15.0,
    ) -> None:
        if not path or "\x00" in path:
            raise ValueError("path must be a non-empty string without NUL bytes")
        payload = data.encode("utf-8") if isinstance(data, str) else bytes(data)
        mode_octal = format(int(mode) & 0o7777, "o")
        scaled = self._scaled(timeout)
        deadline = time.monotonic() + scaled
        status, rest = self._request(
            "WRITE_FILE",
            [mode_octal, _encode_hex(path.encode("utf-8")), _encode_hex(payload)],
            deadline,
            f"WRITE_FILE({path})",
        )
        if status != "OK":
            raise GuestAgentError(f"unexpected WRITE_FILE response: {status} {rest}")

    def wm_sync(self, timeout: float = 3.0) -> WmSyncState | None:
        scaled = self._scaled(timeout)
        timeout_ms = max(100, int(round(scaled * 1000.0)))
        deadline = time.monotonic() + scaled + 2.0
        status, rest = self._request(
            "WM_SYNC",
            [str(timeout_ms)],
            deadline,
            "WM_SYNC",
        )
        if status == "NO_WM":
            return None
        if status == "TIMEOUT":
            raise GuestAgentTimeoutError(f"WM_SYNC timed out after {scaled:.2f}s")
        if status != "OK":
            raise GuestAgentError(f"unexpected WM_SYNC response: {status} {rest}")
        fields: dict[str, int] = {}
        for tok in rest.split():
            if "=" in tok:
                k, v = tok.split("=", 1)
                try:
                    fields[k] = int(v)
                except ValueError:
                    pass
        return WmSyncState(
            frame_number=fields.get("frame", 0),
            window_count=fields.get("windows", 0),
            focused_window_id=fields.get("focus", 0),
            graphics_active=bool(fields.get("graphics", 0)),
            shell_ready=bool(fields.get("shell", 0)),
            taskbar_page=fields.get("page", 0),
            taskbar_pages=fields.get("pages", 1),
            taskbar_slot_count=fields.get("slots", 0),
            timed_out=bool(fields.get("timeout", 0)),
        )

    def reset(self, keep_wm: bool = True, timeout: float = 15.0) -> None:
        scaled = self._scaled(timeout)
        deadline = time.monotonic() + scaled
        flag = "1" if keep_wm else "0"
        status, rest = self._request("RESET", [flag], deadline, f"RESET({flag})")
        if status != "OK":
            raise GuestAgentError(f"unexpected RESET response: {status} {rest}")

    def _alloc_id(self) -> int:
        req_id = self._next_id
        self._next_id += 1
        return req_id

    @staticmethod
    def _parse_pid_kv(rest: str) -> int | None:
        for tok in rest.split():
            if tok.startswith("pid="):
                try:
                    return int(tok.split("=", 1)[1])
                except ValueError:
                    return None
        return None

    @staticmethod
    def _parse_response_line(line: str) -> tuple[int, str, str] | None:
        if not line.startswith("RES "):
            return None
        parts = line.split(" ", 3)
        if len(parts) < 3:
            return None
        try:
            res_id = int(parts[1])
        except ValueError:
            return None
        status = parts[2]
        rest = parts[3] if len(parts) > 3 else ""
        return res_id, status, rest

    def _request(
        self, op: str, args: list[str], deadline: float, description: str
    ) -> tuple[str, str]:
        if self.sock is None:
            raise GuestAgentError("GuestAgentClient is not connected")
        req_id = self._alloc_id()
        arg_str = (" " + " ".join(args)) if args else ""
        wire = f"REQ {req_id} {op}{arg_str}\n"
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise GuestAgentTimeoutError(f"{description} timed out before send")
        self._send_raw_line(wire, remaining)

        while True:
            line = self._read_line_until(deadline, description=description)
            parsed = self._parse_response_line(line)
            if parsed is None:
                continue
            res_id, status, rest = parsed
            if res_id != req_id:
                continue
            if status == "ERR":
                try:
                    err_num = int(rest.strip() or str(errno.EINVAL))
                except ValueError:
                    err_num = errno.EPROTO
                raise GuestAgentRemoteError(err_num, description)
            return status, rest

    def _send_raw_line(self, line: str, timeout: float) -> None:
        if self.sock is None:
            raise GuestAgentError("GuestAgentClient is not connected")
        data = memoryview(line.encode("ascii"))
        deadline = time.monotonic() + max(0.01, timeout)
        offset = 0

        with selectors.DefaultSelector() as sel:
            sel.register(self.sock, selectors.EVENT_WRITE | selectors.EVENT_READ)
            while offset < len(data):
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise GuestAgentTimeoutError(
                        "timed out sending request to guest agent"
                    )
                events = sel.select(timeout=min(0.05, remaining))
                for _key, mask in events:
                    if mask & selectors.EVENT_READ:
                        self._drain_socket_nonblock()
                    if mask & selectors.EVENT_WRITE and offset < len(data):
                        end = min(len(data), offset + self.send_chunk_size)
                        try:
                            sent = self.sock.send(data[offset:end])
                        except BlockingIOError:
                            continue
                        except OSError as exc:
                            raise GuestAgentError(
                                f"guest agent socket write failed: {exc}"
                            ) from exc
                        if sent == 0:
                            raise GuestAgentError("guest agent socket closed on write")
                        offset += sent
                        if offset < len(data) and sent >= self.send_chunk_size:
                            time.sleep(DEFAULT_SEND_CHUNK_PACE_SEC)

    def _drain_socket_nonblock(self) -> bool:
        if self.sock is None:
            return False
        while True:
            try:
                chunk = self.sock.recv(65536)
            except BlockingIOError:
                return True
            except OSError as exc:
                raise GuestAgentError(f"guest agent socket read failed: {exc}") from exc
            if not chunk:
                return False
            self._rx_buf.extend(chunk)
            if len(chunk) < 65536:
                return True

    def _read_line_until(
        self, deadline: float, *, description: str = "guest agent"
    ) -> str:
        if self.sock is None:
            raise GuestAgentError("GuestAgentClient is not connected")

        with selectors.DefaultSelector() as sel:
            sel.register(self.sock, selectors.EVENT_READ)
            while True:
                nl_idx = self._rx_buf.find(b"\n")
                if nl_idx != -1:
                    raw = bytes(self._rx_buf[:nl_idx])
                    del self._rx_buf[: nl_idx + 1]
                    if raw.endswith(b"\r"):
                        raw = raw[:-1]
                    return raw.decode("utf-8", errors="replace")

                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise GuestAgentTimeoutError(
                        f"timed out waiting for {description} response"
                    )
                events = sel.select(timeout=min(0.05, remaining))
                if not events:
                    continue
                if not self._drain_socket_nonblock():
                    raise GuestAgentError(
                        f"guest agent socket disconnected while waiting for {description}"
                    )
