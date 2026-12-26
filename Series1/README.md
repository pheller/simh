# IBM Series/1 Simulator

This is a simulator for the IBM Series/1 minicomputer, built on the
[open-simh](https://github.com/open-simh/simh) simulation framework.
It emulates the 4956 Processor, Model K00, along with several
peripheral devices sufficient to boot and run the EDX operating system.

## Caveat Emptor
This entire emulator was developed primarily by an LLM.  No matter how good the guidance and prompts, there are bound to be instructions that were improperly implemented, or not implemented at all.  Ancillary hardware, too, may be improperly implemented.  Please open bugs and I'll research them.

## Emulated Hardware

| Device | Description | I/O Address |
|--------|-------------|-------------|
| CPU    | 4956 Processor, Model K00 (up to 2 MB memory) | — |
| TTY    | Teletypewriter Adapter (Feature 7850) | 0x00 |
| LPT    | 4974 Printer (off by default) | 0x01 |
| DS     | 4979 Display Station (off by default) | 0x04 |
| ACCA   | Asynchronous single-line card, feature 1610, with a 3101 display terminal (off by default) | 0x08 |
| MFA    | Multifunction attachment, feature 1310, with up to four 3101 display terminals (off by default) | 0x58 - 0x5B |
| SDLC   | SDLC communications attachment, feature 2090 (off by default) | 0x0A |
| MT     | 4969 Magnetic Tape Subsystem, up to four drives (off by default) | 0x4C - 0x4F |
| DK     | 4964 Disk Storage Unit | 0x02, 0x03 |
| HD     | 4967 Disk Unit Subsystem and Attachment Feature, Model 3CA (358.9 MB) | 0x48, 0x49 |

The graphical Operator / Programmer Console panel is also available, providing
interactive access to the front panel controls (Load, Start, Stop,
hex keypad, register display, IPL source selection, etc.).

## Quick Start

### Building

From the top-level open-simh directory:

```
make series1
```

The resulting binary is placed in `BIN/series1`.

`Series1/packaging/build.sh linux|macos|windows` makes a package for download instead, with
SDL2 linked into the program. The "Series/1" workflow on GitHub runs it for Linux, macOS
and Windows and attaches the packages to the workflow run.

### Minimal Configuration

Create a configuration file (e.g., `myconfig.ini`):

```
; Minimum configuration for EDX installation
set cpu 2048K
set console -u telnet=1988
set tty baud=4800

; Attach boot floppy
att dk0 /path/to/boot_floppy.IMD

; Attach hard disk (auto-creates empty image if file does not exist)
att hd0 /path/to/harddisk.img

; Configure IPL sources
set cpu iplprimary=dk0
set cpu iplalternate=dk0
set cpu iplsource=primary
```

Run it:

```
BIN/series1 myconfig.ini
```

### Connecting a Terminal

The Teletypewriter Adapter serves as the system console. When
configured with `set console telnet=<port>`, connect via:

```
telnet 127.0.0.1 1988
```

The simulator will wait for a telnet connection before executing any
`boot`, `ipl`, or `go` command -- you'll see "Waiting for console
Telnet connection" repeated every 10 seconds until a client connects.
To allow the system to start without waiting, enable buffered mode
as a separate command:

```
set console -u telnet=1988
set console telnet=buffered
```

Console output is then buffered and delivered when a telnet client
eventually connects.

The `-u` flag enables `SO_REUSEADDR`, which prevents "address already
in use" errors when restarting the simulator quickly.

### Booting (IPL)

From the `sim>` prompt:

```
sim> ipl
```

This boots from whichever device is selected as the current IPL source.
You can also specify explicitly:

```
sim> ipl primary
sim> ipl alternate
```

Or boot a specific device directly:

```
sim> boot dk0
sim> boot hd0
```

The simulator does not IPL without user action, unless the IPL mode has been set to auto:

```
sim> set cpu mode=auto
```

If `cpu mode=auto` appears in a configuration file used to start the simulator, then the system will IPL automatically per the configured IPL source, and these settings will be reflected on the Operator / Programmer Console.

Alternatively and as is described in OS installation documents, one can IPL from the Operator / Programmer Console by selecting the desired IPL source, and clicking "Load".

## 4979 Display Station

EDX's full-screen programs, such as `$FSEDIT`, need a display. The TTY prints one
line after another and cannot run them.

```
set ds enabled
attach ds 2323
boot dk0
```

Then connect with `telnet localhost 2323`, in a window of at least 80 by 24. EDX
R6.1 looks for a display at address 04 when it starts. If it finds one, it uses
that instead of the TTY, so the display is off by default.

Typing changes only the screen. Nothing reaches the program until you press Enter,
Attn or a PF key, and the keyboard then stays locked until the program unlocks it.
Fields you can type in are brighter than protected text.

| 4979 key | Terminal key |
|---|---|
| Enter | Enter |
| Attn (EDX's `>` prompt) | Esc |
| PF1 to PF6 | F1 to F6 |
| Tab, back tab | Tab, Shift-Tab |
| New line | Ctrl-N |
| Cursor | arrow keys; Backspace moves left |
| Insert, delete, reset | Insert, Delete, Ctrl-R |
| Erase to end of line, field, screen | Ctrl-E, Ctrl-F, Ctrl-X |
| Dup character, line | Ctrl-D, Ctrl-U |

The PF keys' codes do not follow their numbers (GA34-0026-2 p.3-11), and EDX counts
them by code. When EDX says PF1, 2, 3, 4, 5 or 6, press F1, F4, F2, F5, F3
or F6.

Without a network, `show ds screen` prints the screen, `set ds type="text"` types,
and `set ds key=enter` presses a key.

To use `$FSEDIT` (R6.1 diskette 18), first make a work data set with `$DISKUT1`
(`AL EDITWORK 200 D`), then load `$L $FSEDIT,XX7004` and give it
`EDITWORK,EDX002`.

Not emulated: international keyboards, and a display that is switched off.

## 3101 Display Terminal

A second full-screen terminal, on the asynchronous single-line card (feature 1610,
ACCA). It works alongside the 4979 or without it.

```
set acca enabled
attach acca 2324
boot dk0
```

Then connect with `telnet localhost 2324`, in a window of at least 80 by 24. The EDX
R6.1 starter system looks for a 3101 at address 08 when it starts, so nothing needs
to be generated. Press Esc for EDX's `>` prompt.

| 3101 key | Terminal key |
|---|---|
| Send | Enter |
| PF1 to PF8 | F1 to F8; Esc is also PF8 (EDX's attention) |
| Send the whole page | F12 |
| Tab, back tab | Tab, Shift-Tab |
| New line | Ctrl-N |
| Cursor | arrow keys, Home; Backspace moves left |
| Insert, delete character | Insert, Delete |
| Insert, delete line | F9, F10 |
| Erase to end of field, of screen | Ctrl-F, Ctrl-X |
| Erase input, clear | Ctrl-K, Ctrl-W |
| Reset, break | Ctrl-R, Ctrl-B |
| Repaint the window | Ctrl-L |

A mistake, such as typing in a protected field, locks the keyboard until Reset. Unlike
on the 4979, the PF keys have the numbers that EDX gives them.

The switches of the terminal are settings:

- `set acca block` (default) or `character`, `mono` (default) or `dual` for small letters
- `set acca noautolf` (default) or `autolf`
- `set acca parity=space` (default), `mark`, `odd` or `even`

EDX wants the defaults. IBM's diagnostics want `character` and `autolf`.

`set acca tty` removes the 3101, and the telnet session is then a plain terminal. A
system must be told so when it is generated; the starter system expects a 3101.

Without a network, `show acca screen` prints the screen, `set acca type="text"` types,
and `set acca key=send` presses a key.

Not emulated: the terminal's own printer, its local and program modes, and the send mark.

### More 3101s: the multifunction attachment

The multifunction attachment (feature 1310, MFA) takes up to four 3101s, one on each
port. `MFA0` is at address 58, `MFA1` at 59, and so on.

```
set mfa enabled
attach mfa1 2325
boot dk0
```

The EDX R6.1 starter system looks for this card before the single-line card, loads it and
puts a 3101 on address 59, which is `MFA1`. It has a printer on address 58, and nothing
that is emulated on 5A and 5B. To put a 3101 on each of them, generate a system that says so.

The keys and settings are those of the ACCA above, for each unit: `set mfa1 dual`, for
example. The card does nothing until a program has loaded it, as EDX does. After that,
`show mfa ports` shows what each port has on it.

Not emulated: 4975 printers and the synchronous (BSC) line.

## 4974 Printer

The printer writes to a text file:

```
set lpt enabled
attach lpt print.txt
```

`attach` adds to the end of the file; `attach -n` starts a new one. A form feed
starts each new form, a carriage return alone means overprinting, and characters
outside ASCII are UTF-8.

EDX R6.1 uses a printer at address 01 as its system printer, `$SYSPRTR`:

- PF6 on the display (F6) prints a copy of the screen.
- In `$DISKUT1`, `LISTP` sends listings to the printer, and `LA` then lists every
  data set.
- The assembler and other utilities print there unless told otherwise.

Attach the file before you print. Without one the printer is not ready, and some
EDX programs then lose their output without a message.

If you generate your own EDX system, define the printer in it with
`$SYSPRTR TERMINAL DEVICE=4974,ADDRESS=01`.

`set lpt tof` makes the current line the first of the form, like the TOP position of
the mode switch.

The standard characters are capitals, digits and punctuation. A program can load
others, including lower case, as dot patterns. The simulator checks which characters
those patterns define, but prints the usual character for each code and not the
pattern itself. Printing 8 lines per inch is accepted and makes no difference in a
file.

## 4969 Magnetic Tape

```
set mt enabled
attach -n mt0 backup.tap        (a new tape; leave out -n for one that exists)
```

There are two drives, `mt0` and `mt1`; `set mt2 enabled` and `set mt3 enabled` add
the others. Tapes are SIMH tape files, which other simulators and tape tools can
read. `attach -r` is a tape without its write ring.

- **End of tape.** A tape has no end unless you set one before you attach it:
  `set mt0 capacity=40` is about 40 MB. Programs that write until the end of the
  tape need one.
- **Offline.** A program can rewind a tape and take the drive offline. `set mt0
  online` is the On Line switch.
- **Density.** Programs choose 800 or 1600 bits per inch. It is not recorded in the
  file, so a tape written at one can be read at the other.
- Loading (IPL) from tape, real tape speeds and tape errors are not emulated.

### EDX with tape

The ready-made EDX systems have no tape support. Generate one with these
statements in `$EDXDEFS`:

```
TAPE DEVICE=4969,ADDRESS=4C,ID=TAPE0,TASK=YES
TAPE DEVICE=4969,ADDRESS=4D,ID=TAPE1,END=YES
```

and with `D4969A` included in `LINKCNTL`. A statement must end by column 71. Then
`$TAPEUT1` works with tapes: `IT` initializes one, `ST` saves a disk or volume and
`RT` restores it. Run it in a partition with enough free storage. EDX will not
overwrite a tape before its expiration date, so set the date with `$T` first.

## SDLC Communications

The SDLC card (GA34-0245-0) is the hardware under IBM's SNA software. It moves
frames between storage and a line; the program does the protocol. The line is a TCP
connection between two simulators, and the card can be either end of it.

```
set sdlc enabled
attach sdlc 2400                 (one machine waits)
attach sdlc otherhost:2400       (the other connects)
```

There is no password or encryption on the connection, so use it on a network you
trust. After a line drops, the machine that waits accepts a new connection within a
second or so; the machine that connects tries again by itself.
If the waiting machine is detached or restarted, the operating system may refuse the
port for about a minute ("Address already in use"). Wait and attach again.

`set sdlc station=C1` sets the station address jumpers. `set sdlc wrap` fits IBM's
wrap connector in place of a line, for diagnostics. `set sdlc frame=C193` acts as if
a frame had arrived, and `show sdlc frame` prints the last one sent. `set sdlc
debug=frame` logs all frames.

On the connection each frame is two bytes of length, high byte first, then the
address, control and information fields. There is no frame check sequence.

Where the simulator had to choose, or differs from the card:

- Up to 16 frames wait for the program to receive them. They are dropped when it
  transmits, because the card cannot receive while it sends.
- Timers run in real time with a line attached, and count instructions without one.
- The NRZI and hold-line-active bits are accepted and do nothing.
- The checksums from the Start Diagnostic commands are made up.

Not emulated: dial-up lines, more than two stations on a line, the indicator panel,
and real serial hardware.

## Hard Disk Images

The 4967 Model 3CA has the following geometry:

- 1024 cylinders, 14 heads, 49 sectors/track, 512 bytes/sector
- 2 records/sector (256 bytes each), 98 records/track
- Full capacity: 358.9 MB

When you attach a file that does not exist, the simulator automatically
creates an empty image file. The disk returns zeros for any unwritten
area, so a newly created image behaves as a blank, unformatted disk --
exactly what the operating system installer expects.

```
sim> att hd0 my_disk.img
HD0: creating new file
```

No manual `dd` or pre-allocation step is required.

## Diskette Images

The 4964 Disk Storage Unit supports IMD (ImageDisk) format images.
Geometry is 77 cylinders, 2 heads, with 128-, 256-, or 512-byte
sectors depending on the format written to the media.

```
sim> att dk0 floppy.IMD
```

## Operator / Programmer Console

![Series/1 Programmer Console](doc/console.png)

Enable the graphical front panel with:

```
set cpu panel
```

Every 4956 has the basic console: power, IPL source, Load and Mode, the upper third of the
picture. The programmer console below it was an optional feature. It is installed unless
you remove it:

```
set cpu console=basic
set cpu console=programmer
```

An open window changes to the other console. Without the programmer console the Stop and
SECON instructions do nothing, so the Diagnostic position of the Mode switch has no effect,
as on the real machine.

The window opens at four fifths of the display's height, up to the full 1026 by 1540
pixels of the picture (1026 by 528 for the basic console). To choose the height yourself:

```
set cpu panel=500
```

A height that the display has no room for is reduced. The window can also be resized with
the mouse, and keeps the shape of the console: on Windows and macOS while an edge is
dragged, on Linux as soon as the mouse button is released. On a scaled display
(macOS Retina, or Windows with SDL 2.24 or later) the height is in points and the
picture uses all the display's pixels.

The panel needs the SDL2 development files when the simulator is built.

The panel provides interactive controls:

- **Load** -- IPL from the selected source (Primary/Alternate toggle)
- **Start** -- Resume execution
- **Stop** -- Halt the processor
- **Instruct Step** -- Single-step one instruction
- **Hex keypad** (0-F) -- Enter values into the hex display buffer
- **Register keys** (IAR, LSR, PSW, etc.) -- Select a register for display/modify
- **Store** -- Write the hex display buffer to the selected register or memory
- **Check Restart / Stop on Error / Stop on Address** -- Diagnostic controls
- **Mode switch** -- Auto / Normal / Diagnostic

### Console Modes

| Mode | Behavior |
|------|----------|
| **Auto** | Automatically IPL on startup from the configured source |
| **Normal** | Standard operation; STOP instructions are treated as NOPs |
| **Diagnostic** | STOP instructions halt execution; used for testing |

Set the mode in your configuration:

```
set cpu mode=auto
set cpu mode=normal
set cpu mode=diagnostic
```

## Installing EDX R6.1 from Floppy

This section covers beginning installation of EDX Release 6.1 from
a set of diskette images onto a 4967 fixed disk. Refer to the EDX
installation and system generation documentation (Chapter 3, Step 2
onward) for detailed procedures.

### 1. Create a configuration file

```
set cpu 2048K
set console -u telnet=1988
set tty baud=4800

att dk0 /path/to/R61_01.IMD
att hd0 /path/to/edx_disk.img

set cpu iplprimary=dk0
set cpu iplsource=primary
```

### 2. Start the simulator and connect

```
BIN/series1 edx_install.ini
```

In another terminal:

```
telnet 127.0.0.1 1988
```

### 3. Boot from the first floppy

At the `sim>` prompt:

```
sim> ipl
```

Or, as described in the installation documentation, select the desired
IPL source on the Operator / Programmer Console and click **Load**.

The system should IPL from the first diskette and eventually respond
to the Attention key (ESC in the telnet session).

### 4. Follow the installation manual

The EDX installation manual will guide you through disk initialization and system generation. When it asks you to insert the next diskette:

1. Press **Ctrl-E** in the simulator terminal to return to the `sim>` prompt
2. Swap the diskette image:

```
sim> det dk0
sim> att dk0 /path/to/next_floppy.IMD
sim> c
```

3. Back in the telnet session, follow the system instructions to `$varyon` the diskette drive online and continue installation.

Repeat the swap procedure for each subsequent diskette in the set.

bitsavers' image of the third diskette (`R61_03.IMD`, volume XS6003) has one sector
that cannot be read: cylinder 9, head 1, sector 12, the 250th record of `TEMPLATE`.
Diskette `R61_40.IMD` holds the same file, and every record that can be read on both
is the same, so the sector can be copied from there.

### 5. EDX's clock

The processor's clock keeps real time, so EDX's time of day is right once you have
set it with `$T`. It can gain a few seconds just after the simulator starts, while
SIMH measures the speed of your computer.

The simulator uses a whole core of your computer. `set throttle 1M` slows it to about
the speed this simulator assumes for a real machine, and uses much less. Leave the
throttle off while installing.

## EDX SNA

EDX SNA version 2 (5719-XX9) runs over the SDLC card and answers a host. SC34-0773
chapter 2 and SC34-0936 chapter 5 are the manuals. What it takes:

1. Generate an EDX supervisor. In `$EDXDEF`: the 4979 display, `DISK
   DEVICE=4967-2A,ADDRESS=48`, `DISK DEVICE=4964,ADDRESS=02` and `EXIODEV
   ADDRESS=0A,MAXDCB=2,RSB=4,END=YES`. In `$LNKCNTL`: include `EDXTIMR2`, `IOSEXIO`
   and `FULLMSG` (in place of `MINMSG`), and leave out the four lines marked
   "DELETE FOR SYSGEN".
2. Install the product with `$INSTAL` from `S1_46.IMD`, then the update from
   `S1_49.IMD`. The control data set is `$$INXX9,XX9001` both times.
3. Rename `$SNASDLC` to `$SNA` with `$DISKUT1`.

The network definition that comes with it, `$NET1`, fits the card as it is. To try it:

```
sim> set sdlc enabled
sim> set sdlc station=C1
sim> att sdlc 2400
sim> boot hd0

$ python3 Series1/tests/sna/sna_host.py 2400

> $L $SNA
$NET1 NETWORK ACTIVATION IN PROGRESS
$NET1 LINK LEVEL ACTIVATED VIA SNA
```

The test host brings up the link, the physical unit and logical unit 1, and prints
every frame. The only application behind it is an echo.

### A session

`tests/sna/snaecho.edl` is an EDX program that opens a session on LU 1, sends the
lines you type and shows the replies. To build it:

1. With `$DISKUT1`, allocate `SNAESRC 60 D` and `SNAELNK 10 D` on EDX002. With
   `$FSEDIT`, put the source in the first and these lines in the second:

   ```
   AUTOCALL $AUTO,ASMLIB
   INCLUDE ASMOBJ,EDX002
   INCLUDE $NETCMD,EDX003
   LINK SNAECHO,EDX002 REPLACE END
   ```

2. In `$EDXL,ASMLIB`, add `*EXTLIB  $EDXLSNA ASMLIB` after the other `*EXTLIB` line,
   so that the assembler knows the SNA instructions.
3. Run `$EDXASM` on `SNAESRC` with `ASMWORK` and `ASMOBJ`, then `$EDXLINK` with
   `SNAELNK` and `LINKWORK`.

With `$SNA` active and the test host connected (`--poll 600` keeps it there for ten
minutes):

```
> $L SNAECHO
SNAECHO - STARTING A SESSION
SESSION STARTED
MESSAGE (OR END): SECOND MESSAGE

HOST: YOU SENT: SECOND MESSAGE
MESSAGE (OR END): END

SESSION ENDED
```

After pressing Attention, wait for the `>` before typing; the display drops keys
pressed sooner.

### Experimental: an IBM 3705 line

`tests/sna/line3705.py` joins the SDLC card to a line of the
[IBM 3705 emulator](https://github.com/snhstq/IBM3705_R5), which runs IBM's NCP for a
mainframe on Hercules. The Series/1 takes the place of that emulator's 3274. With
`att sdlc 2400` as above, for line 20 (port 37520):

```
$ python3 Series1/tests/sna/line3705.py localhost:2400 localhost:37520
```

**This has not been tried with a real 3705, NCP or VTAM.** EDX SNA has run sessions
through it to the test host above, which can act as a 3705 line (`--line3705`). The
emulator's own 3274 also accepts the test host's frames, up to an active logical unit.
A mainframe would still need the Series/1 defined to NCP and VTAM, and an application
for it to talk to. `tests/sna/test_line3705.py` tests the frame conversion.

## APPC between two Series/1s

IBM's APPC, on the EDX R6.1 diskettes, lets programs on two simulators talk to each
other over the SDLC card. It needs neither EDX SNA nor a host. This was an
experiment: only the pair of programs in `tests/sna` has been tried.

1. Generate a system with the SDLC card at 0A as `EXIODEV` with `MAXDCB=16`, and with
   `SWAITM`, `$SNASTUB` and `DLCROUTE` included and `MECBLST=12`.
2. Install APPC (`$$INXS6D` from XS6007, `$$INXS6E` from XS6008) and the Network
   Definition Utility (5719-XT5, `$$INXT5`).
3. With `$NDU`, define the two machines. They differ in the station type (`PRI` on
   one, `SEC` on the other), the names (`NODEA` and `LUA1`, `NODEB` and `LUB1`) and
   the station ID. Set `PLSZ` of the SDLC device to 20; with 11 the link driver ended
   without a message. PF keys here are as printed: its PF3 is F3, not F2.
4. Build `tests/sna/apctalk.edl` on machine A and `tests/sna/apcserv.edl` on machine
   B with `$EDXASM` and `$EDXLINK`, as for `SNAECHO` but without its two SNA lines.

Use `set sdlc station=C1` on both, attach one card to a port and
the other to that port, and boot. Then, after `$CP 3`, enter on each machine:

```
> $L $APPC,APPC
> APDEFINE MU,NODEA                 (NODEB on machine B)
> APDEFINE LU,LUA1,MDL=SLUMDL       (LUB1 on machine B)
> APDEFINE PU,DLCPU
APPC0069 LINK CONNECTION IS OPERATIVE TO PHYSICAL UNIT DLCPU
```

When both show that message, `APLIMINT LUA1,ACT=DEF` on B and then `APLIMINT LUB1`
on A set up the sessions. `$L APCSERV` on B and `$L APCTALK` on A:

```
CONVERSATION STARTED
MESSAGE (OR END): HELLO FROM MACHINE A
REPLY: YOU SENT: HELLO FROM MACHINE A
MESSAGE (OR END): END
CONVERSATION ENDED
```

## CPU Configuration Reference

### Memory Size

```
set cpu 16K|32K|48K|64K|128K|256K|512K|1024K|2048K
```

The default is 2048 KB (2 MB). Sizes above 64 KB use the K00 address
extension with segment registers for expanded addressing.

### Clock

```
set cpu clock=real|instructions
```

`real`, the default, keeps real time. `instructions` counts a millisecond for every
1000 instructions, whatever the time. That is repeatable, so the tests use it, and
IBM's diagnostic 2000 needs it: with `real` it reports a fault at step 2605.

### IPL Configuration

```
set cpu iplprimary=<device>       ; e.g., dk0, hd0
set cpu iplalternate=<device>     ; secondary boot device
set cpu iplsource=primary|alternate
```

### Debug Options

```
dep IOTRACE 1                     ; trace I/O instructions
dep BOOTTRACE 1                   ; trace instructions during IPL

set cpu debug=pchk                ; program check events
set cpu debug=int                 ; interrupt dispatching
set cpu debug=io                  ; I/O operations
set cpu debug=watch               ; address watchpoints

set dk debug=cmd;io;int           ; diskette command/IO/interrupt trace
set hd debug=cmd;io;int           ; hard disk command/IO/interrupt trace
set tty debug=cmd;io;int          ; TTY command/IO/interrupt trace

set ds debug=cmd;int;key           ; display command/interrupt/key trace

set debug mylogfile.log           ; send debug output to file
```

## Device Address Configuration

Device I/O addresses can be changed from their defaults:

```
set dk0 devaddr=02
set dk1 devaddr=03
set hd0 devaddr=48
set hd1 devaddr=49
```

## Simulator Control

| Key / Command | Effect |
|---------------|--------|
| **Ctrl-E** (in simulator terminal) | Break to `sim>` prompt (stops CPU) |
| `go` or `c` | Continue execution |
| `step` | Execute one instruction |
| `ipl` | Boot from configured IPL source |
| `boot <dev>` | Boot from a specific device |
| `quit` | Exit the simulator |

## Development Tools

### Instruction Disassembly

Use `examine -m` to disassemble memory as Series/1 mnemonics:

```
sim> examine -m 0-1F
0:      MVW R1,0x0100
4:      AW R1,R2
6:      JC Z,0x0012
```

### Address Translation

The `xlat` command translates a virtual address through the segment
registers, showing the physical mapping:

```
sim> xlat 0 8000
Virtual 0x8000 key=0 -> seg[16]=0x1804 -> physical 0x18000: 4770
```

The first argument is the storage key (0--F), the second is the
16-bit virtual address.

### Memory Dump

The `dumpmem` command writes raw memory contents to a binary file
for offline analysis:

```
sim> dumpmem snapshot.bin
Wrote 2097152 bytes to snapshot.bin
```

## Floating Point

The 4956 Model K00 has sixteen 64-bit floating-point registers, four for each
level, and they are installed by default. `set cpu nofpu` removes them, for
software configured without the feature: the instructions then cause a soft
exception with invalid function. `ex fr0h` and `ex fr0l` show the two halves of
register 0 on level 0; `ex fpr[0-31]` shows all levels.

## Running IBM's Diagnostics

`tests/diag/run_diag.py` runs IBM's own diagnostic diskettes. It needs Python 3
and nothing else. It downloads the images from a bitsavers mirror the first
time and keeps them in `~/.cache/simh-series1`; they are not part of this
repository, and `make series1` never uses them.

```
make series1
python3 Series1/tests/diag/run_diag.py
```

Of the 51 images, 38 are not IPL diskettes and halt with `EEEE`. The script IPLs
the other 13 and compares the data lights with the values below. It exits with a
non-zero status if a check fails, a diskette never halts, or the download fails.

| Images | Diskette | Lights after IPL |
|---|---|---|
| 01 02 03 18 46 | Basic Diagnostic 1635001 | `3801` alternate console error, use the programmer console |
| 32 | Basic Diagnostic 1635001, never configured | `3820` asks for the alternate console |
| 05 20 | System Verify 1635003 | `3401` as for `3801` (by analogy) |
| 34 | System Verify 1635003 | `34CE` console on line |
| 50 | MFA initialization 6031185 | `E601` option menu, on a console once the diskette has been given one |
| 48 49 51 | RAM load diskettes | STOP instruction, reason not established |

The `3801` and `3401` codes appear because those diskettes were configured for a
console at another address. The script reconfigures a temporary copy of image 01
to use the TTY, runs diagnostic 2000 (processor and storage), and prints the
console output. **Diagnostic 2000 passes**: it prints `ST`, then `PT` with no
message between them. Do not type while it runs; its storage test overwrites the
interrupt pointers.

Diagnostic 2000 follows the processor ID and the diskette's configuration table,
which describes the machine the diskette was made for. By hand it also passes on
images 03, 18 and 46 as they are, on 32 after IBM's automatic configuration, and
on 02 (made for a 4952) after option 06 of the menu is set to a 4956 with 2048K
and no floating point (with `set cpu nofpu`).

**Diagnostic 3D01 (floating point) passes.** It is on image 06, which cannot be
IPLed, so the script starts from image 01 and changes the diskette. In trials with
faults added to the simulator it noticed only errors in division.

Diagnostic 3D00, on the same diskette, tests the other floating-point
instructions too, but it stops at step 0002. After a floating-point exception in
a register-to-register instruction it expects register 7 to hold the address of
the next instruction. The simulator follows the manual, which says the address of
the attempted instruction (GA34-0152 p.7-7). 3D00 does not check the processor
ID, so it is not known which is right for a 4956. In a test build with only that
address changed, 3D00 passes.

**Diagnostic 6400 (4974 printer) passes.** It goes on to 6401, which prints test
patterns, reads the status and tests the attachment.

**Diagnostics 5800 and 5820 (4969 tape) pass.** They are on image 16. 5800 tests both
drives by itself and goes on to 5801, 5810 and 5811. 5820 and 5821 ask the operator
to work the drive; the script puts it back online and removes the write ring when
they expect it. The manual says the diagnostic command is for the first drive only,
but 5801 uses it on the second as well, so the simulator accepts it there.

**Diagnostic 4400 (4979 display station) passes.** The script lets IBM's automatic
configuration on image 32 find the display, copies the result to image 06, and
runs the test there. By hand it also passes on images 21 and 35, and so does 4420,
the interactive test of the screen and keyboard, on image 06. IBM's programs can
use the display as their console too: answer `0444` instead of `0040`.

**Diagnostic E800 (asynchronous single-line card) passes.** It is on image 04 and goes on
to E801 and E802. The script gives the card the specify code `8119`. E810, which comes
after a failure, asks the operator questions and has not been worked through. 8100,
the 3101 display test, is for a 3101 on another card (device type 81, RPQ D02350). IBM's
programs can use the 3101 as their console: `set acca character`, `set acca autolf`, and
answer `08E8` instead of `0040`. The script does that too.

**IBM's MFA initialization diskette and its 3101 exerciser (E6E5) work.** The script lets
IBM's configuration program give image 50 a console, then configures the card and loads it:
`ALL ADDRESSES LOADED`. E6E5, on image 04, finds the 3101's speed and parity and ends with
`RIPPLE PRINT COMPLETE`. By hand, its keyboard echo test works too. IBM's tests of the card
itself start at E600. E605, E660 and E665 pass. E610, E625, E630, E640, E645 and E657 fail
because they run code on the card's own microprocessor, which is not emulated, and E620
needs a wrap plug.

**Diagnostic F800 (SDLC attachment) passes**, with the wrap connector. It is on
image 04, configured in the same way, and goes on to F801. By hand, the card's
operator self-test (`B3CEF` on the Basic Diagnostic, then `F0A01`) prints
`THE TEST WAS SUCCESSFUL`. F810, a guided repair procedure, cannot finish: it reads
the switches of IBM's Communications Indicator Panel, which is not emulated.

Three details follow what the diagnostic requires of processor ID `0306`, because
the manuals do not give them: the fifth address key bit, used after `EN` with bit
X'20'; the storage check-bit code; and `CPSR` leaving its second word unchanged.

System Verify on image 34 stops with a STOP instruction at `646E` after taking an
empty entry from its test list. The cause is not established.

To work the diskettes by hand, `dep CONDATA <hex>` enters a value in the data
buffer and `CONINT` presses Console Interrupt; `ex LIGHTS` shows the data lights.
