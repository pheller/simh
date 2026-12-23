# Series/1 Backlog

Known gaps and undecided points. Nothing here blocks EDX R6.1 or the tests.

## Processor

- **Register 7 after a floating-point exception.** For a register-to-register
  instruction the simulator puts the address of the *failing* instruction in
  register 7, as the manual says (GA34-0152 p.7-7). IBM's diagnostic 3D00
  expects the address of the *next* instruction, and stops at step 0002.
  **The diagnostic is likely right, and we may switch to its behavior later.**
  It is IBM's general floating-point test, and with only this changed it passes.
  - To switch: at the end of `exec_fp()` in `series1_cpu.c`, pass
    `reg_form ? pc : ea` instead of `ea` with `PSW_FP_EXCEPTION`. Leave the "not
    installed" trap alone. Update the "FA overflow" SAR in
    `tests/test_tier49_fp.ini` (0100 becomes 0102), add 3D00 to
    `tests/diag/run_diag.py`, and update `README.md`.
  - What would settle it: a real 4956, or software that uses register 7 there.
- Power and thermal warning interrupts are not emulated.
- Most Diagnose functions do nothing (channel, self-modifying code detector,
  local storage other than the general registers).
- What FMVC and FMVCD store when the number does not fit is not in the manual;
  the simulator stores the low-order bits.

## Diagnostics

- System Verify, image 34, stops at `646E` on an empty entry in its test list.
  Its configuration table is nearly blank, which may be the cause.
- The stop codes of images 48 to 51 are not explained in the manuals we have.

## Hardware

In the order planned: SNA over the SDLC card, then the 4974 printer, then timers
and tape. The multi-function adapter waits for its programming manual.

- **SNA.** EDX SNA (5719-XX9) on a generated EDX R6.1 system brings up its link, PU
  and LU 1 with the test host in `tests/sna`, and an EDX program there exchanges
  messages with it. Only short messages on one half-duplex session have been tried:
  no message longer than one RU, no resynchronization, no transaction started by the
  host.
  - Software: bitsavers' `S1.zip` has EDX SNA (5719-SX1, and 5719-XX9, which
    SC34-0773 describes installing on EDX 6), SNA remote job entry (5719-RJ1) and
    the Network Definition Utility (5719-XT5). APPC and shared SDLC support are
    on the EDX R6.1 diskettes. Primary SNA is product 5719-XT4; parts of it are on
    the 5719-XT5 update diskette, but it is not known whether they are enough.
  - EDX SNA is a secondary station (PU type 2), so it always needs a host.
- **APPC between two Series/1s.** Next. It does not need EDX SNA or Primary SNA:
  an APPC station can be primary or secondary (`STAN=PRI` or `SEC` in the Network
  Definition Utility). What it takes, all readable on the diskettes:
  - Shared SDLC and Common Services: `R61_07`. APPC: `R61_08`, update `R61_14`.
    Network Definition Utility, 5719-XT5: `S1_42` or `S1_43`; it runs on a 4979.
  - A new supervisor with `EXIODEV ... MAXDCB=16`, `$SNASTUB` and `SWAITM`.
  - Shared SDLC supports the card we emulate, feature 2090.
  - The programming guide, SC34-0960, is not on bitsavers. The comments in IBM's
    macro source (`R61_23` to `R61_25`) describe the instructions and operands. No
    list of APPC return codes has been found.
- **Communications Indicator Panel.** A service tool that plugs into the SDLC card.
  The card returns 0 for its switches, as GA34-0245 p.2-21 says it does without a
  panel, so IBM's guided repair procedure F810 stops with "SWITCH VALUE READ, NOT
  CORRECT". A setting for the switch positions may be enough for F810; the positions
  it expects are not known yet. The lights would only be for show, because
  `set sdlc debug=frame` logs the line.
- **4978 display.** No manual found, only a summary. It can load its character
  shapes and keyboard tables.
- **Serial terminals** (3101, 3151, 3161) would add blink, reverse video and
  underline. They need an asynchronous adapter as well.
- **4979 details the manual does not settle:** the order in which
  an odd chain address is checked against the other parameter checks; the cursor,
  lock and blank settings still take effect when an operation ends at a field, line
  or screen boundary.
