# Series/1: run IBM's diagnostics (step 1 of 5) - design

Approved in conversation. Later steps, each its own project: instruction audit
(starting with SLT/SLTD), missing processor features, refactoring, hardware.

## Intent
Use IBM's own diagnostic diskettes (bitsavers `bits/IBM/Series_1/floppy/Diag.zip`)
as an independent check on the simulator. The existing tests were written from the
same reading of the manuals as the code, so they repeat its mistakes.

## Goals
- Basic Diagnostic (PN 1635001) and System Verify (PN 1635003) IPL and run.
- A repeatable script downloads the images, runs them, and reports each halt code
  with its documented meaning.
- Failures that belong to later steps are reported, not hidden.

## Non-goals / constraints
- No instruction fixes, new peripherals or restructuring here.
- IBM's images and manuals are never committed.
- `make series1` stays offline: the diagnostics run is separate and opt-in.
- The `series1` branch is untouched. EDX must still IPL.

## What the evidence says
| Symptom | Cause | Source |
|---|---|---|
| 1635001 jumps into zeros | Extended IPL missing: if bytes 255-256 of the IPL record are X'83C4', all 26 sectors of cyl 0 head 0 are loaded (3328 bytes) and those two bytes are stored as zero | SY34-0044-1, IPL |
| Halt at 0B22 | Start Diagnostic (command 7D) is rejected | SY34-0044-1 p.4-16; MAP 2070-12 |
| 1635003 waits at 3401 | No alternate console at address 24; operator must press Console Interrupt, which is not implemented | MAP 0016-21; GA34-0851 p.3-15; GA34-0152 p.3-17 |
| 1635003 waits at 340B | Diagnostic writes to its own diskette, which was read-only | observed DCB, ISB 80 |

The nine images that failed to start are exactly those carrying X'83C4'.

## Approaches
1. **Fix the simulator, drive it with a script (chosen).** Tests what a user boots.
2. Deposit track 0 from the script. Quick, but hides the IPL bug.
3. Extract test routines and run them alone. Loses IBM's documented halt codes.
