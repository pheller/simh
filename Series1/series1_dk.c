/* series1_dk.c: IBM Series/1 4964 Diskette Controller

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

   IBM 4964 Diskette Unit:
     GA34-0024-02 - 4962/4964 Description (Chapter 4: diskette operations)
     SY34-0044-1 - 4964 Theory Diagrams
     GA34-0152 - Principles of Operation (pages 46-47: IPL)

   The 4964 is a cycle-steal (DMA) diskette controller supporting:
   - 2-sided, 77-cylinder (00-76) floppy diskettes
   - Sector sizes: 128 bytes (26/track), 256 bytes (15/track), 512 bytes (8/track)
   - IPL track (cyl 0, head 0) always 128-byte sectors

   Device addressing: default 0x02 per EDX convention.
   Device ID: 0x0106 (GA34-0024, page 4-4).

   Command set:
     DPC (immediate, no interrupt):
       Prepare (0x60) - set interrupt level and I-bit
       Device Reset (0x6F) - reset controls (not prepare register)
       Read Device ID (0x20) - returns 0x0106

     Cycle steal (DCB-based, raise interrupt):
       Start (0x70) - execute operation per DCB
       Start CSS (0x7F) - read status words
       Start Diagnostic (0x7D) - attachment self-test results
       Halt I/O (0xF0) - abort current operation

   DCB operations (modifier byte in DCB word 0 bits 8-15):
     0x01 - Write Data / Data AM
     0x02 - Format Track
     0x03 - Write Data / Control AM
     0x05 - Seek
     0x07 - Seek Recalibrate
     0x09 - Read Data
     0x0A - Read Sector ID
     0x0C - Read Verify
         (Note: this is REVERSED from the 4962 disk seek direction.)
     A10. Read Sector ID byte count must be 0x0004 (N, C, H, R bytes).
     A11. Start CSS byte count must be 0x0004 or 0x0008.
     A12. The Halt I/O command (0xF0) returns CC7 per convention.
     A13. Attention interrupts (diskette-ready notification) are not
          implemented since the simulator always has the image attached.
*/

#include "series1_defs.h"
#include "sim_imd.h"

extern uint8 M[];
extern uint32 watch_addr;
extern uint16 cpu_last_pc;

/* Drive parameters */

#define DK_NUMDR        2                               /* max drives */
#define DK_BASE         0x02                            /* default base address */
#define DK_MAX_CYL      77                              /* cylinders 00-76 */
#define DK_MAX_HEAD     2                               /* heads 0-1 */
#define DK_DEVID        0x0106                          /* device ID (GA34-0024 p.4-4) */

/* Sector sizes and counts per track */

#define DK_SEC128       128
#define DK_SEC256       256
#define DK_SEC512       512
#define DK_SPT128       26                              /* sectors/track for 128-byte */
#define DK_SPT256       15                              /* sectors/track for 256-byte */
#define DK_SPT512       8                               /* sectors/track for 512-byte */

/* DCB modifier codes (DCB word 0 bits 8-15) — GA34-0024 Figure 4-6 */

#define DK_OP_WR_DATA   0x01                            /* Write Data / Data AM */
#define DK_OP_FORMAT    0x02                            /* Format Track */
#define DK_OP_WR_CTL    0x03                            /* Write Data / Control AM */
#define DK_OP_SEEK      0x05                            /* Seek */
#define DK_OP_SEEK_RCL  0x07                            /* Seek Recalibrate */
#define DK_OP_READ      0x09                            /* Read Data */
#define DK_OP_RD_SECID  0x0A                            /* Read Sector ID */
#define DK_OP_RD_VERIFY 0x0C                            /* Read Verify */

/* DCB word 0 flags (IBM bit numbering: bit 0 = MSB = 0x8000) */

#define DCB_CHAIN       0x8000                          /* bit 0: chaining flag */
#define DCB_INPUT       0x2000                          /* bit 2: input flag */

/* Sector length encoding (high byte of DCB word 3) — GA34-0024 p.4-7 */

#define DK_NFIELD_128   0x00
#define DK_NFIELD_256   0x10
#define DK_NFIELD_512   0x20
#define DK_NFIELD_DEF   0xF0                            /* format defective */

/* ISB bit definitions (interrupt status byte, IIB high byte) — GA34-0024 p.4-17 */

#define ISB_STATUS_AVAIL    0x80                        /* bit 0: status available */
#define ISB_DELAYED_REJECT  0x40                        /* bit 1: delayed cmd reject */
#define ISB_DCB_SPEC_CHK    0x10                        /* bit 3: DCB spec check */
#define ISB_STORAGE_CHK     0x08                        /* bit 4: storage data check */
#define ISB_INV_STORAGE     0x04                        /* bit 5: invalid storage addr */
#define ISB_PROTECT_CHK     0x02                        /* bit 6: protect check */
#define ISB_IFACE_CHK       0x01                        /* bit 7: interface data check */

/* CSS word 1 bit definitions — GA34-0024 p.4-19 */

#define CSS1_NO_DATA_FIELD  0x4000                      /* bit 01: no data field found */
#define CSS1_OVERRUN        0x2000                      /* bit 02: overrun */
#define CSS1_CONTROL_AM     0x1000                      /* bit 03: control AM */
#define CSS1_NOT_READY      0x0800                      /* bit 04: file not ready */
#define CSS1_NO_RECORD      0x0400                      /* bit 05: no record found */
#define CSS1_END_OF_TRACK   0x0200                      /* bit 06: end of track */
#define CSS1_DATA_CHECK     0x0100                      /* bit 07: file data check */
#define CSS1_INDEX_TIME     0x0080                      /* bit 08: index pulse wrong */
#define CSS1_INV_SIDE       0x0040                      /* bit 09: invalid side */

/* Simulated timing (in microseconds of simulated time) */

#define DK_SEEK_TIME        5000                        /* ~5ms per cylinder */
#define DK_RECAL_TIME       410000                      /* 0.41 sec recalibrate */
#define DK_ROT_TIME         166000                      /* ~166ms per rotation */
#define DK_SECTOR_TIME      6400                        /* ~6.4ms per sector */
#define DK_SCSS_TIME        100                         /* CSS is fast */

/* Extended IPL - SY34-0044-1, "IPL" */

#define DK_IPL_SECTORS      2                           /* normal IPL record: 256 bytes */
#define DK_IPL_MARKER       0x83C4                      /* bytes 255-256: load whole track */

/* drv->dcb_op values for commands other than Start: above any DCB modifier */

#define DK_OP_SCSS          0x1FF                       /* Start Cycle Steal Status */
#define DK_OP_DIAG          0x1FD                       /* Start Diagnostic */

/* Start Diagnostic results - SY34-0044-1 p.4-16.
   The real ROS checksums are not documented, so these are arbitrary.  All
   that is checked is that each word pair is complementary. */

#define DK_DIAG_BYTES       0x000E                      /* seven words */
#define DK_DIAG_CKSUM1      0x4964
#define DK_DIAG_CKSUM2      0x0106
#define DK_DIAG_INDEX       0x6458                      /* mid-range of 5F7C-6934 */
#define DK_DIAG_WRAP        0x6E00                      /* data wrap successful */

/* Debug flags */

#define DBG_CMD         0x0001                          /* command dispatch */
#define DBG_IO          0x0002                          /* data transfer details */
#define DBG_INT         0x0004                          /* interrupt activity */

/* Per-drive state */

typedef struct {
    DISK_INFO   *imd;                                   /* IMD image handle */
    uint8       cylinder;                               /* current cylinder (0-76) */
    uint8       head;                                   /* current head (0-1) */
    uint32      armed;                                  /* interrupt enabled */
    uint32      int_level;                              /* assigned interrupt level */
    uint32      busy;                                   /* operation in progress */
    uint16      dcb_addr;                               /* DCB address for current op */
    uint16      dcb_op;                                 /* current DCB operation code */
    uint16      dcb[8];                                 /* cached DCB words */
    uint8       isb;                                    /* interrupt status byte */
    uint16      css_word0;                              /* cycle steal status word 0 */
    uint16      css_word1;                              /* cycle steal status word 1 */
    uint16      css_word2;                              /* CSS word 2 (search arg N,C) */
    uint16      css_word3;                              /* CSS word 3 (search arg H,R) */
    uint32      devaddr;                                /* configured device address */
} DK_DRIVE;

static DK_DRIVE dk_drv[DK_NUMDR];

/* Forward declarations */

uint32  dk_io(uint32 dev, uint32 cmd, uint16 *data);
t_stat  dk_svc(UNIT *uptr);
t_stat  dk_reset(DEVICE *dptr);
t_stat  dk_boot(int32 unitno, DEVICE *dptr);
t_stat  dk_attach(UNIT *uptr, CONST char *cptr);
t_stat  dk_detach(UNIT *uptr);
t_stat  dk_set_devaddr(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat  dk_show_devaddr(FILE *st, UNIT *uptr, int32 val, CONST void *desc);

static int  dk_dev_to_unit(uint32 dev);
static void dk_raise_interrupt(int unit, uint32 cc);
static void dk_do_operation(int unit);
static int  dk_sector_size(uint8 nfield);
static int  dk_sectors_per_track(uint8 nfield);

/* Units: one per drive */

UNIT dk_unit[DK_NUMDR] = {
    { UDATA(&dk_svc, UNIT_FIX | UNIT_ATTABLE | UNIT_ROABLE, 0) },
    { UDATA(&dk_svc, UNIT_FIX | UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE | UNIT_DIS, 0) }
};

/* Registers visible to SIMH */

REG dk_reg[] = {
    { DRDATA (CYL0,   dk_drv[0].cylinder,  8), PV_LEFT },
    { DRDATA (CYL1,   dk_drv[1].cylinder,  8), PV_LEFT },
    { DRDATA (HEAD0,  dk_drv[0].head,      1), PV_LEFT },
    { DRDATA (HEAD1,  dk_drv[1].head,      1), PV_LEFT },
    { FLDATA (ARMED0, dk_drv[0].armed,     0) },
    { FLDATA (ARMED1, dk_drv[1].armed,     0) },
    { DRDATA (ILVL0,  dk_drv[0].int_level, 2), PV_LEFT },
    { DRDATA (ILVL1,  dk_drv[1].int_level, 2), PV_LEFT },
    { FLDATA (BUSY0,  dk_drv[0].busy,      0) },
    { FLDATA (BUSY1,  dk_drv[1].busy,      0) },
    { HRDATA (ISB0,   dk_drv[0].isb,       8) },
    { HRDATA (ISB1,   dk_drv[1].isb,       8) },
    { HRDATA (CSS0W0, dk_drv[0].css_word0, 16) },
    { HRDATA (CSS0W1, dk_drv[0].css_word1, 16) },
    { HRDATA (CSS1W0, dk_drv[1].css_word0, 16) },
    { HRDATA (CSS1W1, dk_drv[1].css_word1, 16) },
    { HRDATA (DCBA0,  dk_drv[0].dcb_addr, 16) },
    { HRDATA (DCBOP0, dk_drv[0].dcb_op,   12) },
    { HRDATA (DCB0W0, dk_drv[0].dcb[0],   16) },
    { HRDATA (DCB0W3, dk_drv[0].dcb[3],   16) },
    { HRDATA (DCB0W4, dk_drv[0].dcb[4],   16) },
    { HRDATA (DCB0W6, dk_drv[0].dcb[6],   16) },
    { HRDATA (DCB0W7, dk_drv[0].dcb[7],   16) },
    { NULL }
};

/* Modifiers */

MTAB dk_mod[] = {
    { MTAB_XTD | MTAB_VUN, 0, "DEVADDR", "DEVADDR",
        &dk_set_devaddr, &dk_show_devaddr, NULL,
        "Set device address (hex)" },
    { MTAB_XTD | MTAB_VUN, 0, "write enabled", "WRITEENABLED",
        &set_writelock, &show_writelock, NULL,
        "Write enable floppy drive" },
    { MTAB_XTD | MTAB_VUN, 1, NULL, "LOCKED",
        &set_writelock, NULL, NULL,
        "Write lock floppy drive" },
    { 0 }
};

/* Debug flag table */

DEBTAB dk_debug[] = {
    { "CMD",  DBG_CMD, "command dispatch"    },
    { "IO",   DBG_IO,  "data transfer"      },
    { "INT",  DBG_INT, "interrupt activity"  },
    { 0 }
};

/* Device Information Block — uses a dynamic dispatch approach:
   We register device addresses for both units during reset/attach.
   The DIB covers the base address; per-unit addresses are set via modifiers. */

S1_DIB dk_dib = { DK_BASE, DK_NUMDR, &dk_io };

/* Device definition */

DEVICE dk_dev = {
    "DK",                                               /* name */
    dk_unit,                                            /* units */
    dk_reg,                                             /* registers */
    dk_mod,                                             /* modifiers */
    DK_NUMDR,                                           /* numunits */
    16,                                                 /* aradix */
    20,                                                 /* awidth */
    1,                                                  /* aincr */
    16,                                                 /* dradix */
    8,                                                  /* dwidth */
    NULL,                                               /* examine */
    NULL,                                               /* deposit */
    &dk_reset,                                          /* reset */
    &dk_boot,                                           /* boot */
    &dk_attach,                                         /* attach */
    &dk_detach,                                         /* detach */
    &dk_dib,                                            /* ctxt -> DIB */
    DEV_DISABLE | DEV_DEBUG,                            /* flags */
    0,                                                  /* dctrl */
    dk_debug                                            /* debflags */
};

/* Map device address to unit number, -1 if not found */

static int dk_dev_to_unit(uint32 dev)
{
int i;

for (i = 0; i < DK_NUMDR; i++) {
    if (dk_drv[i].devaddr == dev)
        return i;
    }
return -1;
}

/* Return sector size in bytes from N-field encoding */

static int dk_sector_size(uint8 nfield)
{
switch (nfield) {
    case DK_NFIELD_128:     return DK_SEC128;
    case DK_NFIELD_256:     return DK_SEC256;
    case DK_NFIELD_512:     return DK_SEC512;
    default:                return 0;
    }
}

/* Return sectors per track from N-field encoding */

static int dk_sectors_per_track(uint8 nfield)
{
switch (nfield) {
    case DK_NFIELD_128:     return DK_SPT128;
    case DK_NFIELD_256:     return DK_SPT256;
    case DK_NFIELD_512:     return DK_SPT512;
    default:                return 0;
    }
}

/* Raise interrupt on the drive's configured level — GA34-0024 p.4-19 */

static void dk_raise_interrupt(int unit, uint32 cc)
{
DK_DRIVE *drv = &dk_drv[unit];

drv->busy = 0;
if (drv->armed) {
    uint32 da = drv->devaddr;
    dev_int[da].pending = 1;
    dev_int[da].level = drv->int_level;
    dev_int[da].cc = cc;
    dev_int[da].devaddr = da;
    /* IIB per GA34-0152 p.3-6: CC2/CC6 = ISB, CC3/CC7 = 0, CC0 = 0 */
    dev_int[da].iib = (cc == 2) ? drv->isb : 0;
    io_set_int(drv->int_level);
    sim_debug(DBG_INT, &dk_dev, "DK%d: interrupt level=%d cc=%d isb=%02X\n",
              unit, drv->int_level, cc, drv->isb);
    }
}

/* DK I/O handler — called by CPU IO instruction dispatch.
   dev = actual device address, cmd = 8-bit command byte, data = IDCB word 1.
   Returns 3-bit condition code (0-7).
   See GA34-0024 Chapter 4 for command descriptions. */

uint32 dk_io(uint32 dev, uint32 cmd, uint16 *data)
{
int unit;
DK_DRIVE *drv;
uint32 i;

unit = dk_dev_to_unit(dev);
if (unit < 0)
    return IOCC_NOT_ATTACHED;
if (dk_unit[unit].flags & UNIT_DIS)                     /* drive not installed */
    return IOCC_NOT_ATTACHED;

drv = &dk_drv[unit];

switch (cmd) {

case 0x20:                                              /* Read Device ID — GA34-0024 p.4-4 */
    *data = DK_DEVID;
    sim_debug(DBG_CMD, &dk_dev, "DK%d: Read ID -> 0x%04X\n", unit, DK_DEVID);
    return IOCC_SATISFACTORY;

case 0x60:                                              /* Prepare — GA34-0024 p.4-3 */
    drv->int_level = IO_PREP_LEVEL(*data);
    if (IO_PREP_IENABLE(*data))
        drv->armed = 1;
    else
        drv->armed = 0;
    sim_debug(DBG_CMD, &dk_dev, "DK%d: Prepare level=%d armed=%d\n",
              unit, drv->int_level, drv->armed);
    return IOCC_SATISFACTORY;

case 0x6F:                                              /* Device Reset — GA34-0024 p.4-4 */
    /* Resets all pending interrupts and status conditions.
       Does NOT reset: device ID, device address, prepare register.
       See GA34-0024 p.4-20 (Resets section) */
    drv->busy = 0;
    drv->isb = 0;
    drv->css_word0 = 0;
    drv->css_word1 = 0;
    drv->css_word2 = 0;
    drv->css_word3 = 0;
    sim_cancel(&dk_unit[unit]);
    dev_int[drv->devaddr].pending = 0;
    recompute_int_level(drv->int_level);
    sim_debug(DBG_CMD, &dk_dev, "DK%d: Device Reset\n", unit);
    return IOCC_SATISFACTORY;

case 0x70:                                              /* Start — GA34-0024 p.4-9 */
    if (!(dk_unit[unit].flags & UNIT_ATT)) {
        sim_debug(DBG_CMD, &dk_dev, "DK%d: Start rejected (not attached)\n", unit);
        return IOCC_CMD_REJECT;                         /* no disk image attached */
        }
    if (drv->busy)
        return IOCC_BUSY;
    /* Fetch 8-word DCB using cycle-steal address key 0 — GA34-0152 p.4-17 */
    drv->dcb_addr = *data;
    if (drv->dcb_addr & 1) {                            /* odd DCB address */
        drv->isb = ISB_DELAYED_REJECT;
        dk_raise_interrupt(unit, 2);
        return IOCC_SATISFACTORY;                       /* accepted then fails async */
        }
    for (i = 0; i < 8; i++) {
        uint16 la = (uint16)(drv->dcb_addr + i * 2);
        uint32 pa = xlat_io(la, 0);
        if (xlat_fault) {
            xlat_fault = 0;
            drv->isb = ISB_INV_STORAGE | ISB_STATUS_AVAIL;
            dk_raise_interrupt(unit, 2);
            return IOCC_SATISFACTORY;
            }
        drv->dcb[i] = (uint16)((M[pa & PAMASK] << 8) | M[(pa + 1) & PAMASK]);
        }
    drv->dcb_op = drv->dcb[0] & 0xFF;                  /* modifier = low byte of word 0 */
    drv->busy = 1;
    drv->isb = 0;
    drv->css_word0 = 0;
    drv->css_word1 = 0;
    drv->css_word2 = 0;
    drv->css_word3 = 0;
    sim_debug(DBG_CMD, &dk_dev, "DK%d: Start DCB@%04X mod=%02X w0=%04X w1=%04X w3=%04X w4=%04X w5=%04X w6=%04X w7=%04X\n",
              unit, drv->dcb_addr, drv->dcb_op,
              drv->dcb[0], drv->dcb[1], drv->dcb[3], drv->dcb[4],
              drv->dcb[5], drv->dcb[6], drv->dcb[7]);
    /* Schedule service based on operation type */
    switch (drv->dcb_op) {
        case DK_OP_SEEK_RCL:
            sim_activate(&dk_unit[unit], DK_RECAL_TIME / 10);
            break;
        case DK_OP_SEEK:
            sim_activate(&dk_unit[unit], DK_SEEK_TIME / 10);
            break;
        default:
            sim_activate(&dk_unit[unit], DK_SECTOR_TIME / 10);
            break;
        }
    return IOCC_SATISFACTORY;

case 0x7D:                                              /* Start Diagnostic - SY34-0044-1 p.4-16 */
case 0x7F:                                              /* Start CSS — GA34-0024 p.4-15 */
    if (drv->busy)
        return IOCC_BUSY;
    /* Fetch DCB using key 0 — GA34-0152 p.4-17 */
    drv->dcb_addr = *data;
    if (drv->dcb_addr & 1) {
        drv->isb = ISB_DELAYED_REJECT;
        dk_raise_interrupt(unit, 2);
        return IOCC_SATISFACTORY;
        }
    for (i = 0; i < 8; i++) {
        uint16 la = (uint16)(drv->dcb_addr + i * 2);
        uint32 pa = xlat_io(la, 0);
        if (xlat_fault) {
            xlat_fault = 0;
            drv->isb = ISB_INV_STORAGE | ISB_STATUS_AVAIL;
            dk_raise_interrupt(unit, 2);
            return IOCC_SATISFACTORY;
            }
        drv->dcb[i] = (uint16)((M[pa & PAMASK] << 8) | M[(pa + 1) & PAMASK]);
        }
    drv->dcb_op = (cmd == 0x7D) ? DK_OP_DIAG : DK_OP_SCSS;
    if (cmd == 0x7D)                                    /* new operation: clear old status */
        drv->isb = 0;
    sim_debug(DBG_CMD, &dk_dev, "DK%d: Start %s DCB@%04X w6=%04X w7=%04X\n", unit,
              (cmd == 0x7D) ? "Diagnostic" : "CSS", drv->dcb_addr, drv->dcb[6], drv->dcb[7]);
    drv->busy = 1;
    sim_activate(&dk_unit[unit], DK_SCSS_TIME);
    return IOCC_SATISFACTORY;

case 0xF0:                                              /* Halt I/O — GA34-0024 p.4-20 */
    if (drv->busy) {
        sim_cancel(&dk_unit[unit]);
        drv->busy = 0;
        }
    sim_debug(DBG_CMD, &dk_dev, "DK%d: Halt I/O\n", unit);
    return IOCC_SATISFACTORY;

default:
    sim_debug(DBG_CMD, &dk_dev, "DK%d: Unknown cmd=%02X -> reject\n", unit, cmd);
    return IOCC_CMD_REJECT;
    }
}

/* Cycle-steal n bytes between buf and main storage, using the device's address
   key (DCB word 0 bits 5-7) and the I/O segmentation registers, never the keys
   of the running program - GA34-0152 p.5-7.  On an invalid address, reports it
   and returns FALSE. */

static t_bool dk_dma(int unit, uint32 laddr, uint32 key, uint8 *buf, uint32 n, t_bool store)
{
uint32 i, pa;

for (i = 0; i < n; i++) {
    pa = xlat_io((uint16)(laddr + i), key);
    if (xlat_fault) {
        xlat_fault = 0;
        dk_drv[unit].isb = ISB_INV_STORAGE | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return FALSE;
        }
    pa &= PAMASK;
    if (store) {
        M[pa] = buf[i];
        MC_CLEAR(pa);
        }
    else
        buf[i] = M[pa];
    }
return TRUE;
}

/* Execute SCSS — transfer status words to memory.
   GA34-0024 p.4-15: byte count must be 0x0004 or 0x0008. */

static void dk_do_scss(int unit)
{
DK_DRIVE *drv = &dk_drv[unit];
uint16 byte_count = drv->dcb[6];
uint16 data_addr = drv->dcb[7];
uint16 css[4];
uint8 buf[8];
uint32 i;

if (byte_count != 0x0004 && byte_count != 0x0008) {
    drv->isb = ISB_DCB_SPEC_CHK;
    dk_raise_interrupt(unit, 2);
    return;
    }
if (data_addr & 1) {
    drv->isb = ISB_DCB_SPEC_CHK;
    dk_raise_interrupt(unit, 2);
    return;
    }

/* Transfer CSS words 0-1 (always), 2-3 (if byte count = 8) */
css[0] = drv->css_word0;
css[1] = drv->css_word1;
css[2] = drv->css_word2;
css[3] = drv->css_word3;
for (i = 0; i < byte_count; i++)
    buf[i] = (uint8)((i & 1) ? css[i / 2] : (css[i / 2] >> 8));
if (!dk_dma(unit, data_addr, DCB_ADDR_KEY(drv->dcb[0]), buf, byte_count, TRUE))
    return;
dk_raise_interrupt(unit, 3);                            /* device end */
}

/* Execute Start Diagnostic - transfer the attachment's self-test results.
   SY34-0044-1 p.4-16.  The simulated attachment is always healthy. */

static void dk_do_diag(int unit)
{
DK_DRIVE *drv = &dk_drv[unit];
uint32 key = DCB_ADDR_KEY(drv->dcb[0]);
uint16 byte_count = drv->dcb[6];
uint16 data_addr = drv->dcb[7];
uint16 result[DK_DIAG_BYTES / 2];
uint32 i;

if ((byte_count & 1) || (byte_count == 0) || (byte_count > DK_DIAG_BYTES) ||
    (data_addr & 1)) {
    drv->isb = ISB_DCB_SPEC_CHK;
    dk_raise_interrupt(unit, 2);
    return;
    }
result[0] = DK_DIAG_CKSUM1;                             /* words 1-2: ROS module 1 */
result[1] = DK_DIAG_CKSUM1 ^ WMASK;
result[2] = DK_DIAG_CKSUM2;                             /* words 3-4: ROS module 2 */
result[3] = DK_DIAG_CKSUM2 ^ WMASK;
result[4] = DK_DIAG_INDEX;                              /* word 5: index pulse count */
result[5] = 0;                                          /* word 6: no echo-check errors */
result[6] = DK_DIAG_WRAP;                               /* word 7: data wrap */
for (i = 0; i < byte_count; i++) {
    uint32 pa = xlat_io((uint16)(data_addr + i), key);
    if (xlat_fault) {
        xlat_fault = 0;
        drv->isb = ISB_INV_STORAGE | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    M[pa & PAMASK] = (uint8)((i & 1) ? result[i / 2] : (result[i / 2] >> 8));
    MC_CLEAR(pa & PAMASK);
    }
dk_raise_interrupt(unit, 3);                            /* device end */
}

/* Execute a DCB operation — called from dk_svc.
   Handles Seek, Seek Recal, Read Data, Write Data, Read Verify,
   Read Sector ID, Format Track.
   See GA34-0024 Chapter 4 for each operation. */

static void dk_do_operation(int unit)
{
DK_DRIVE *drv = &dk_drv[unit];
UNIT *uptr = &dk_unit[unit];
uint8 modifier = drv->dcb_op;
uint16 ctrl_word = drv->dcb[0];
uint16 seek_ctrl = drv->dcb[1];
uint8 nfield = (drv->dcb[3] >> 8) & 0xFF;
uint8 cyl = drv->dcb[3] & 0xFF;
uint8 head = (drv->dcb[4] >> 8) & 0xFF;
uint8 sector = drv->dcb[4] & 0xFF;
uint16 chain_addr = drv->dcb[5];
uint16 byte_count = drv->dcb[6];
uint16 data_addr = drv->dcb[7];
int secsize, spt;
uint32 flags, rwlen;
uint8 buf[512];
uint32 bytes_done, sec_bytes;
uint32 cur_sector;
int32 seek_diff;
uint32 i;
uint32 dcb_key = DCB_ADDR_KEY(ctrl_word);                /* cycle-steal address key */
t_stat r;

switch (modifier) {

case DK_OP_SEEK_RCL:                                    /* Seek Recalibrate — GA34-0024 p.4-10 */
    drv->cylinder = 0;
    drv->head = 0;
    sim_debug(DBG_CMD, &dk_dev, "DK%d: Seek Recalibrate\n", unit);
    dk_raise_interrupt(unit, 3);                        /* device end */
    return;

case DK_OP_SEEK:                                        /* Seek — GA34-0024 p.4-10 */
    /* Seek direction: bit 4 of seek_ctrl (0x0800)
       0 = increase cyl# (toward center), 1 = decrease cyl# (toward edge) */
    seek_diff = seek_ctrl & 0xFF;                       /* bits 8-15: seek difference */
    if (seek_ctrl & 0x0800)                             /* bit 4: direction */
        seek_diff = -seek_diff;                         /* decrease cylinder */
    drv->cylinder = (uint8)((int32)drv->cylinder + seek_diff);
    if (drv->cylinder >= DK_MAX_CYL)
        drv->cylinder = DK_MAX_CYL - 1;                /* clamp (A9 note) */
    drv->head = head & 0x01;
    sim_debug(DBG_CMD, &dk_dev, "DK%d: Seek -> cyl=%d head=%d\n",
              unit, drv->cylinder, drv->head);
    dk_raise_interrupt(unit, 3);                        /* device end */
    return;

case DK_OP_READ:                                        /* Read Data — GA34-0024 p.4-13 */
    secsize = dk_sector_size(nfield);
    spt = dk_sectors_per_track(nfield);
    if (secsize == 0 || spt == 0) {                     /* invalid N-field */
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    if (cyl >= DK_MAX_CYL) {                            /* invalid cylinder */
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    if (sector < 1 || sector > (uint8)spt) {            /* invalid sector */
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    if ((byte_count & 1) || byte_count == 0) {          /* odd or zero byte count */
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    if (data_addr & 1) {                                /* odd data address */
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    if (!(ctrl_word & DCB_INPUT)) {                     /* input flag must be set for read */
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    sim_debug(DBG_IO, &dk_dev, "DK%d: Read cyl=%d head=%d sec=%d count=%d addr=%04X key=%d\n",
              unit, cyl, head, sector, byte_count, data_addr, dcb_key);

    /* Read sectors and transfer to memory via cycle-steal DMA.
       The DCB address key (bits 5-7 of control word) specifies the
       storage key used for address translation — GA34-0152 p.4-17.
       Multi-track: advance head/cylinder at end-of-track. */
    bytes_done = 0;
    cur_sector = sector;
    while (bytes_done < byte_count) {
        if (cur_sector > (uint32)spt) {                 /* end of track */
            drv->css_word1 |= CSS1_END_OF_TRACK;
            head++;
            if (head >= DK_MAX_HEAD) {                  /* both heads done */
                head = 0;
                cyl++;
                if (cyl >= DK_MAX_CYL)                  /* end of media */
                    break;
                }
            cur_sector = 1;
            continue;
            }
        r = sectRead(drv->imd, cyl, head, cur_sector, buf, secsize, &flags, &rwlen);
        if (r != SCPE_OK || rwlen == 0) {
            drv->css_word1 |= CSS1_NO_RECORD;
            drv->isb = ISB_STATUS_AVAIL;
            dk_raise_interrupt(unit, 2);
            return;
            }
        /* Transfer min(remaining, sector_size) bytes to memory */
        sec_bytes = byte_count - bytes_done;
        if (sec_bytes > (uint32)secsize)
            sec_bytes = secsize;
        for (i = 0; i < sec_bytes; i++) {
            uint16 la = (uint16)(data_addr + bytes_done + i);
            uint32 pa = xlat_io(la, dcb_key);
            if (xlat_fault) {
                xlat_fault = 0;
                drv->isb = ISB_INV_STORAGE | ISB_STATUS_AVAIL;
                dk_raise_interrupt(unit, 2);
                return;
                }
            if (watch_addr != 0xFFFFFFFF && (pa & PAMASK) == watch_addr)
                sim_printf("DK-DMA-WATCH: pa=%06X val=%02X la=%04X key=%d pc=%04X\n",
                    pa & PAMASK, buf[i] & 0xFF, la, dcb_key, cpu_last_pc);
            M[pa & PAMASK] = (uint8)(buf[i] & BMASK);
            MC_CLEAR(pa & PAMASK);
            }
        bytes_done += sec_bytes;
        drv->css_word0 = (data_addr + bytes_done) & 0xFFFF;    /* residual address (logical) */
        /* Control AM stops multi-sector read — GA34-0024 p.4-13:
           "When a control AM is detected, the diskette unit reads data until
           the end of the sector containing the control AM, ends the operation,
           and requests an interrupt." */
        if (flags & IMD_DISK_IO_DELETED_ADDR_MARK) {
            drv->css_word1 |= CSS1_CONTROL_AM;
            drv->css_word2 = (nfield << 8) | cyl;
            drv->css_word3 = (head << 8) | cur_sector;
            drv->isb = ISB_STATUS_AVAIL;
            sim_debug(DBG_IO, &dk_dev, "DK%d: Control AM at cyl=%d head=%d sec=%d, stopping read\n",
                      unit, cyl, head, cur_sector);
            dk_raise_interrupt(unit, 2);                        /* exception */
            return;
            }
        cur_sector++;
        }
    /* Save search argument in CSS words 2-3 for error reporting */
    drv->css_word2 = (nfield << 8) | cyl;
    drv->css_word3 = (head << 8) | (cur_sector > sector ? cur_sector - 1 : sector);
    dk_raise_interrupt(unit, 3);                        /* device end */
    return;

case DK_OP_WR_DATA:                                     /* Write Data / Data AM — GA34-0024 p.4-11 */
case DK_OP_WR_CTL:                                      /* Write Data / Control AM — GA34-0024 p.4-12 */
    secsize = dk_sector_size(nfield);
    spt = dk_sectors_per_track(nfield);
    if (secsize == 0 || spt == 0) {
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    if (cyl >= DK_MAX_CYL) {
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    if (sector < 1 || sector > (uint8)spt) {
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    if ((byte_count & 1) || byte_count == 0) {
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    if (data_addr & 1) {
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    if (ctrl_word & DCB_INPUT) {                        /* input flag must be clear for write */
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    sim_debug(DBG_IO, &dk_dev, "DK%d: Write mod=%02X cyl=%d head=%d sec=%d count=%d addr=%04X\n",
              unit, modifier, cyl, head, sector, byte_count, data_addr);
    if (dk_unit[unit].flags & UNIT_RO) {                /* write-locked */
        drv->css_word1 |= CSS1_DATA_CHECK;
        drv->isb = ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }

    /* Read from memory and write to sectors.
       Multi-track: advance head/cylinder at end-of-track. */
    bytes_done = 0;
    cur_sector = sector;
    while (bytes_done < byte_count) {
        if (cur_sector > (uint32)spt) {
            drv->css_word1 |= CSS1_END_OF_TRACK;
            head++;
            if (head >= DK_MAX_HEAD) {
                head = 0;
                cyl++;
                if (cyl >= DK_MAX_CYL)
                    break;
                }
            cur_sector = 1;
            continue;
            }
        /* Fill buffer: data from memory, pad with zeros */
        memset(buf, 0, secsize);
        sec_bytes = byte_count - bytes_done;
        if (sec_bytes > (uint32)secsize)
            sec_bytes = secsize;
        if (!dk_dma(unit, data_addr + bytes_done, dcb_key, buf, sec_bytes, FALSE))
            return;
        r = sectWrite(drv->imd, cyl, head, cur_sector, buf, secsize, &flags, &rwlen);
        if (r != SCPE_OK) {
            drv->css_word1 |= CSS1_DATA_CHECK;
            drv->isb = ISB_STATUS_AVAIL;
            dk_raise_interrupt(unit, 2);
            return;
            }
        bytes_done += sec_bytes;
        drv->css_word0 = (data_addr + bytes_done) & AMASK;
        cur_sector++;
        }
    drv->css_word2 = (nfield << 8) | cyl;
    drv->css_word3 = (head << 8) | (cur_sector > sector ? cur_sector - 1 : sector);
    dk_raise_interrupt(unit, 3);
    return;

case DK_OP_RD_VERIFY:                                   /* Read Verify — GA34-0024 p.4-12 */
    secsize = dk_sector_size(nfield);
    spt = dk_sectors_per_track(nfield);
    if (secsize == 0 || spt == 0) {
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    if (cyl >= DK_MAX_CYL || sector < 1 || sector > (uint8)spt) {
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    if ((byte_count & 1) || byte_count == 0) {
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    /* Read and verify CRC (simulated: just read each sector, no transfer).
       Multi-track: advance head/cylinder at end-of-track. */
    bytes_done = 0;
    cur_sector = sector;
    while (bytes_done < byte_count) {
        if (cur_sector > (uint32)spt) {
            drv->css_word1 |= CSS1_END_OF_TRACK;
            head++;
            if (head >= DK_MAX_HEAD) {
                head = 0;
                cyl++;
                if (cyl >= DK_MAX_CYL)
                    break;
                }
            cur_sector = 1;
            continue;
            }
        r = sectRead(drv->imd, cyl, head, cur_sector, buf, secsize, &flags, &rwlen);
        if (r != SCPE_OK || rwlen == 0) {
            drv->css_word1 |= CSS1_DATA_CHECK;
            drv->isb = ISB_STATUS_AVAIL;
            dk_raise_interrupt(unit, 2);
            return;
            }
        if (flags & IMD_DISK_IO_ERROR_CRC) {
            drv->css_word1 |= CSS1_DATA_CHECK;
            drv->isb = ISB_STATUS_AVAIL;
            dk_raise_interrupt(unit, 2);
            return;
            }
        sec_bytes = byte_count - bytes_done;
        if (sec_bytes > (uint32)secsize)
            sec_bytes = secsize;
        bytes_done += sec_bytes;
        cur_sector++;
        }
    dk_raise_interrupt(unit, 3);
    return;

case DK_OP_RD_SECID:                                    /* Read Sector ID — GA34-0024 p.4-13 */
    if (byte_count != 0x0004) {
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    if (data_addr & 1) {
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    /* Return N, C, H, R of current position.
       GA34-0024 p.4-13 note: the N-byte on the diskette (01 = 256 bytes) has
       its nibbles interchanged before it is stored.  DK_NFIELD_xxx is already
       in that form, the same as DCB word 3.
       We report current cylinder/head and sector 1 as a reasonable default. */
    {
    uint8 cur_nfield = DK_NFIELD_128;                   /* assume 128-byte (IPL track) */

    /* Try to detect actual sector size from IMD track info */
    if (drv->imd != NULL) {
        TRACK_INFO *ti = &drv->imd->track[drv->cylinder][drv->head];
        if (ti->nsects > 0) {
            switch (ti->sectsize) {
                case 128:  cur_nfield = DK_NFIELD_128; break;
                case 256:  cur_nfield = DK_NFIELD_256; break;
                case 512:  cur_nfield = DK_NFIELD_512; break;
                default:   cur_nfield = DK_NFIELD_128; break;
                }
            }
        }
    /* Write 4 bytes: N, C, H, R */
    buf[0] = cur_nfield;
    buf[1] = drv->cylinder;
    buf[2] = drv->head;
    buf[3] = 1;                                         /* first sector on track */
    if (!dk_dma(unit, data_addr, dcb_key, buf, 4, TRUE))
        return;
    }
    dk_raise_interrupt(unit, 3);
    return;

case DK_OP_FORMAT:                                      /* Format Track — GA34-0024 p.4-14 */
    if (dk_unit[unit].flags & UNIT_RO) {
        drv->css_word1 |= CSS1_DATA_CHECK;
        drv->isb = ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    if (cyl >= DK_MAX_CYL) {
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    {
    uint16 fmt_data = drv->dcb[2];                      /* format data word */
    uint8 mode;
    uint8 smap[26];

    secsize = dk_sector_size(nfield);
    spt = dk_sectors_per_track(nfield);
    if (nfield == DK_NFIELD_DEF) {                      /* defective track marker */
        secsize = DK_SEC128;
        spt = DK_SPT128;
        }
    else if (secsize == 0 || spt == 0) {
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    /* Build sector map (1-based sector IDs) */
    for (i = 0; i < (uint32)spt; i++)
        smap[i] = i + 1;
    /* Use MFM 250K as default diskette mode */
    mode = IMD_MODE_250K_MFM;
    /* Fill each sector with the format data word */
    r = trackWrite(drv->imd, cyl, head, spt, secsize,
                   smap, mode, (uint8)(fmt_data >> 8), &flags);
    if (r != SCPE_OK) {
        drv->css_word1 |= CSS1_DATA_CHECK;
        drv->isb = ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    }
    dk_raise_interrupt(unit, 3);
    return;

case 0x0D:                                              /* Undocumented Read variant — EDX boot uses this */
    /* DCB: modifier=0x0D, no input flag, search args all zero.
       Reads from current drive position (ignoring DCB search args).
       Detects sector size from actual track format. */
    cyl = drv->cylinder;
    head = drv->head;
    /* Detect sector size from IMD track info at current position */
    if (drv->imd != NULL) {
        TRACK_INFO *ti = &drv->imd->track[cyl][head];
        if (ti->nsects > 0) {
            switch (ti->sectsize) {
                case 128: nfield = DK_NFIELD_128; break;
                case 256: nfield = DK_NFIELD_256; break;
                case 512: nfield = DK_NFIELD_512; break;
                default:  nfield = DK_NFIELD_128; break;
                }
            }
        }
    secsize = dk_sector_size(nfield);
    spt = dk_sectors_per_track(nfield);
    if (secsize == 0 || spt == 0) {
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return;
        }
    sector = 1;                                         /* start at first sector */
    bytes_done = 0;
    cur_sector = sector;
    while (bytes_done < byte_count) {
        if (cur_sector > (uint32)spt) {
            drv->css_word1 |= CSS1_END_OF_TRACK;
            head++;
            if (head >= DK_MAX_HEAD) {
                head = 0;
                cyl++;
                if (cyl >= DK_MAX_CYL)
                    break;
                }
            cur_sector = 1;
            continue;
            }
        r = sectRead(drv->imd, cyl, head, cur_sector, buf, secsize, &flags, &rwlen);
        if (r != SCPE_OK || rwlen == 0) {
            drv->css_word1 |= CSS1_NO_RECORD;
            drv->isb = ISB_STATUS_AVAIL;
            dk_raise_interrupt(unit, 2);
            return;
            }
        sec_bytes = byte_count - bytes_done;
        if (sec_bytes > (uint32)secsize)
            sec_bytes = secsize;
        for (i = 0; i < sec_bytes; i++) {
            uint16 la = (uint16)(data_addr + bytes_done + i);
            uint32 pa = xlat_io(la, dcb_key);
            if (xlat_fault) {
                xlat_fault = 0;
                drv->isb = ISB_INV_STORAGE | ISB_STATUS_AVAIL;
                dk_raise_interrupt(unit, 2);
                return;
                }
            M[pa & PAMASK] = (uint8)(buf[i] & BMASK);
            MC_CLEAR(pa & PAMASK);
            }
        bytes_done += sec_bytes;
        drv->css_word0 = (data_addr + bytes_done) & 0xFFFF;
        cur_sector++;
        }
    drv->css_word2 = (nfield << 8) | cyl;
    drv->css_word3 = (head << 8) | (cur_sector > sector ? cur_sector - 1 : sector);
    dk_raise_interrupt(unit, 3);
    return;

default:                                                /* unknown modifier */
    drv->isb = ISB_DELAYED_REJECT;
    dk_raise_interrupt(unit, 2);
    return;
    }
}

/* Service routine — fires after simulated delay */

t_stat dk_svc(UNIT *uptr)
{
int unit = (int)(uptr - dk_unit);
DK_DRIVE *drv = &dk_drv[unit];

if (drv->dcb_op == DK_OP_SCSS) {
    dk_do_scss(unit);
    return SCPE_OK;
    }
if (drv->dcb_op == DK_OP_DIAG) {
    dk_do_diag(unit);
    return SCPE_OK;
    }

/* Execute the DCB operation */
dk_do_operation(unit);

/* Check for DCB command chaining — GA34-0024 p.4-8
   Chaining suppresses the intermediate interrupt: the device continues
   to the next DCB without notifying the CPU.  Only the final operation
   in the chain (or an error) raises an interrupt. */
if ((drv->dcb[0] & DCB_CHAIN) && drv->isb == 0) {
    uint16 chain_addr = drv->dcb[5];
    uint32 i;

    /* Suppress the device-end interrupt raised by the just-completed operation */
    dev_int[drv->devaddr].pending = 0;
    recompute_int_level(drv->int_level);

    if (chain_addr & 1) {                               /* odd chain address */
        drv->isb = ISB_DCB_SPEC_CHK | ISB_STATUS_AVAIL;
        dk_raise_interrupt(unit, 2);
        return SCPE_OK;
        }
    /* Fetch next DCB using cycle-steal address key 0 — GA34-0152 p.4-17 */
    drv->dcb_addr = chain_addr;
    for (i = 0; i < 8; i++) {
        uint16 la = (uint16)(drv->dcb_addr + i * 2);
        uint32 pa = xlat_io(la, 0);
        if (xlat_fault) {
            xlat_fault = 0;
            drv->isb = ISB_INV_STORAGE | ISB_STATUS_AVAIL;
            dk_raise_interrupt(unit, 2);
            return SCPE_OK;
            }
        drv->dcb[i] = (uint16)((M[pa & PAMASK] << 8) | M[(pa + 1) & PAMASK]);
        }
    drv->dcb_op = drv->dcb[0] & 0xFF;
    drv->busy = 1;                                      /* still busy */
    sim_debug(DBG_CMD, &dk_dev, "DK%d: Chain DCB@%04X mod=%02X w0=%04X w1=%04X w3=%04X w4=%04X w5=%04X w6=%04X w7=%04X\n",
              unit, drv->dcb_addr, drv->dcb_op,
              drv->dcb[0], drv->dcb[1], drv->dcb[3], drv->dcb[4],
              drv->dcb[5], drv->dcb[6], drv->dcb[7]);
    /* Schedule next operation */
    switch (drv->dcb_op) {
        case DK_OP_SEEK_RCL:
            sim_activate(uptr, DK_RECAL_TIME / 10);
            break;
        case DK_OP_SEEK:
            sim_activate(uptr, DK_SEEK_TIME / 10);
            break;
        default:
            sim_activate(uptr, DK_SECTOR_TIME / 10);
            break;
        }
    return SCPE_OK;
    }

return SCPE_OK;
}

/* Reset */

t_stat dk_reset(DEVICE *dptr)
{
int i;

for (i = 0; i < DK_NUMDR; i++) {
    if (dk_drv[i].devaddr == 0)
        dk_drv[i].devaddr = DK_BASE + i;               /* default addresses */
    dk_drv[i].busy = 0;
    dk_drv[i].isb = 0;
    dk_drv[i].css_word0 = 0;
    dk_drv[i].css_word1 = 0;
    dk_drv[i].css_word2 = 0;
    dk_drv[i].css_word3 = 0;
    dk_drv[i].cylinder = 0;
    dk_drv[i].head = 0;
    sim_cancel(&dk_unit[i]);
    }
/* Update the DIB to reflect current addresses.
   The DIB base/ndev is used by the CPU init_dev_tab() to populate dev_tab[].
   Since our drives may have non-contiguous addresses, we set the DIB to cover
   the range from min to max address. */
dk_dib.dno = dk_drv[0].devaddr;
dk_dib.ndev = 0;
for (i = 0; i < DK_NUMDR; i++) {
    uint32 da = dk_drv[i].devaddr;
    if (da < dk_dib.dno)
        dk_dib.dno = da;
    if (da - dk_dib.dno + 1 > dk_dib.ndev)
        dk_dib.ndev = da - dk_dib.dno + 1;
    }
return SCPE_OK;
}

/* Attach — open IMD image file */

t_stat dk_attach(UNIT *uptr, CONST char *cptr)
{
t_stat r;
int unit = (int)(uptr - dk_unit);

r = attach_unit(uptr, cptr);
if (r != SCPE_OK)
    return r;
dk_drv[unit].imd = diskOpenEx(uptr->fileref, 0, &dk_dev, 0, 0);
if (dk_drv[unit].imd == NULL) {
    detach_unit(uptr);
    return SCPE_OPENERR;
    }
dk_drv[unit].cylinder = 0;
dk_drv[unit].head = 0;

/* If the drive is prepared (armed) and not busy, post an attention
   interrupt (CC=4) to signal that the drive has become ready.
   GA34-0024 p.3-20: attention sent when drive becomes 'ready'. */
if (dk_drv[unit].armed && !dk_drv[unit].busy) {
    dk_raise_interrupt(unit, 4);
    sim_debug(DBG_INT, &dk_dev, "DK%d: Attention (media inserted)\n", unit);
    }

return SCPE_OK;
}

/* Detach — close IMD image file */

t_stat dk_detach(UNIT *uptr)
{
int unit = (int)(uptr - dk_unit);

if (dk_drv[unit].imd) {
    diskClose(&dk_drv[unit].imd);
    dk_drv[unit].imd = NULL;
    }
dk_drv[unit].busy = 0;
sim_cancel(uptr);
return detach_unit(uptr);
}

/* Set device address (per-unit) */

t_stat dk_set_devaddr(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
int unit = (int)(uptr - dk_unit);
uint32 da;
t_stat r;

if (cptr == NULL)
    return SCPE_ARG;
da = (uint32)get_uint(cptr, 16, DEV_MAX, &r);
if (r != SCPE_OK)
    return r;
dk_drv[unit].devaddr = da;
dk_reset(&dk_dev);                                      /* update DIB */
return SCPE_OK;
}

/* Show device address */

t_stat dk_show_devaddr(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
int unit = (int)(uptr - dk_unit);

fprintf(st, "DEVADDR=%02X", dk_drv[unit].devaddr);
return SCPE_OK;
}

/* IPL boot routine — GA34-0024 p.4-20, GA34-0152 pages 2-33, 2-34
   1. System reset
   2. Seek recalibrate to cyl 0, head 0
   3. Read 256 bytes from sectors 1-2 (128-byte format) to address 0x0000.
      If bytes 255-256 are X'83C4', also read sectors 3-26 (extended IPL,
      used by diagnostic diskettes - SY34-0044-1, "IPL")
   4. Set up CPU state:
      - Supervisor state, level 0
      - Summary mask enabled, all level masks enabled
      - AKR[0] = 0
      - IAR[0] = 0
   5. Post device-end interrupt (CC=3) on level 0 with devaddr in R7 bits 8-15 */

extern DEVICE cpu_dev;
extern t_stat cpu_reset(DEVICE *dptr);
extern uint16 IAR[];
extern uint16 LSR[];
extern uint16 AKR[];
extern uint16 R[][8];
extern uint8  mask_reg;
extern uint32 current_level;

t_stat dk_boot(int32 unitno, DEVICE *dptr)
{
UNIT *uptr = &dptr->units[unitno];
DK_DRIVE *drv = &dk_drv[unitno];
uint8 buf[DK_SPT128 * DK_SEC128];
uint32 flags, readlen, i;
uint32 nsect = DK_IPL_SECTORS;
t_stat r;

if (!(uptr->flags & UNIT_ATT))
    return SCPE_UNATT;
if (drv->imd == NULL)
    return SCPE_UNATT;

/* 1. System reset */
cpu_reset(&cpu_dev);

/* 2. Seek recalibrate */
drv->cylinder = 0;
drv->head = 0;

/* 3. Read 256 bytes from cyl 0, head 0, sectors 1-2 (128-byte format)
   GA34-0024 p.4-20: byte count 0x0100 (256), first two sectors after index.
   Sectors are 1-based, so sectors 1 and 2. */
for (i = 0; i < nsect; i++) {
    r = sectRead(drv->imd, 0, 0, i + 1, buf + i * 128, 128, &flags, &readlen);
    if (r != SCPE_OK || readlen != 128) {
        return sim_messagef(SCPE_IOERR,
            "DK%d: IPL read error on sector %d\n", unitno, i + 1);
        }
    if ((i == DK_IPL_SECTORS - 1) &&
        (((buf[254] << 8) | buf[255]) == DK_IPL_MARKER)) {
        nsect = DK_SPT128;                              /* extended IPL: rest of the track */
        buf[254] = buf[255] = 0;                        /* marker is stored as zero */
        }
    }

/* Write the IPL record to memory at address 0x0000 */
for (i = 0; i < nsect * DK_SEC128; i++)
    WriteB(i, buf[i]);

/* 4. Set up CPU state — GA34-0152 p.2-34
   In-process must be set so the pending interrupt does NOT dispatch
   until the bootstrap code issues LEX after setting up the DDB vector table. */
IAR[0] = 0;
current_level = 0;
mask_reg = 0x0F;                                        /* all 4 levels enabled */
LSR[0] = LSR_SUPERVISOR | LSR_INPROCESS | LSR_SUMMARYMASK;
AKR[0] = 0;

/* 5. Arm device for interrupts on level 0 — GA34-0152 p.2-34
   The IPL hardware effectively prepares the device for level 0 with
   interrupts enabled. This must persist so subsequent I/O operations
   from the IPL bootstrap code can generate completion interrupts.
   See also p.4-10 (Prepare) and p.4-11 (Device Reset preserves I-bit). */
drv->armed = 1;
drv->int_level = 0;

/* 6. Post device-end interrupt on level 0 — GA34-0152 p.2-34
   "The IPL source has a pending interrupt request on level 0."
   "The device address of the IPL source is set into bits 8-15 of
    register 7 on level 0. Condition code 3, device end, is reported." */
{
uint32 da = drv->devaddr;
dev_int[da].pending = 1;
dev_int[da].level = 0;
dev_int[da].cc = 3;                                     /* device end */
dev_int[da].devaddr = da;
dev_int[da].iib = 0;                                    /* CC3: IIB = 0 */
io_set_int(0);
R[0][7] = (uint16)(da & 0xFF);                         /* devaddr in R7 bits 8-15 */
}

return SCPE_OK;
}
