#!/usr/bin/env python3

from pathlib import Path


def parse_serial_hex(text):
    revoked = set()
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        compact = line.replace(":", "").replace(" ", "").replace("\t", "")
        if len(compact) == 0 or len(compact) % 2 != 0:
            raise AssertionError("revocation serial must contain an even number of hex digits")
        int(compact, 16)
        revoked.add(compact.upper().lstrip("0") or "0")
    return revoked


text = "01:AB:CD:EF\n# comment\n00:10\n"
revoked = parse_serial_hex(text)
assert "1ABCDEF" in revoked
assert "10" in revoked
assert "ABCD" not in revoked

try:
    parse_serial_hex("xyz")
except AssertionError:
    pass
else:
    raise AssertionError("invalid hex serial was accepted")

print("revocation list format tests passed")
