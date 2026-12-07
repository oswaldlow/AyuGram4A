#!/usr/bin/env python3
"""Every drawing call must be skippable during the second eye pass.

The top screen is drawn once per eye. While the right eye is being drawn the
bottom screen's target is not bound, so any draw that is not guarded by
stereo::suppressed() paints bottom-screen content onto the top screen in one
eye only. That reads as a double image, and it has already happened twice
(text runs, then emoji/avatar images), so the rule is checked here instead of
being remembered."""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DRAW = re.compile(r"\bC2D_Draw\w*\s*\(|\bGui::Draw(String|Sprite|_Rect)\s*\(")
GUARD = "stereo::suppressed()"


def functions(text):
    """Yield (start_line, end_line, body) for every top-level function body."""
    depth = 0
    start = None
    start_line = 0
    for index, char in enumerate(text):
        if char == "{":
            if depth == 0:
                start = index
                start_line = text.count("\n", 0, index) + 1
            depth += 1
        elif char == "}":
            depth -= 1
            if depth == 0 and start is not None:
                yield start_line, text.count("\n", 0, index) + 1, text[start:index]
                start = None


def main():
    failures = []
    checked = 0
    for path in sorted((ROOT / "source").rglob("*.cpp")):
        text = path.read_text(errors="replace")
        if not DRAW.search(text):
            continue
        bodies = list(functions(text))
        for number, line in enumerate(text.splitlines(), start=1):
            code = line.split("//", 1)[0]
            if not DRAW.search(code):
                continue
            checked += 1
            enclosing = [body for first, last, body in bodies if first <= number <= last]
            if not any(GUARD in body for body in enclosing):
                failures.append(f"{path.relative_to(ROOT)}:{number}: {code.strip()[:70]}")
    if failures:
        print("Unguarded draw calls (add a stereo::suppressed() check):")
        for failure in failures:
            print("  " + failure)
        return 1
    print(f"stereo guards: {checked} draw calls all skip the suppressed eye pass")
    return 0


if __name__ == "__main__":
    sys.exit(main())
