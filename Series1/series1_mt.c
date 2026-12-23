/* series1_mt.c: IBM 4969 Magnetic Tape Subsystem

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


   IBM 4969 Magnetic Tape Subsystem - SY34-0092-0 chapter 4 (page references below
   are to it)
   Device addresses: 0x4C to 0x4F, one for each drive
   Device ID:        0x3186 with one or two drives, 0x3286 with three or four

   Commands:
     0x20  Read ID
     0x41  Attachment General Diagnostic
     0x4C  Attachment Storage Diagnostic
     0x60  Prepare
     0x6F  Device Reset
     0x70  Start
     0x7D  Start Cycle Steal Diagnostic
     0x7E  Start Status
     0x7F  Start Cycle Steal Status

   The drives are the dual-density model.  Tape files do not record a density, so a
   tape can be read at 800 (NRZI) or 1600 bpi (PE).

   Each drive works by itself: the attachment never reports that its controller is
   busy with another drive (condition code 6), so it has no controller end either.
*/

#include "series1_defs.h"
#include "sim_tape.h"

extern uint8 M[];

#define MT_DEVADDR      0x4C                            /* divisible by 4 - p.4-2 */
#define MT_DRIVES       4
#define MT_OP_TIME      500                             /* instructions per operation */
#define MT_MAXREC       65536
#define POSTAMBLE       41
#define PATCH_SIZE      512                             /* what 5801 reads */
#define WRAP_BC         0x3E                            /* bytes sent */
#define WRAP_D          0x40

/* DCB word 0 - pp.4-5, 4-6 */
#define W0_CHAIN        0x8000
#define W0_INPUT        0x2000
#define W0_SUPPRESS     0x0800
#define W0_ZERO         0x50FF                          /* must be 0 for Start */

/* DCB word 1 - pp.4-6 to 4-8 */
#define W1_PE           0x0008
#define W1_TEST         0x0004
#define W1_LOW          0x0002
#define W1_ZERO         0x00F1                          /* must be 0 */

#define OP_REWOFF       0x30
#define OP_OFFLINE      0x70
#define OP_REWIND       0xB0
#define OP_BSTM         0xDE
#define OP_BSR          0xDF
#define OP_FSTM         0xEE
#define OP_FSR          0xEF
#define OP_ERASE        0xF7
#define OP_WTM          0xFB
#define OP_READ         0xFD
#define OP_WRITE        0xFE

/* Interrupt status byte - p.4-11 */
#define ISB_STATUS      0x80
#define ISB_REJECT      0x40
#define ISB_LENGTH      0x20
#define ISB_SPEC        0x10
#define ISB_ADDR        0x04

/* Residual status word 1, and the current status - pp.4-9, 4-10 */
#define S1_READY        0x8000
#define S1_NRZI         0x4000                          /* always 1: dual density */
#define S1_PROTECT      0x2000
#define S1_LOADPT       0x1000
#define S1_EOT          0x0800
#define S1_TMARK        0x0400
#define S1_IDENTS       0x0100
#define S1_SENT         0x0080
#define S1_ERROR        0x0020
#define S1_POWER        0x0008
#define S1_LOW          0x0002

/* Residual status word 2 - p.4-10 */
#define S2_TAPE         0x4000
#define S2_CRCPAR       0x1000
#define S2_REJECT       0x0800
#define S2_BUFFER       0x0200
#define S2_PARITY       0x0100
#define S2_TIMEOUT      0x0020

/* Residual status block flags - p.4-5 */
#define RSB_END         0x8000
#define RSB_LENGTH      0x0002
#define RSB_GOOD        0x0001

/* Interrupt condition codes - p.4-10 */
#define INTCC_EXCEPTION 2
#define INTCC_DEVEND    3
#define INTCC_ATTN      4                               /* added to the two above */

#define ERASE_LENGTH    37                              /* 3.7 inches - p.4-7 */

#define DBG_CMD         0x01
#define DBG_INT         0x02

uint32 mt_io(uint32 dev, uint32 cmd, uint16 *data);
t_stat mt_svc(UNIT *uptr);
t_stat mt_reset(DEVICE *dptr);
t_stat mt_attach(UNIT *uptr, CONST char *cptr);
t_stat mt_detach(UNIT *uptr);
t_stat mt_set_online(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat mt_show_online(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
t_stat mt_help(FILE *st, DEVICE *dptr, UNIT *uptr, int32 flag, const char *cptr);
const char *mt_description(DEVICE *dptr);

/* One of each for every drive */
static uint32 mt_level = 0;                             /* the drives share a level - p.4-4 */
static uint8 mt_armed[MT_DRIVES];
static uint8 mt_offline[MT_DRIVES];
static uint8 mt_busy[MT_DRIVES];
static uint8 mt_held[MT_DRIVES];                        /* interrupt not yet enabled */
static uint8 mt_held_cc[MT_DRIVES], mt_held_iib[MT_DRIVES];
static uint8 mt_cmd[MT_DRIVES];
static uint8 mt_iib[MT_DRIVES];                         /* for a normal end */
static uint16 mt_dcb_addr[MT_DRIVES];
static uint16 mt_residual[MT_DRIVES];                   /* cycle steal status words */
static uint16 mt_rescount[MT_DRIVES];
static uint16 mt_over[MT_DRIVES];
static uint16 mt_st1[MT_DRIVES];
static uint16 mt_st2[MT_DRIVES];
static uint16 mt_repeat[MT_DRIVES];
static uint16 mt_last_dcb[MT_DRIVES];
static uint8 mt_patch[PATCH_SIZE];                      /* diagnostic patch area */
static uint8 mt_buf[MT_MAXREC + 2 * WRAP_D + POSTAMBLE + 2];

static S1_DIB mt_dib = { MT_DEVADDR, MT_DRIVES, &mt_io };

#define MT_UFLAGS       (UNIT_ATTABLE | UNIT_ROABLE)

static UNIT mt_unit[MT_DRIVES] = {
    { UDATA (&mt_svc, MT_UFLAGS, 0) },
    { UDATA (&mt_svc, MT_UFLAGS | UNIT_DISABLE, 0) },
    { UDATA (&mt_svc, MT_UFLAGS | UNIT_DISABLE | UNIT_DIS, 0) },
    { UDATA (&mt_svc, MT_UFLAGS | UNIT_DISABLE | UNIT_DIS, 0) }
    };

static REG mt_reg[] = {
    { HRDATAD (MTLVL, mt_level, 4, "interrupt level") },
    { BRDATAD (MTARM, mt_armed, 16, 1, MT_DRIVES, "interrupts enabled") },
    { BRDATAD (MTOFF, mt_offline, 16, 1, MT_DRIVES, "drive is offline") },
    { BRDATAD (MTBUSY, mt_busy, 16, 1, MT_DRIVES, "operation in progress") },
    { BRDATAD (MTHELD, mt_held, 16, 1, MT_DRIVES, "interrupt held until enabled") },
    { BRDATAD (MTHCC, mt_held_cc, 16, 3, MT_DRIVES, "its condition code") },
    { BRDATAD (MTHIIB, mt_held_iib, 16, 8, MT_DRIVES, "its status") },
    { BRDATAD (MTCMD, mt_cmd, 16, 8, MT_DRIVES, "current command") },
    { BRDATAD (MTIIB, mt_iib, 16, 8, MT_DRIVES, "status of the chain so far") },
    { BRDATAD (MTDCB, mt_dcb_addr, 16, 16, MT_DRIVES, "DCB address") },
    { BRDATAD (MTRES, mt_residual, 16, 16, MT_DRIVES, "residual address") },
    { BRDATAD (MTCNT, mt_rescount, 16, 16, MT_DRIVES, "residual byte count") },
    { BRDATAD (MTOVER, mt_over, 16, 16, MT_DRIVES, "overflow byte count") },
    { BRDATAD (MTST1, mt_st1, 16, 16, MT_DRIVES, "residual status word 1") },
    { BRDATAD (MTST2, mt_st2, 16, 16, MT_DRIVES, "residual status word 2") },
    { BRDATAD (MTREP, mt_repeat, 16, 16, MT_DRIVES, "residual repeat count") },
    { BRDATAD (MTLAST, mt_last_dcb, 16, 16, MT_DRIVES, "last DCB address") },
    { BRDATA (MTPATCH, mt_patch, 16, 8, PATCH_SIZE), REG_HIDDEN },
    { NULL }
    };

static MTAB mt_mod[] = {
    { MTAB_XTD|MTAB_VUN|MTAB_VALR, 0, "FORMAT", "FORMAT",
      &sim_tape_set_fmt, &sim_tape_show_fmt, NULL, "Tape file format" },
    { MTAB_XTD|MTAB_VUN|MTAB_VALR, 0, "CAPACITY", "CAPACITY",
      &sim_tape_set_capac, &sim_tape_show_capac, NULL,
      "Tape length in MB, 0 for no end" },
    { MTAB_XTD|MTAB_VUN, 1, "ONLINE", "ONLINE",
      &mt_set_online, &mt_show_online, NULL, "Press On Line" },
    { MTAB_XTD|MTAB_VUN, 0, NULL, "OFFLINE",
      &mt_set_online, NULL, NULL, "Press Reset: take the drive offline" },
    { 0 }
    };

static DEBTAB mt_debug[] = {
    { "CMD", DBG_CMD, "commands and DCBs" },
    { "INT", DBG_INT, "interrupts" },
    { "POS", MTSE_DBG_POS, "tape positioning" },
    { NULL, 0 }
    };

DEVICE mt_dev = {
    "MT", mt_unit, mt_reg, mt_mod,
    MT_DRIVES, 16, 31, 1, 16, 8,
    NULL, NULL, &mt_reset,
    NULL, &mt_attach, &mt_detach,
    &mt_dib, DEV_DISABLE | DEV_DIS | DEV_DEBUG | DEV_TAPE, 0,
    mt_debug, NULL, NULL, &mt_help, NULL, NULL,
    &mt_description
    };

/* --- Attachment --- */

/* An interrupt that Prepare has not enabled is held, and the drive stays busy */

static void mt_present(uint32 u)
{
S1_INT *ip = &dev_int[MT_DEVADDR + u];

if (!mt_held[u] || !mt_armed[u])
    return;
mt_held[u] = 0;
ip->pending = 1;
ip->level = mt_level;
ip->cc = mt_held_cc[u];
ip->devaddr = MT_DEVADDR + u;
ip->iib = mt_held_iib[u];
io_set_int(mt_level);
sim_debug(DBG_INT, &mt_dev, "MT%d interrupt level=%d cc=%d iib=%02X status=%04X %04X\n",
          u, mt_level, mt_held_cc[u], mt_held_iib[u], mt_st1[u], mt_st2[u]);
}

static void mt_interrupt(uint32 u, uint32 cc, uint32 iib)
{
mt_held[u] = 1;
mt_held_cc[u] = (uint8)cc;
mt_held_iib[u] = (uint8)iib;
mt_present(u);
}

/* Take back an interrupt that has not been accepted.  Returns 1 if there was one. */

static uint32 mt_withdraw(uint32 u)
{
if (!dev_int[MT_DEVADDR + u].pending)
    return 0;
dev_int[MT_DEVADDR + u].pending = 0;
recompute_int_level(dev_int[MT_DEVADDR + u].level);
return 1;
}

/* Cycle steal.  The residual address is the last byte - p.4-9.  Returns the ISB. */

static uint32 mt_steal(uint32 u, uint32 addr, uint32 key, int write, uint8 *buf, uint32 count)
{
uint32 i, pa;

for (i = 0; i < count; i++) {
    mt_residual[u] = (uint16)(addr + i);
    pa = xlat_io((uint16)(addr + i), key);
    if (xlat_fault) {
        xlat_fault = 0;
        return ISB_ADDR;
        }
    if (write) {
        M[pa & PAMASK] = buf[i];
        MC_CLEAR(pa & PAMASK);
        }
    else buf[i] = M[pa & PAMASK];
    }
return 0;
}

static uint32 mt_put_words(uint32 u, uint32 addr, uint32 key, const uint16 *w, uint32 count)
{
uint8 b[16];
uint32 i;

for (i = 0; i < count; i++) {
    b[2 * i] = (uint8)(w[i] >> 8);
    b[2 * i + 1] = (uint8)w[i];
    }
return mt_steal(u, addr, key, 1, b, 2 * count);
}

/* The residual address of a bad DCB is the bad word - p.4-11 */

static uint32 mt_bad_dcb(uint32 u, uint32 word)
{
mt_residual[u] = (uint16)(mt_dcb_addr[u] + 2 * word + 1);
return ISB_SPEC;
}

/* --- Tape --- */

static t_bool mt_ready(uint32 u)
{
return (mt_unit[u].flags & UNIT_ATT) && !mt_offline[u];
}

/* Current status - p.4-10 */

static uint32 mt_current(uint32 u)
{
UNIT *uptr = &mt_unit[u];
uint32 s = S1_NRZI | S1_POWER;

if (mt_ready(u)) s |= S1_READY;
if (uptr->flags & UNIT_ATT) {
    if (sim_tape_wrp(uptr)) s |= S1_PROTECT;
    if (sim_tape_bot(uptr)) s |= S1_LOADPT;
    }
return s;
}

/* Keep what a tape operation found.  Returns 0 if it was good. */

static uint32 mt_result(uint32 u, t_stat r)
{
switch (r) {
    case MTSE_OK:
        return 0;
    case MTSE_TMK:
        mt_st1[u] |= S1_TMARK;
        break;
    case MTSE_BOT:                                      /* the status has load point */
    case MTSE_LEOT:
        break;
    case MTSE_WRP:
        mt_st2[u] |= S2_REJECT;
        break;
    case MTSE_EOM:                                      /* blank tape */
    case MTSE_RUNAWAY:
        mt_st2[u] |= S2_TIMEOUT;
        break;
    default:
        mt_st2[u] |= S2_TAPE | S2_PARITY;
        break;
    }
return ISB_STATUS;
}

/* Space over records or tape marks.  A tape mark ends spacing over records. */

static uint32 mt_space(uint32 u, uint32 op)
{
UNIT *uptr = &mt_unit[u];
t_bool back = (op == OP_BSR) || (op == OP_BSTM), marks = (op == OP_FSTM) || (op == OP_BSTM);
t_mtrlnt len;
t_stat r;

if (back && sim_tape_bot(uptr)) {                       /* p.4-10 */
    mt_st2[u] |= S2_REJECT;
    return ISB_STATUS;
    }
do {
    do r = back ? sim_tape_sprecr(uptr, &len) : sim_tape_sprecf(uptr, &len);
    while (marks && ((r == MTSE_OK) || (r == MTSE_RECE)));
    if (r == MTSE_TMK)
        mt_st1[u] |= S1_TMARK;
    if (r != (marks ? MTSE_TMK : MTSE_OK))
        return mt_result(u, r);
    if (mt_repeat[u] > 0)
        mt_repeat[u]--;
    } while (mt_repeat[u] > 0);
return 0;
}

/* The CRC and LRC bytes of an NRZI record - p.4-11.  Returns the parity bit. */

static uint32 mt_crc(const uint8 *buf, uint32 count, uint8 *check)
{
uint32 i, bits, crc = 0, lrc = 0;

for (i = 0; i < count; i++) {
    bits = buf[i] ^ (buf[i] >> 4);
    bits ^= bits >> 2;
    bits ^= bits >> 1;
    crc ^= buf[i] | ((bits & 1) ? 0 : 0x100);           /* odd parity */
    crc = (crc >> 1) | ((crc & 1) << 8);
    if (crc & 0x100)
        crc ^= 0x3C;
    lrc ^= buf[i];
    }
crc ^= 0x1D7;
check[0] = (uint8)crc;
check[1] = (uint8)(lrc ^ crc);
return crc & 0x100;
}

static uint32 mt_read(uint32 u, const uint16 *w)
{
t_mtrlnt len = 0;
uint32 isb, count;
t_stat r = sim_tape_rdrecf(&mt_unit[u], mt_buf, &len, MT_MAXREC);

if ((r != MTSE_OK) && (r != MTSE_RECE))
    return mt_result(u, r);
if ((w[1] & W1_TEST) && (w[1] & W1_PE)) {               /* the postamble - p.4-7 */
    mt_st2[u] |= S2_BUFFER;
    mt_buf[len] = 0xFF;
    memset(&mt_buf[len + 1], 0, POSTAMBLE - 1);
    len += POSTAMBLE;
    }
else if (w[1] & W1_TEST) {
    if (mt_crc(mt_buf, len, mt_buf + len))
        mt_st2[u] |= S2_CRCPAR;
    len += 2;
    }
count = (len < w[6]) ? len : w[6];
isb = mt_steal(u, w[7], DCB_ADDR_KEY(w[0]), 1, mt_buf, count);
if (isb)
    return isb;
mt_rescount[u] = (uint16)(w[6] - count);
mt_over[u] = (uint16)(len - count);
isb = mt_result(u, r);
if (mt_st2[u] & S2_BUFFER)
    isb = ISB_STATUS;
if (len != w[6])
    isb |= ISB_STATUS | ISB_LENGTH;
return isb;
}

static uint32 mt_write(uint32 u, const uint16 *w)
{
uint32 isb;

if (w[6] == 0)                                          /* p.4-8 */
    return 0;
if ((isb = mt_steal(u, w[7], DCB_ADDR_KEY(w[0]), 0, mt_buf, w[6])))
    return isb;
mt_rescount[u] = 0;
return mt_result(u, sim_tape_wrrecf(&mt_unit[u], mt_buf, w[6]));
}

/* Which word of a DCB for Start is wrong?  Returns -1 for none - pp.4-5 to 4-8 */

static int mt_check_dcb(const uint16 *w)
{
uint32 op = w[1] >> 8;

if (w[0] & W0_ZERO)
    return 0;
switch (op) {
    case OP_READ:
    case OP_WRITE:
        if (((w[0] & W0_INPUT) != 0) != (op == OP_READ))
            return 0;
        if ((op == OP_WRITE) && (w[6] & 1))
            return 6;
        if (w[7] & 1)
            return 7;
        break;
    case OP_REWOFF: case OP_OFFLINE: case OP_REWIND: case OP_BSTM: case OP_BSR:
    case OP_FSTM: case OP_FSR: case OP_ERASE: case OP_WTM:
        break;
    default:
        return 1;
    }
if (w[1] & W1_ZERO)
    return 1;
if ((w[0] & W0_SUPPRESS) && (w[4] & 1))
    return 4;
if ((w[0] & W0_CHAIN) && (w[5] & 1))
    return 5;
return -1;
}

/* One DCB of a Start.  Returns the ISB. */

static uint32 mt_execute(uint32 u, const uint16 *w)
{
UNIT *uptr = &mt_unit[u];
uint32 op = w[1] >> 8, isb = 0, start = 0;
int bad = mt_check_dcb(w);

mt_st1[u] = mt_st2[u] = 0;
mt_rescount[u] = w[6];
mt_over[u] = 0;
mt_repeat[u] = w[3] & 0xFF;
if (bad >= 0) {
    mt_st1[u] = (uint16)mt_current(u);
    return mt_bad_dcb(u, bad);
    }
if (!mt_ready(u)) {
    mt_st1[u] = (uint16)mt_current(u);
    return ISB_STATUS;
    }
start = sim_tape_bot(uptr);
switch (op) {
    case OP_REWOFF:
        sim_tape_rewind(uptr);
    case OP_OFFLINE:                                    /* fall through */
        mt_offline[u] = 1;
        break;
    case OP_REWIND:
        isb = mt_result(u, sim_tape_rewind(uptr));
        break;
    case OP_BSTM: case OP_BSR: case OP_FSTM: case OP_FSR:
        isb = mt_space(u, op);
        break;
    case OP_ERASE:
        do {
            isb = mt_result(u, sim_tape_wrgap(uptr, ERASE_LENGTH));
            if (!isb && (mt_repeat[u] > 0))
                mt_repeat[u]--;
            } while (!isb && (mt_repeat[u] > 0) && !sim_tape_eot(uptr));    /* p.4-7 */
        break;
    case OP_WTM:
        isb = mt_result(u, sim_tape_wrtmk(uptr));
        if (!isb)
            mt_st1[u] |= S1_TMARK;                      /* the drive reads it back - p.4-7 */
        break;
    case OP_READ:
        isb = mt_read(u, w);
        break;
    case OP_WRITE:
        isb = mt_write(u, w);
        break;
    }
if (sim_tape_eot(uptr)) {
    mt_st1[u] |= S1_EOT;
    if ((op == OP_ERASE) || (op == OP_WTM) || (op == OP_WRITE))
        isb |= ISB_STATUS;                              /* pp.4-7, 4-8 */
    }
if (start && (w[1] & W1_PE) && !sim_tape_bot(uptr))
    mt_st1[u] |= S1_IDENTS;
mt_st1[u] |= mt_current(u) | S1_SENT | ((w[1] & W1_LOW) ? S1_LOW : 0);
if (mt_st2[u] & ~S2_CRCPAR)
    mt_st1[u] |= S1_ERROR;
return isb;
}

/* The residual status block, which takes the place of an exception for a record of
   the wrong length - pp.4-5, 4-6.  Returns the ISB. */

static uint32 mt_suppress(uint32 u, const uint16 *w, uint32 isb)
{
uint16 rsb[6];
uint32 flags = (w[0] & W0_CHAIN) ? 0 : RSB_END, bad;

if (isb & ~(ISB_STATUS | ISB_LENGTH))
    return isb;
if (isb == (ISB_STATUS | ISB_LENGTH)) {
    flags |= RSB_LENGTH;
    if (!(mt_st2[u] & ~S2_CRCPAR)) {
        isb = 0;
        mt_iib[u] = 0x80;                               /* permissive device end - p.4-11 */
        }
    }
else if (!isb)
    flags |= RSB_GOOD;
rsb[0] = mt_rescount[u];
rsb[1] = (uint16)flags;
rsb[2] = mt_over[u];
rsb[3] = mt_residual[u];
rsb[4] = mt_st2[u];
rsb[5] = mt_dcb_addr[u];
if ((bad = mt_put_words(u, w[4], 0, rsb, 6)))          /* key 0, like the DCB - GA34-0152 p.5-4 */
    return bad;
return isb;
}

/* Start Status and Start Cycle Steal Status - pp.4-8, 4-9.  Returns the ISB. */

static uint32 mt_sense(uint32 u, const uint16 *w, uint32 cmd, uint32 residual)
{
uint16 s[8];
uint32 count = (cmd == 0x7E) ? 2 : 16;

if ((w[0] & ~0x0700) != W0_INPUT)
    return mt_bad_dcb(u, 0);
if (w[6] != count)
    return mt_bad_dcb(u, 6);
if (w[7] & 1)
    return mt_bad_dcb(u, 7);
if (cmd == 0x7E)
    s[0] = (uint16)mt_current(u);
else {
    s[0] = (uint16)residual;
    s[1] = mt_rescount[u];
    s[2] = mt_over[u];
    s[3] = mt_st1[u];
    s[4] = mt_st2[u];
    s[5] = (uint16)mt_current(u);
    s[6] = mt_repeat[u];
    s[7] = mt_last_dcb[u];
    }
return mt_put_words(u, w[7], DCB_ADDR_KEY(w[0]), s, count / 2);
}

/* Diagnostic wraps B to D.  The manual only names them.  IBM's diagnostic 5811 has
   the data that goes out at the start of its buffer and compares what follows it:
   the last word sent, the data, and then the fill byte from DCB word 1.  In B and C
   the first byte of the data is lost. */

static uint32 mt_wrap(uint32 u, const uint16 *w, uint32 out)
{
uint32 key = DCB_ADDR_KEY(w[0]), lost = (out == WRAP_D) ? 0 : 1, isb;
uint8 *in = mt_buf + out;

if (w[6] <= out)
    return 0;
if ((isb = mt_steal(u, w[7], key, 0, mt_buf, out)))
    return isb;
memset(in, w[1] >> 8, 2 + out + w[6]);
memcpy(in, mt_buf + out - 2, 2);
memcpy(in + 2, mt_buf + lost, out - lost);
return mt_steal(u, w[7] + out, key, 1, in, w[6] - out);
}

/* Start Cycle Steal Diagnostic - p.4-8.  The attachment has nothing wrong with it. */

static uint32 mt_diagnose(uint32 u, const uint16 *w)
{
static const uint16 sums[2] = { 0, 0 };                 /* calculated, reference */
uint32 key = DCB_ADDR_KEY(w[0]), i;

switch (w[0] & 0xFF) {
    case 0x01: case 0x05: case 0x06:                    /* wraps A, E, F */
        return 0;
    case 0x02: case 0x03:
        return mt_wrap(u, w, WRAP_BC);
    case 0x04:
        return mt_wrap(u, w, WRAP_D);
    case 0x10:
        return mt_steal(u, w[7], key, 1, mt_patch, (w[6] < PATCH_SIZE) ? w[6] : PATCH_SIZE);
    case 0x11:
        return mt_steal(u, w[7], key, 0, mt_patch, (w[6] < PATCH_SIZE) ? w[6] : PATCH_SIZE);
    case 0x12:
        return mt_put_words(u, w[7], key, sums, 2);
    case 0x13:                                          /* 5801 wants each byte twice: 0000 0101 ... */
        for (i = 0; i < w[6]; i++)
            mt_buf[i] = (uint8)(i >> 1);
        return mt_steal(u, w[7], key, 1, mt_buf, w[6]);
    case 0x14:
        return mt_steal(u, w[7], key, 0, mt_buf, w[6]);
    }
return mt_bad_dcb(u, 0);
}

/* Operation service: one DCB */

t_stat mt_svc(UNIT *uptr)
{
uint32 u = (uint32)(uptr - mt_unit), i, isb, residual = mt_residual[u];
uint8 b[16];
uint16 w[8];

if ((mt_cmd[u] == 0x41) || (mt_cmd[u] == 0x4C)) {       /* p.4-4; 5801 waits for the interrupt */
    mt_busy[u] = 0;
    mt_interrupt(u, INTCC_DEVEND, 0);
    return SCPE_OK;
    }
if ((mt_cmd[u] != 0x70) && (mt_cmd[u] != 0x7E) && (mt_cmd[u] != 0x7F) &&
    (mt_cmd[u] != 0x7D)) {                              /* 7D works at any drive: 5801 needs it at 4D */
    mt_busy[u] = 0;
    mt_interrupt(u, INTCC_EXCEPTION, ISB_REJECT);
    return SCPE_OK;
    }
isb = mt_steal(u, mt_dcb_addr[u], 0, 0, b, 16);
for (i = 0; i < 8; i++)
    w[i] = (uint16)((b[2 * i] << 8) | b[2 * i + 1]);
if (!isb)
    sim_debug(DBG_CMD, &mt_dev, "MT%d cmd=%02X DCB@%04X %04X %04X %04X %04X %04X %04X %04X %04X\n",
              u, mt_cmd[u], mt_dcb_addr[u], w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
if (mt_cmd[u] != 0x70) {
    if (!isb)
        isb = (mt_cmd[u] == 0x7D) ? mt_diagnose(u, w) : mt_sense(u, w, mt_cmd[u], residual);
    if (!isb)
        mt_residual[u] = (uint16)residual;              /* it is that of a Start - p.4-9 */
    }
else {
    mt_last_dcb[u] = mt_dcb_addr[u];
    if (!isb) {
        isb = mt_execute(u, w);
        if (w[0] & W0_SUPPRESS)
            isb = mt_suppress(u, w, isb);
        }
    if (!isb && (w[0] & W0_CHAIN)) {
        mt_dcb_addr[u] = w[5];
        sim_activate(uptr, MT_OP_TIME);
        return SCPE_OK;
        }
    }
mt_busy[u] = 0;
mt_interrupt(u, isb ? INTCC_EXCEPTION : INTCC_DEVEND, isb ? isb : mt_iib[u]);
return SCPE_OK;
}

/* I/O commands - pp.4-3 to 4-10.  Busy lasts until the interrupt is accepted. */

uint32 mt_io(uint32 dev, uint32 cmd, uint16 *data)
{
uint32 u = dev - MT_DEVADDR, i;
uint32 busy;

if ((u >= MT_DRIVES) || (mt_unit[u].flags & UNIT_DIS))
    return IOCC_NOT_ATTACHED;
busy = mt_busy[u] || mt_held[u] || dev_int[dev].pending;

sim_debug(DBG_CMD, &mt_dev, "MT%d command %02X data=%04X%s\n", u, cmd, *data, busy ? " (busy)" : "");
switch (cmd) {

    case 0x20:                                          /* Read ID */
        *data = ((mt_unit[2].flags & mt_unit[3].flags) & UNIT_DIS) ? 0x3186 : 0x3286;
        return IOCC_SATISFACTORY;

    case 0x60:                                          /* Prepare */
        for (i = 0; i < MT_DRIVES; i++)
            mt_held[i] |= mt_withdraw(i);
        mt_level = IO_PREP_LEVEL(*data) & (NUM_LEVELS - 1);
        mt_armed[u] = IO_PREP_IENABLE(*data);
        for (i = 0; i < MT_DRIVES; i++)
            mt_present(i);
        return IOCC_SATISFACTORY;

    case 0x6F:                                          /* Device Reset */
    case 0xF0:                                          /* Halt I/O */
        sim_cancel(&mt_unit[u]);
        mt_busy[u] = mt_held[u] = 0;
        mt_withdraw(u);
        return IOCC_SATISFACTORY;

    default:
        if (busy)
            return IOCC_BUSY;
        if (((cmd & 0xF0) != 0x70) && ((cmd & 0xE0) != 0x40))
            return IOCC_CMD_REJECT;
        if (((cmd & 0xF0) == 0x70) && (*data & 1))
            return IOCC_CMD_REJECT;
        mt_cmd[u] = (uint8)cmd;                         /* unknown Start or Write: rejected later */
        mt_dcb_addr[u] = *data;
        mt_iib[u] = 0;
        mt_busy[u] = 1;
        sim_activate(&mt_unit[u], MT_OP_TIME);
        return IOCC_SATISFACTORY;
    }
}

/* --- Operator --- */

/* A drive that becomes ready asks for attention - p.4-10 */

static void mt_now_ready(uint32 u)
{
if (!mt_armed[u] || mt_busy[u])
    return;
if (dev_int[MT_DEVADDR + u].pending)
    dev_int[MT_DEVADDR + u].cc |= INTCC_ATTN;
else mt_interrupt(u, INTCC_ATTN, 0);
}

t_stat mt_reset(DEVICE *dptr)
{
uint32 u;

for (u = 0; u < MT_DRIVES; u++) {
    sim_cancel(&mt_unit[u]);
    sim_tape_reset(&mt_unit[u]);
    sim_tape_set_dens(&mt_unit[u], MT_DENS_1600, NULL, NULL);   /* for the length of an erase */
    mt_withdraw(u);
    mt_busy[u] = mt_held[u] = mt_armed[u] = mt_iib[u] = 0;
    if (sim_switches & SWMASK('P')) {
        mt_residual[u] = mt_rescount[u] = mt_over[u] = mt_repeat[u] = mt_last_dcb[u] = 0;
        mt_st1[u] = mt_st2[u] = 0;
        mt_offline[u] = 0;
        }
    }
mt_level = 0;
return SCPE_OK;
}

t_stat mt_attach(UNIT *uptr, CONST char *cptr)
{
uint32 u = (uint32)(uptr - mt_unit);
t_stat r = sim_tape_attach(uptr, cptr);

if (r != SCPE_OK)
    return r;
mt_offline[u] = 0;
mt_now_ready(u);
return SCPE_OK;
}

t_stat mt_detach(UNIT *uptr)
{
return sim_tape_detach(uptr);
}

t_stat mt_set_online(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
uint32 u = (uint32)(uptr - mt_unit);
t_bool was = mt_ready(u);

if (cptr)
    return SCPE_ARG;
mt_offline[u] = !val;
if (!was && mt_ready(u))
    mt_now_ready(u);
return SCPE_OK;
}

t_stat mt_show_online(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
fprintf(st, mt_offline[uptr - mt_unit] ? "offline" : "online");
return SCPE_OK;
}

t_stat mt_help(FILE *st, DEVICE *dptr, UNIT *uptr, int32 flag, const char *cptr)
{
fprintf(st, "IBM 4969 Magnetic Tape Subsystem (%s)\n\n", dptr->name);
fprintf(st, "Up to four dual-density drives (800 and 1600 bpi) at addresses %02X to %02X.\n",
        MT_DEVADDR, MT_DEVADDR + MT_DRIVES - 1);
fprintf(st, "Two are there at first; SET MT2 ENABLED adds the third.\n\n");
fprintf(st, "  sim> set mt enabled\n");
fprintf(st, "  sim> attach mt0 backup.tap      (-n for a new tape, -r without a write ring)\n\n");
fprintf(st, "A program can take a drive offline; SET MT0 ONLINE brings it back.  A tape has no\n");
fprintf(st, "end unless SET MT0 CAPACITY gives it one before ATTACH.\n");
fprint_set_help(st, dptr);
fprint_show_help(st, dptr);
fprint_reg_help(st, dptr);
return SCPE_OK;
}

const char *mt_description(DEVICE *dptr)
{
return "4969 magnetic tape";
}
