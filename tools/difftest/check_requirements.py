"""Are the Python packages of a requirements file installed for THIS interpreter (test-only)?

    python -B check_requirements.py requirements.txt

Each line is `name` followed by comma-separated `==`, `>=`, `<=`, `>` or `<` bounds on the version (numeric dotted
versions; `#` starts a comment). Prints one line per requirement that is not met and exits 1; exits 0 silently when
all are. Standard library only: it must run where nothing is installed yet. Exit 2: a line it cannot read (nothing
is guessed).
"""
from __future__ import annotations

import importlib.metadata
import re
import sys
from pathlib import Path

LINE = re.compile(r"^([A-Za-z0-9][A-Za-z0-9._-]*)\s*(.*)$")
BOUND = re.compile(r"^(==|>=|<=|>|<)\s*([0-9]+(?:\.[0-9]+)*)$")
COMPARE = {"==": lambda a, b: a == b, ">=": lambda a, b: a >= b, "<=": lambda a, b: a <= b,
           ">": lambda a, b: a > b, "<": lambda a, b: a < b}


def numbers(version: str) -> tuple[int, ...]:
    """The leading numeric fields of a version ("5.0.9" -> (5, 0, 9); "5.0.0rc2" -> (5, 0, 0))."""
    return tuple(int(part) for part in re.findall(r"[0-9]+", re.split(r"[^0-9.]", version, maxsplit=1)[0]))


def padded(a: tuple[int, ...], b: tuple[int, ...]):
    width = max(len(a), len(b))
    return a + (0,) * (width - len(a)), b + (0,) * (width - len(b))


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    missing = []
    for number, raw in enumerate(Path(sys.argv[1]).read_text(encoding="utf-8").splitlines(), 1):
        text = raw.split("#", 1)[0].strip()
        if not text:
            continue
        line = LINE.match(text)
        bounds = [BOUND.match(part.strip()) for part in line.group(2).split(",") if part.strip()] if line else [None]
        if not line or any(bound is None for bound in bounds):
            print(f"{sys.argv[1]}:{number}: not a requirement this check reads: {raw!r}")
            return 2
        name = line.group(1)
        try:
            installed = importlib.metadata.version(name)
        except importlib.metadata.PackageNotFoundError:
            missing.append(f"{name}: not installed (needs {line.group(2) or 'any version'})")
            continue
        for bound in bounds:
            have, want = padded(numbers(installed), numbers(bound.group(2)))
            if not COMPARE[bound.group(1)](have, want):
                missing.append(f"{name}: version {installed} is installed, needs {line.group(2)}")
                break
    for entry in missing:
        print(entry)
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
