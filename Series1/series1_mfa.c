/* series1_mfa.c: IBM Series/1 Multi-Function Attachment (MFA) with console

   *** INCOMPLETE - WORK IN PROGRESS ***
   This module is not functional.  The MFA programming reference
   (GA34-0144) has not been located, so much of this implementation
   is speculative.  Do not rely on it.

   Copyright (c) 2026, Phillip Heller

   Permission is hereby granted, free of charge, to any person obtaining a
   copy of this software and associated documentation files (the "Software"),
   to deal in the Software without restriction, including without limitation
   the rights to use, copy, modify, merge, publish, distribute, sublicense,
   and/or sell copies of the Software, and to permit persons to whom the
   Software is furnished to do so, subject to the following conditions:

   The above copyright notice and this permission notice shall be included in
   all copies or substantial portions of the Software.

   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.

   IBM 1310 Multi-Function Attachment (MFA):
     GA34-0147 - MFA Initialization Guide (available)
     GA34-0144 - MFA Programming Reference (NOT available)

   The MFA occupies 4 consecutive device addresses (default 0x58-0x5B).
   Port 0 (0x58) is the MFA controller itself.
   Port 1 (0x59) is the console (IBM 3151 ASCII Display Station).
   Ports 2-3 (0x5A-0x5B) are unused.

   NOTE: Without GA34-0144, several aspects of this implementation are
   provisional and based on inference from the Principles of Operation
   (GA34-0152) and the MFA Initialization Guide (GA34-0147):
     - Read ID: all ports return 0x3236 (MFA hardware card, 4-port config)
     - Read Status format is simplified (invented)
     - Control command handling is minimal
     - Start command (firmware load) is simulated
   The console supports both polled and interrupt-driven I/O modes.
   When armed via Prepare, input/output completion raises interrupts.
*/

#include "series1_defs.h"
#include "sim_tmxr.h"

extern uint8 M[];

/* MFA device address layout */

#define MFA_BASE        0x58                            /* default base address */
#define MFA_PORTS       4                               /* 4 consecutive addresses */
#define MFA_CON_PORT    1                               /* console port offset */

/* Per-port state flags */

#define MFA_F_INIT      0x01                            /* firmware initialized */
#define MFA_F_ARMED     0x02                            /* interrupt armed */
#define MFA_F_BUSY      0x04                            /* port busy (output pending) */
#define MFA_F_CHAR      0x08                            /* input character pending */

/* Unit indices */

#define TTI             0                               /* keyboard input unit */
#define TTO             1                               /* display output unit */
#define MFA_CS          2                               /* cycle-steal operation unit */

/* Read ID return values — see GA34-0152 p.95 (4-8) for Device ID format:
   bits 0-3: class, bit 4: 0, bits 5-13: assigned code, bit 14: CS, bit 15: D.
   MFA hardware card shows ID word: 0011 00XX 0011 0110, where XX = device count.
   For 4 devices (standard): XX=10, giving 0x3236.
   GA34-0147 p.2-4: 0x2016 is the 3101 terminal *device type* stored in
   attachment storage, NOT the hardware device ID returned by Read ID.
   All MFA ports return the same hardware ID (0x3236 for 4-port MFA). */

#define MFA_CON_DEVID   0x3236                          /* MFA 4-port hardware ID */
#define MFA_CTL_DEVID   0x3236                          /* MFA 4-port hardware ID */

/* DCB Control Word bits — GA34-0034 p.3-27 */

#define MFA_DCB_CHAIN   0x8000                          /* bit 0: chaining flag */
#define MFA_DCB_INPUT   0x2000                          /* bit 2: input flag */
#define MFA_DCB_CSKEY   0x0700                          /* bits 5-7: CS address key */

/* ISB bits — GA34-0034 p.3-29 */

#define MFA_ISB_STATUS_AVAIL   0x80                     /* bit 0: device-dependent status */
#define MFA_ISB_DELAYED_REJECT 0x40                     /* bit 1: delayed command reject */
#define MFA_ISB_INC_LENGTH     0x20                     /* bit 2: incorrect-length record */
#define MFA_ISB_DCB_SPEC_CHK   0x10                     /* bit 3: DCB specification check */

/* Start Control operation codes — GA34-0034 p.3-27 */

#define MFA_OP_CS_READ_ID      0xFF
#define MFA_OP_CS_STATUS       0xFD
#define MFA_OP_EXEC_STORAGE    0xEC
#define MFA_OP_LOAD_INIT       0xEA
#define MFA_OP_LOAD_STORAGE    0xE8
#define MFA_OP_READ_STORAGE    0xE4
#define MFA_OP_INIT            0xE2
#define MFA_OP_DIAG            0xD0

/* Timing */

#define MFA_CS_TIME            100                      /* cycle-steal operation delay */

/* Debug flags */

#define DBG_CMD         0x0001                          /* command dispatch */
#define DBG_IO          0x0002                          /* data transfer details */
#define DBG_INT         0x0004                          /* interrupt activity */

/* Forward declarations */

uint32 mfa_io(uint32 dev, uint32 cmd, uint16 *data);
t_stat mfa_tti_svc(UNIT *uptr);
t_stat mfa_tto_svc(UNIT *uptr);
t_stat mfa_cs_svc(UNIT *uptr);
t_stat mfa_reset(DEVICE *dptr);

/* MFA state */

uint32 mfa_port_flags[MFA_PORTS] = { 0 };              /* per-port state */
uint32 mfa_int_level[MFA_PORTS] = { 0 };               /* interrupt level per port */
uint8  mfa_ibuf = 0;                                   /* input character buffer */

/* Start Control state (cycle-steal operations) */

uint16 mfa_dcb[8] = { 0 };                             /* DCB for active operation */
uint16 mfa_dcb_addr = 0;                               /* DCB address in memory */
uint8  mfa_dcb_op = 0;                                 /* operation code (DCB word 0 bits 8-15) */
uint8  mfa_isb = 0;                                    /* interrupt status byte */
uint16 mfa_css[3] = { 0 };                             /* cycle-steal status words */

/* Units: TTI for input polling, TTO for output scheduling */

UNIT mfa_unit[] = {
    { UDATA(&mfa_tti_svc, TT_MODE_7B, 0), KBD_POLL_WAIT },    /* TTI */
    { UDATA(&mfa_tto_svc, TT_MODE_7B, 0), SERIAL_OUT_WAIT },  /* TTO */
    { UDATA(&mfa_cs_svc,  0,           0), MFA_CS_TIME }       /* CS */
    };

/* Registers visible to SIMH */

REG mfa_reg[] = {
    { HRDATA (IBUF,   mfa_ibuf,          8) },
    { HRDATA (OBUF,   mfa_unit[TTO].buf, 8) },
    { HRDATA (ISB,    mfa_isb,           8) },
    { HRDATA (DCBOP,  mfa_dcb_op,        8) },
    { DRDATA (ITIME,  mfa_unit[TTI].wait, 24), PV_LEFT },
    { DRDATA (OTIME,  mfa_unit[TTO].wait, 24), PV_LEFT },
    { NULL }
    };

/* Debug flag table */

DEBTAB mfa_debug[] = {
    { "CMD",  DBG_CMD, "command dispatch"    },
    { "IO",   DBG_IO,  "data transfer"      },
    { "INT",  DBG_INT, "interrupt activity"  },
    { 0 }
};

/* Device Information Block */

S1_DIB mfa_dib = { MFA_BASE, MFA_PORTS, &mfa_io };

/* Device definition */

DEVICE mfa_dev = {
    "MFA",                                              /* name */
    mfa_unit,                                           /* units */
    mfa_reg,                                            /* registers */
    NULL,                                               /* modifiers */
    3,                                                  /* numunits (TTI + TTO + CS) */
    16,                                                 /* aradix */
    16,                                                 /* awidth */
    1,                                                  /* aincr */
    16,                                                 /* dradix */
    8,                                                  /* dwidth */
    NULL,                                               /* examine */
    NULL,                                               /* deposit */
    &mfa_reset,                                         /* reset */
    NULL,                                               /* boot */
    NULL,                                               /* attach */
    NULL,                                               /* detach */
    &mfa_dib,                                           /* ctxt -> DIB */
    DEV_DIS | DEV_DISABLE | DEV_DEBUG,                  /* flags: disabled by default, user can enable */
    0,                                                  /* dctrl */
    mfa_debug                                           /* debflags */
    };

/* MFA I/O handler
   Called by the CPU IO instruction dispatch for addresses 0x58-0x5B.
   dev = actual device address, cmd = 8-bit command byte, data = IDCB word 1.
   Returns 3-bit condition code (0-7). */

uint32 mfa_io(uint32 dev, uint32 cmd, uint16 *data)
{
uint32 port = dev - MFA_BASE;

if (mfa_dev.flags & DEV_DIS)                            /* device disabled */
    return IOCC_NOT_ATTACHED;

/* Only the controller (port 0) and console (port 1) respond */
if (port >= MFA_PORTS)
    return IOCC_NOT_ATTACHED;
if (port != 0 && port != MFA_CON_PORT)
    return IOCC_NOT_ATTACHED;

/* Controller port (0x58) handles Read ID and Device Reset */
if (port == 0) {
    switch (cmd) {
    case 0x20:                                          /* Read ID */
        *data = MFA_CTL_DEVID;
        sim_debug(DBG_CMD, &mfa_dev, "MFA port %d: Read ID -> 0x%04X\n", port, MFA_CTL_DEVID);
        return IOCC_SATISFACTORY;

    case 0x6F:                                          /* Device Reset */
        /* GA34-0152 p.98: I-bit and level are NOT changed by Device Reset */
        mfa_port_flags[0] &= MFA_F_ARMED;              /* preserve armed state */
        mfa_dcb_op = 0;
        mfa_isb = 0;
        sim_cancel(&mfa_unit[MFA_CS]);
        sim_debug(DBG_CMD, &mfa_dev, "MFA port %d: Device Reset\n", port);
        return IOCC_SATISFACTORY;

    default:
        if (cmd == 0x70) {                              /* Start (firmware load) */
            /* Simulate firmware load completion.
               Real MFA loads microcode via Start commands; we just accept them. */
            mfa_port_flags[0] |= MFA_F_INIT;
            sim_debug(DBG_CMD, &mfa_dev, "MFA port %d: Start (firmware load) cmd=%02X\n", port, cmd);
            return IOCC_SATISFACTORY;
            }
        if (cmd == 0x7C || cmd == 0x7F) {               /* Start Control / Start CSS */
            /* Controller-level Start Control: accept as no-op */
            sim_debug(DBG_CMD, &mfa_dev, "MFA port %d: Start Control cmd=%02X (no-op)\n", port, cmd);
            return IOCC_SATISFACTORY;
            }
        sim_debug(DBG_CMD, &mfa_dev, "MFA port %d: Unknown cmd=%02X -> reject\n", port, cmd);
        return IOCC_CMD_REJECT;
        }
    }

/* Console port (0x59) */
switch (cmd & 0xE0) {

case 0x00:                                              /* Read (0x00-0x1F) */
    if (mfa_port_flags[MFA_CON_PORT] & MFA_F_CHAR) {
        *data = (uint16)mfa_ibuf;                       /* return buffered char */
        mfa_port_flags[MFA_CON_PORT] &= ~MFA_F_CHAR;   /* consume it */
        /* Clear pending interrupt for this device */
        dev_int[MFA_BASE + MFA_CON_PORT].pending = 0;
        recompute_int_level(mfa_int_level[MFA_CON_PORT]);
        sim_debug(DBG_IO, &mfa_dev, "MFA con: Read char -> 0x%02X '%c'\n",
                  mfa_ibuf, (mfa_ibuf >= 0x20 && mfa_ibuf < 0x7F) ? mfa_ibuf : '.');
        return IOCC_SATISFACTORY;
        }
    return IOCC_BUSY;                                   /* no character available */

case 0x20:                                              /* Read ID / Read Status */
    if (cmd == 0x20) {                                  /* Read ID */
        *data = MFA_CON_DEVID;
        sim_debug(DBG_CMD, &mfa_dev, "MFA con: Read ID -> 0x%04X\n", MFA_CON_DEVID);
        return IOCC_SATISFACTORY;
        }
    /* Read Status (0x21-0x3F)
       NOTE: Status word format is provisional without GA34-0144.
       We return a simple ready/busy indication. */
    *data = (mfa_port_flags[MFA_CON_PORT] & MFA_F_CHAR) ? 0x8000 : 0x0000;
    sim_debug(DBG_CMD, &mfa_dev, "MFA con: Read Status cmd=%02X -> 0x%04X\n", cmd, *data);
    return IOCC_SATISFACTORY;

case 0x40:                                              /* Write (0x40-0x5F) */
    if (mfa_port_flags[MFA_CON_PORT] & MFA_F_BUSY)
        return IOCC_BUSY;
    mfa_unit[TTO].buf = *data & 0x7F;                   /* buffer character (7-bit ASCII) */
    mfa_port_flags[MFA_CON_PORT] |= MFA_F_BUSY;
    sim_activate(&mfa_unit[TTO], mfa_unit[TTO].wait);   /* schedule output */
    sim_debug(DBG_IO, &mfa_dev, "MFA con: Write char 0x%02X '%c'\n",
              *data & 0x7F, (*data >= 0x20 && *data < 0x7F) ? *data & 0x7F : '.');
    return IOCC_SATISFACTORY;

case 0x60:                                              /* Control / Prepare / Reset */
    if (cmd == 0x60) {                                  /* Prepare */
        mfa_int_level[MFA_CON_PORT] = IO_PREP_LEVEL(*data);
        if (IO_PREP_IENABLE(*data))
            mfa_port_flags[MFA_CON_PORT] |= MFA_F_ARMED;
        else
            mfa_port_flags[MFA_CON_PORT] &= ~MFA_F_ARMED;
        sim_debug(DBG_CMD, &mfa_dev, "MFA con: Prepare level=%d armed=%d\n",
                  mfa_int_level[MFA_CON_PORT],
                  (mfa_port_flags[MFA_CON_PORT] & MFA_F_ARMED) ? 1 : 0);
        return IOCC_SATISFACTORY;
        }
    if (cmd == 0x6F) {                                  /* Device Reset */
        /* GA34-0152 p.98: I-bit and level are NOT changed by Device Reset */
        mfa_port_flags[MFA_CON_PORT] &= MFA_F_ARMED;   /* preserve armed state */
        mfa_ibuf = 0;
        mfa_dcb_op = 0;
        mfa_isb = 0;
        sim_cancel(&mfa_unit[TTO]);
        sim_cancel(&mfa_unit[MFA_CS]);
        /* Clear any pending interrupt */
        dev_int[MFA_BASE + MFA_CON_PORT].pending = 0;
        recompute_int_level(mfa_int_level[MFA_CON_PORT]);
        sim_debug(DBG_CMD, &mfa_dev, "MFA con: Device Reset\n");
        return IOCC_SATISFACTORY;
        }
    /* Other control commands - accept without action
       NOTE: Real MFA supports various control commands for line parameters,
       modem control, etc. We accept them to avoid cmd-reject errors. */
    sim_debug(DBG_CMD, &mfa_dev, "MFA con: Control cmd=%02X (no-op)\n", cmd);
    return IOCC_SATISFACTORY;

default:                                                /* 0x70-0xFF: Start, Halt, etc. */
    if (cmd == 0x7C) {                                  /* Start Control (cycle steal) */
        uint16 dcb_addr;
        uint32 j;
        if (sim_is_active(&mfa_unit[MFA_CS]))           /* CS operation in progress */
            return IOCC_BUSY;
        dcb_addr = *data;
        if (dcb_addr & 1) {                             /* odd address check */
            sim_debug(DBG_CMD, &mfa_dev, "MFA con: Start Control odd DCB addr %04X -> reject\n", dcb_addr);
            return IOCC_CMD_REJECT;
            }
        /* Fetch 8-word DCB from memory */
        mfa_dcb_addr = dcb_addr;
        for (j = 0; j < 8; j++)
            mfa_dcb[j] = ReadW((dcb_addr + j * 2) & AMASK);
        mfa_dcb_op = mfa_dcb[0] & 0xFF;                /* operation code from bits 8-15 */
        mfa_isb = 0;
        mfa_css[0] = mfa_css[1] = mfa_css[2] = 0;
        sim_activate(&mfa_unit[MFA_CS], MFA_CS_TIME);
        sim_debug(DBG_CMD, &mfa_dev, "MFA con: Start Control DCB=%04X op=%02X bc=%04X da=%04X\n",
                  dcb_addr, mfa_dcb_op, mfa_dcb[6], mfa_dcb[7]);
        return IOCC_SATISFACTORY;
        }
    if (cmd == 0xF0) {                                  /* Halt I/O */
        sim_cancel(&mfa_unit[MFA_CS]);
        sim_cancel(&mfa_unit[TTO]);
        mfa_port_flags[MFA_CON_PORT] &= ~MFA_F_BUSY;
        sim_debug(DBG_CMD, &mfa_dev, "MFA con: Halt I/O\n");
        return IOCC_SATISFACTORY;
        }
    if ((cmd & 0xF0) == 0x70) {                         /* Other Start commands */
        sim_debug(DBG_CMD, &mfa_dev, "MFA con: Start cmd=%02X (no-op)\n", cmd);
        return IOCC_SATISFACTORY;
        }
    sim_debug(DBG_CMD, &mfa_dev, "MFA con: Unknown cmd=%02X -> reject\n", cmd);
    return IOCC_CMD_REJECT;
    }
}

/* TTI service - poll keyboard for input */

t_stat mfa_tti_svc(UNIT *uptr)
{
int32 c;

sim_activate(uptr, uptr->wait);                         /* reschedule polling */
if ((c = sim_poll_kbd()) < SCPE_KFLAG)                  /* poll for character */
    return c;                                           /* no char or error */
if (c & SCPE_BREAK)
    mfa_ibuf = 0;
else
    mfa_ibuf = sim_tt_inpcvt(c, TT_GET_MODE(uptr->flags));
mfa_port_flags[MFA_CON_PORT] |= MFA_F_CHAR;            /* flag char pending */
uptr->pos = uptr->pos + 1;                              /* count characters */
sim_debug(DBG_IO, &mfa_dev, "MFA con: Input char 0x%02X '%c'\n",
          mfa_ibuf, (mfa_ibuf >= 0x20 && mfa_ibuf < 0x7F) ? mfa_ibuf : '.');

/* Raise interrupt if armed - GA34-0152 p.83 */
if (mfa_port_flags[MFA_CON_PORT] & MFA_F_ARMED) {
    uint32 da = MFA_BASE + MFA_CON_PORT;
    dev_int[da].pending = 1;
    dev_int[da].level = mfa_int_level[MFA_CON_PORT];
    dev_int[da].cc = IOCC_SATISFACTORY;
    dev_int[da].devaddr = da;
    dev_int[da].iib = 0;                                /* CC7: IIB = 0 */
    io_set_int(mfa_int_level[MFA_CON_PORT]);
    sim_debug(DBG_INT, &mfa_dev, "MFA con: Input interrupt level=%d\n",
              mfa_int_level[MFA_CON_PORT]);
    }
return SCPE_OK;
}

/* TTO service - output buffered character */

t_stat mfa_tto_svc(UNIT *uptr)
{
int32 c;
t_stat r;

c = sim_tt_outcvt(uptr->buf, TT_GET_MODE(uptr->flags));
if (c >= 0) {
    if ((r = sim_putchar_s(c)) != SCPE_OK) {            /* try to output */
        sim_activate(uptr, uptr->wait);                 /* stall: retry */
        return (r == SCPE_STALL) ? SCPE_OK : r;
        }
    }
mfa_port_flags[MFA_CON_PORT] &= ~MFA_F_BUSY;           /* clear busy */
uptr->pos = uptr->pos + 1;

/* Raise interrupt if armed - GA34-0152 p.83 */
if (mfa_port_flags[MFA_CON_PORT] & MFA_F_ARMED) {
    uint32 da = MFA_BASE + MFA_CON_PORT;
    dev_int[da].pending = 1;
    dev_int[da].level = mfa_int_level[MFA_CON_PORT];
    dev_int[da].cc = IOCC_SATISFACTORY;
    dev_int[da].devaddr = da;
    dev_int[da].iib = 0;                                /* CC7: IIB = 0 */
    io_set_int(mfa_int_level[MFA_CON_PORT]);
    sim_debug(DBG_INT, &mfa_dev, "MFA con: Output interrupt level=%d\n",
              mfa_int_level[MFA_CON_PORT]);
    }
return SCPE_OK;
}

/* Raise interrupt on console port — follows DK/HD pattern.
   CC2: error (IIB = ISB), CC3/CC4: success (IIB = 0).
   GA34-0034 p.3-29 */

static void mfa_raise_interrupt(uint32 port, uint32 cc)
{
if (mfa_port_flags[port] & MFA_F_ARMED) {
    uint32 da = MFA_BASE + port;
    dev_int[da].pending = 1;
    dev_int[da].level = mfa_int_level[port];
    dev_int[da].cc = cc;
    dev_int[da].devaddr = da;
    dev_int[da].iib = (cc == 2) ? mfa_isb : 0;
    io_set_int(mfa_int_level[port]);
    sim_debug(DBG_INT, &mfa_dev, "MFA port %d: interrupt level=%d cc=%d isb=%02X\n",
              port, mfa_int_level[port], cc, mfa_isb);
    }
}

/* Cycle-steal service routine — processes Start Control operations.
   Dispatches on mfa_dcb_op extracted from DCB word 0 bits 8-15.
   GA34-0034 p.3-26 through p.3-29. */

t_stat mfa_cs_svc(UNIT *uptr)
{
uint16 data_addr = mfa_dcb[7];                          /* DCB word 7: data address */
uint16 byte_count = mfa_dcb[6];                         /* DCB word 6: byte count */
uint32 i;

sim_debug(DBG_CMD, &mfa_dev, "MFA CS: op=%02X data_addr=%04X byte_count=%04X\n",
          mfa_dcb_op, data_addr, byte_count);

switch (mfa_dcb_op) {

case MFA_OP_CS_READ_ID:                                 /* 0xFF: CS Read ID */
    /* Write device ID (2 bytes) to data_addr */
    WriteB(data_addr & AMASK, (MFA_CON_DEVID >> 8) & 0xFF);
    WriteB((data_addr + 1) & AMASK, MFA_CON_DEVID & 0xFF);
    mfa_css[0] = (data_addr + 2) & AMASK;              /* residual address */
    sim_debug(DBG_IO, &mfa_dev, "MFA CS: Read ID -> 0x%04X at %04X\n",
              MFA_CON_DEVID, data_addr);
    mfa_raise_interrupt(MFA_CON_PORT, IOCC_SATISFACTORY);
    break;

case MFA_OP_CS_STATUS:                                  /* 0xFD: CS Attachment Status */
    /* Write CSS words to data_addr, up to byte_count bytes */
    for (i = 0; i < 6 && i < byte_count; i++) {
        uint16 w = mfa_css[i / 2];
        uint8 b = (i & 1) ? (w & 0xFF) : ((w >> 8) & 0xFF);
        WriteB((data_addr + i) & AMASK, b);
        }
    mfa_css[0] = (data_addr + i) & AMASK;
    sim_debug(DBG_IO, &mfa_dev, "MFA CS: Attachment Status -> %d bytes at %04X\n",
              i, data_addr);
    mfa_raise_interrupt(MFA_CON_PORT, IOCC_SATISFACTORY);
    break;

case MFA_OP_LOAD_STORAGE:                               /* 0xE8: Load Attachment Storage */
case MFA_OP_LOAD_INIT: {                                /* 0xEA: Load + Initialize */
    /* Output: read bytes from memory, send to console */
    int32 c;
    t_stat r;
    for (i = 0; i < byte_count; i++) {
        c = sim_tt_outcvt(ReadB((data_addr + i) & AMASK),
                          TT_GET_MODE(mfa_unit[TTO].flags));
        if (c >= 0) {
            r = sim_putchar_s(c);
            if (r != SCPE_OK && r != SCPE_STALL)
                break;
            }
        }
    mfa_css[0] = (data_addr + i) & AMASK;
    if (i < byte_count)
        mfa_isb |= MFA_ISB_INC_LENGTH;
    sim_debug(DBG_IO, &mfa_dev, "MFA CS: Load Storage -> %d bytes from %04X\n",
              i, data_addr);
    mfa_raise_interrupt(MFA_CON_PORT, mfa_isb ? 2 : IOCC_SATISFACTORY);
    break;
    }

case MFA_OP_READ_STORAGE:                               /* 0xE4: Read Attachment Storage */
    /* Input: write buffered char(s) to memory */
    i = 0;
    if (mfa_port_flags[MFA_CON_PORT] & MFA_F_CHAR) {
        WriteB(data_addr & AMASK, mfa_ibuf);
        mfa_port_flags[MFA_CON_PORT] &= ~MFA_F_CHAR;
        dev_int[MFA_BASE + MFA_CON_PORT].pending = 0;
        recompute_int_level(mfa_int_level[MFA_CON_PORT]);
        i = 1;
        }
    mfa_css[0] = (data_addr + i) & AMASK;
    if (i < byte_count)
        mfa_isb |= MFA_ISB_INC_LENGTH;
    sim_debug(DBG_IO, &mfa_dev, "MFA CS: Read Storage -> %d bytes to %04X\n",
              i, data_addr);
    mfa_raise_interrupt(MFA_CON_PORT, IOCC_SATISFACTORY);
    break;

case MFA_OP_EXEC_STORAGE:                               /* 0xEC: Execute Attachment Storage */
case MFA_OP_INIT:                                       /* 0xE2: Initialize Attachment */
case MFA_OP_DIAG:                                       /* 0xD0: Start Diagnostic */
    /* Accept as no-op, report success */
    sim_debug(DBG_CMD, &mfa_dev, "MFA CS: op=%02X (no-op)\n", mfa_dcb_op);
    mfa_raise_interrupt(MFA_CON_PORT, IOCC_SATISFACTORY);
    break;

default:                                                /* Unknown operation */
    mfa_isb = MFA_ISB_DELAYED_REJECT;
    sim_debug(DBG_CMD, &mfa_dev, "MFA CS: unknown op=%02X -> delayed reject\n", mfa_dcb_op);
    mfa_raise_interrupt(MFA_CON_PORT, 2);               /* CC2 = error */
    break;
    }

/* DCB chaining: if chain bit set and no error, fetch next DCB */
if ((mfa_dcb[0] & MFA_DCB_CHAIN) && mfa_isb == 0) {
    uint16 chain_addr = mfa_dcb[5];                     /* DCB word 5: chain address */
    if (chain_addr & 1) {                               /* odd address check */
        mfa_isb = MFA_ISB_DCB_SPEC_CHK;
        mfa_raise_interrupt(MFA_CON_PORT, 2);
        return SCPE_OK;
        }
    /* Suppress intermediate interrupt — clear what we just raised */
    dev_int[MFA_BASE + MFA_CON_PORT].pending = 0;
    recompute_int_level(mfa_int_level[MFA_CON_PORT]);
    /* Fetch next DCB */
    mfa_dcb_addr = chain_addr;
    for (i = 0; i < 8; i++)
        mfa_dcb[i] = ReadW((chain_addr + i * 2) & AMASK);
    mfa_dcb_op = mfa_dcb[0] & 0xFF;
    mfa_isb = 0;
    sim_debug(DBG_CMD, &mfa_dev, "MFA CS: chain -> DCB at %04X op=%02X\n",
              chain_addr, mfa_dcb_op);
    sim_activate(&mfa_unit[MFA_CS], MFA_CS_TIME);
    }
return SCPE_OK;
}

/* MFA reset */

t_stat mfa_reset(DEVICE *dptr)
{
uint32 i;

tmxr_set_console_units(&mfa_unit[TTI], &mfa_unit[TTO]);
for (i = 0; i < MFA_PORTS; i++) {
    mfa_port_flags[i] = 0;
    mfa_int_level[i] = 0;
    }
mfa_ibuf = 0;
mfa_dcb_op = 0;
mfa_isb = 0;
mfa_dcb_addr = 0;
memset(mfa_dcb, 0, sizeof(mfa_dcb));
memset(mfa_css, 0, sizeof(mfa_css));
sim_cancel(&mfa_unit[TTO]);
sim_cancel(&mfa_unit[MFA_CS]);
if (!(dptr->flags & DEV_DIS))
    sim_activate_abs(&mfa_unit[TTI], mfa_unit[TTI].wait);  /* start polling */
return SCPE_OK;
}
