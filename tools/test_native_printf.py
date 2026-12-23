#!/usr/bin/env python3

from pathlib import Path

root = Path(__file__).resolve().parent.parent
cc = (root / "kernel" / "src" / "dev" / "cc.c").read_text(encoding="utf-8")

assert 'kstrcmp(name, "printf") == 0 && printf_literal' in cc
assert 'Preserve variadic arguments' in cc
assert "spec == 'd'" in cc
assert "spec == 's'" in cc
assert 'kstrcmp(name, "printf") == 0' in cc

print("native C printf source tests passed")
