/* series1_hd.c: IBM Series/1 4967 Fixed Disk Controller (3CA)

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

   IBM 4967 Fixed Disk (3CA model):
     GA34-0227-1 - 4967 Fixed Disk Description

   Geometry (3CA):
   - 1024 cylinders, 14 heads, 49 sectors/track, 512 bytes/sector
   - 2 records/sector (256 bytes/record), 98 records/track, 1372 records/cylinder
   - Total capacity: ~358 MB

   Device addressing: default 0x48, 0x49 for two drives.
   Device ID: 0x3116.

   Command set:
     DPC (immediate, no interrupt):
       Read Device ID (0x20) - returns 0x3116
       Sense Unit Direct (0x54) - returns unit status
       Prepare (0x60) - set interrupt level and I-bit
       Device Reset (0x6F) - reset controls (not prepare register)
       Write Cache Control (0x45) - no-op, returns CC7
       Diagnostics (0x41-0x4F) - no-op, returns CC7

     Cycle steal (DCB-based, raise interrupt):
       Start (0x70) - execute operation per DCB
       Halt I/O (0xF0) - abort current operation

   DCB operations (modifier byte in DCB word 0 bits 8-15):
     0x01 - Recalibrate (physical/CHS)
     0x10 - Read Data (logical/RBA — bit 7 is Invert ECC, not phys/log)
     0x11 - Read Verify (logical/RBA)
     0x14 - Read ID (physical/CHS)
     0x20 - Write Data (logical/RBA)
     0x21 - Write Data + Verify (logical/RBA)
     0x24 - Write Format (physical/CHS — zero-fill track)
     0x30-0x35 - Scan (stub: always report equal)

   Disk image format: raw binary file. fseek/fread/fwrite on uptr->fileref.
     file_offset = ((cyl * 14 + head) * 49 + sector) * 512
*/

#include "series1_defs.h"

extern uint8 M[];
extern DEVICE cpu_dev;
extern t_stat cpu_reset(DEVICE *dptr);
extern uint16 IAR[];
extern uint16 LSR[];
extern uint16 AKR[];
extern uint16 R[][8];
extern uint8  mask_reg;
extern uint32 current_level;

/* Drive parameters — GA34-0227-1 */

#define HD_NUMDR        2                               /* max drives */
#define HD_BASE         0x48                            /* default base address */
#define HD_MAX_CYL      1024                            /* cylinders 0-1023 */
#define HD_MAX_HEAD     14                              /* heads 0-13 */
#define HD_MAX_SEC      49                              /* sectors 0-48 */
#define HD_SEC_SIZE     512                             /* bytes per sector */
#define HD_REC_SIZE     256                             /* bytes per record */
#define HD_REC_PER_SEC  2                               /* records per sector */
#define HD_REC_PER_TRK  (HD_MAX_SEC * HD_REC_PER_SEC)  /* 98 records/track */
#define HD_REC_PER_CYL  (HD_REC_PER_TRK * HD_MAX_HEAD) /* 1372 records/cylinder */
#define HD_DEVID        0x3116                          /* device ID */
#define HD_DISK_SIZE    (HD_MAX_CYL * HD_MAX_HEAD * HD_MAX_SEC * HD_SEC_SIZE)

/* DCB flags (word 0) */

#define HD_DCB_CHAIN    0x8000                          /* bit 0: chaining flag */
#define HD_DCB_SE       0x4000                          /* bit 1: status event (write RSB) */
#define HD_DCB_INPUT    0x2000                          /* bit 2: input flag (read) */

/* DCB modifier codes (word 0 bits 8-15) — GA34-0227-1 */

#define HD_OP_RECAL     0x01                            /* Recalibrate */
/* Read/Write/Verify/Scan are logical operations — w2 is always RBA.
   Bit 7 (0x80) is Invert ECC, NOT a physical/logical selector.
   Physical CHS format applies only to Recalibrate, Read ID, Write Format,
   Write ID, and Read Data Recovery — see GA34-0227 Appendix A. */
#define HD_OP_READ      0x10                            /* Read Data (logical/RBA) */
#define HD_OP_RD_VERIFY 0x11                            /* Read Verify (logical/RBA) */
#define HD_OP_RD_REPEAT 0x12                            /* Read Data Repeat (logical/RBA) */
#define HD_OP_RD_ID     0x14                            /* Read ID (physical/CHS) */
#define HD_OP_RD_DIRECT 0x18                            /* Read Disk Unit Direct (logical/RBA) */
#define HD_OP_RD_RECOV1 0x1E                            /* Read Data Recovery Record 1 (physical/CHS) */
#define HD_OP_RD_RECOV2 0x1F                            /* Read Data Recovery Record 2 (physical/CHS) */
#define HD_OP_WRITE     0x20                            /* Write Data (logical/RBA) */
#define HD_OP_WR_VERIFY 0x21                            /* Write Data + Verify (logical/RBA) */
#define HD_OP_WR_REPEAT 0x22                            /* Write Data Repeat (logical/RBA) */
#define HD_OP_WR_FORMAT 0x24                            /* Write Format (physical/CHS) */
#define HD_OP_WR_ID     0x25                            /* Write ID (physical/CHS) */
#define HD_OP_SCAN_EQ   0x30                            /* Scan Equal */
#define HD_OP_SCAN_NE   0x31                            /* Scan Not Equal */
#define HD_OP_SCAN_HE   0x32                            /* Scan High or Equal */
#define HD_OP_SCAN_HI   0x33                            /* Scan High */
#define HD_OP_SCAN_LE   0x34                            /* Scan Low or Equal */
#define HD_OP_SCAN_LO   0x35                            /* Scan Low */
#define HD_OP_SCAN_ID   0x36                            /* Scan Read Single ID (logical/RBA) */
#define HD_OP_SCAN_ALT  0x37                            /* Scan Alternate IDs (physical/CHS) */
/* Invert ECC variants (bit 7 set) — same operations, same DCB format */
#define HD_OP_READ_I    0x90                            /* Read Data + Invert ECC */
#define HD_OP_RD_VER_I  0x91                            /* Read Verify + Invert ECC */
#define HD_OP_WRITE_I   0xA0                            /* Write Data + Invert ECC */
#define HD_OP_WR_VER_I  0xA1                            /* Write Data + Verify + Invert ECC */
#define HD_OP_WR_FMT_I  0xA4                            /* Write Format + Invert ECC */

/* ISB bit definitions — GA34-0227-1 */

#define HD_ISB_STATUS_AVAIL     0x80                    /* bit 0: status available */
#define HD_ISB_DELAYED_REJECT   0x40                    /* bit 1: delayed command reject */
#define HD_ISB_DCB_SPEC_CHK     0x10                    /* bit 3: DCB specification check */
#define HD_ISB_STORAGE_CHK      0x08                    /* bit 4: storage data check */
#define HD_ISB_INV_STORAGE      0x04                    /* bit 5: invalid storage address */
#define HD_ISB_PROTECT_CHK      0x02                    /* bit 6: protect check */

/* Sense Unit Direct status bits — GA34-0227-1 */

#define HD_SUD_READY            0x8000                  /* bit 0: unit ready */
#define HD_SUD_ON_CYL           0x4000                  /* bit 1: on cylinder */

/* Simulated timing (instruction counts) */

#define HD_SEEK_TIME        200                         /* seek */
#define HD_RECAL_TIME       2000                        /* recalibrate */
#define HD_SECTOR_TIME      50                          /* data transfer */
#define HD_SCSS_TIME        50                          /* SCSS status transfer */
#define HD_CSS_WORDS        14                          /* number of CSS words — GA34-0227 p.2-72 */

/* Debug flags */

#define DBG_CMD         0x0001                          /* command dispatch */
#define DBG_IO          0x0002                          /* data transfer details */
#define DBG_INT         0x0004                          /* interrupt activity */

/* Per-drive state */

typedef struct {
    uint16      cylinder;                               /* current cylinder (0-1023) */
    uint8       head;                                   /* current head (0-13) */
    uint32      armed;                                  /* interrupt enabled */
    uint32      int_level;                              /* assigned interrupt level */
    uint32      busy;                                   /* operation in progress */
    uint16      dcb_addr;                               /* DCB address for current op */
    uint8       dcb_op;                                 /* current DCB operation code */
    uint16      dcb[8];                                 /* cached DCB words */
    uint8       isb;                                    /* interrupt status byte */
    uint8       rsb[6];                                 /* result status bytes */
    uint32      devaddr;                                /* configured device address */
} HD_DRIVE;

static HD_DRIVE hd_drv[HD_NUMDR];

/* Forward declarations */

uint32  hd_io(uint32 dev, uint32 cmd, uint16 *data);
t_stat  hd_svc(UNIT *uptr);
t_stat  hd_reset(DEVICE *dptr);
t_stat  hd_attach(UNIT *uptr, CONST char *cptr);
t_stat  hd_detach(UNIT *uptr);
t_stat  hd_boot(int32 unitno, DEVICE *dptr);
t_stat  hd_set_devaddr(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat  hd_show_devaddr(FILE *st, UNIT *uptr, int32 val, CONST void *desc);

static int  hd_dev_to_unit(uint32 dev);
static void hd_raise_interrupt(int unit, uint32 cc);
static void hd_do_operation(int unit);

/* Units: one per drive */

UNIT hd_unit[HD_NUMDR] = {
    { UDATA(&hd_svc, UNIT_FIX | UNIT_ATTABLE | UNIT_ROABLE, HD_DISK_SIZE) },
    { UDATA(&hd_svc, UNIT_FIX | UNIT_ATTABLE | UNIT_ROABLE, HD_DISK_SIZE) }
};

/* Registers visible to SIMH */

REG hd_reg[] = {
    { DRDATA (CYL0,   hd_drv[0].cylinder, 16), PV_LEFT },
    { DRDATA (CYL1,   hd_drv[1].cylinder, 16), PV_LEFT },
    { DRDATA (HEAD0,  hd_drv[0].head,      4), PV_LEFT },
    { DRDATA (HEAD1,  hd_drv[1].head,      4), PV_LEFT },
    { FLDATA (ARMED0, hd_drv[0].armed,     0) },
    { FLDATA (ARMED1, hd_drv[1].armed,     0) },
    { DRDATA (ILVL0,  hd_drv[0].int_level, 2), PV_LEFT },
    { DRDATA (ILVL1,  hd_drv[1].int_level, 2), PV_LEFT },
    { FLDATA (BUSY0,  hd_drv[0].busy,      0) },
    { FLDATA (BUSY1,  hd_drv[1].busy,      0) },
    { HRDATA (ISB0,   hd_drv[0].isb,       8) },
    { HRDATA (ISB1,   hd_drv[1].isb,       8) },
    { HRDATA (DCBA0,  hd_drv[0].dcb_addr, 16) },
    { HRDATA (DCBOP0, hd_drv[0].dcb_op,    8) },
    { HRDATA (DCB0W0, hd_drv[0].dcb[0],   16) },
    { HRDATA (DCB0W1, hd_drv[0].dcb[1],   16) },
    { HRDATA (DCB0W2, hd_drv[0].dcb[2],   16) },
    { HRDATA (DCB0W3, hd_drv[0].dcb[3],   16) },
    { HRDATA (DCB0W6, hd_drv[0].dcb[6],   16) },
    { HRDATA (DCB0W7, hd_drv[0].dcb[7],   16) },
    { NULL }
};

/* Modifiers */

MTAB hd_mod[] = {
    { MTAB_XTD | MTAB_VUN, 0, "DEVADDR", "DEVADDR",
        &hd_set_devaddr, &hd_show_devaddr, NULL,
        "Set device address (hex)" },
    { MTAB_XTD | MTAB_VUN, 0, "write enabled", "WRITEENABLED",
        &set_writelock, &show_writelock, NULL,
        "Write enable drive" },
    { MTAB_XTD | MTAB_VUN, 1, NULL, "LOCKED",
        &set_writelock, NULL, NULL,
        "Write lock drive" },
    { 0 }
};

/* Debug flag table */

DEBTAB hd_debug[] = {
    { "CMD",  DBG_CMD, "command dispatch"    },
    { "IO",   DBG_IO,  "data transfer"      },
    { "INT",  DBG_INT, "interrupt activity"  },
    { 0 }
};

/* Device Information Block */

S1_DIB hd_dib = { HD_BASE, HD_NUMDR, &hd_io };

/* Device definition */

DEVICE hd_dev = {
    "HD",                                               /* name */
    hd_unit,                                            /* units */
    hd_reg,                                             /* registers */
    hd_mod,                                             /* modifiers */
    HD_NUMDR,                                           /* numunits */
    16,                                                 /* aradix */
    24,                                                 /* awidth */
    1,                                                  /* aincr */
    16,                                                 /* dradix */
    8,                                                  /* dwidth */
    NULL,                                               /* examine */
    NULL,                                               /* deposit */
    &hd_reset,                                          /* reset */
    &hd_boot,                                            /* boot */
    &hd_attach,                                         /* attach */
    &hd_detach,                                         /* detach */
    &hd_dib,                                            /* ctxt -> DIB */
    DEV_DISABLE | DEV_DEBUG,                            /* flags */
    0,                                                  /* dctrl */
    hd_debug                                            /* debflags */
};

/* Map device address to unit number, -1 if not found */

static int hd_dev_to_unit(uint32 dev)
{
int i;

for (i = 0; i < HD_NUMDR; i++) {
    if (hd_drv[i].devaddr == dev)
        return i;
    }
return -1;
}

/* Compute file offset from cylinder/head/sector */

static uint32 hd_chs_offset(uint32 cyl, uint32 head, uint32 sector)
{
return ((cyl * HD_MAX_HEAD + head) * HD_MAX_SEC + sector) * HD_SEC_SIZE;
}

/* Convert RBA (record-based address) to CHS + record offset.
   RBA is a 256-byte record number. */

static void hd_rba_to_chs(uint32 rba, uint32 *cyl, uint32 *head,
                           uint32 *sector, uint32 *record)
{
*cyl    = rba / HD_REC_PER_CYL;
*head   = (rba % HD_REC_PER_CYL) / HD_REC_PER_TRK;
*sector = (rba % HD_REC_PER_TRK) / HD_REC_PER_SEC;
*record = rba % HD_REC_PER_SEC;
}

/* Read bytes from disk image. Reads beyond EOF return zeros. */

static void hd_read_bytes(UNIT *uptr, uint32 file_off, uint8 *buf, uint32 count)
{
uint32 nread;

if (uptr->fileref == NULL) {
    memset(buf, 0, count);
    return;
    }
if (sim_fseek(uptr->fileref, file_off, SEEK_SET) != 0) {
    memset(buf, 0, count);
    return;
    }
nread = (uint32)sim_fread(buf, 1, count, uptr->fileref);
if (nread < count)
    memset(buf + nread, 0, count - nread);              /* zero-fill beyond EOF */
}

/* Write bytes to disk image. */

static t_stat hd_write_bytes(UNIT *uptr, uint32 file_off, uint8 *buf, uint32 count)
{
if (uptr->fileref == NULL)
    return SCPE_IOERR;
if (sim_fseek(uptr->fileref, file_off, SEEK_SET) != 0)
    return SCPE_IOERR;
if (sim_fwrite(buf, 1, count, uptr->fileref) != count)
    return SCPE_IOERR;
return SCPE_OK;
}

/* Raise interrupt on the drive's configured level */

static void hd_raise_interrupt(int unit, uint32 cc)
{
HD_DRIVE *drv = &hd_drv[unit];

drv->busy = 0;
if (drv->armed) {
    uint32 da = drv->devaddr;
    dev_int[da].pending = 1;
    dev_int[da].level = drv->int_level;
    dev_int[da].cc = cc;
    dev_int[da].devaddr = da;
    dev_int[da].iib = (cc == 2) ? drv->isb : 0;
    io_set_int(drv->int_level);
    sim_debug(DBG_INT, &hd_dev, "HD%d: interrupt level=%d cc=%d isb=%02X\n",
              unit, drv->int_level, cc, drv->isb);
    }
}

/* HD I/O handler — called by CPU IO instruction dispatch.
   dev = actual device address, cmd = 8-bit command byte, data = IDCB word 1.
   Returns 3-bit condition code (0-7).
   See GA34-0227-1 for command descriptions. */

uint32 hd_io(uint32 dev, uint32 cmd, uint16 *data)
{
int unit;
HD_DRIVE *drv;
uint32 i;

unit = hd_dev_to_unit(dev);
if (unit < 0)
    return IOCC_NOT_ATTACHED;

if (hd_dev.flags & DEV_DIS)                             /* device disabled */
    return IOCC_NOT_ATTACHED;

drv = &hd_drv[unit];

switch (cmd) {

case 0x20:                                              /* Read Device ID — GA34-0227-1 */
    if (!(hd_unit[unit].flags & UNIT_ATT))              /* no disk image attached */
        return IOCC_NOT_ATTACHED;
    *data = HD_DEVID;
    sim_debug(DBG_CMD, &hd_dev, "HD%d: Read ID -> 0x%04X\n", unit, HD_DEVID);
    return IOCC_SATISFACTORY;

case 0x54:                                              /* Sense Unit Direct — GA34-0227-1 */
    if (hd_unit[unit].flags & UNIT_ATT)
        *data = HD_SUD_READY | HD_SUD_ON_CYL;
    else
        *data = 0;
    sim_debug(DBG_CMD, &hd_dev, "HD%d: Sense Unit Direct -> 0x%04X\n", unit, *data);
    return IOCC_SATISFACTORY;

case 0x60:                                              /* Prepare — GA34-0227-1 */
    drv->int_level = IO_PREP_LEVEL(*data);
    if (IO_PREP_IENABLE(*data))
        drv->armed = 1;
    else
        drv->armed = 0;
    sim_debug(DBG_CMD, &hd_dev, "HD%d: Prepare level=%d armed=%d\n",
              unit, drv->int_level, drv->armed);
    return IOCC_SATISFACTORY;

case 0x6F:                                              /* Device Reset — GA34-0227-1 */
    drv->busy = 0;
    drv->isb = 0;
    memset(drv->rsb, 0, sizeof(drv->rsb));
    sim_cancel(&hd_unit[unit]);
    dev_int[drv->devaddr].pending = 0;
    recompute_int_level(drv->int_level);
    sim_debug(DBG_CMD, &hd_dev, "HD%d: Device Reset\n", unit);
    return IOCC_SATISFACTORY;

case 0x70:                                              /* Start — GA34-0227-1 */
    if (!(hd_unit[unit].flags & UNIT_ATT)) {
        sim_debug(DBG_CMD, &hd_dev, "HD%d: Start rejected (not attached)\n", unit);
        return IOCC_CMD_REJECT;                         /* no disk image attached */
        }
    if (drv->busy)
        return IOCC_BUSY;
    /* Fetch 8-word DCB using cycle-steal address key 0 — GA34-0152 p.4-17 */
    drv->dcb_addr = *data;
    if (drv->dcb_addr & 1) {                            /* odd DCB address */
        drv->isb = HD_ISB_DELAYED_REJECT;
        hd_raise_interrupt(unit, 2);
        return IOCC_SATISFACTORY;
        }
    for (i = 0; i < 8; i++) {
        uint16 la = (uint16)(drv->dcb_addr + i * 2);
        uint32 pa = xlat_io(la, 0);
        if (xlat_fault) {
            xlat_fault = 0;
            drv->isb = HD_ISB_INV_STORAGE | HD_ISB_STATUS_AVAIL;
            hd_raise_interrupt(unit, 2);
            return IOCC_SATISFACTORY;
            }
        drv->dcb[i] = (uint16)((M[pa & PAMASK] << 8) | M[(pa + 1) & PAMASK]);
        }
    drv->dcb_op = drv->dcb[0] & 0xFF;                  /* modifier = low byte of word 0 */
    drv->busy = 1;
    drv->isb = 0;
    memset(drv->rsb, 0, sizeof(drv->rsb));
    sim_debug(DBG_CMD, &hd_dev, "HD%d: Start DCB@%04X mod=%02X w0=%04X w1=%04X w2=%04X w3=%04X w6=%04X w7=%04X\n",
              unit, drv->dcb_addr, drv->dcb_op,
              drv->dcb[0], drv->dcb[1], drv->dcb[2], drv->dcb[3],
              drv->dcb[6], drv->dcb[7]);
    /* Schedule service based on operation type */
    if (drv->dcb_op == HD_OP_RECAL)
        sim_activate(&hd_unit[unit], HD_RECAL_TIME);
    else
        sim_activate(&hd_unit[unit], HD_SECTOR_TIME);
    return IOCC_SATISFACTORY;

case 0x7F:                                              /* Start CSS — GA34-0227 p.2-70 */
    if (drv->busy)
        return IOCC_BUSY;
    drv->dcb_addr = *data;
    if (drv->dcb_addr & 1) {
        drv->isb = HD_ISB_DELAYED_REJECT;
        hd_raise_interrupt(unit, 2);
        return IOCC_SATISFACTORY;
        }
    for (i = 0; i < 8; i++) {
        uint16 la = (uint16)(drv->dcb_addr + i * 2);
        uint32 pa = xlat_io(la, 0);
        if (xlat_fault) {
            xlat_fault = 0;
            drv->isb = HD_ISB_INV_STORAGE | HD_ISB_STATUS_AVAIL;
            hd_raise_interrupt(unit, 2);
            return IOCC_SATISFACTORY;
            }
        drv->dcb[i] = (uint16)((M[pa & PAMASK] << 8) | M[(pa + 1) & PAMASK]);
        }
    drv->dcb_op = 0xFF;                                 /* sentinel: SCSS */
    drv->busy = 1;
    sim_debug(DBG_CMD, &hd_dev, "HD%d: Start CSS DCB@%04X bytecount=%04X dataaddr=%04X\n",
              unit, drv->dcb_addr, drv->dcb[6], drv->dcb[7]);
    sim_activate(&hd_unit[unit], HD_SCSS_TIME);
    return IOCC_SATISFACTORY;

case 0xF0:                                              /* Halt I/O — GA34-0227-1 */
    if (drv->busy) {
        sim_cancel(&hd_unit[unit]);
        drv->busy = 0;
        }
    sim_debug(DBG_CMD, &hd_dev, "HD%d: Halt I/O\n", unit);
    return IOCC_SATISFACTORY;

default:
    /* Diagnostic commands 0x41-0x4F and Write Cache Control 0x45: no-op */
    if (cmd >= 0x41 && cmd <= 0x4F) {
        sim_debug(DBG_CMD, &hd_dev, "HD%d: Diag cmd=%02X (no-op)\n", unit, cmd);
        return IOCC_SATISFACTORY;
        }
    sim_debug(DBG_CMD, &hd_dev, "HD%d: Unknown cmd=%02X -> reject\n", unit, cmd);
    return IOCC_CMD_REJECT;
    }
}

/* Advance CHS to the next sector, wrapping through heads and cylinders.
   Returns 0 on success, -1 if end of media. */

static int hd_advance_chs(uint32 *cyl, uint32 *head, uint32 *sector)
{
(*sector)++;
if (*sector >= HD_MAX_SEC) {
    *sector = 0;
    (*head)++;
    if (*head >= HD_MAX_HEAD) {
        *head = 0;
        (*cyl)++;
        if (*cyl >= HD_MAX_CYL)
            return -1;                                  /* end of media */
        }
    }
return 0;
}

/* Execute SCSS — transfer 14 cycle-steal status words to memory.
   GA34-0227 pp.2-72 to 2-80: byte count should be 28 (14 words).
   Word 0: residual address, Word 1: residual count,
   Words 2-5: error status, Word 6: cache info, Word 7: scan/model info,
   Word 8: last DCB addr, Words 9-10: last RBA, Words 11-13: diagnostics. */

static void hd_do_scss(int unit)
{
HD_DRIVE *drv = &hd_drv[unit];
uint16 ctrl_word = drv->dcb[0];
uint32 dcb_key = DCB_ADDR_KEY(ctrl_word);
uint16 byte_count = drv->dcb[6];
uint16 data_addr = drv->dcb[7];
uint32 nwords, i;
uint16 scss[HD_CSS_WORDS];

if (data_addr & 1) {
    drv->isb = HD_ISB_DCB_SPEC_CHK | HD_ISB_STATUS_AVAIL;
    hd_raise_interrupt(unit, 2);
    return;
    }
nwords = byte_count / 2;
if (nwords > HD_CSS_WORDS)
    nwords = HD_CSS_WORDS;

/* Build SCSS data — GA34-0227 pp.2-72 to 2-80 */
memset(scss, 0, sizeof(scss));
/* Word 5 bit 14: Home — set after power-up or recalibrate (p.2-78) */
scss[5] = 0x0002;
/* Word 6 bit 7: Cache installed (always=1) (p.2-79) */
scss[6] = 0x0100;
/* Word 7 bits 1-3: Model ID — 001 = 3CA/3CB (p.2-80) */
scss[7] = 0x1000;
/* Word 8: Last DCB address */
scss[8] = drv->dcb_addr;

/* Write status words via DMA */
for (i = 0; i < nwords; i++) {
    uint16 la = (uint16)(data_addr + i * 2);
    uint32 pa = xlat_io(la, dcb_key);
    if (xlat_fault) {
        xlat_fault = 0;
        drv->isb = HD_ISB_INV_STORAGE | HD_ISB_STATUS_AVAIL;
        hd_raise_interrupt(unit, 2);
        return;
        }
    M[pa & PAMASK] = (scss[i] >> 8) & 0xFF;
    M[(pa + 1) & PAMASK] = scss[i] & 0xFF;
    MC_CLEAR(pa & PAMASK);
    MC_CLEAR((pa + 1) & PAMASK);
    }
sim_debug(DBG_IO, &hd_dev, "HD%d: SCSS transferred %d words to %04X key=%d\n",
          unit, nwords, data_addr, dcb_key);
hd_raise_interrupt(unit, 3);                            /* device end */
}

/* Execute a DCB operation — called from hd_svc.
   Handles Recalibrate, Read/Write (physical and logical), Read ID,
   Read Verify, Write Format, Scan.
   See GA34-0227-1 for each operation. */

static void hd_do_operation(int unit)
{
HD_DRIVE *drv = &hd_drv[unit];
UNIT *uptr = &hd_unit[unit];
uint8 modifier = drv->dcb_op;
uint16 ctrl_word = drv->dcb[0];
uint32 dcb_key = DCB_ADDR_KEY(ctrl_word);               /* cycle-steal address key */
uint16 chain_addr = drv->dcb[5];
uint16 byte_count = drv->dcb[6];
uint16 data_addr = drv->dcb[7];
uint32 cyl, head, sector, record;
uint32 file_off;
uint8 buf[HD_SEC_SIZE];
uint32 bytes_done, xfer_len;

switch (modifier) {

case HD_OP_RECAL:                                       /* Recalibrate */
    drv->cylinder = 0;
    drv->head = 0;
    sim_debug(DBG_CMD, &hd_dev, "HD%d: Recalibrate\n", unit);
    hd_raise_interrupt(unit, 3);                        /* device end */
    return;

case HD_OP_RD_ID:                                       /* Read ID — return CHS info */
    if (byte_count < 6) {
        drv->isb = HD_ISB_DCB_SPEC_CHK | HD_ISB_STATUS_AVAIL;
        hd_raise_interrupt(unit, 2);
        return;
        }
    /* Return current position: cyl(16), head(8), sector(8), 2 pad bytes.
       Transfer via DMA using cycle-steal address key — GA34-0152 p.4-17 */
    {
    uint8 id_buf[6];
    uint32 j;
    id_buf[0] = (drv->cylinder >> 8) & 0xFF;
    id_buf[1] = drv->cylinder & 0xFF;
    id_buf[2] = drv->head;
    id_buf[3] = 0;                                      /* sector 0 */
    id_buf[4] = 0;                                      /* pad */
    id_buf[5] = 0;                                      /* pad */
    for (j = 0; j < 6; j++) {
        uint16 la = (uint16)(data_addr + j);
        uint32 pa = xlat_io(la, dcb_key);
        if (xlat_fault) {
            xlat_fault = 0;
            drv->isb = HD_ISB_INV_STORAGE | HD_ISB_STATUS_AVAIL;
            hd_raise_interrupt(unit, 2);
            return;
            }
        M[pa & PAMASK] = id_buf[j];
        MC_CLEAR(pa & PAMASK);
        }
    }
    hd_raise_interrupt(unit, 3);
    return;

case HD_OP_READ:                                        /* Read Data (logical/RBA) */
case HD_OP_READ_I:                                      /* Read Data + Invert ECC */
    {
    /* Read Data is always a logical operation — w2 is RBA, not CHS.
       Bit 7 (0x80) is Invert ECC option, not physical/logical selector.
       See GA34-0227 Appendix A p.A-3 */
    uint32 rba_hi = ((drv->dcb[1] & 0x0001) << 4) | ((drv->dcb[3] >> 12) & 0x0F);
    uint32 rba_lo = drv->dcb[2];
    uint32 rba = (rba_hi << 16) | rba_lo;
    hd_rba_to_chs(rba, &cyl, &head, &sector, &record);
    sim_debug(DBG_IO, &hd_dev, "HD%d: Read Data rba=%d cyl=%d head=%d sec=%d rec=%d count=%d addr=%04X key=%d\n",
              unit, rba, cyl, head, sector, record, byte_count, data_addr, dcb_key);
    }

    /* Validate */
    if (cyl >= HD_MAX_CYL || head >= HD_MAX_HEAD || sector >= HD_MAX_SEC) {
        drv->isb = HD_ISB_DCB_SPEC_CHK | HD_ISB_STATUS_AVAIL;
        hd_raise_interrupt(unit, 2);
        return;
        }
    if (byte_count == 0) {
        drv->isb = HD_ISB_DCB_SPEC_CHK | HD_ISB_STATUS_AVAIL;
        hd_raise_interrupt(unit, 2);
        return;
        }

    drv->cylinder = (uint16)cyl;
    drv->head = (uint8)head;

    /* Read loop: transfer bytes from disk to memory via DMA.
       Uses cycle-steal address key from DCB — GA34-0152 p.4-17 */
    bytes_done = 0;
    while (bytes_done < byte_count) {
        file_off = hd_chs_offset(cyl, head, sector);
        hd_read_bytes(uptr, file_off, buf, HD_SEC_SIZE);
        /* Transfer from current record position within sector */
        {
        uint32 sec_off = record * HD_REC_SIZE;
        uint32 avail = HD_SEC_SIZE - sec_off;
        xfer_len = byte_count - bytes_done;
        if (xfer_len > avail)
            xfer_len = avail;
        for (uint32 j = 0; j < xfer_len; j++) {
            uint16 la = (uint16)(data_addr + bytes_done + j);
            uint32 pa = xlat_io(la, dcb_key);
            if (xlat_fault) {
                xlat_fault = 0;
                drv->isb = HD_ISB_INV_STORAGE | HD_ISB_STATUS_AVAIL;
                hd_raise_interrupt(unit, 2);
                return;
                }
            M[pa & PAMASK] = buf[sec_off + j];
            MC_CLEAR(pa & PAMASK);
            }
        bytes_done += xfer_len;
        record = 0;                                     /* after first partial, start at record 0 */
        }
        if (bytes_done >= byte_count)
            break;
        if (hd_advance_chs(&cyl, &head, &sector) < 0)
            break;                                      /* end of media */
        }

    drv->cylinder = (uint16)cyl;
    drv->head = (uint8)head;
    hd_raise_interrupt(unit, 3);                        /* device end */
    return;

case HD_OP_RD_VERIFY:                                   /* Read Verify (logical/RBA) */
case HD_OP_RD_VER_I:                                    /* Read Verify + Invert ECC */
    {
    /* Read Verify is always logical — see GA34-0227 Appendix A */
    uint32 rba_hi = ((drv->dcb[1] & 0x0001) << 4) | ((drv->dcb[3] >> 12) & 0x0F);
    uint32 rba_lo = drv->dcb[2];
    uint32 rba = (rba_hi << 16) | rba_lo;
    hd_rba_to_chs(rba, &cyl, &head, &sector, &record);
    }
    if (cyl >= HD_MAX_CYL || head >= HD_MAX_HEAD || sector >= HD_MAX_SEC) {
        drv->isb = HD_ISB_DCB_SPEC_CHK | HD_ISB_STATUS_AVAIL;
        hd_raise_interrupt(unit, 2);
        return;
        }
    drv->cylinder = (uint16)cyl;
    drv->head = (uint8)head;
    hd_raise_interrupt(unit, 3);
    return;

case HD_OP_WRITE:                                       /* Write Data (logical/RBA) */
case HD_OP_WR_VERIFY:                                   /* Write Data + Verify (logical/RBA) */
case HD_OP_WRITE_I:                                     /* Write Data + Invert ECC */
case HD_OP_WR_VER_I:                                    /* Write Data + Verify + Invert ECC */
    if (uptr->flags & UNIT_RO) {
        drv->isb = HD_ISB_STATUS_AVAIL;
        hd_raise_interrupt(unit, 2);
        return;
        }
    {
    /* Write Data is always logical — see GA34-0227 Appendix A */
    uint32 rba_hi = ((drv->dcb[1] & 0x0001) << 4) | ((drv->dcb[3] >> 12) & 0x0F);
    uint32 rba_lo = drv->dcb[2];
    uint32 rba = (rba_hi << 16) | rba_lo;
    hd_rba_to_chs(rba, &cyl, &head, &sector, &record);
    sim_debug(DBG_IO, &hd_dev, "HD%d: Write Data rba=%d cyl=%d head=%d sec=%d rec=%d count=%d addr=%04X key=%d\n",
              unit, rba, cyl, head, sector, record, byte_count, data_addr, dcb_key);
    }

    if (cyl >= HD_MAX_CYL || head >= HD_MAX_HEAD || sector >= HD_MAX_SEC) {
        drv->isb = HD_ISB_DCB_SPEC_CHK | HD_ISB_STATUS_AVAIL;
        hd_raise_interrupt(unit, 2);
        return;
        }
    if (byte_count == 0) {
        drv->isb = HD_ISB_DCB_SPEC_CHK | HD_ISB_STATUS_AVAIL;
        hd_raise_interrupt(unit, 2);
        return;
        }

    drv->cylinder = (uint16)cyl;
    drv->head = (uint8)head;

    /* Write loop: transfer bytes from memory to disk via DMA.
       Uses cycle-steal address key from DCB — GA34-0152 p.4-17 */
    bytes_done = 0;
    while (bytes_done < byte_count) {
        file_off = hd_chs_offset(cyl, head, sector);
        /* Read-modify-write for partial sectors */
        hd_read_bytes(uptr, file_off, buf, HD_SEC_SIZE);
        {
        uint32 sec_off = record * HD_REC_SIZE;
        uint32 avail = HD_SEC_SIZE - sec_off;
        xfer_len = byte_count - bytes_done;
        if (xfer_len > avail)
            xfer_len = avail;
        for (uint32 j = 0; j < xfer_len; j++) {
            uint16 la = (uint16)(data_addr + bytes_done + j);
            uint32 pa = xlat_io(la, dcb_key);
            if (xlat_fault) {
                xlat_fault = 0;
                drv->isb = HD_ISB_INV_STORAGE | HD_ISB_STATUS_AVAIL;
                hd_raise_interrupt(unit, 2);
                return;
                }
            buf[sec_off + j] = M[pa & PAMASK];
            }
        }
        if (hd_write_bytes(uptr, file_off, buf, HD_SEC_SIZE) != SCPE_OK) {
            drv->isb = HD_ISB_STORAGE_CHK | HD_ISB_STATUS_AVAIL;
            hd_raise_interrupt(unit, 2);
            return;
            }
        bytes_done += xfer_len;
        record = 0;
        if (bytes_done >= byte_count)
            break;
        if (hd_advance_chs(&cyl, &head, &sector) < 0)
            break;
        }

    drv->cylinder = (uint16)cyl;
    drv->head = (uint8)head;
    hd_raise_interrupt(unit, 3);
    return;

case HD_OP_WR_FORMAT:                                   /* Write Format (physical/CHS) — zero-fill track */
case HD_OP_WR_FMT_I:                                    /* Write Format + Invert ECC */
    sim_debug(DBG_IO, &hd_dev, "HD%d: Write Format mod=%02X\n", unit, modifier);
    if (uptr->flags & UNIT_RO) {
        drv->isb = HD_ISB_STATUS_AVAIL;
        hd_raise_interrupt(unit, 2);
        return;
        }
    /* Write Format is a physical operation — w2 is CHS.
       See GA34-0227 Appendix A p.A-1 */
    sector = 0;
    head = (drv->dcb[2] >> 10) & 0x0F;
    cyl = drv->dcb[2] & 0x03FF;
    if (cyl >= HD_MAX_CYL || head >= HD_MAX_HEAD) {
        drv->isb = HD_ISB_DCB_SPEC_CHK | HD_ISB_STATUS_AVAIL;
        hd_raise_interrupt(unit, 2);
        return;
        }

    drv->cylinder = (uint16)cyl;
    drv->head = (uint8)head;

    /* Zero-fill all sectors on the track */
    memset(buf, 0, HD_SEC_SIZE);
    for (sector = 0; sector < HD_MAX_SEC; sector++) {
        file_off = hd_chs_offset(cyl, head, sector);
        if (hd_write_bytes(uptr, file_off, buf, HD_SEC_SIZE) != SCPE_OK) {
            drv->isb = HD_ISB_STORAGE_CHK | HD_ISB_STATUS_AVAIL;
            hd_raise_interrupt(unit, 2);
            return;
            }
        }
    hd_raise_interrupt(unit, 3);
    return;

case HD_OP_SCAN_EQ:                                     /* Scan operations — stub */
case HD_OP_SCAN_HI:
case HD_OP_SCAN_HE:
case HD_OP_SCAN_NE:
case HD_OP_SCAN_LO:
case HD_OP_SCAN_LE:
    /* Stub: always report "equal" (scan condition met) */
    hd_raise_interrupt(unit, 3);
    return;

default:                                                /* unknown modifier */
    drv->isb = HD_ISB_DELAYED_REJECT;
    hd_raise_interrupt(unit, 2);
    return;
    }
}

/* Service routine — fires after simulated delay */

t_stat hd_svc(UNIT *uptr)
{
int unit = (int)(uptr - hd_unit);
HD_DRIVE *drv = &hd_drv[unit];

if (drv->dcb_op == 0xFF) {                              /* SCSS command */
    hd_do_scss(unit);
    return SCPE_OK;
    }

/* Execute the DCB operation */
hd_do_operation(unit);

/* Check for DCB command chaining — suppress intermediate interrupt,
   fetch next DCB, and re-activate. */
if ((drv->dcb[0] & HD_DCB_CHAIN) && drv->isb == 0) {
    uint16 next_addr = drv->dcb[5];
    uint32 i;

    /* Suppress the device-end interrupt raised by the just-completed operation */
    dev_int[drv->devaddr].pending = 0;
    recompute_int_level(drv->int_level);

    if (next_addr & 1) {                                /* odd chain address */
        drv->isb = HD_ISB_DCB_SPEC_CHK | HD_ISB_STATUS_AVAIL;
        hd_raise_interrupt(unit, 2);
        return SCPE_OK;
        }
    /* Fetch next DCB using cycle-steal address key 0 — GA34-0152 p.4-17 */
    drv->dcb_addr = next_addr;
    for (i = 0; i < 8; i++) {
        uint16 la = (uint16)(drv->dcb_addr + i * 2);
        uint32 pa = xlat_io(la, 0);
        if (xlat_fault) {
            xlat_fault = 0;
            drv->isb = HD_ISB_INV_STORAGE | HD_ISB_STATUS_AVAIL;
            hd_raise_interrupt(unit, 2);
            return SCPE_OK;
            }
        drv->dcb[i] = (uint16)((M[pa & PAMASK] << 8) | M[(pa + 1) & PAMASK]);
        }
    drv->dcb_op = drv->dcb[0] & 0xFF;                  /* modifier = low byte */
    drv->busy = 1;
    if (drv->dcb_op == HD_OP_RECAL)
        sim_activate(uptr, HD_RECAL_TIME);
    else
        sim_activate(uptr, HD_SECTOR_TIME);
    return SCPE_OK;
    }

return SCPE_OK;
}

/* Reset */

t_stat hd_reset(DEVICE *dptr)
{
int i;

for (i = 0; i < HD_NUMDR; i++) {
    if (hd_drv[i].devaddr == 0)
        hd_drv[i].devaddr = HD_BASE + i;               /* default addresses */
    hd_drv[i].busy = 0;
    hd_drv[i].isb = 0;
    memset(hd_drv[i].rsb, 0, sizeof(hd_drv[i].rsb));
    hd_drv[i].cylinder = 0;
    hd_drv[i].head = 0;
    sim_cancel(&hd_unit[i]);
    }
/* Update DIB to reflect current addresses */
hd_dib.dno = hd_drv[0].devaddr;
hd_dib.ndev = 0;
for (i = 0; i < HD_NUMDR; i++) {
    uint32 da = hd_drv[i].devaddr;
    if (da < hd_dib.dno)
        hd_dib.dno = da;
    if (da - hd_dib.dno + 1 > hd_dib.ndev)
        hd_dib.ndev = da - hd_dib.dno + 1;
    }
return SCPE_OK;
}

/* Attach — open raw disk image file */

t_stat hd_attach(UNIT *uptr, CONST char *cptr)
{
t_stat r;
int unit = (int)(uptr - hd_unit);

r = attach_unit(uptr, cptr);
if (r != SCPE_OK)
    return r;
hd_drv[unit].cylinder = 0;
hd_drv[unit].head = 0;
return SCPE_OK;
}

/* Detach — close disk image file */

t_stat hd_detach(UNIT *uptr)
{
int unit = (int)(uptr - hd_unit);

hd_drv[unit].busy = 0;
sim_cancel(uptr);
return detach_unit(uptr);
}

/* IPL (boot) from fixed disk — GA34-0152 p.2-34 */

t_stat hd_boot(int32 unitno, DEVICE *dptr)
{
UNIT *uptr = &dptr->units[unitno];
HD_DRIVE *drv = &hd_drv[unitno];
uint8 buf[256];
uint32 i;

if (!(uptr->flags & UNIT_ATT))
    return SCPE_UNATT;

/* 1. System reset */
cpu_reset(&cpu_dev);

/* 2. Seek to cylinder 0, head 0 */
drv->cylinder = 0;
drv->head = 0;

/* 3. Read 256 bytes from RBA 0 (file offset 0) */
hd_read_bytes(uptr, 0, buf, 256);

/* 4. Write 256 bytes to memory at address 0x0000 */
for (i = 0; i < 256; i++)
    WriteB(i, buf[i]);

/* 5. Set up CPU state — GA34-0152 p.2-34 */
IAR[0] = 0;
current_level = 0;
mask_reg = 0x0F;                                        /* all 4 levels enabled */
LSR[0] = LSR_SUPERVISOR | LSR_INPROCESS | LSR_SUMMARYMASK;
AKR[0] = 0;

/* 6. Arm device for interrupts on level 0 */
drv->armed = 1;
drv->int_level = 0;

/* 7. Post device-end interrupt on level 0 — GA34-0152 p.2-34 */
{
uint32 da = drv->devaddr;
dev_int[da].pending = 1;
dev_int[da].level = 0;
dev_int[da].cc = 3;                                     /* device end */
dev_int[da].devaddr = da;
dev_int[da].iib = 0;
io_set_int(0);
R[0][7] = (uint16)(da & 0xFF);                         /* devaddr in R7 bits 8-15 */
}

return SCPE_OK;
}

/* Set device address (per-unit) */

t_stat hd_set_devaddr(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
int unit = (int)(uptr - hd_unit);
uint32 da;
t_stat r;

if (cptr == NULL)
    return SCPE_ARG;
da = (uint32)get_uint(cptr, 16, DEV_MAX, &r);
if (r != SCPE_OK)
    return r;
hd_drv[unit].devaddr = da;
hd_reset(&hd_dev);                                      /* update DIB */
return SCPE_OK;
}

/* Show device address */

t_stat hd_show_devaddr(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
int unit = (int)(uptr - hd_unit);

fprintf(st, "DEVADDR=%02X", hd_drv[unit].devaddr);
return SCPE_OK;
}
