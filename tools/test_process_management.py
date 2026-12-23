#!/usr/bin/env python3

from pathlib import Path

root = Path(__file__).resolve().parent.parent
sched_h = (root / "kernel" / "src" / "sched" / "sched.h").read_text(encoding="utf-8")
sched_c = (root / "kernel" / "src" / "sched" / "sched.c").read_text(encoding="utf-8")
shell_c = (root / "kernel" / "src" / "shell" / "shell.c").read_text(encoding="utf-8")
gui_c = (root / "kernel" / "src" / "gui" / "gui.c").read_text(encoding="utf-8")

for state in (
    "TASK_CREATED",
    "TASK_READY",
    "TASK_RUNNING",
    "TASK_BLOCKED",
    "TASK_TERMINATING",
    "TASK_TERMINATED",
):
    assert state in sched_h

assert "sched_request_exit" in sched_h
assert "sched_force_kill" in sched_h
assert "protected" in sched_h
assert "TASK_TERMINATED" in sched_c
assert "cleanup_dead_slot" in sched_c
assert "vmm_free_user_pml4" in sched_c
assert "pstest" in shell_c
assert "100" in shell_c
assert "C_TFORCE" in gui_c
assert "INST" in gui_c

print("process management source tests passed")
