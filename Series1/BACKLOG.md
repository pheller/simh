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

- **Multifunction attachment (MFA), feature 1310.** Works with EDX R6.1 for 3101 terminals.
  Its programming manual, GA34-0144, is not on bitsavers. The sources used instead are
  listed in `series1_mfa.c`. Not emulated:
  - The 4975 printer. SY34-0609 has its commands and status but not all of its print data.
  - The synchronous (BSC) line on port 0. The manuals we have say too little about it.
  - Running code on the card ("execute attachment storage", X'EC'). It is for the card's
    own microprocessor, whose program we do not have. IBM's E610, E625, E630, E640, E645
    and E657 depend on it, so they fail. E620 needs a wrap plug on the connector.
  - The reply to Start Diagnostic (X'D0') is a level that EDX accepts, not one from a manual.

- **7840 timer card.** Not worth building for EDX: it uses the card only on a 4955. On
  a 4956 it uses the processor's own clock (EDX installation guide, TIMER statement).

- **4974 printer.** Works with EDX R6.1 and passes IBM's 6400 and 6401. Not emulated:
  the dots of characters that a program loads (the usual character is printed), the
  check for adjacent dots, the Wait position of the mode switch, the end of the
  paper, and the margins in status word 7. The manual does not explain status words
  4 to 6 or Start Diagnostic; those answers come from 6401.

- **4969 tape.** Works with EDX R6.1 (`$TAPEUT1` save, restore and exerciser) and passes
  IBM's 5800 and 5820. Not emulated: IPL from tape, tape speeds and tape errors.
  Diagnostic wraps A, E and F and the diagnostic write only report success. That
  satisfies IBM's tests, which use all but A, but the manual does not say what they do.
- **4968 tape.** Mostly the same commands as the 4969, and IBM's 5900 tests it. We have
  only the reference summary for it, GA34-0034.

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
- **APPC between two Series/1s.** Works, as an experiment; see `README.md`. One
  mapped conversation at a time, started by the primary machine, with messages of up
  to 60 bytes. Not tried: conversations started by the secondary machine, confirmation,
  long messages, recovery when the line drops.
  - The programming guide, SC34-0960, is not on bitsavers. The comments in IBM's
    macro source (`R61_23` to `R61_25`) describe the instructions and operands, but
    not the return codes. Seen so far: -1 done, or data received; 2 our turn to send;
    10 partner ended; 11 partner ended abnormally; 74 partner's program not there;
    -10 sending when it is not our turn; -57 from `APLIMINT` when no LU is defined.
- **X.25.** We have the upper half only.
  - Have: the X.25 handler `$.IO0AB8` and its operator screens, in the EDX
    Communications Facility (5719-CF2, on about 15 diskettes of `S1.zip`). Its
    installation guide, SL23-0104-2 on bitsavers, has three worked X.25 examples.
  - Missing: `$XHCS`, the program that runs the line. It is a separate product, X.25/
    HDLC Communications Support, 5719-HD2. None of our 94 diskettes has it, and its
    manual is not on bitsavers (IBM's macros cite GC09-1029 for the product).
  - Without it: write a replacement, taking the interface from `$.IO0AB8`. Large.
  - Today's X.25-over-TCP networks (XOT, RFC 1613) also need a gateway from the SDLC
    card's line to TCP.
- **Token ring.** We have most of the software but nothing that describes the card,
  "Series/1 Token-Ring Attachment", feature 2200.
  - Have: the Outboard Application Access Method (`$OAAM`, `$OAAMI`, `$CDY` on
    `R61_07`), token-ring forms in the Network Definition Utility (`S1_43`), and
    support in `$LINTRC` and `$IOTEST`. The supervisor needs `$COPAM`; not yet
    checked that it is on the diskettes.
  - Missing: any manual for the card, and the Token-Ring Network User's Guide,
    SC34-1010. IBM's message guide names a "Token-Ring Interface Program"; nothing
    by that name was found, and it is not known if it is a separate product.
  - Without them: work out what the card must answer from `$OAAM` and `$LINTRC`, with
    no manual or IBM diagnostic found to check against.
- **Communications Indicator Panel.** A service tool that plugs into the SDLC card.
  The card returns 0 for its switches, as GA34-0245 p.2-21 says it does without a
  panel, so IBM's guided repair procedure F810 stops with "SWITCH VALUE READ, NOT
  CORRECT". A setting for the switch positions may be enough for F810; the positions
  it expects are not known yet. The lights would only be for show, because
  `set sdlc debug=frame` logs the line.
- **4978 display.** No manual found, only a summary. It can load its character
  shapes and keyboard tables.
- **3101 terminal and asynchronous card.** Work with EDX R6.1; the card passes IBM's E800,
  E801 and E802. Not emulated: the 3101's printer, local and program modes, send mark and
  its display of parity errors; on the card, Start Diagnostic 2, which reports success
  without data. Two choices follow EDX and not the 3101's manual, and are noted in
  `series1_3101.c`: only keys mark a field as modified, and what a key sends is lost if the
  program transmits before it reads. How long the card stays busy after a reset is a
  guess that suits both E800 and IBM's console program.
- **3151 and 3161 terminals** would add reverse video and underline. Both can stand in
  for a 3101.
- **4979 details the manual does not settle:** the order in which
  an odd chain address is checked against the other parameter checks; the cursor,
  lock and blank settings still take effect when an operation ends at a field, line
  or screen boundary.

## Realtime Programming System (RPS)

IBM's other operating system for the Series/1. A search in December 2026 found no copy
that can be installed, and none of its main programming manuals. A clone would have to
invent its call numbers, messages and disk format, so it waits for one of these:

- **Diskettes.** Version 7 (5719-PC7) suits this emulator best, then version 6 (5719-PC6)
  from modification level 1. Developing programs also needs 5719-AS7 or AS6. Versions 1
  to 5 (5719-PC1 to PC5) need a 4962 or 4963 disk, which is not emulated.
- **Manuals**, the most useful first:

  | Manual | Version 5 | Version 6 |
  |---|---|---|
  | Macro Reference | SC34-0367 | SC34-0463 |
  | Control Blocks | SC34-0373 | SC34-0472 |
  | Supervisor Services | SC34-0363 | SC34-0469 |
  | Logic Description | LY34-0207 | none listed |
  | Data Management | SC34-0365 | SC34-0468 |
  | Operator commands and utilities | SC34-0364 | SC34-0465, SC34-0565 |
  | Messages and Codes | SC34-0368 | SC34-0464 |
  | Batch guide (job streams) | SC34-0376 | SC34-0476 |
  | Problem Determination | SC34-0372 | SC34-0470 |
  | Generation and installation | SC34-0359, SC34-0360 | SC34-0466, SC34-0467 |
  | Command Language Facility | SC34-0362 | SC34-0462 |

  Macro Reference of versions 1 to 4: SC34-0106, SC34-0169, SC34-0201, SC34-0211.

Not yet searched for them: WorldCat, HathiTrust, Google Books, the US Copyright Office
(IBM registered manuals of versions 1 to 3) and the Computer History Museum's guide to
its IBM documents.

What there is:

- On bitsavers: GC34-0471-1, version 6 Concepts and Facilities (the file is misnamed
  GG34-0371-1); GC34-0102-0, version 1 Introduction and Planning; GC34-0121-0, Program
  Preparation Subsystem Introduction; SC34-0124-0, Macro Assembler.
- On the Stuttgart computer museum's server: SC34-0215-1, the System/370 Channel Attach
  Program for versions 3 to 5, with the parameters and return codes of OPEN, CLOSE, READ,
  WRITE and EXIO.
- In unused space on two bitsavers diskettes: part of a version 5 fix diskette (`S1_32` in
  `S1.zip`), and the symbols of an early supervisor (`R61_10` in `EDX_R6.1.zip`). They show
  the layout of supervisor calls, but not which number is which service.

## Unix

Several Unix systems ran on the Series/1. A search in December 2026 found no copy of any:

- **Interactive Executive (IX)**, IBM, 5719-UN1. Based on System V; 4956 only, with 512 KB
  and floating point.
- **Serix**, CMI Corporation. Based on System III.
- **CPIX**, IBM, 1982. For telephone companies, according to one secondary source.
- **Cleveland State University's port** of Version 7: P. Jalics and T. Heines,
  "Transporting a portable operating system: UNIX to an IBM minicomputer", CACM 26(12),
  December 1983. Its C compiler came from the University of Delaware. Paper not read yet.

Part of IX survives in unused space on one bitsavers diskette, `R61_14` in `EDX_R6.1.zip`,
in EDX records 1041 to 1180 (256 bytes each, record 1 at cylinder 1). It is part of the C
library, copyright 1985, with version tags of July 1984. There is no kernel, compiler or
shell.

- A directory listing of the long-arithmetic routines, and C and assembler source for some
  of them. The source shows the assembler's syntax.
- Object files: a COFF-like layout, magic number 0x0150, with `.text`, `.data` and `.bss`.
- Compiled C (`cvt.c`, `_aldiv.c`), which shows the compiler's calling convention.
- Twelve complete system-call routines. Each is 6 bytes: an SVC, then a branch to
  `cerror`. The SVC numbers, in decimal:

  | Call | SVC | Call | SVC | Call | SVC |
  |---|---|---|---|---|---|
  | `sigsys` | 48 | `msgsnd` | 67 | `shmat` | 71 |
  | `utssys` | 57 | `semctl` | 68 | `shmctl` | 72 |
  | `utrace` | 64 | `semget` | 69 | `shmdt` | 73 |
  | `msgrcv` | 66 | `semop` | 70 | `shmget` | 74 |

Too little survives to recreate IX. A new port of Version 7, whose source is freely
licensed, looks possible. It needs a C compiler back end and an assembler for the Series/1,
the machine-dependent part of the kernel, and drivers for the disk, terminal and clock. A
first step would be to compile one C program and run it without an operating system.
