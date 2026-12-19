#!/usr/bin/env python3
"""
Automated QEMU boot test runner for MariniOS (BIOS & 64-bit UEFI).

Usage:
  python tools/qemu_boot_test.py --mode both
  python tools/qemu_boot_test.py --mode bios --timeout 30
  python tools/qemu_boot_test.py --mode uefi --timeout 40
"""

import argparse
import os
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD_DIR = ROOT / "build"
ISO_PATH = BUILD_DIR / "ai-os.iso"
USB_IMG_PATH = BUILD_DIR / "ai-os-usb.img"
SATA_DISK_PATH = BUILD_DIR / "ai-os-disk.img"

DEFAULT_QEMU = r"C:\msys64\ucrt64\bin\qemu-system-x86_64.exe"
DEFAULT_OVMF = r"C:\msys64\ucrt64\share\qemu\edk2-x86_64-code.fd"

REQUIRED_MARKERS = [
    "[CPU ]",
    "[MEM ]",
    "[SMP ]",
    "[HW  ]",
    "[SYS ]",
    "[TEST] PIT 100Hz IRQ0 verified",
    "[GUI ] Backbuffer enabled",
]

FATAL_MARKERS = [
    "[KERNEL PANIC]",
    "[KERNEL HALTED]",
    "[EXCEPTION] Vector",
    "[HEAP] Corrupt",
    "[HEAP] Double free",
]


def find_qemu(explicit: str) -> str:
    if explicit:
        return explicit
    if os.path.exists(DEFAULT_QEMU):
        return DEFAULT_QEMU
    return "qemu-system-x86_64"


def run_boot_test(mode: str, qemu_bin: str, ovmf_path: str, timeout_s: int, save_log: str = "") -> bool:
    cmd = [
        qemu_bin,
        "-M", "q35",
        "-m", "512M",
        "-smp", "2",
        "-display", "none",
        "-serial", "stdio",
        "-no-reboot",
        "-device", "qemu-xhci,id=xhci",
        "-device", "usb-kbd,bus=xhci.0",
        "-device", "usb-tablet,bus=xhci.0",
        "-netdev", "user,id=net0",
        "-device", "e1000,netdev=net0",
        "-audiodev", "none,id=snd0",
        "-device", "AC97,audiodev=snd0",
    ]

    if SATA_DISK_PATH.exists():
        cmd += ["-drive", f"id=sata0,file={SATA_DISK_PATH},if=none,format=raw,snapshot=on"]
        cmd += ["-device", "ide-hd,drive=sata0,bus=ide.0"]

    if mode == "uefi":
        if not os.path.exists(ovmf_path):
            print(f"[BOOT-TEST] FAIL ({mode}): OVMF firmware not found at {ovmf_path}")
            return False
        img = USB_IMG_PATH if USB_IMG_PATH.exists() else ISO_PATH
        if not img.exists():
            print(f"[BOOT-TEST] FAIL ({mode}): boot image not found: {img}")
            return False
        cmd += ["-drive", f"if=pflash,format=raw,readonly=on,file={ovmf_path}"]
        cmd += ["-device", "usb-ehci,id=ehci"]
        cmd += ["-drive", f"file={img},if=none,id=usbstick,format=raw,snapshot=on"]
        cmd += ["-device", "usb-storage,bus=ehci.0,drive=usbstick,removable=on"]
    else:
        if not ISO_PATH.exists():
            print(f"[BOOT-TEST] FAIL ({mode}): ISO not found: {ISO_PATH}")
            return False
        cmd += ["-cdrom", str(ISO_PATH), "-boot", "d"]

    print(f"[BOOT-TEST] Starting {mode.upper()} boot (timeout={timeout_s}s)...")
    t0 = time.monotonic()
    lines = []
    fatal_hit = None
    seen = set()

    proc = subprocess.Popen(
        cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        stdin=subprocess.DEVNULL,
        text=True,
        errors="replace",
    )

    def reader():
        nonlocal fatal_hit
        assert proc.stdout is not None
        for line in proc.stdout:
            s = line.rstrip("\r\n")
            lines.append(s)
            for fm in FATAL_MARKERS:
                if fm in s and fatal_hit is None:
                    fatal_hit = s
            for rm in REQUIRED_MARKERS:
                if rm in s:
                    seen.add(rm)

    th = threading.Thread(target=reader, daemon=True)
    th.start()

    ok = False
    while (time.monotonic() - t0) < timeout_s:
        if fatal_hit is not None:
            break
        if len(seen) == len(REQUIRED_MARKERS):
            # Allow a brief settle period to catch immediate post-GUI exceptions
            time.sleep(2.0)
            ok = (fatal_hit is None)
            break
        if proc.poll() is not None:
            break
        time.sleep(0.25)

    try:
        proc.terminate()
        proc.wait(timeout=3)
    except Exception:
        try:
            proc.kill()
        except Exception:
            pass
    th.join(timeout=2)

    elapsed = time.monotonic() - t0
    if save_log:
        Path(save_log).write_text("\n".join(lines) + "\n", encoding="utf-8")

    missing = [m for m in REQUIRED_MARKERS if m not in seen]
    if fatal_hit:
        print(f"[BOOT-TEST] FAIL ({mode.upper()}) in {elapsed:.1f}s - Fatal error: {fatal_hit}")
        for l in lines[-15:]:
            print(f"  | {l}")
        return False
    if not ok or missing:
        print(f"[BOOT-TEST] FAIL ({mode.upper()}) in {elapsed:.1f}s - Missing markers: {missing}")
        for l in lines[-20:]:
            print(f"  | {l}")
        return False

    print(f"[BOOT-TEST] PASS ({mode.upper()}) in {elapsed:.1f}s - All {len(REQUIRED_MARKERS)} boot markers verified")
    for l in lines:
        if any(tag in l for tag in ("[MEM ]", "[SMP ]", "[HW  ]", "[FS  ]", "[DISK]", "[NET ]", "[PROC]", "[GUI ]")):
            print(f"  | {l}")
    return True


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--mode", choices=["bios", "uefi", "both"], default="both")
    ap.add_argument("--timeout", type=int, default=35)
    ap.add_argument("--qemu", default="")
    ap.add_argument("--ovmf", default=DEFAULT_OVMF)
    ap.add_argument("--log-dir", default="")
    args = ap.parse_args()

    qemu_bin = find_qemu(args.qemu)
    modes = ["bios", "uefi"] if args.mode == "both" else [args.mode]
    all_ok = True

    for m in modes:
        log_path = ""
        if args.log_dir:
            Path(args.log_dir).mkdir(parents=True, exist_ok=True)
            log_path = str(Path(args.log_dir) / f"boot-{m}.log")
        if not run_boot_test(m, qemu_bin, args.ovmf, args.timeout, log_path):
            all_ok = False

    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
