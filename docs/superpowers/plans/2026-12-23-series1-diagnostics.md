# Series/1 Diagnostics Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans. Executed inline, as the user asked to start.

**Goal:** IBM's Basic Diagnostic and System Verify diskettes run, with halts reported by meaning.

**Architecture:** Three simulator fixes, each pinned by an offline SIMH test, then an opt-in Python script that fetches and runs the real diskettes.

**Tech Stack:** C (SIMH), SIMH command files, Python 3 standard library.

**Spec:** docs/superpowers/specs/2026-12-23-series1-diagnostics-design.md

## Global Constraints
- Never commit IBM images. `make series1` must not need the network.
- Every hardware behaviour cites its manual page in a comment.

## Review Focus
- Ordinary diskettes (no X'83C4') still load exactly 256 bytes: Task 1.
- Console Interrupt with the summary mask off is dropped, not remembered: Task 3.
- Start Diagnostic with a bad byte count or odd address reports an exception: Task 2.
- Download fails or is truncated: the script says so and exits non-zero: Task 4.
- A diagnostic that never halts: the script stops at a limit and reports it: Task 4.

### Task 1: Extended IPL
**Files:** `Series1/series1_dk.c` (`dk_boot`), new `Series1/tests/test_tier38_ext_ipl.ini`
- [ ] Failing test: a generated diskette with the marker loads 0x000-0xCFF with 0xFE-0xFF zero; without it, 0x100 stays untouched
- [ ] Implement, pass, commit

### Task 2: Start Diagnostic (7D)
**Files:** `Series1/series1_dk.c` (`dk_io`, new `dk_do_diag(int unit)`), `test_tier39_dk_diag.ini`
- [ ] Failing test: words 1=2, 3=4, word 5 within 5F7C-6934, word 6 low byte 0, word 7 = 6E00; then device end
- [ ] Implement, pass, commit

### Task 3: Console Interrupt
**Files:** `Series1/series1_cpu.c` (`con_intr_req`, `dispatch_con_int`), `series1_sys.c` (`CONINT` command), `test_tier40_con_int.ini`
- [ ] Failing test: LSB stored via 001C, IAR from 001E, AKR 0, from run and wait (wait goes to level 0); ignored with mask off
- [ ] Implement, pass, commit

### Task 4: Diagnostics script
**Files:** `Series1/tests/diag/run_diag.py`, `Series1/README.md`
- [ ] Download with checksum, writable copy, run, decode halt codes, exit status
- [ ] Run every bootable image; record results; commit
