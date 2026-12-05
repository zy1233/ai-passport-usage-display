#!/usr/bin/env python3
"""Generate and check the CJK font subsets used by the AI usage display UI.

The device UI (main/usage_ui.c, main/usage_proto.c) shows a fixed set of Chinese
strings. LVGL's built-in Source Han Sans SC subsets do not cover all of them, so
this script builds application subsets from the Source Han Sans SC font that ships
with LVGL (SIL OFL 1.1) using the pinned converter lv_font_conv 1.5.3.

    python3 tools/gen_usage_fonts.py            # regenerate assets/fonts/usage_cjk_*.c
    python3 tools/gen_usage_fonts.py --check    # verify inventory and glyph coverage

The inventory is every non-ASCII character inside C string literals of the
source files (comments are ignored) plus printable ASCII. Regenerate after adding
or changing any Chinese string; --check (run by the host tests) fails otherwise.
"""

from __future__ import annotations

import argparse
import hashlib
import re
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
SOURCES = ("main/usage_ui.c", "main/usage_proto.c")
FONT_DIR = "assets/fonts"
INVENTORY = f"{FONT_DIR}/usage_cjk_symbols.txt"
SIZES = (14, 20)
ASCII_RANGE = "0x20-0x7E"
CONVERTER_VERSION = "1.5.3"
# Relative to the repository root so the generated header records no local paths.
DEFAULT_FONT = "managed_components/lvgl__lvgl/scripts/built_in_font/SourceHanSansSC-Normal.otf"
FONT_SHA256 = "1ee89e1669362dee13851129c0a8a791a87521eb4148e5efbf5d26596738e25b"


def font_name(size: int) -> str:
    return f"usage_cjk_{size}"


def font_path(size: int) -> str:
    return f"{FONT_DIR}/{font_name(size)}.c"


def string_literals(source: str) -> list[str]:
    """Return the raw contents of C string literals, skipping comments and char literals."""
    out: list[str] = []
    i, n = 0, len(source)
    while i < n:
        c = source[i]
        if source.startswith("//", i):
            j = source.find("\n", i)
            i = n if j < 0 else j
        elif source.startswith("/*", i):
            j = source.find("*/", i + 2)
            i = n if j < 0 else j + 2
        elif c in "\"'":
            j = i + 1
            while j < n and source[j] != c:
                j += 2 if source[j] == "\\" else 1
            if c == '"':
                out.append(source[i + 1:j])
            i = j + 1
        else:
            i += 1
    return out


def required_chars(repo: Path = REPO, sources=SOURCES) -> list[str]:
    """Sorted non-ASCII characters used in string literals of the UI sources."""
    chars: set[str] = set()
    for rel in sources:
        for literal in string_literals((repo / rel).read_text(encoding="utf-8")):
            chars.update(ch for ch in literal if ord(ch) > 0x7E)
    return sorted(chars)


def covered_codepoints(generated_c: str) -> set[int]:
    """Code points with a glyph bitmap in an lv_font_conv output file."""
    return {int(m, 16) for m in re.findall(r"/\* U\+([0-9A-Fa-f]{4,6}) ", generated_c)}


def missing_codepoints(generated_c: str, codepoints) -> list[int]:
    have = covered_codepoints(generated_c)
    return [cp for cp in codepoints if cp not in have]


def check(repo: Path = REPO) -> list[str]:
    """Return a list of problems; empty means the committed fonts cover the UI."""
    problems: list[str] = []
    chars = required_chars(repo)
    inventory = repo / INVENTORY
    expected = "".join(chars) + "\n"
    if not inventory.is_file() or inventory.read_text(encoding="utf-8") != expected:
        problems.append(f"{INVENTORY} is stale; run python3 tools/gen_usage_fonts.py")
    wanted = list(range(0x20, 0x7F)) + [ord(ch) for ch in chars]
    for size in SIZES:
        path = repo / font_path(size)
        if not path.is_file():
            problems.append(f"{font_path(size)} is missing")
            continue
        text = path.read_text(encoding="utf-8")
        missing = missing_codepoints(text, wanted)
        if missing:
            problems.append(f"{font_path(size)} lacks "
                            + " ".join(f"U+{cp:04X}" for cp in missing))
        if f"lv_font_montserrat_{size}" not in text:
            problems.append(f"{font_path(size)} does not fall back to Montserrat {size}")
    return problems


def generate(converter: str, font: str) -> None:
    font_file = REPO / font
    if not font_file.is_file():
        sys.exit(f"font not found: {font} (run an ESP-IDF build once to fetch LVGL)")
    digest = hashlib.sha256(font_file.read_bytes()).hexdigest()
    if digest != FONT_SHA256:
        sys.exit(f"unexpected font sha256 {digest}; expected {FONT_SHA256}")
    version = subprocess.run([converter, "--version"], capture_output=True, text=True,
                             check=True).stdout.strip()
    if version != CONVERTER_VERSION:
        sys.exit(f"lv_font_conv {CONVERTER_VERSION} required, found {version}")

    chars = required_chars()
    (REPO / FONT_DIR).mkdir(parents=True, exist_ok=True)
    (REPO / INVENTORY).write_text("".join(chars) + "\n", encoding="utf-8")
    for size in SIZES:
        cmd = [converter, "--font", font, "--range", ASCII_RANGE, "--symbols", "".join(chars),
               "--size", str(size), "--bpp", "4", "--format", "lvgl", "--no-compress",
               "--lv-font-name", font_name(size), "--lv-include", "lvgl.h",
               "--lv-fallback", f"lv_font_montserrat_{size}", "--output", font_path(size)]
        subprocess.run(cmd, cwd=REPO, check=True)
        print(f"wrote {font_path(size)}")
    problems = check()
    if problems:
        sys.exit("\n".join(problems))
    print(f"{len(chars)} non-ASCII characters + printable ASCII at sizes {SIZES}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true", help="verify only, write nothing")
    parser.add_argument("--converter", default="lv_font_conv",
                        help=f"lv_font_conv {CONVERTER_VERSION} executable")
    parser.add_argument("--font", default=DEFAULT_FONT,
                        help="source font, relative to the repository root")
    args = parser.parse_args()
    if args.check:
        problems = check()
        if problems:
            sys.exit("\n".join(problems))
        print("usage fonts: coverage OK")
    else:
        generate(args.converter, args.font)


if __name__ == "__main__":
    main()
