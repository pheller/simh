/* series1_lpt.c: IBM 4974 Printer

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


   IBM 4974 Printer - GA34-0025-3 (page references below are to it)
   Device address: 0x01 (where EDX looks for it)
   Device ID:      0x0206

   Commands:
     0x20  Read ID
     0x60  Prepare
     0x6F  Device Reset
     0x70  Start
     0x7D  Start Diagnostic (not in the manual)
     0x7F  Start Cycle Steal Status

   132 columns.  The printer is a file: ATTACH LPT <file> adds to the end of it.
   Without a file the printer has no power.  A new line is LF, a new form is FF
   and overprinting is CR.  Characters are UTF-8.

   Every printed character comes from the wire-image buffer.  This device looks a
   character up there as the printer does, to find out if it prints, but writes
   the character that its code usually stands for, whatever its dots are.
*/

#include "series1_defs.h"

extern uint8 M[];

#define LPT_DEVADDR     0x01                            /* EDX starter system */
#define LPT_DEVID       0x0206                          /* p.2-3 */
#define LPT_COLS        132
#define LPT_OP_TIME     200                             /* instructions per DCB */
#define LPT_HEAD_TIME   100000                          /* head back at rest after printing */

/* DCB word 0 - pp.2-5 to 2-8 */
#define W0_CHAIN        0x8000
#define W0_INPUT        0x2000
#define W0_FORMS        0x0080
#define W0_INIT         0x0040
#define W0_WIRE         0x0020
#define W0_DIAG         0x0010
#define W0_8LPI         0x0008
#define W0_RETRY        0x0001
#define W0_ZERO         0x5806                          /* must be 0 */

/* Interrupt status byte - p.2-14 */
#define ISB_STATUS      0x80
#define ISB_REJECT      0x40
#define ISB_SPEC        0x10
#define ISB_ADDR        0x04

/* Device status, status word 1 - pp.2-11, 2-12 */
#define ST_NOTREADY     0x8000
#define ST_OVERFLOW     0x0010
#define ST_BADWIRE      0x0004

/* Status words 5 and 6 - "not explained in this manual" (p.2-12).  IBM's diagnostic
   6401 wants the first bit on just after printing and off when the printer rests,
   and one of 0010 and 0020 on, but never both. */
#define ST5_HEAD        0x0004
#define ST6_MARK        0x0010

/* Interrupt condition codes - p.2-13 */
#define INTCC_EXCEPTION 2
#define INTCC_DEVEND    3
#define INTCC_ATTN      4

#define DBG_CMD         0x01
#define DBG_INT         0x02

#define WIRE_SIZE       1792                            /* p.2-9 */
#define DIAG_SIZE       2048

uint32 lpt_io(uint32 dev, uint32 cmd, uint16 *data);
t_stat lpt_svc(UNIT *uptr);
t_stat lpt_head_svc(UNIT *uptr);
t_stat lpt_reset(DEVICE *dptr);
t_stat lpt_attach(UNIT *uptr, CONST char *cptr);
t_stat lpt_detach(UNIT *uptr);
t_stat lpt_set_tof(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat lpt_help(FILE *st, DEVICE *dptr, UNIT *uptr, int32 flag, const char *cptr);
const char *lpt_description(DEVICE *dptr);

/* Printer state */
static uint32 lpt_line = 1;                             /* current line of the form */
static uint32 lpt_length = 66;                          /* p.2-12 */
static uint32 lpt_overflow = 60;
static uint32 lpt_custom = 0;                           /* wire images from the program */
static uint8 lpt_wire[WIRE_SIZE];
static uint8 lpt_diag[DIAG_SIZE];
static uint8 lpt_alt[256];                              /* alternate character, or 0 */
static uint8 lpt_buf[LPT_COLS];
static uint32 lpt_len = 0;

/* What the file has on the current line */
static uint32 lpt_inked = 0;                            /* something is printed there */
static uint32 lpt_owed = 0;                             /* new lines not written yet */

/* Attachment state */
static uint32 lpt_level = 0;
static uint32 lpt_armed = 0;
static uint32 lpt_busy = 0;
static uint32 lpt_held = 0;                             /* interrupt not yet enabled */
static uint32 lpt_held_cc = 0, lpt_held_iib = 0;
static uint32 lpt_cmd = 0;
static uint32 lpt_dcb_addr = 0;
static uint32 lpt_isb = 0;
static uint32 lpt_residual = 0;                         /* status word 0 */
static uint32 lpt_status = 0;                           /* status word 1 */
static uint32 lpt_togo = 0;                             /* residual line count */
static uint32 lpt_unprinted = 0;                        /* a retry has to print */

static S1_DIB lpt_dib = { LPT_DEVADDR, 1, &lpt_io };

static UNIT lpt_unit[] = {
    { UDATA (&lpt_svc, UNIT_ATTABLE | UNIT_SEQ | UNIT_TEXT, 0) },
    { UDATA (&lpt_head_svc, UNIT_DIS, 0) }              /* active: the head moves */
    };

static REG lpt_reg[] = {
    { DRDATAD (LINE, lpt_line, 8, "current line of the form") },
    { DRDATAD (LENGTH, lpt_length, 8, "form length") },
    { DRDATAD (OVLINE, lpt_overflow, 8, "overflow line") },
    { FLDATAD (CUSTOM, lpt_custom, 0, "wire images loaded by the program") },
    { BRDATA (WIRE, lpt_wire, 16, 8, WIRE_SIZE), REG_HIDDEN },
    { BRDATA (DIAG, lpt_diag, 16, 8, DIAG_SIZE), REG_HIDDEN },
    { BRDATA (ALT, lpt_alt, 16, 8, 256), REG_HIDDEN },
    { BRDATA (LPTBUF, lpt_buf, 16, 8, LPT_COLS), REG_HIDDEN },
    { DRDATA (LPTLEN, lpt_len, 8), REG_HIDDEN },
    { FLDATA (INKED, lpt_inked, 0), REG_HIDDEN },
    { DRDATA (OWED, lpt_owed, 8), REG_HIDDEN },
    { HRDATAD (LPTLVL, lpt_level, 4, "interrupt level") },
    { FLDATAD (LPTARM, lpt_armed, 0, "interrupts enabled") },
    { FLDATAD (LPTBUSY, lpt_busy, 0, "operation in progress") },
    { FLDATAD (LPTHELD, lpt_held, 0, "interrupt held until enabled") },
    { HRDATAD (LPTHCC, lpt_held_cc, 3, "its condition code") },
    { HRDATAD (LPTHIIB, lpt_held_iib, 8, "its status") },
    { HRDATAD (LPTCMD, lpt_cmd, 8, "current command") },
    { HRDATAD (LPTDCB, lpt_dcb_addr, 16, "DCB address") },
    { HRDATAD (LPTISB, lpt_isb, 8, "interrupt status byte") },
    { HRDATAD (LPTRES, lpt_residual, 16, "residual address") },
    { HRDATAD (LPTST, lpt_status, 16, "device status") },
    { DRDATAD (TOGO, lpt_togo, 8, "residual line count") },
    { FLDATA (UNPRINTED, lpt_unprinted, 0), REG_HIDDEN },
    { NULL }
    };

static MTAB lpt_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, NULL, "TOF",
      &lpt_set_tof, NULL, NULL, "Mode switch to TOP: this is line 1 of the form" },
    { 0 }
    };

static DEBTAB lpt_debug[] = {
    { "CMD", DBG_CMD, "commands and DCBs" },
    { "INT", DBG_INT, "interrupts" },
    { NULL, 0 }
    };

DEVICE lpt_dev = {
    "LPT", lpt_unit, lpt_reg, lpt_mod,
    2, 16, 16, 1, 16, 8,
    NULL, NULL, &lpt_reset,
    NULL, &lpt_attach, &lpt_detach,
    &lpt_dib, DEV_DISABLE | DEV_DIS | DEV_DEBUG, 0,
    lpt_debug, NULL, NULL, &lpt_help, NULL, NULL,
    &lpt_description
    };

/* --- Characters --- */

/* EBCDIC other than letters and digits.  std marks the ones in the printer's own
   wire images: 64 characters and five more (p.2-6); the rest need images from the
   program, as in the 96-character table of Appendix B. */
static const struct { uint8 ebc, std; const char *utf; } lpt_graphic[] = {
    { 0x4A, 1, "\302\242" }, { 0x4B, 1, "." }, { 0x4C, 1, "<" }, { 0x4D, 1, "(" },
    { 0x4E, 1, "+" }, { 0x4F, 1, "|" }, { 0x50, 1, "&" }, { 0x5A, 1, "!" },
    { 0x5B, 1, "$" }, { 0x5C, 1, "*" }, { 0x5D, 1, ")" }, { 0x5E, 1, ";" },
    { 0x5F, 1, "\302\254" }, { 0x60, 1, "-" }, { 0x61, 1, "/" }, { 0x6A, 1, "\302\246" },
    { 0x6B, 1, "," }, { 0x6C, 1, "%" }, { 0x6D, 1, "_" }, { 0x6E, 1, ">" },
    { 0x6F, 1, "?" }, { 0x79, 1, "`" }, { 0x7A, 1, ":" }, { 0x7B, 1, "#" },
    { 0x7C, 1, "@" }, { 0x7D, 1, "'" }, { 0x7E, 1, "=" }, { 0x7F, 1, "\"" },
    { 0xA1, 1, "~" }, { 0xC0, 1, "{" }, { 0xD0, 1, "}" }, { 0xE0, 1, "\\" },
    { 0, 0, NULL } };

/* Alternate characters 1 to 42 - Figure 2-5 */
static const struct { uint8 ebc; const char *utf; } lpt_alternate[42] = {
    { 0x4A, "#" }, { 0x4F, "!" }, { 0x5A, "$" }, { 0x5B, "\302\243" },
    { 0x7B, "\303\204" }, { 0x7C, "\303\226" }, { 0x4A, "$" }, { 0x4A, "[" },
    { 0x5A, "]" }, { 0x5F, "^" }, { 0x7C, "\303\240" }, { 0xE0, "\303\247" },
    { 0x4A, "\302\260" }, { 0x5A, "\302\247" }, { 0x7B, "\302\243" }, { 0x5A, "\303\251" },
    { 0x7C, "\302\247" }, { 0x4A, "\302\243" }, { 0x5B, "\302\245" }, { 0xE0, "$" },
    { 0x4A, "\302\247" }, { 0x5A, "\302\244" }, { 0x5B, "\303\205" }, { 0xE0, "\303\211" },
    { 0x7B, "\303\206" }, { 0x7C, "\303\230" }, { 0x4C, "\303\247" }, { 0x7B, "\303\203" },
    { 0x7C, "\303\225" }, { 0x5B, "\342\202\247" }, { 0x7B, "\303\221" }, { 0x4A, "\303\211" },
    { 0x5B, "\303\207" }, { 0x5A, "/" }, { 0xA1, "\342\210\236" }, { 0xE0, "b" },
    { 0x7B, "\303\225" }, { 0x7C, "\303\203" }, { 0x4A, "\303\204" }, { 0x5A, "\303\234" },
    { 0x4A, "\303\240" }, { 0xE0, "\303\226" } };

/* The character for a code, and whether the printer's own images have it */

static const char *lpt_char(uint8 c, uint32 *std)
{
static char s[2];
uint32 row = c >> 4, col = c & 0xF, i;
char a = 0;

*std = 1;
if (lpt_alt[c])
    return lpt_alternate[lpt_alt[c] - 1].utf;
if (col <= 9) {
    if (row == 0xF) a = '0' + col;
    else if (col >= 1) {
        if (row == 0xC) a = 'A' + col - 1;
        else if (row == 0xD) a = 'J' + col - 1;
        else if ((row == 0xE) && (col >= 2)) a = 'S' + col - 2;
        else if (row == 0x8) a = 'a' + col - 1;
        else if (row == 0x9) a = 'j' + col - 1;
        else if ((row == 0xA) && (col >= 2)) a = 's' + col - 2;
        }
    }
if (a) {
    *std = (row >= 0xC);                                /* capitals and digits */
    s[0] = a;
    return s;
    }
for (i = 0; lpt_graphic[i].ebc; i++)
    if (c == lpt_graphic[i].ebc)
        return lpt_graphic[i].utf;
*std = 0;
return "?";                                             /* the program's own character */
}

/* Look a character up in the program's wire images - p.2-18.  Returns 1 if it is
   there, 0 if it is not printed, -1 after four tries, which is a check. */

static int lpt_find(uint8 c)
{
uint32 at = 8 * (c & 0x3F), tries, step;

for (tries = 0; tries < 4; tries++) {
    if (at + 8 > WIRE_SIZE)
        return -1;
    if ((lpt_wire[at] >> 6) == (c >> 6)) {
        for (step = 1; step < 8; step++)
            if (lpt_wire[at + step])
                return 1;
        return 0;                                       /* a null character */
        }
    step = lpt_wire[at] & 0x3F;
    if (step == 0)
        return 0;
    at += 8 * (step + 3);
    }
return -1;
}

/* --- Paper --- */

static void lpt_put(const char *s)
{
if (lpt_unit[0].flags & UNIT_ATT) {
    fputs(s, lpt_unit[0].fileref);
    lpt_unit[0].pos += (t_addr)strlen(s);               /* SIMH goes there on each RUN */
    }
}

/* Move up one line.  A new form drops the blank lines that end the old one. */

static void lpt_feed(void)
{
if (lpt_line >= lpt_length) {
    lpt_put(lpt_inked ? "\n\f" : "\f");
    lpt_line = 1;
    lpt_inked = lpt_owed = 0;
    return;
    }
lpt_line++;
if (lpt_inked)
    lpt_put("\n");
else lpt_owed++;
lpt_inked = 0;
}

/* Move the forms.  They stop at the overflow line - p.2-9.  Returns 1 if they did.
   No line has the number 0 or one past the form, so those mean no overflow line. */

static uint32 lpt_move(void)
{
while (lpt_togo > 0) {
    lpt_feed();
    lpt_togo--;
    if (lpt_line == lpt_overflow)
        return 1;
    }
return 0;
}

static uint32 lpt_print(void)
{
uint32 i, end = 0, std, bad = 0;
const char *text[LPT_COLS];
static char own[LPT_COLS][8];

for (i = 0; i < lpt_len; i++) {
    int found = 1;

    strcpy(own[i], lpt_char(lpt_buf[i], &std));
    if (lpt_buf[i] == 0x40) found = 0;                  /* a blank is not looked up */
    else if (lpt_custom) found = lpt_find(lpt_buf[i]);
    else found = std;
    if (found < 0)
        bad = 1;
    text[i] = (found > 0) ? own[i] : " ";
    if (found > 0)
        end = i + 1;
    }
if (bad)
    return ST_BADWIRE;
if (end == 0)
    return 0;
for ( ; lpt_owed > 0; lpt_owed--)
    lpt_put("\n");
if (lpt_inked)
    lpt_put("\r");
for (i = 0; i < end; i++)
    lpt_put(text[i]);
lpt_inked = 1;
return 0;
}

/* --- Attachment --- */

/* An interrupt that Prepare has not enabled is held, and the printer stays busy */

static void lpt_present(void)
{
if (!lpt_held || !lpt_armed)
    return;
lpt_held = 0;
dev_int[LPT_DEVADDR].pending = 1;
dev_int[LPT_DEVADDR].level = lpt_level;
dev_int[LPT_DEVADDR].cc = lpt_held_cc;
dev_int[LPT_DEVADDR].devaddr = LPT_DEVADDR;
dev_int[LPT_DEVADDR].iib = lpt_held_iib;
io_set_int(lpt_level);
sim_debug(DBG_INT, &lpt_dev, "interrupt level=%d cc=%d iib=%02X status=%04X\n",
          lpt_level, lpt_held_cc, lpt_held_iib, lpt_status);
}

static void lpt_interrupt(uint32 cc, uint32 iib)
{
lpt_held = 1;
lpt_held_cc = cc;
lpt_held_iib = iib;
lpt_present();
}

/* Take back an interrupt that has not been accepted.  Returns 1 if there was one. */

static uint32 lpt_withdraw(void)
{
if (!dev_int[LPT_DEVADDR].pending)
    return 0;
dev_int[LPT_DEVADDR].pending = 0;
recompute_int_level(dev_int[LPT_DEVADDR].level);
return 1;
}

/* Cycle steal one byte.  Returns 0, or the ISB if the address is invalid. */

static uint32 lpt_steal(uint32 addr, uint32 key, int write, uint8 *byte)
{
uint32 pa = xlat_io((uint16)addr, key);

if (xlat_fault) {
    xlat_fault = 0;
    return ISB_ADDR;
    }
if (write) {
    M[pa & PAMASK] = *byte;
    MC_CLEAR(pa & PAMASK);
    }
else *byte = M[pa & PAMASK];
return 0;
}

/* Transfer data and keep the residual address: the last byte - p.2-10 */

static uint32 lpt_transfer(const uint16 *w, uint8 *buf)
{
uint32 i, isb;

for (i = 0; i < w[6]; i++) {
    lpt_residual = (w[7] + i) & AMASK;
    if ((isb = lpt_steal(w[7] + i, DCB_ADDR_KEY(w[0]), (w[0] & W0_INPUT) != 0, &buf[i])))
        return isb;
    }
return 0;
}

static uint32 lpt_fetch_dcb(uint16 *w)
{
uint32 i, isb;
uint8 hi, lo;

for (i = 0; i < 8; i++) {
    lpt_residual = (lpt_dcb_addr + 2 * i + 1) & AMASK;
    if ((isb = lpt_steal(lpt_dcb_addr + 2 * i, 0, 0, &hi)) ||
        (isb = lpt_steal(lpt_dcb_addr + 2 * i + 1, 0, 0, &lo)))
        return isb;
    w[i] = (hi << 8) | lo;
    }
return 0;
}

/* Is the DCB of a Start correct? - pp.2-5 to 2-9 */

static int lpt_dcb_ok(const uint16 *w)
{
uint32 w0 = w[0], length = (w0 & W0_FORMS) ? w[1] >> 8 : lpt_length, max = LPT_COLS;

if ((w0 & W0_ZERO) || ((w0 & W0_CHAIN) && (w[5] & 1)))
    return 0;
if ((w0 & W0_INPUT) && !(w0 & W0_DIAG))                 /* only diagnostic data comes back */
    return 0;
if (w0 & W0_INIT) max = 8;
else if (w0 & W0_WIRE) max = WIRE_SIZE;
else if (w0 & W0_DIAG) {
    if (w[4] >= DIAG_SIZE)
        return 0;
    max = DIAG_SIZE - w[4];
    }
return (w[6] <= max) && (length > 0) && ((w[2] >> 8) <= length);
}

/* Finish the forms movement and print.  Returns the ISB. */

static uint32 lpt_finish(void)
{
if (!(lpt_unit[0].flags & UNIT_ATT)) {                  /* no power */
    lpt_status = ST_NOTREADY;
    return ISB_STATUS;
    }
if (lpt_move())
    lpt_status |= ST_OVERFLOW;
if (lpt_togo == 0) {                                    /* past overflow nothing prints - p.2-11 */
    if (lpt_unprinted) {
        lpt_status |= lpt_print();
        sim_cancel(&lpt_unit[1]);
        sim_activate(&lpt_unit[1], LPT_HEAD_TIME);
        }
    if (!(lpt_status & ST_BADWIRE))
        lpt_unprinted = 0;
    }
fflush(lpt_unit[0].fileref);
return lpt_status ? ISB_STATUS : 0;
}

/* One DCB of a Start.  Returns the ISB. */

static uint32 lpt_execute(const uint16 *w)
{
uint32 w0 = w[0], skip = w[2] >> 8, isb, i;
uint8 bits[8];

lpt_status = 0;
if (!lpt_dcb_ok(w))
    return ISB_SPEC;
if ((w0 & W0_RETRY) && (lpt_isb & ISB_STATUS))          /* go on where it stopped - p.2-7 */
    return lpt_finish();

if (w0 & W0_FORMS) {
    lpt_length = w[1] >> 8;
    lpt_overflow = w[1] & 0xFF;
    if (lpt_line > lpt_length)
        lpt_line = 1;
    }
if (w0 & W0_INIT) {                                     /* own images, then alternates */
    if ((isb = lpt_transfer(w, bits)))
        return isb;
    lpt_custom = 0;
    memset(lpt_alt, 0, sizeof(lpt_alt));
    for (i = 0; (i < 8 * (uint32)w[6]) && (i < 42); i++)
        if (bits[i / 8] & (0x80 >> (i % 8)))
            lpt_alt[lpt_alternate[i].ebc] = (uint8)(i + 1);
    return 0;
    }
if (w0 & W0_WIRE) {
    if ((isb = lpt_transfer(w, lpt_wire)))
        return isb;
    lpt_custom = 1;
    memset(lpt_alt, 0, sizeof(lpt_alt));
    return 0;
    }
if (w0 & W0_DIAG)                                       /* also the 8-lines-per-inch data */
    return lpt_transfer(w, &lpt_diag[w[4]]);

if ((isb = lpt_transfer(w, lpt_buf)))
    return isb;
lpt_len = w[6];
lpt_unprinted = (lpt_len > 0);
/* p.2-9 has "less" for "greater": a line that is not ahead is on the next form */
if (skip == 0) lpt_togo = w[2] & 0xFF;                  /* space */
else if (skip > lpt_line) lpt_togo = skip - lpt_line;
else lpt_togo = lpt_length - lpt_line + skip;
return lpt_finish();
}

/* Start Cycle Steal Status - pp.2-10 to 2-12 */

static uint32 lpt_sense(const uint16 *w)
{
uint16 s[8];
uint32 i, isb;
uint8 c;

if ((w[0] & (0xFFFF & ~0x0700)) != W0_INPUT || (w[6] > 16) || (w[6] & 1) || (w[7] & 1))
    return ISB_SPEC;
memset(s, 0, sizeof(s));
s[0] = (uint16)lpt_residual;
s[1] = (uint16)lpt_status;
s[2] = (uint16)((lpt_togo << 8) | lpt_line);
s[3] = (uint16)((lpt_length << 8) | lpt_overflow);
s[5] = sim_is_active(&lpt_unit[1]) ? ST5_HEAD : 0;
s[6] = ST6_MARK;
for (i = 0; i < w[6]; i++) {
    c = (i & 1) ? (s[i / 2] & 0xFF) : (s[i / 2] >> 8);
    if ((isb = lpt_steal(w[7] + i, DCB_ADDR_KEY(w[0]), 1, &c)))
        return isb;
    }
return 0;
}

/* Start Diagnostic.  The manual does not have it; IBM's diagnostic 6401 reads six
   words.  The second must be the complement of the first and the fourth of the
   third.  In the others, each bit that is on is a fault. */

static uint32 lpt_diagnose(const uint16 *w)
{
uint32 i, isb;
uint8 c;

if (!(w[0] & W0_INPUT) || (w[7] & 1))
    return ISB_SPEC;
for (i = 0; i < w[6]; i++) {
    c = ((i < 8) && (i & 2)) ? 0xFF : 0;
    if ((isb = lpt_steal(w[7] + i, DCB_ADDR_KEY(w[0]), 1, &c)))
        return isb;
    }
return 0;
}

t_stat lpt_head_svc(UNIT *uptr)
{
return SCPE_OK;
}

/* Operation service: one DCB */

t_stat lpt_svc(UNIT *uptr)
{
uint16 w[8];
uint32 keep = lpt_residual, isb;

if ((lpt_cmd != 0x70) && (lpt_cmd != 0x7D) && (lpt_cmd != 0x7F)) {
    lpt_isb = ISB_REJECT;
    lpt_busy = 0;
    lpt_interrupt(INTCC_EXCEPTION, ISB_REJECT);
    return SCPE_OK;
    }
isb = lpt_fetch_dcb(w);
if (!isb)
    sim_debug(DBG_CMD, &lpt_dev, "DCB@%04X %04X %04X %04X %04X %04X %04X %04X %04X\n",
              lpt_dcb_addr, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
if (lpt_cmd != 0x70) {
    lpt_residual = keep;                                /* not altered - p.2-10 */
    if (!isb)
        isb = (lpt_cmd == 0x7F) ? lpt_sense(w) : lpt_diagnose(w);
    }
else {
    if (!isb)
        isb = lpt_execute(w);
    lpt_isb = isb;
    if (!isb && (w[0] & W0_CHAIN)) {
        lpt_dcb_addr = w[5];
        sim_activate(uptr, LPT_OP_TIME);
        return SCPE_OK;
        }
    }
lpt_busy = 0;
lpt_interrupt(isb ? INTCC_EXCEPTION : INTCC_DEVEND, isb);
return SCPE_OK;
}

/* I/O commands - pp.2-3 to 2-10.  Busy lasts until the interrupt is accepted. */

uint32 lpt_io(uint32 dev, uint32 cmd, uint16 *data)
{
uint32 busy = lpt_busy || lpt_held || dev_int[LPT_DEVADDR].pending;

switch (cmd) {

    case 0x20:                                          /* Read ID */
        if (busy)
            return IOCC_BUSY;
        *data = LPT_DEVID;
        return IOCC_SATISFACTORY;

    case 0x60:                                          /* Prepare */
        lpt_held |= lpt_withdraw();
        lpt_level = IO_PREP_LEVEL(*data) & (NUM_LEVELS - 1);
        lpt_armed = IO_PREP_IENABLE(*data);
        sim_debug(DBG_CMD, &lpt_dev, "Prepare level=%d enable=%d\n", lpt_level, lpt_armed);
        lpt_present();
        return IOCC_SATISFACTORY;

    case 0x6F:                                          /* Device Reset */
    case 0xF0:                                          /* Halt I/O */
        sim_debug(DBG_CMD, &lpt_dev, "Reset\n");
        sim_cancel(&lpt_unit[0]);
        lpt_busy = lpt_held = 0;
        lpt_withdraw();
        return IOCC_SATISFACTORY;

    default:
        if (busy)
            return IOCC_BUSY;
        if (((cmd & 0xF0) != 0x70) && ((cmd & 0xE0) != 0x40))
            return IOCC_CMD_REJECT;
        if (*data & 1)                                  /* odd DCB address - p.2-13 */
            return IOCC_CMD_REJECT;
        lpt_cmd = cmd;                                  /* unknown Start or Write: rejected later */
        lpt_dcb_addr = *data;
        lpt_busy = 1;
        sim_activate(&lpt_unit[0], LPT_OP_TIME);
        return IOCC_SATISFACTORY;
    }
}

/* Reset keeps the form position; turning the power on does not */

t_stat lpt_reset(DEVICE *dptr)
{
sim_cancel(&lpt_unit[0]);
sim_cancel(&lpt_unit[1]);
lpt_withdraw();
lpt_busy = lpt_held = lpt_armed = lpt_level = 0;
lpt_isb = lpt_status = lpt_togo = lpt_unprinted = 0;
if (sim_switches & SWMASK('P')) {
    lpt_length = 66;
    lpt_overflow = 60;
    lpt_line = 1;
    lpt_custom = lpt_residual = 0;
    memset(lpt_alt, 0, sizeof(lpt_alt));
    }
return SCPE_OK;
}

/* Paper in and power on: an attention interrupt - p.2-13 */

t_stat lpt_attach(UNIT *uptr, CONST char *cptr)
{
t_stat r = attach_unit(uptr, cptr);

if (r != SCPE_OK)
    return r;
sim_fseek(uptr->fileref, 0, SEEK_END);
uptr->pos = (t_addr)sim_ftell(uptr->fileref);
lpt_line = 1;
lpt_inked = lpt_owed = 0;
if (lpt_armed && !lpt_busy && !lpt_held && !dev_int[LPT_DEVADDR].pending)
    lpt_interrupt(INTCC_ATTN, 0);
return SCPE_OK;
}

t_stat lpt_detach(UNIT *uptr)
{
if ((uptr->flags & UNIT_ATT) && lpt_inked)
    lpt_put("\n");
lpt_inked = lpt_owed = 0;
sim_cancel(&lpt_unit[1]);
return detach_unit(uptr);
}

t_stat lpt_set_tof(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
if (cptr)
    return SCPE_ARG;
lpt_line = 1;
return SCPE_OK;
}

t_stat lpt_help(FILE *st, DEVICE *dptr, UNIT *uptr, int32 flag, const char *cptr)
{
fprintf(st, "IBM 4974 Printer (%s)\n\n", dptr->name);
fprintf(st, "A 132-column matrix printer at address %02X, where the EDX starter system\n", LPT_DEVADDR);
fprintf(st, "expects one.  It prints to a file:\n\n");
fprintf(st, "  sim> set lpt enabled\n");
fprintf(st, "  sim> attach lpt print.txt       (adds to the file; -n starts a new one)\n\n");
fprintf(st, "A form feed starts each new form.  SET LPT TOF makes the current line the first\n");
fprintf(st, "of the form.  Without a file the printer has no power.\n");
fprint_set_help(st, dptr);
fprint_show_help(st, dptr);
fprint_reg_help(st, dptr);
return SCPE_OK;
}

const char *lpt_description(DEVICE *dptr)
{
return "4974 printer";
}
