#!/usr/bin/env python3

from pathlib import Path

root = Path(__file__).resolve().parent.parent

prelude = (root / "user" / "web" / "prelude.js").read_text(encoding="utf-8")
native = (root / "user" / "web" / "js.c").read_text(encoding="utf-8")
net = (root / "user" / "web" / "net.c").read_text(encoding="utf-8")
paint = (root / "user" / "web" / "paint.c").read_text(encoding="utf-8")

assert "getContext(t)" in prelude
assert "fillRect" in prelude
assert "storage('session')" in prelude
assert "f_canvas" in native
assert "access-control-allow-origin" in net
assert "n->canvas_px" in paint
assert "SameSite" in net or "secure" in net

print("browser feature smoke tests passed")
