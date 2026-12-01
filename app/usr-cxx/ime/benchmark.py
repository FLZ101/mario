#!/usr/bin/env python3

import argparse
import csv
import os
import subprocess
import sys
import tempfile
from collections import defaultdict
from pathlib import Path


def load_cases(path):
    with path.open(encoding="utf-8", newline="") as source:
        cases = list(csv.DictReader(source, delimiter="\t"))
    if len(cases) < 100:
        raise ValueError(f"benchmark needs at least 100 cases, got {len(cases)}")
    if any(
        not row.get("category") or not row.get("pinyin") or not row.get("expected")
        for row in cases
    ):
        raise ValueError("benchmark rows require category, pinyin, and expected")
    if len({row["pinyin"] for row in cases}) != len(cases):
        raise ValueError("benchmark Pinyin inputs must be unique")
    return cases


def run_probe(command, cases, env):
    inputs = "".join(f"{row['pinyin']}\n" for row in cases)
    result = subprocess.run(
        command,
        input=inputs,
        capture_output=True,
        check=True,
        text=True,
        timeout=120,
        env=env,
    )
    lines = result.stdout.splitlines()
    if len(lines) != len(cases):
        raise RuntimeError(
            f"probe returned {len(lines)} rows for {len(cases)} benchmark cases"
        )
    candidates = {}
    for row, line in zip(cases, lines, strict=True):
        fields = line.split("\t")
        if fields[0] != row["pinyin"]:
            raise RuntimeError(f"probe output order mismatch for {row['pinyin']!r}")
        candidates[row["pinyin"]] = fields[1:]
    return candidates


def score(cases, candidates):
    totals = defaultdict(lambda: [0, 0, 0])
    for row in cases:
        actual = candidates[row["pinyin"]]
        expected = row["expected"]
        totals["all"][0] += 1
        totals[row["category"]][0] += 1
        if actual and actual[0] == expected:
            totals["all"][1] += 1
            totals[row["category"]][1] += 1
        if expected in actual[:5]:
            totals["all"][2] += 1
            totals[row["category"]][2] += 1
    return totals


def report(name, totals):
    for category, (count, top_one, top_five) in sorted(totals.items()):
        print(
            f"{name:8} {category:12} top1={top_one:3}/{count:<3} "
            f"({100 * top_one / count:5.1f}%) top5={top_five:3}/{count:<3} "
            f"({100 * top_five / count:5.1f}%)"
        )


def main():
    parser = argparse.ArgumentParser(
        description="Compare Mario and Rime Pinyin ranking"
    )
    parser.add_argument("--mario-probe", type=Path, required=True)
    parser.add_argument("--dictionary", type=Path, required=True)
    parser.add_argument("--rime-probe", type=Path, required=True)
    parser.add_argument("--shared-data-dir", type=Path, required=True)
    parser.add_argument(
        "--cases", type=Path, default=Path(__file__).with_name("pinyin-quality.tsv")
    )
    parser.add_argument("--enforce-gates", action="store_true")
    args = parser.parse_args()
    cases = load_cases(args.cases)

    mario = run_probe(
        [str(args.mario_probe), str(args.dictionary)], cases, os.environ.copy()
    )
    mario_score = score(cases, mario)

    with tempfile.TemporaryDirectory(prefix="mario-rime-quality-") as user_data:
        user_path = Path(user_data)
        (user_path / "default.custom.yaml").write_text(
            "patch:\n  schema_list:\n    - schema: pinyin_simp\n",
            encoding="utf-8",
        )
        env = os.environ.copy()
        env["RIME_SHARED_DIR"] = str(args.shared_data_dir.resolve())
        env["RIME_USER_DIR"] = str(user_path)
        selftest = subprocess.run(
            [str(args.rime_probe), "--selftest"],
            capture_output=True,
            check=True,
            text=True,
            timeout=120,
            env=env,
        )
        if "RIME_SELFTEST_OK" not in selftest.stdout:
            raise RuntimeError("Rime API self-test did not complete")

    with tempfile.TemporaryDirectory(prefix="mario-rime-quality-") as user_data:
        user_path = Path(user_data)
        (user_path / "default.custom.yaml").write_text(
            "patch:\n  schema_list:\n    - schema: pinyin_simp\n",
            encoding="utf-8",
        )
        env = os.environ.copy()
        env["RIME_SHARED_DIR"] = str(args.shared_data_dir.resolve())
        env["RIME_USER_DIR"] = str(user_path)
        rime = run_probe([str(args.rime_probe)], cases, env)
    rime_score = score(cases, rime)

    report("Mario", mario_score)
    report("Rime", rime_score)
    count, mario_top1, _ = mario_score["all"]
    _, rime_top1, rime_top5 = rime_score["all"]
    gain = 100 * (rime_top1 - mario_top1) / count
    print(f"Rime top-1 improvement: {gain:.1f} percentage points")
    passed = gain >= 20 and rime_top5 / count >= 0.90
    print(f"Quality gate: {'PASS' if passed else 'FAIL'}")
    if args.enforce_gates and not passed:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
