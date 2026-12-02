#!/usr/bin/env python3
"""Run Mario QEMU network integration suites in parallel."""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_SUITES = (
    "boot.py",
    "ethernet.py",
    "python_net.py",
    "https.py",
    "tools.py",
    "ssh.py",
    "monitors.py",
)


def resolve_suites(paths: list[str]) -> list[Path]:
    if not paths:
        return [ROOT / "tests/net" / name for name in DEFAULT_SUITES]
    resolved: list[Path] = []
    for item in paths:
        path = Path(item)
        if path.is_dir():
            resolved.extend(
                path / name for name in DEFAULT_SUITES if (path / name).exists()
            )
        else:
            resolved.append(path)
    return resolved


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", nargs="*", help="optional net test scripts or dir")
    parser.add_argument("--smp", type=int, default=1)
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    if args.smp < 1 or args.jobs < 1:
        parser.error("--smp and --jobs must be positive")

    suites = resolve_suites(args.paths)
    if not suites:
        parser.error("no network test suites found")

    env = os.environ.copy()
    tests_dir = str(ROOT / "tests")
    existing_pythonpath = env.get("PYTHONPATH", "")
    env["PYTHONPATH"] = (
        f"{tests_dir}:{existing_pythonpath}" if existing_pythonpath else tests_dir
    )

    def execute(script: Path) -> tuple[Path, int, str]:
        completed = subprocess.run(
            [sys.executable, str(script), "--smp", str(args.smp)],
            cwd=ROOT,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            check=False,
        )
        return script, completed.returncode, completed.stdout

    failed = False
    with ThreadPoolExecutor(max_workers=min(args.jobs, len(suites))) as pool:
        futures = [pool.submit(execute, suite) for suite in suites]
        for future in as_completed(futures):
            script, returncode, output = future.result()
            if output:
                sys.stdout.write(output)
                if not output.endswith("\n"):
                    sys.stdout.write("\n")
            if returncode != 0:
                rel = script.resolve().relative_to(ROOT)
                print(f"FAIL: {rel} exited with status {returncode}", flush=True)
                failed = True
            else:
                sys.stdout.flush()

    if failed:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
