"""C/C++ code-budget & xuna_core purity ratchet guard for xuna_firmware.

Enforces docs/architecture/XUNA_CODE_STANDARDS.md (Balanced Tier):
- File <= 450 LOC (excluding generated pixel/font asset tables & vendored libs)
- Class / struct <= 350 LOC
- Function / method <= 75 LOC
- Cyclomatic complexity <= 12
- Hardware-purity boundary on lib/xuna_core/ (mirroring check_core_purity.py)
"""

import argparse
import json
import re
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import Any

SCHEMA_VERSION = 1
DEFAULT_BUDGETS: dict[str, int] = {
    "fileMaxLoc": 450,
    "uiFileMaxLoc": 250,
    "classMaxLoc": 350,
    "functionMaxLoc": 75,
    "functionMaxComplexity": 12,
}
FIRMWARE_ROOT = Path(__file__).resolve().parents[1]
DEFAULT_BASELINE_PATH = FIRMWARE_ROOT / "tools" / "code_budget_baseline.json"
SOURCE_SUFFIXES = {".h", ".hpp", ".c", ".cpp", ".cc"}
EXEMPT_REL_PREFIXES = (
    "src/assets/",
    "lib/qrcodegen/",
)
INCLUDE_RE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.MULTILINE)
CLASS_RE = re.compile(
    r"^\s*(?:template\s*<[^>]*>\s*)?(?:class|struct)\s+([A-Za-z_][A-Za-z0-9_]*)"
)
FUNC_NAME_RE = re.compile(r"([A-Za-z_~][A-Za-z0-9_:~]*)\s*\(")
BRANCH_RE = re.compile(r"\b(?:if|for|while|case|catch)\b|&&|\|\|")
CONTROL_KEYWORDS = frozenset(
    {
        "if",
        "else",
        "for",
        "while",
        "switch",
        "catch",
        "try",
        "do",
        "return",
        "throw",
        "case",
        "default",
        "class",
        "struct",
        "enum",
        "namespace",
        "typedef",
        "using",
        "sizeof",
        "static_assert",
    }
)


@dataclass(frozen=True, slots=True)
class FirmwareSnapshot:
    files: dict[str, int]
    classes: dict[str, int]
    functions: dict[str, int]
    complexity: dict[str, int]
    layer_violations: list[str]

    def category(self, name: str) -> dict[str, int]:
        return dict(getattr(self, name))

    def to_baseline_dict(self, budgets: dict[str, int]) -> dict[str, Any]:
        return {
            "schemaVersion": SCHEMA_VERSION,
            "budgets": dict(budgets),
            "files": dict(sorted(self.files.items())),
            "classes": dict(sorted(self.classes.items())),
            "functions": dict(sorted(self.functions.items())),
            "complexity": dict(sorted(self.complexity.items())),
            "layerViolations": sorted(set(self.layer_violations)),
        }


def strip_cpp_comments_and_strings(source: str) -> str:
    """Replace C/C++ comments and string/char literals with spaces, keeping newlines."""
    out: list[str] = []
    n = len(source)
    i = 0
    while i < n:
        ch = source[i]
        nxt = source[i + 1] if i + 1 < n else ""
        if ch == "/" and nxt == "/":
            while i < n and source[i] != "\n":
                out.append(" ")
                i += 1
        elif ch == "/" and nxt == "*":
            out.append("  ")
            i += 2
            while i < n:
                if source[i] == "*" and i + 1 < n and source[i + 1] == "/":
                    out.append("  ")
                    i += 2
                    break
                out.append("\n" if source[i] == "\n" else " ")
                i += 1
        elif ch in {'"', "'"}:
            quote = ch
            out.append(" ")
            i += 1
            while i < n:
                cur = source[i]
                if cur == "\\" and i + 1 < n:
                    out.append(" \n" if source[i + 1] == "\n" else "  ")
                    i += 2
                    continue
                out.append("\n" if cur == "\n" else " ")
                i += 1
                if cur == quote or cur == "\n":
                    break
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def check_xuna_core_purity(rel_path: str, raw_content: str) -> list[str]:
    if not rel_path.startswith("lib/xuna_core/"):
        return []
    violations: list[str] = []
    for match in INCLUDE_RE.finditer(raw_content):
        name = match.group(1)
        base = name.rsplit("/", 1)[-1]
        if (
            base in {"Arduino.h", "Preferences.h"}
            or base.startswith(("esp_", "BLE", "TFT_eSPI"))
            or name.startswith(("freertos/", "soc/"))
        ):
            violations.append(
                f"{rel_path} -> #include <{name}> (xuna_core must stay hardware-free)"
            )
    return violations


def _find_open_brace(
    lines: list[str], start: int, max_lookahead: int = 8
) -> int | None:
    end = min(len(lines) - 1, start + max_lookahead)
    for idx in range(start, end + 1):
        line = lines[idx]
        brace = line.find("{")
        semi = line.find(";")
        if semi >= 0 and (brace < 0 or semi < brace):
            return None
        if brace >= 0:
            return idx
    return None


def _find_close_brace(lines: list[str], open_line: int) -> int:
    balance = 0
    started = False
    for idx in range(open_line, len(lines)):
        for ch in lines[idx]:
            if ch == "{":
                balance += 1
                started = True
            elif ch == "}":
                balance -= 1
                if started and balance <= 0:
                    return idx
    return len(lines) - 1


def _extract_func_name(header: str) -> str | None:
    sig = header.split("{", 1)[0]
    if ";" in sig:
        return None
    matches = FUNC_NAME_RE.findall(sig)
    for cand in reversed(matches):
        short = cand.rsplit("::", 1)[-1]
        if short not in CONTROL_KEYWORDS:
            return cand
    return None


def _record_max(store: dict[str, int], key: str, value: int) -> None:
    if value > store.get(key, 0):
        store[key] = value


def _scan_cpp_blocks(
    lines: list[str],
    rel_path: str,
    budgets: dict[str, int],
    classes: dict[str, int],
    functions: dict[str, int],
    complexity: dict[str, int],
) -> None:
    depth = 0
    scope_stack: list[tuple[str, int]] = []
    i = 0
    while i < len(lines):
        line = lines[i]
        stripped = line.strip()
        cls_match = CLASS_RE.match(line)
        if cls_match and not stripped.endswith(";"):
            open_idx = _find_open_brace(lines, i)
            if open_idx is not None:
                end_idx = _find_close_brace(lines, open_idx)
                name = cls_match.group(1)
                loc = end_idx - i + 1
                if loc > budgets["classMaxLoc"]:
                    _record_max(classes, f"{rel_path}::{name}", loc)
                scope_stack.append((name, depth))
        elif stripped and not stripped.startswith("#") and "(" in stripped:
            first_word = re.match(r"^([A-Za-z_]+)", stripped)
            if not (first_word and first_word.group(1) in CONTROL_KEYWORDS):
                open_idx = _find_open_brace(lines, i)
                if open_idx is not None:
                    header = " ".join(lines[i : open_idx + 1])
                    name = _extract_func_name(header)
                    if name is not None:
                        end_idx = _find_close_brace(lines, open_idx)
                        loc = end_idx - i + 1
                        prefix = ".".join(s[0] for s in scope_stack)
                        qual = (
                            f"{prefix}.{name}" if prefix and "::" not in name else name
                        )
                        key = f"{rel_path}::{qual}"
                        if loc > budgets["functionMaxLoc"]:
                            _record_max(functions, key, loc)
                        cc = 1 + sum(
                            len(BRANCH_RE.findall(lines[k]))
                            for k in range(open_idx, end_idx + 1)
                        )
                        if cc > budgets["functionMaxComplexity"]:
                            _record_max(complexity, key, cc)
                        for k in range(i, end_idx + 1):
                            depth = max(
                                0, depth + lines[k].count("{") - lines[k].count("}")
                            )
                        while scope_stack and depth <= scope_stack[-1][1]:
                            scope_stack.pop()
                        i = end_idx + 1
                        continue
        depth = max(0, depth + line.count("{") - line.count("}"))
        while scope_stack and depth <= scope_stack[-1][1]:
            scope_stack.pop()
        i += 1


def collect_firmware_files(root: Path) -> list[Path]:
    found: list[Path] = []
    for sub in ("src", "include", "lib/xuna_core"):
        base = root / sub
        if not base.exists():
            continue
        for path in sorted(base.rglob("*")):
            if not path.is_file() or path.suffix not in SOURCE_SUFFIXES:
                continue
            rel = path.relative_to(root).as_posix()
            if rel.startswith(EXEMPT_REL_PREFIXES):
                continue
            found.append(path)
    return found


def scan_firmware(
    root: Path, *, budgets: dict[str, int] | None = None
) -> FirmwareSnapshot:
    limits = dict(DEFAULT_BUDGETS if budgets is None else budgets)
    files: dict[str, int] = {}
    classes: dict[str, int] = {}
    functions: dict[str, int] = {}
    complexity: dict[str, int] = {}
    layer_violations: list[str] = []

    for path in collect_firmware_files(root):
        rel = path.relative_to(root).as_posix()
        raw = path.read_text(encoding="utf-8", errors="ignore")
        loc = len(raw.splitlines())
        if loc > limits["fileMaxLoc"]:
            files[rel] = loc
        layer_violations.extend(check_xuna_core_purity(rel, raw))
        cleaned = strip_cpp_comments_and_strings(raw).splitlines()
        _scan_cpp_blocks(cleaned, rel, limits, classes, functions, complexity)

    return FirmwareSnapshot(
        files=files,
        classes=classes,
        functions=functions,
        complexity=complexity,
        layer_violations=sorted(set(layer_violations)),
    )


def check_against_baseline(
    snapshot: FirmwareSnapshot,
    baseline: dict[str, Any],
) -> tuple[list[str], int]:
    violations: list[str] = []
    raw_budgets: dict[str, Any] = dict(baseline.get("budgets", {}))
    for key, approved in DEFAULT_BUDGETS.items():
        actual = raw_budgets.get(key, approved)
        if not isinstance(actual, int) or actual > approved:
            violations.append(
                f"[budgets] {key}={actual} exceeds approved cap {approved}"
            )
    budgets = dict(DEFAULT_BUDGETS)
    shrinkable = 0
    mapping = (
        ("files", "fileMaxLoc"),
        ("classes", "classMaxLoc"),
        ("functions", "functionMaxLoc"),
        ("complexity", "functionMaxComplexity"),
    )
    for cat, limit_key in mapping:
        limit = int(budgets[limit_key])
        current = snapshot.category(cat)
        allowed: dict[str, int] = dict(baseline.get(cat, {}))
        for key, value in sorted(current.items()):
            cap = allowed.get(key)
            if cap is None:
                violations.append(
                    f"[{cat}] NEW violation {key}: {value} > limit {limit}"
                )
            elif value > cap:
                violations.append(
                    f"[{cat}] REGRESSION {key}: grew {cap} -> {value} (limit {limit})"
                )
            elif value < cap:
                shrinkable += 1
        for key in allowed:
            if key not in current:
                shrinkable += 1
    allowed_layer = set(baseline.get("layerViolations", []))
    for item in snapshot.layer_violations:
        if item not in allowed_layer:
            violations.append(f"[layer] NEW violation {item}")
    return violations, shrinkable


def shrink_baseline_dict(
    snapshot: FirmwareSnapshot,
    baseline: dict[str, Any],
) -> dict[str, Any]:
    budgets = dict(DEFAULT_BUDGETS)
    budgets.update(baseline.get("budgets", {}))
    out: dict[str, Any] = {"schemaVersion": SCHEMA_VERSION, "budgets": budgets}
    for cat in ("files", "classes", "functions", "complexity"):
        current = snapshot.category(cat)
        allowed: dict[str, int] = dict(baseline.get(cat, {}))
        out[cat] = {
            k: min(allowed[k], v) for k, v in sorted(current.items()) if k in allowed
        }
    allowed_layer = set(baseline.get("layerViolations", []))
    out["layerViolations"] = [
        v for v in snapshot.layer_violations if v in allowed_layer
    ]
    return out


def run_self_test() -> int:
    """Rule H7: verify the firmware guard fails on purity and budget violations."""
    with tempfile.TemporaryDirectory(prefix="xuna_fw_budget_") as tmp:
        root = Path(tmp)
        bad_core = root / "lib" / "xuna_core" / "bad.h"
        bad_core.parent.mkdir(parents=True, exist_ok=True)
        filler = "\n".join(f"  int f{i};" for i in range(360))
        branches = "\n".join(f"    if (x == {i}) return {i};" for i in range(13))
        long_body = "\n".join(f"    int v{i} = {i};" for i in range(76))
        bad_core.write_text(
            "#include <Arduino.h>\n"
            "class HugeCore {\n"
            f"{filler}\n"
            "  int tooComplex(int x) {\n"
            f"{branches}\n"
            "    return -1;\n"
            "  }\n"
            "  int tooLong() {\n"
            f"{long_body}\n"
            "    return v0;\n"
            "  }\n"
            "};\n",
            encoding="utf-8",
        )
        snap = scan_firmware(root)
        empty = {
            "schemaVersion": 1,
            "budgets": DEFAULT_BUDGETS,
            "files": {},
            "classes": {},
            "functions": {},
            "complexity": {},
            "layerViolations": [],
        }
        violations, _ = check_against_baseline(snap, empty)
        joined = "\n".join(violations)
        expected = (
            "[files] NEW violation lib/xuna_core/bad.h",
            "[classes] NEW violation lib/xuna_core/bad.h::HugeCore",
            "[functions] NEW violation lib/xuna_core/bad.h::HugeCore.tooLong",
            "[complexity] NEW violation lib/xuna_core/bad.h::HugeCore.tooComplex",
            "[layer] NEW violation lib/xuna_core/bad.h -> #include <Arduino.h>",
        )
        for token in expected:
            if token not in joined:
                sys.stderr.write(f"SELF-TEST FAIL: missing {token}\nGot:\n{joined}\n")
                return 1
    sys.stdout.write("firmware code-budget self-test: PASS\n")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="XUNA firmware code-budget ratchet guard."
    )
    parser.add_argument("--root", type=Path, default=FIRMWARE_ROOT)
    parser.add_argument("--baseline", type=Path, default=DEFAULT_BASELINE_PATH)
    parser.add_argument("--init-baseline", action="store_true")
    parser.add_argument("--shrink-baseline", action="store_true")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args(argv)

    if args.self_test:
        return run_self_test()

    snapshot = scan_firmware(args.root)
    if args.init_baseline:
        args.baseline.write_text(
            json.dumps(snapshot.to_baseline_dict(DEFAULT_BUDGETS), indent=2) + "\n",
            encoding="utf-8",
        )
        sys.stdout.write(f"Initialized baseline: {args.baseline}\n")
        return 0

    baseline = json.loads(args.baseline.read_text(encoding="utf-8"))
    violations, shrinkable = check_against_baseline(snapshot, baseline)
    if violations:
        for item in violations:
            sys.stderr.write(f"FAIL: {item}\n")
        return 1

    if args.shrink_baseline:
        shrunk = shrink_baseline_dict(snapshot, baseline)
        args.baseline.write_text(json.dumps(shrunk, indent=2) + "\n", encoding="utf-8")
        sys.stdout.write(f"Shrunk baseline ({shrinkable} improved): {args.baseline}\n")
        return 0

    hint = f" ({shrinkable} entries can be shrunk)" if shrinkable else ""
    sys.stdout.write(f"firmware code-budget check: PASS{hint}\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
