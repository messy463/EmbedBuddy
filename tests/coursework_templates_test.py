#!/usr/bin/env python3
"""Compile and run the no-key coursework template checks.

Usage: python tests/coursework_templates_test.py
Does not call a model and does not need an API key.
"""
import subprocess
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
binary = root / "tests" / "test_coursework"
cmd = [
    "g++", "-std=c++17", "-O1", "-Isrc", "-Iinclude",
    str(root / "tests" / "test_coursework.cpp"),
    str(root / "src" / "periph.cpp"),
    str(root / "src" / "diagram.cpp"),
    "-o", str(binary),
]
print(" ".join(cmd), flush=True)
compiled = subprocess.run(cmd, cwd=root)
if compiled.returncode != 0:
    sys.exit(compiled.returncode)
ran = subprocess.run([str(binary)], cwd=root)
sys.exit(ran.returncode)
