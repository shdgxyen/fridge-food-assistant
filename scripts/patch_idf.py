#!/usr/bin/env python3
"""Apply the narrow UTF-8 path fix to the project-local pinned ESP-IDF only.

IDF 6.0.1 reads GCC response files with CMake file(STRINGS) in its default
ASCII mode. Chinese paths are split into invalid lines when flags are added
or removed. Selecting UTF-8 preserves the original flags and paths.
"""
import json
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]
SDK = ROOT / ".cache/esp-idf"
lock = json.loads((ROOT / "upstream.lock.json").read_text())["esp_idf"]
commit = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=SDK, text=True).strip()
if commit != lock["commit"]:
    raise SystemExit("Refusing to patch an unrecognized SDK")
relative = "tools/cmake/toolchain_flags.cmake"
original = subprocess.check_output(["git", "show", f"HEAD:{relative}"], cwd=SDK, text=True)
anchor = 'file(STRINGS "${file_path}" existing_lines)'
if original.count(anchor) != 2:
    raise SystemExit("Unexpected SDK toolchain_flags.cmake; UTF-8 patch anchor changed")
patched = original.replace(anchor, 'file(STRINGS "${file_path}" existing_lines ENCODING UTF-8)')
(SDK / relative).write_text(patched, encoding="utf-8")
print("Applied project-local IDF UTF-8 response-file fix")
