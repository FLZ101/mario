#!/usr/bin/env python3
"""Scan kernel C for unsafe-under-spinlock operations and lock-order inversions.

All patterns are loaded from a JSON rules file.  The default rules file lives
next to this script at ../config/default.json, so the scanner itself is
codebase-independent.  Projects can add their own lock names, lock/unlock
patterns, forbidden pairs, and unsafe-operation checks.
"""

import argparse
import json
import re
import sys
from pathlib import Path


DEFAULT_CONFIG = Path(__file__).resolve().parent.parent / "config" / "default.json"
EXIT_STMT_RE = re.compile(r"\b(?:return|goto|continue|break)\b")
CTRL_HEADER_RE = re.compile(
    r"^(?:if|for|while|switch|for_each_task|list_for_each(?:_safe)?)\s*\("
)
CASE_LABEL_RE = re.compile(r"^(?:case\b[^:]*|default)\s*:")
GOTO_LABEL_RE = re.compile(r"^([A-Za-z_]\w*)\s*:(?!:)")


def load_rules(path):
    data = json.loads(path.read_text())

    unsafe_checks = []
    for item in data.get("unsafe_checks", []):
        patterns = item.get("patterns", [item.get("pattern")])
        message = item.get("message", "unsafe operation inside spinlock region")
        for pattern in patterns:
            unsafe_checks.append((re.compile(pattern), message))

    generic_lock = re.compile(data["generic_lock_pattern"])
    generic_unlock = re.compile(data["generic_unlock_pattern"])

    locks = []
    for item in data.get("locks", []):
        locks.append(
            {
                "name": item["name"],
                "lock": re.compile(item["lock_pattern"]),
                "unlock": re.compile(item["unlock_pattern"]),
            }
        )

    lock_by_name = {lock["name"]: lock for lock in locks}
    forbidden_pairs = []
    for item in data.get("forbidden_pairs", []):
        before = item["before"]
        after = item["after"]
        if before not in lock_by_name or after not in lock_by_name:
            raise ValueError(f"unknown lock in forbidden_pairs: {before} -> {after}")
        forbidden_pairs.append((before, after))

    return {
        "unsafe_checks": unsafe_checks,
        "generic_lock": generic_lock,
        "generic_unlock": generic_unlock,
        "locks": locks,
        "forbidden_pairs": forbidden_pairs,
    }


def strip_comments_and_strings(text: str) -> str:
    """Blank C comments and string/char contents while preserving newlines."""
    out: list[str] = []
    index = 0
    length = len(text)
    while index < length:
        ch = text[index]
        if ch == "/" and index + 1 < length and text[index + 1] == "/":
            while index < length and text[index] != "\n":
                out.append(" ")
                index += 1
        elif ch == "/" and index + 1 < length and text[index + 1] == "*":
            out.append("  ")
            index += 2
            while index < length and not (
                text[index] == "*" and index + 1 < length and text[index + 1] == "/"
            ):
                out.append("\n" if text[index] == "\n" else " ")
                index += 1
            if index < length:
                out.append("  ")
                index += 2
        elif ch in ('"', "'"):
            quote = ch
            out.append(quote)
            index += 1
            while index < length and text[index] != quote:
                if text[index] == "\\" and index + 1 < length:
                    out.append(" ")
                    index += 1
                    out.append("\n" if text[index] == "\n" else " ")
                    index += 1
                else:
                    out.append("\n" if text[index] == "\n" else " ")
                    index += 1
            if index < length:
                out.append(quote)
                index += 1
        else:
            out.append(ch)
            index += 1
    return "".join(out)


def split_c_units(cleaned: str):
    """Yield `(kind, start_line, segment)` for C scopes, headers, and statements."""
    proc_lines: list[str] = []
    in_macro = False
    for raw_line in cleaned.splitlines(keepends=True):
        stripped = raw_line.lstrip()
        if in_macro or stripped.startswith("#"):
            in_macro = raw_line.rstrip("\r\n").endswith("\\")
            proc_lines.append("\n" if raw_line.endswith("\n") else "")
        else:
            proc_lines.append(raw_line)
    text = "".join(proc_lines)

    pos = 0
    length = len(text)
    line = 1

    def skip_ws(idx: int, ln: int) -> tuple[int, int]:
        while idx < length and text[idx].isspace():
            if text[idx] == "\n":
                ln += 1
            idx += 1
        return idx, ln

    def read_balanced_parens(open_idx: int) -> int:
        depth = 0
        idx = open_idx
        while idx < length:
            if text[idx] == "(":
                depth += 1
            elif text[idx] == ")":
                depth -= 1
                if depth == 0:
                    return idx + 1
            idx += 1
        return length

    while pos < length:
        pos, line = skip_ws(pos, line)
        if pos >= length:
            break
        ch = text[pos]
        if ch in ("{", "}"):
            yield (ch, line, ch)
            pos += 1
            continue

        case_match = CASE_LABEL_RE.match(text[pos:])
        if case_match:
            seg = case_match.group(0)
            yield ("label", line, seg)
            line += seg.count("\n")
            pos += len(seg)
            continue

        label_match = GOTO_LABEL_RE.match(text[pos:])
        if label_match:
            seg = label_match.group(0)
            yield ("label", line, seg)
            line += seg.count("\n")
            pos += len(seg)
            continue

        else_match = re.match(r"^else\b", text[pos:])
        if else_match:
            after_else = pos + len(else_match.group(0))
            after_ws, _ = skip_ws(after_else, line + else_match.group(0).count("\n"))
            if re.match(r"^if\s*\(", text[after_ws:]):
                end_idx = read_balanced_parens(text.find("(", after_ws))
                seg = text[pos:end_idx]
                yield ("else_ctrl", line, seg)
                line += seg.count("\n")
                pos = end_idx
                continue
            seg = else_match.group(0)
            yield ("else_ctrl", line, seg)
            line += seg.count("\n")
            pos = after_else
            continue

        do_match = re.match(r"^do\b", text[pos:])
        if do_match:
            seg = do_match.group(0)
            yield ("do", line, seg)
            line += seg.count("\n")
            pos += len(seg)
            continue

        ctrl_match = CTRL_HEADER_RE.match(text[pos:])
        if ctrl_match:
            end_idx = read_balanced_parens(text.find("(", pos))
            seg = text[pos:end_idx]
            after_ctrl, _ = skip_ws(end_idx, line)
            if (
                after_ctrl < length
                and text[after_ctrl] == ";"
                and seg.lstrip().startswith("while")
            ):
                seg = text[pos : after_ctrl + 1]
                yield ("stmt", line, seg)
                line += seg.count("\n")
                pos = after_ctrl + 1
                continue
            yield ("ctrl", line, seg)
            line += seg.count("\n")
            pos = end_idx
            continue

        paren_depth = 0
        end_idx = pos
        while end_idx < length:
            cur = text[end_idx]
            if cur == "(":
                paren_depth += 1
            elif cur == ")" and paren_depth > 0:
                paren_depth -= 1
            elif paren_depth == 0 and cur in (";", "{", "}"):
                if cur == ";":
                    end_idx += 1
                break
            end_idx += 1
        seg = text[pos:end_idx]
        yield ("stmt", line, seg)
        line += seg.count("\n")
        pos = end_idx


def scan_file(path, rules):
    try:
        raw_text = path.read_text()
    except UnicodeDecodeError:
        return []

    cleaned = strip_comments_and_strings(raw_text)
    units = list(split_c_units(cleaned))
    findings = []
    lock_by_name = {lock["name"]: lock for lock in rules["locks"]}

    def fresh_state():
        return [0, {lock["name"]: 0 for lock in rules["locks"]}]

    def clone_state(current):
        return [current[0], dict(current[1])]

    def inspect_segment(state, base_line: int, seg: str):
        generic_depth, lock_depths = state
        spinlock_held = generic_depth > 0 or any(
            depth > 0 for depth in lock_depths.values()
        )

        for before, after in rules["forbidden_pairs"]:
            if lock_depths[before] > 0:
                match = lock_by_name[after]["lock"].search(seg)
                if match:
                    line_no = base_line + seg[: match.start()].count("\n")
                    findings.append((path, line_no, f"{before} -> {after} inversion"))

        if spinlock_held:
            for pattern, message in rules["unsafe_checks"]:
                for match in pattern.finditer(seg):
                    line_no = base_line + seg[: match.start()].count("\n")
                    findings.append((path, line_no, message))

    def update_locks(state, seg: str):
        state[0] += len(rules["generic_lock"].findall(seg))
        state[0] -= len(rules["generic_unlock"].findall(seg))
        state[0] = max(state[0], 0)
        for lock in rules["locks"]:
            name = lock["name"]
            state[1][name] += len(lock["lock"].findall(seg))
            state[1][name] -= len(lock["unlock"].findall(seg))
            state[1][name] = max(state[1][name], 0)

    state = fresh_state()
    scope_stack = []
    dead_branch = False

    for idx, (kind, line, seg) in enumerate(units):
        next_kind = units[idx + 1][0] if idx + 1 < len(units) else None

        if kind == "label":
            if dead_branch:
                for scope_kind, saved, _ in reversed(scope_stack):
                    if scope_kind == "brace":
                        state = clone_state(saved)
                        break
                dead_branch = False
            continue

        if kind == "{":
            is_func = len(scope_stack) == 0
            if is_func:
                state = fresh_state()
                dead_branch = False
            scope_stack.append(("brace", clone_state(state), is_func))
            continue

        if kind == "}":
            while scope_stack and scope_stack[-1][0] == "single":
                _, saved_single, is_if = scope_stack.pop()
                if dead_branch or (is_if and next_kind == "else_ctrl"):
                    state = clone_state(saved_single)
                    dead_branch = False
            if scope_stack:
                _, saved_brace, is_func = scope_stack.pop()
                if is_func:
                    state = fresh_state()
                    dead_branch = False
                elif dead_branch or next_kind == "else_ctrl":
                    state = clone_state(saved_brace)
                    dead_branch = False
            if next_kind != "else_ctrl":
                while scope_stack and scope_stack[-1][0] == "single":
                    _, saved_single, _ = scope_stack.pop()
                    if dead_branch:
                        state = clone_state(saved_single)
                        dead_branch = False
            continue

        if kind in ("ctrl", "else_ctrl", "do"):
            if scope_stack and not dead_branch:
                inspect_segment(state, line, seg)
                update_locks(state, seg)
            if kind in ("ctrl", "else_ctrl") and next_kind != "{":
                is_if = seg.lstrip().startswith(("if", "else"))
                scope_stack.append(("single", clone_state(state), is_if))
            continue

        if not scope_stack:
            continue

        if not dead_branch:
            inspect_segment(state, line, seg)
            update_locks(state, seg)
            if EXIT_STMT_RE.search(seg):
                dead_branch = True

        while scope_stack and scope_stack[-1][0] == "single":
            _, saved_single, is_if = scope_stack.pop()
            if dead_branch or (is_if and next_kind == "else_ctrl"):
                state = clone_state(saved_single)
                dead_branch = False
            if is_if and next_kind == "else_ctrl":
                break

    return findings


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "path",
        nargs="?",
        default="src",
        help="file or directory to scan (default: src)",
    )
    parser.add_argument(
        "--config",
        type=Path,
        default=DEFAULT_CONFIG,
        help=f"JSON rules file (default: {DEFAULT_CONFIG})",
    )
    args = parser.parse_args()

    rules = load_rules(args.config)
    root = Path(args.path)
    paths = [root] if root.is_file() else sorted(root.rglob("*.c"))

    found = False
    for path in paths:
        for file_path, line, message in scan_file(path, rules):
            print(f"{file_path}:{line}: {message}")
            found = True

    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
