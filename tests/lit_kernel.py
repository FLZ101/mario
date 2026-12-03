"""Shared kernel-artifact resolution and lockless selftest builds for lit runners."""

from __future__ import annotations

import fcntl
import hashlib
import os
import subprocess
import sys
import tempfile
from contextlib import contextmanager
from pathlib import Path
from typing import Generator


ROOT = Path(__file__).resolve().parent.parent
NORMAL_KERNEL_EXE = ROOT / "src" / "kernel" / "kernel.exe"
HD1_TEXT_IMAGE = ROOT / "qemu" / "hd1-text.img"
HD1_VBE_IMAGE = ROOT / "qemu" / "hd1-vbe.img"
HD1_VBE_1080P_IMAGE = ROOT / "qemu" / "hd1-vbe-1080p.img"
RDX_IMAGE = ROOT / "rd" / "rdx"

# REBUILD-KERNEL is a test-header directive, not a correctness check for other
# tests.  It must be the first execution directive so the selected out-of-tree
# self-test kernel is built before that test's runner starts QEMU.
#
# Each REBUILD-KERNEL target compiles into ``build/<target>/`` without running
# ``clean-kernel`` or touching ``src/kernel/kernel.exe``, and VBE boot-disk
# staging writes ``qemu/tmp/hd1-<target>.img`` without touching ``hd1-vbe.img``
# or ``hd1-text.img``.  Ordinary tests therefore require zero global artifact
# locking, and self-test builds only take a per-target flock so concurrent
# requests for the same self-test target serialize cleanly.
REBUILD_KERNEL_TARGETS = frozenset(
    {
        "selftest-kmalloc",
        "selftest-page",
        "selftest-stack",
        "selftest-ubsan",
        "selftest-fb-write-generation",
        "selftest-fb-write-chunks",
        "selftest-fb-transition-race",
        "selftest-fbcon-start-failure",
    }
)


class KernelBuildError(RuntimeError):
    pass


def validate_rebuild_kernel(target: str, test_path: Path | str) -> str:
    if target not in REBUILD_KERNEL_TARGETS:
        supported = ", ".join(sorted(REBUILD_KERNEL_TARGETS))
        raise ValueError(
            f"{test_path}: unsupported REBUILD-KERNEL target {target!r}; "
            f"supported targets: {supported}"
        )
    return target


def selftest_kernel_path(rebuild_target: str) -> Path:
    validate_rebuild_kernel(rebuild_target, "<selftest_kernel_path>")
    return ROOT / "build" / rebuild_target / "kernel" / "kernel.exe"


def selftest_hd1_path(rebuild_target: str) -> Path:
    validate_rebuild_kernel(rebuild_target, "<selftest_hd1_path>")
    return ROOT / "qemu" / "tmp" / f"hd1-{rebuild_target}.img"


def _wants_vbe_boot_image(disk_image_target: str | None) -> bool:
    if not disk_image_target:
        return False
    return disk_image_target == "disk-image-vbe_1024x768" or "vbe" in disk_image_target


def _vbe_boot_menu(disk_image_target: str | None) -> str:
    if disk_image_target and "1920x1080" in disk_image_target:
        return "grub4dos-0.4.6a/menu.lst.vbe_1920x1080"
    return "grub4dos-0.4.6a/menu.lst.vbe_1024x768"


def resolve_kernel_artifacts(
    rebuild_target: str | None, disk_image_target: str | None = None
) -> tuple[Path, Path]:
    if rebuild_target is None:
        if _wants_vbe_boot_image(disk_image_target):
            if disk_image_target and "1920x1080" in disk_image_target:
                return NORMAL_KERNEL_EXE, HD1_VBE_1080P_IMAGE
            return NORMAL_KERNEL_EXE, HD1_VBE_IMAGE
        return NORMAL_KERNEL_EXE, HD1_TEXT_IMAGE

    kernel_path = selftest_kernel_path(rebuild_target)
    if _wants_vbe_boot_image(disk_image_target):
        return kernel_path, selftest_hd1_path(rebuild_target)
    return kernel_path, HD1_TEXT_IMAGE


def _selftest_lock_path(rebuild_target: str) -> Path:
    identity = hashlib.sha256(str(ROOT).encode()).hexdigest()[:16]
    return (
        Path(tempfile.gettempdir())
        / f"mario-selftest-{rebuild_target}-{os.getuid()}-{identity}.lock"
    )


def _run_make(target: str) -> None:
    completed = subprocess.run(
        ["make", target],
        cwd=ROOT,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    if completed.returncode:
        output = completed.stdout.rstrip()
        detail = f"\n{output}" if output else ""
        raise KernelBuildError(
            f"make {target} failed with exit status {completed.returncode}{detail}"
        )


def _python_executable() -> str:
    venv_python = ROOT / ".venv" / "bin" / "python"
    if venv_python.exists():
        return str(venv_python)
    return sys.executable


def _selftest_hd1_up_to_date(image_path: Path, kernel_path: Path) -> bool:
    if not image_path.is_file():
        return False
    image_mtime = image_path.stat().st_mtime
    boot_bin = kernel_path.parent.parent / "boot" / "boot.bin"
    inputs = (
        kernel_path,
        boot_bin,
        RDX_IMAGE,
        ROOT / "qemu" / "make-hd1.py",
        ROOT / "qemu" / "mkdisk.py",
    )
    for dep in inputs:
        if dep.exists() and dep.stat().st_mtime > image_mtime:
            return False
    return True


def _stage_selftest_hd1(
    rebuild_target: str, disk_image_target: str | None = None
) -> Path:
    kernel_path = selftest_kernel_path(rebuild_target)
    image_path = selftest_hd1_path(rebuild_target)
    if _selftest_hd1_up_to_date(image_path, kernel_path):
        return image_path

    image_path.parent.mkdir(parents=True, exist_ok=True)
    print(f"REBUILD-KERNEL: staging {image_path.relative_to(ROOT)}", flush=True)
    env = os.environ.copy()
    env["MARIO_HD1_GTK"] = "0"
    env["MARIO_HD1_NAME"] = f"tmp/hd1-{rebuild_target}"
    env["MARIO_KERNEL_EXE"] = str(kernel_path)
    env["MARIO_BOOT_MENU"] = _vbe_boot_menu(disk_image_target)

    completed = subprocess.run(
        [_python_executable(), "make-hd1.py"],
        cwd=ROOT / "qemu",
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    if completed.returncode:
        output = completed.stdout.rstrip()
        detail = f"\n{output}" if output else ""
        raise KernelBuildError(
            f"make-hd1.py for {rebuild_target} failed with exit status "
            f"{completed.returncode}{detail}"
        )
    return image_path


def _build_selftest_artifacts(
    rebuild_target: str, disk_image_target: str | None = None
) -> tuple[Path, Path]:
    validate_rebuild_kernel(rebuild_target, "<kernel_artifacts>")
    with _selftest_lock_path(rebuild_target).open("a+") as lock_file:
        fcntl.flock(lock_file.fileno(), fcntl.LOCK_EX)
        try:
            print(f"REBUILD-KERNEL: building {rebuild_target}", flush=True)
            _run_make(rebuild_target)
            if _wants_vbe_boot_image(disk_image_target):
                _stage_selftest_hd1(rebuild_target, disk_image_target)
            return resolve_kernel_artifacts(rebuild_target, disk_image_target)
        finally:
            fcntl.flock(lock_file.fileno(), fcntl.LOCK_UN)


@contextmanager
def rebuild_kernel_batch(
    disk_image_target: str | None = None,
) -> Generator[None, None, None]:
    """Compatibility wrapper for REBUILD-KERNEL test batches.

    Out-of-tree selftest builds and disjoint ``qemu/tmp/hd1-<target>.img`` boot
    disks never mutate shared kernel or disk artifacts, so no global lock or
    normal-kernel restoration is needed.
    """

    del disk_image_target
    yield


@contextmanager
def kernel_artifacts(
    rebuild_target: str | None, disk_image_target: str | None = None
) -> Generator[tuple[Path, Path], None, None]:
    """Ensure kernel and boot-disk artifacts are ready and yield their paths.

    Normal tests (``rebuild_target is None``) yield immediately with zero global
    lock wait.  ``REBUILD-KERNEL`` tests build ``build/<target>/kernel/kernel.exe``
    under a per-target lock and optionally stage ``qemu/tmp/hd1-<target>.img``.
    """

    if rebuild_target is None:
        yield resolve_kernel_artifacts(None, disk_image_target)
        return

    artifacts = _build_selftest_artifacts(rebuild_target, disk_image_target)
    yield artifacts
