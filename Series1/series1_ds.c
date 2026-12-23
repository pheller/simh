/* series1_ds.c: IBM 4979 Display Station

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


   IBM 4979 Display Station - GA34-0026-2 (page references below are to it)
   Device address: 0x04 (where EDX looks for it)
   Device ID:      0x0406

   Commands:
     0x20  Read Device ID
     0x60  Prepare
     0x6F  Device Reset
     0x70  Start (also 0x71 - p.3-11)
     0x7D  Start Diagnostic
     0x7F  Start Cycle Steal Status

   The display holds 24 lines of 80 characters, each protected or not.  Typing
   and editing change only this buffer.  ENTER, ATTN and the PF keys lock the
   keyboard and interrupt with condition code 4; the program then reads the
   buffer and unlocks the keyboard with a Start.

   The screen is shown on a telnet session (ATTACH DS <port>) as an ANSI
   terminal.  SHOW DS SCREEN, SET DS TYPE and SET DS KEY work without one.
*/

#include "series1_defs.h"
#include "sim_tmxr.h"

extern uint8 M[];

#define DS_DEVADDR      0x04
#define DS_DEVID        0x0406

#define DS_COLS         80
#define DS_LINES        24
#define DS_SIZE         (DS_COLS * DS_LINES)
#define DS_LINE_UNITS   5                               /* shift boundary: address / 16 */

#define DS_OP_TIME      200                             /* operation, instructions */
#define DS_POLL_USEC    20000                           /* telnet poll and repaint */

/* DCB word 0 - pp.3-5 to 3-7 */
#define W0_CHAIN        0x8000
#define W0_INPUT        0x2000
#define W0_ERASE_AFTER  0x0080
#define W0_EOF          0x0040
#define W0_EOL          0x0020
#define W0_ERASE        0x0010
#define W0_POST         0x0008
#define W0_PRE          0x0004
#define W0_UP           0x0002
#define W0_SHIFT        0x0001

/* DCB word 4 - p.3-7 */
#define W4_M            0x8000                          /* scatter */
#define W4_PROT         0x4000
#define W4_LOCK         0x2000
#define W4_BLANK        0x1000
#define W4_COUNT        0x00FF

/* Interrupt status byte - p.3-11 */
#define ISB_STATUS      0x80
#define ISB_REJECT      0x40
#define ISB_SPEC        0x10
#define ISB_ADDR        0x04

/* Status word 2 - p.3-12 */
#define CHK_CURSOR      0x20
#define CHK_WIN_RANGE   0x30
#define CHK_WIN_LINE    0x40
#define CHK_WIN_ORDER   0x50
#define CHK_WIN_EQUAL   0x60
#define CHK_CNT_ZERO    0x70
#define CHK_CNT_RANGE   0x80
#define CHK_CNT_WINDOW  0x90
#define CHK_CHAIN       0xA0
#define CHK_BYTES       0xB0
#define CHK_EOF         0x01
#define CHK_EOL         0x02
#define CHK_EOS         0x03

/* Interrupt condition codes - p.3-10 */
#define INTCC_EXCEPTION 2
#define INTCC_DEVEND    3
#define INTCC_ATTN      4

/* Keys.  The first eight are the interrupt codes of p.3-11. */
enum { K_ENTER, K_ATTN, K_PF1, K_PF4, K_PF2, K_PF5, K_PF3, K_PF6,
       K_TAB, K_BACKTAB, K_NEWLINE, K_UP, K_DOWN, K_LEFT, K_RIGHT,
       K_DUPC, K_DUPL, K_EREOL, K_EREOF, K_EREOS, K_INS, K_DEL, K_RESET, K_NONE };

static const char *ds_key_name[] = {
    "ENTER", "ATTN", "PF1", "PF4", "PF2", "PF5", "PF3", "PF6",
    "TAB", "BACKTAB", "NEWLINE", "UP", "DOWN", "LEFT", "RIGHT",
    "DUPC", "DUPL", "EREOL", "EREOF", "EREOS", "INS", "DEL", "RESET", NULL };

/* The 64 characters less space - p.A-1.  0x80 is the cent sign, 0x81 logical NOT. */
static const struct { uint8 ebc, asc; } ds_graphic[] = {
    { 0x4A, 0x80 }, { 0x4B, '.' }, { 0x4C, '<' }, { 0x4D, '(' }, { 0x4E, '+' },
    { 0x4F, '|' }, { 0x50, '&' }, { 0x5A, '!' }, { 0x5B, '$' }, { 0x5C, '*' },
    { 0x5D, ')' }, { 0x5E, ';' }, { 0x5F, 0x81 }, { 0x60, '-' }, { 0x61, '/' },
    { 0x6B, ',' }, { 0x6C, '%' }, { 0x6D, '_' }, { 0x6E, '>' }, { 0x6F, '?' },
    { 0x7A, ':' }, { 0x7B, '#' }, { 0x7C, '@' }, { 0x7D, '\'' }, { 0x7E, '=' },
    { 0x7F, '"' }, { 0xE0, '\\' }, { 0, 0 } };

#define DBG_CMD         0x01
#define DBG_INT         0x02
#define DBG_KEY         0x04

uint32 ds_io(uint32 dev, uint32 cmd, uint16 *data);
t_stat ds_op_svc(UNIT *uptr);
t_stat ds_poll_svc(UNIT *uptr);
t_stat ds_reset(DEVICE *dptr);
t_stat ds_attach(UNIT *uptr, CONST char *cptr);
t_stat ds_detach(UNIT *uptr);
t_stat ds_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat ds_set_key(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat ds_show_screen(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
t_stat ds_help(FILE *st, DEVICE *dptr, UNIT *uptr, int32 flag, const char *cptr);
const char *ds_description(DEVICE *dptr);

/* Display state */
static uint8 ds_buf[DS_SIZE];                           /* EBCDIC, 0 = null */
static uint8 ds_prot[DS_SIZE];                          /* 1 = protected */
static uint32 ds_cursor = 0;
static uint32 ds_locked = 0;                            /* keyboard locked */
static uint32 ds_blank = 0;                             /* screen blanked */
static uint32 ds_insert = 0;                            /* insert mode */

/* Attachment state */
static uint32 ds_level = 0;
static uint32 ds_armed = 0;
static uint32 ds_busy = 0;
static uint32 ds_held = 0;                              /* interrupt not yet enabled */
static uint32 ds_held_cc = 0, ds_held_iib = 0;
static uint32 ds_cmd = 0;
static uint32 ds_dcb_addr = 0;
static uint32 ds_isb = 0;
static uint32 ds_residual = 0;                          /* status word 0 */
static uint32 ds_check = 0;                             /* status word 2 */

/* Telnet session */
static TMLN ds_ldsc = { 0 };
static TMXR ds_mux = { 1, 0, 0, &ds_ldsc };
static uint16 ds_shown[DS_SIZE];                        /* what the terminal shows */
static uint32 ds_shown_cursor, ds_shown_mode;
static char ds_out[DS_SIZE * 24];                       /* output not yet sent */
static uint32 ds_out_len = 0, ds_out_pos = 0;
static char ds_seq[8];                                  /* partial escape sequence */
static uint32 ds_seq_len = 0;

static S1_DIB ds_dib = { DS_DEVADDR, 1, &ds_io };

static UNIT ds_unit[] = {
    { UDATA (&ds_poll_svc, UNIT_ATTABLE, 0) },          /* telnet */
    { UDATA (&ds_op_svc, UNIT_DIS, 0) }                 /* operation in progress */
    };

static REG ds_reg[] = {
    { BRDATA (BUF, ds_buf, 16, 8, DS_SIZE), REG_HIDDEN },
    { BRDATA (PROT, ds_prot, 16, 1, DS_SIZE), REG_HIDDEN },
    { HRDATAD (CURSOR, ds_cursor, 11, "cursor address") },
    { FLDATAD (LOCKED, ds_locked, 0, "keyboard locked") },
    { FLDATAD (BLANK, ds_blank, 0, "screen blanked") },
    { FLDATAD (INSERT, ds_insert, 0, "insert mode") },
    { HRDATAD (DSLVL, ds_level, 4, "interrupt level") },
    { FLDATAD (ARMED, ds_armed, 0, "interrupts enabled") },
    { FLDATAD (BUSY, ds_busy, 0, "operation in progress") },
    { FLDATAD (HELD, ds_held, 0, "interrupt held until enabled") },
    { HRDATAD (HELDCC, ds_held_cc, 3, "its condition code") },
    { HRDATAD (HELDIIB, ds_held_iib, 8, "its status or key code") },
    { HRDATAD (CMD, ds_cmd, 8, "current command") },
    { HRDATAD (DCB, ds_dcb_addr, 16, "DCB address") },
    { HRDATAD (DSISB, ds_isb, 8, "interrupt status byte") },
    { HRDATAD (RESID, ds_residual, 16, "residual address") },
    { HRDATAD (CHECK, ds_check, 16, "DCB and operation checks") },
    { NULL }
    };

static MTAB ds_mod[] = {
    { MTAB_XTD|MTAB_VDV|MTAB_NMO, 0, "SCREEN", NULL,
      NULL, &ds_show_screen, NULL, "Display the screen" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR|MTAB_QUOTE, 0, NULL, "TYPE",
      &ds_set_type, NULL, NULL, "Type characters" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, NULL, "KEY",
      &ds_set_key, NULL, NULL, "Press a key (ENTER, ATTN, PF1-PF6, TAB, ...)" },
    { 0 }
    };

static DEBTAB ds_debug[] = {
    { "CMD", DBG_CMD, "commands and DCBs" },
    { "INT", DBG_INT, "interrupts" },
    { "KEY", DBG_KEY, "keys" },
    { NULL, 0 }
    };

DEVICE ds_dev = {
    "DS", ds_unit, ds_reg, ds_mod,
    2, 16, 16, 1, 16, 8,
    NULL, NULL, &ds_reset,
    NULL, &ds_attach, &ds_detach,
    &ds_dib, DEV_DISABLE | DEV_DIS | DEV_DEBUG | DEV_MUX, 0,
    ds_debug, NULL, NULL, &ds_help, NULL, (void *)&ds_mux,
    &ds_description
    };

/* Characters outside the set become nulls - p.2-2 */

static uint8 ds_filter(uint8 c)
{
int i;

if ((c == 0x40) || ((c >= 0xF0) && (c <= 0xF9)) ||
    ((c >= 0xC1) && (c <= 0xC9)) || ((c >= 0xD1) && (c <= 0xD9)) ||
    ((c >= 0xE2) && (c <= 0xE9)))
    return c;
for (i = 0; ds_graphic[i].ebc; i++)
    if (c == ds_graphic[i].ebc)
        return c;
return 0;
}

static int ds_to_ascii(uint8 c)
{
int i;

if ((c >= 0xF0) && (c <= 0xF9)) return '0' + (c - 0xF0);
if ((c >= 0xC1) && (c <= 0xC9)) return 'A' + (c - 0xC1);
if ((c >= 0xD1) && (c <= 0xD9)) return 'J' + (c - 0xD1);
if ((c >= 0xE2) && (c <= 0xE9)) return 'S' + (c - 0xE2);
for (i = 0; ds_graphic[i].ebc; i++)
    if (c == ds_graphic[i].ebc)
        return ds_graphic[i].asc;
return ' ';
}

/* The keyboard has capitals only.  Returns 0 if there is no such key. */

static uint8 ds_from_ascii(int a)
{
int i;

if ((a >= 'a') && (a <= 'z')) a -= 'a' - 'A';
if (a == ' ') return 0x40;
if ((a >= '0') && (a <= '9')) return 0xF0 + (a - '0');
if ((a >= 'A') && (a <= 'I')) return 0xC1 + (a - 'A');
if ((a >= 'J') && (a <= 'R')) return 0xD1 + (a - 'J');
if ((a >= 'S') && (a <= 'Z')) return 0xE2 + (a - 'S');
if (a == '^') a = 0x81;                                 /* logical NOT */
if (a == '[') a = 0x80;                                 /* cent sign */
for (i = 0; ds_graphic[i].ebc; i++)
    if (a == ds_graphic[i].asc)
        return ds_graphic[i].ebc;
return 0;
}

/* An interrupt that Prepare has not enabled is held, and the display stays busy.
   IBM's diagnostic 4400 checks that. */

static void ds_present(void)
{
if (!ds_held || !ds_armed)
    return;
ds_held = 0;
dev_int[DS_DEVADDR].pending = 1;
dev_int[DS_DEVADDR].level = ds_level;
dev_int[DS_DEVADDR].cc = ds_held_cc;
dev_int[DS_DEVADDR].devaddr = DS_DEVADDR;
dev_int[DS_DEVADDR].iib = ds_held_iib;
io_set_int(ds_level);
sim_debug(DBG_INT, &ds_dev, "interrupt level=%d cc=%d iib=%02X check=%02X\n",
          ds_level, ds_held_cc, ds_held_iib, ds_check);
}

static void ds_interrupt(uint32 cc, uint32 iib)
{
ds_held = 1;
ds_held_cc = cc;
ds_held_iib = iib;
ds_present();
}

/* Take back an interrupt that has not been accepted.  Returns 1 if there was one. */

static uint32 ds_withdraw(void)
{
if (!dev_int[DS_DEVADDR].pending)
    return 0;
dev_int[DS_DEVADDR].pending = 0;
recompute_int_level(dev_int[DS_DEVADDR].level);
return 1;
}

/* Busy until the interrupt is accepted - p.3-10 */

static uint32 ds_is_busy(void)
{
return ds_busy || ds_held || dev_int[DS_DEVADDR].pending;
}

/* Cycle steal one byte.  Returns 0, or the ISB if the address is invalid. */

static uint32 ds_steal(uint32 addr, uint32 key, int write, uint8 *byte)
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

static uint32 ds_fetch_dcb(uint16 *w)
{
uint32 i, isb;
uint8 hi, lo;

for (i = 0; i < 8; i++) {
    if ((isb = ds_steal(ds_dcb_addr + 2 * i, 0, 0, &hi)) ||
        (isb = ds_steal(ds_dcb_addr + 2 * i + 1, 0, 0, &lo)))
        return isb;
    w[i] = (hi << 8) | lo;
    }
return 0;
}

/* Check the DCB.  Returns the check code for status word 2, or 0 - p.3-12.
   Only the words that the operation uses are checked - p.3-8.  IBM's diagnostic
   4410 shows which check is reported when a DCB has several errors, and that a
   shift count equal to the number of lines is rejected, as p.3-7 says. */

static uint32 ds_check_dcb(const uint16 *w)
{
uint32 hi = w[3] >> 8, lo = w[3] & 0xFF, count = w[4] & W4_COUNT;

if (w[6] > DS_SIZE)
    return CHK_BYTES;
if (((w[0] & W0_POST) && (w[1] >= DS_SIZE)) || ((w[0] & W0_PRE) && (w[2] >= DS_SIZE)))
    return CHK_CURSOR;
if (w[0] & W0_SHIFT) {
    if ((hi > (DS_LINES - 1) * DS_LINE_UNITS) || (lo > (DS_LINES - 1) * DS_LINE_UNITS))
        return CHK_WIN_RANGE;
    if (hi == lo)
        return CHK_WIN_EQUAL;
    if (hi > lo)
        return CHK_WIN_ORDER;
    if ((hi % DS_LINE_UNITS) || (lo % DS_LINE_UNITS))
        return CHK_WIN_LINE;
    if (count == 0)
        return CHK_CNT_ZERO;
    if (count >= DS_LINES)
        return CHK_CNT_RANGE;
    if (count >= (lo - hi) / DS_LINE_UNITS + 1)
        return CHK_CNT_WINDOW;
    }
if ((w[0] & W0_CHAIN) && (w[5] & 1))
    return CHK_CHAIN;
return 0;
}

/* Shift lines by duplication: the lines moved from stay as they were - p.3-7 */

static void ds_shift(uint32 hi, uint32 lo, uint32 count, int up)
{
uint32 top = hi / DS_LINE_UNITS, n = lo / DS_LINE_UNITS - top + 1 - count;
uint32 from = (up ? top + count : top) * DS_COLS;
uint32 to = (up ? top : top + count) * DS_COLS;

memmove(&ds_buf[to], &ds_buf[from], n * DS_COLS);
memmove(&ds_prot[to], &ds_prot[from], n * DS_COLS);
}

static void ds_erase(uint32 pos, int all)
{
if (all || !ds_prot[pos]) {
    ds_buf[pos] = 0;
    ds_prot[pos] = 0;
    }
}

/* Has an operation that began at 'start' and is now at 'pos' reached a boundary?
   'was' tells whether the position before 'pos' was protected before the
   operation changed it.  A field ends where unprotected characters change to
   protected ones - p.3-6. */

static uint32 ds_boundary(uint32 w0, uint32 start, uint32 pos, int was)
{
if ((w0 & W0_EOF) && (pos > start) && (pos < DS_SIZE) && !was && ds_prot[pos])
    return CHK_EOF;
if ((w0 & W0_EOL) && (pos > start) && ((pos % DS_COLS) == 0))
    return CHK_EOL;
if (pos >= DS_SIZE)
    return CHK_EOS;
return 0;
}

/* Execute one DCB.  Returns the ISB: 0 if it ended normally. */

static uint32 ds_execute(const uint16 *w)
{
uint32 w0 = w[0], count = w[6], addr = w[7], key = DCB_ADDR_KEY(w0);
uint32 prot = (w[4] & W4_PROT) != 0, old_cursor = ds_cursor, start, pos, isb = 0, end;
int was = 1;
uint8 c;

if ((ds_check = ds_check_dcb(w)))
    return ISB_SPEC | ISB_STATUS;                       /* p.3-11, bits 0 and 3 */

if (w0 & W0_SHIFT)
    ds_shift(w[3] >> 8, w[3] & 0xFF, w[4] & W4_COUNT, (w0 & W0_UP) != 0);
start = pos = (w0 & W0_PRE) ? w[2] : ds_cursor;

if (!(w0 & W0_INPUT) && (w0 & W0_ERASE)) {              /* erase */
    for ( ; count > 0; count--) {
        if ((ds_check = ds_boundary(w0, start, pos, was)))
            break;
        was = ds_prot[pos];
        ds_erase(pos++, prot);
        }
    }
else {
    for ( ; count > 0; count--) {
        if (w0 & W0_INPUT) {                            /* read */
            while (!(ds_check = ds_boundary(w0, start, pos, was)) &&
                   !prot && ds_prot[pos]) {
                was = 1;
                pos++;                                  /* skip protected */
                }
            }
        else {                                          /* write */
            if (w[4] & W4_M)                            /* scatter - p.3-7 */
                while ((pos < DS_SIZE) && (ds_prot[pos] != prot))
                    pos++;
            ds_check = (pos >= DS_SIZE) ? CHK_EOS : 0;
            }
        if (ds_check)
            break;
        was = ds_prot[pos];
        c = ds_buf[pos];
        ds_residual = addr;
        if ((isb = ds_steal(addr, key, (w0 & W0_INPUT) != 0, &c)))
            break;
        if (!(w0 & W0_INPUT)) {
            ds_buf[pos] = ds_filter(c);
            ds_prot[pos] = prot && ds_buf[pos];         /* a null is never protected */
            }
        else if (w0 & W0_ERASE_AFTER)
            ds_erase(pos, prot);
        pos++;
        addr = (addr + 1) & AMASK;
        }
    if (!isb && !ds_check && (w0 & W0_ERASE_AFTER))     /* erase the rest */
        for ( ; !ds_boundary(w0, start, pos, was); pos++) {
            was = ds_prot[pos];
            ds_erase(pos, prot);
            }
    }

/* Without a post-cursor address the cursor goes back - p.3-7 */
ds_cursor = (w0 & W0_POST) ? w[1] : old_cursor;
ds_locked = (w[4] & W4_LOCK) != 0;
ds_blank = (w[4] & W4_BLANK) != 0;
end = isb ? isb : (ds_check ? ISB_STATUS : 0);
return end;
}

/* Start Cycle Steal Status - pp.3-9, 3-12 */

static uint32 ds_status(const uint16 *w)
{
uint16 s[3];
uint32 i, isb;
uint8 c;

if (!(w[0] & W0_INPUT) || (w[6] != 6) || (w[7] & 1))
    return ISB_SPEC;
s[0] = (uint16)ds_residual;
s[1] = (uint16)((ds_locked << 13) | (ds_blank << 12) | ds_cursor);
s[2] = (uint16)ds_check;
for (i = 0; i < 6; i++) {
    c = (i & 1) ? (s[i / 2] & 0xFF) : (s[i / 2] >> 8);
    if ((isb = ds_steal(w[7] + i, DCB_ADDR_KEY(w[0]), 1, &c)))
        return isb;
    }
return 0;
}

/* Start Diagnostic.  The manual only names the modifier (p.3-11); IBM's diagnostic
   4410 reads five words.  The second must be the complement of the first and the
   fourth of the third.  In the fifth, each bit that is on is a fault. */

static uint32 ds_diagnose(const uint16 *w)
{
uint32 i, isb;
uint8 c;

if (!(w[0] & W0_INPUT) || (w[7] & 1))
    return ISB_SPEC;
for (i = 0; i < w[6]; i++) {
    c = ((i < 8) && (i & 2)) ? 0xFF : 0;
    if ((isb = ds_steal(w[7] + i, DCB_ADDR_KEY(w[0]), 1, &c)))
        return isb;
    }
return 0;
}

/* Operation service: a Start and its whole chain */

t_stat ds_op_svc(UNIT *uptr)
{
uint16 w[8];
uint32 n;

ds_isb = 0;
if ((ds_cmd != 0x70) && (ds_cmd != 0x71) && (ds_cmd != 0x7D) && (ds_cmd != 0x7F))
    ds_isb = ISB_REJECT;
else for (n = 0; ; n++) {
    if ((ds_isb = ds_fetch_dcb(w)))
        break;
    sim_debug(DBG_CMD, &ds_dev, "DCB@%04X %04X %04X %04X %04X %04X %04X %04X %04X\n",
              ds_dcb_addr, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
    if (ds_cmd == 0x7F) {
        ds_isb = ds_status(w);
        break;
        }
    if (ds_cmd == 0x7D) {
        ds_isb = ds_diagnose(w);
        break;
        }
    ds_residual = (ds_dcb_addr + 15) & AMASK;
    ds_isb = ds_execute(w);
    if (ds_isb || !(w[0] & W0_CHAIN))
        break;
    ds_dcb_addr = w[5];
    if (n >= 100) {                                     /* a chain may loop: let the CPU run */
        sim_activate(uptr, DS_OP_TIME);
        return SCPE_OK;
        }
    }
ds_busy = 0;
ds_interrupt(ds_isb ? INTCC_EXCEPTION : INTCC_DEVEND, ds_isb);
return SCPE_OK;
}

/* Stop, home the cursor, unlock and unblank; keep the data - pp.3-3, 3-13 */

static void ds_halt(void)
{
sim_cancel(&ds_unit[1]);
ds_busy = ds_held = 0;
ds_isb = ds_residual = ds_check = 0;
ds_cursor = ds_locked = ds_blank = ds_insert = 0;
ds_withdraw();
}

/* I/O commands - pp.3-2 to 3-10.  Busy lasts until the interrupt is accepted. */

uint32 ds_io(uint32 dev, uint32 cmd, uint16 *data)
{
uint32 busy = ds_is_busy();

switch (cmd) {

    case 0x20:                                          /* Read Device ID */
        if (busy)
            return IOCC_BUSY;
        *data = DS_DEVID;
        return IOCC_SATISFACTORY;

    case 0x60:                                          /* Prepare */
        ds_held |= ds_withdraw();
        ds_level = IO_PREP_LEVEL(*data) & (NUM_LEVELS - 1);
        ds_armed = IO_PREP_IENABLE(*data);
        sim_debug(DBG_CMD, &ds_dev, "Prepare level=%d enable=%d\n", ds_level, ds_armed);
        ds_present();
        return IOCC_SATISFACTORY;

    case 0x6F:                                          /* Device Reset */
    case 0xF0:                                          /* Halt I/O */
        sim_debug(DBG_CMD, &ds_dev, "Reset\n");
        ds_halt();
        return IOCC_SATISFACTORY;

    default:
        if (busy)
            return IOCC_BUSY;
        if (((cmd & 0xF0) != 0x70) && ((cmd & 0xE0) != 0x40))
            return IOCC_CMD_REJECT;
        if (*data & 1)                                  /* odd DCB address - p.3-10 */
            return IOCC_CMD_REJECT;
        ds_cmd = cmd;                                   /* unknown Start or Write: rejected later */
        ds_dcb_addr = *data;
        ds_busy = 1;
        sim_activate(&ds_unit[1], DS_OP_TIME);
        return IOCC_SATISFACTORY;
    }
}

/* --- Keyboard - pp.2-3 to 2-10 --- */

#define DS_NEXT(p)      (((p) + 1) % DS_SIZE)
#define DS_PREV(p)      (((p) + DS_SIZE - 1) % DS_SIZE)
#define DS_UNPROT(p)    (!ds_prot[p])

static int ds_formatted(void)
{
return memchr(ds_prot, 1, DS_SIZE) != NULL;
}

/* End of the run on this line that insert and delete work on */

static uint32 ds_run_end(uint32 pos)
{
do pos++; while ((pos % DS_COLS) && DS_UNPROT(pos));
return pos;
}

static void ds_put(uint8 c)
{
uint32 p = ds_cursor, end;

if (DS_UNPROT(p)) {
    if (ds_insert) {
        end = ds_run_end(p);
        if (ds_buf[end - 1])                            /* no room */
            return;
        memmove(&ds_buf[p + 1], &ds_buf[p], end - p - 1);
        }
    ds_buf[p] = c;
    }
else if (ds_insert)
    return;
ds_cursor = DS_NEXT(p);
}

static int ds_field_start(uint32 p)
{
return DS_UNPROT(p) && ds_prot[DS_PREV(p)];
}

static void ds_key(uint32 key)
{
uint32 p = ds_cursor, i, end;

sim_debug(DBG_KEY, &ds_dev, "key %s%s\n", ds_key_name[key], ds_locked ? " (locked)" : "");
if (ds_locked)
    return;
switch (key) {

    case K_ENTER: case K_ATTN:
    case K_PF1: case K_PF2: case K_PF3: case K_PF4: case K_PF5: case K_PF6:
        if (ds_armed) {                                 /* else nothing happens - p.3-8 */
            ds_locked = 1;
            ds_interrupt(INTCC_ATTN, key);
            }
        break;

    case K_TAB:
    case K_BACKTAB:
        for (i = 0; i < DS_SIZE; i++) {
            p = (key == K_TAB) ? DS_NEXT(p) : DS_PREV(p);
            if (ds_field_start(p) || ((p == 0) && ((key == K_BACKTAB) || !ds_formatted())))
                break;
            }
        ds_cursor = (i < DS_SIZE) ? p : 0;
        break;

    case K_NEWLINE:
        for (i = 1; i <= DS_LINES; i++) {
            p = ((ds_cursor / DS_COLS + i) % DS_LINES) * DS_COLS;
            for (end = p + DS_COLS; (p < end) && ds_prot[p]; p++) ;
            if (p < end) {
                ds_cursor = p;
                break;
                }
            }
        break;

    case K_UP:      ds_cursor = (p + DS_SIZE - DS_COLS) % DS_SIZE;  break;
    case K_DOWN:    ds_cursor = (p + DS_COLS) % DS_SIZE;            break;
    case K_LEFT:    ds_cursor = DS_PREV(p);                         break;
    case K_RIGHT:   ds_cursor = DS_NEXT(p);                         break;

    case K_DUPC:
    case K_DUPL:
        if (DS_UNPROT(p))
            ds_buf[p] = ds_buf[(key == K_DUPC) ? DS_PREV(p) : (p + DS_SIZE - DS_COLS) % DS_SIZE];
        ds_cursor = DS_NEXT(p);
        break;

    case K_EREOL:
        do ds_erase(p++, 0); while (p % DS_COLS);
        ds_cursor = p % DS_SIZE;
        break;

    case K_EREOF:
        if (DS_UNPROT(p))
            while ((p < DS_SIZE) && DS_UNPROT(p)) ds_erase(p++, 0);
        else while ((p < DS_SIZE) && ds_prot[p]) p++;   /* skip to the next field */
        ds_cursor = p % DS_SIZE;
        break;

    case K_EREOS:
        while (p < DS_SIZE) ds_erase(p++, 0);
        ds_cursor = 0;
        break;

    case K_INS:
        ds_insert = 1;
        break;

    case K_DEL:
        ds_insert = 0;
        if (DS_UNPROT(p)) {
            end = ds_run_end(p);
            memmove(&ds_buf[p], &ds_buf[p + 1], end - p - 1);
            ds_buf[end - 1] = 0;
            }
        break;

    case K_RESET:
        ds_insert = 0;
        break;
    }
}

/* --- Telnet session --- */

static const struct { const char *seq; uint32 key; } ds_seqs[] = {
    { "[A", K_UP }, { "[B", K_DOWN }, { "[C", K_RIGHT }, { "[D", K_LEFT },
    { "OA", K_UP }, { "OB", K_DOWN }, { "OC", K_RIGHT }, { "OD", K_LEFT },
    { "OP", K_PF1 }, { "OQ", K_PF2 }, { "OR", K_PF3 }, { "OS", K_PF4 },
    { "[11~", K_PF1 }, { "[12~", K_PF2 }, { "[13~", K_PF3 }, { "[14~", K_PF4 },
    { "[15~", K_PF5 }, { "[17~", K_PF6 },
    { "[[A", K_PF1 }, { "[[B", K_PF2 }, { "[[C", K_PF3 }, { "[[D", K_PF4 }, { "[[E", K_PF5 },
    { "[Z", K_BACKTAB }, { "[2~", K_INS }, { "[3~", K_DEL }, { NULL, 0 } };

static const struct { char c; uint32 key; } ds_ctrls[] = {
    { '\r', K_ENTER }, { '\t', K_TAB }, { '\b', K_LEFT }, { 0x7F, K_LEFT },
    { 'N' - '@', K_NEWLINE }, { 'D' - '@', K_DUPC }, { 'U' - '@', K_DUPL },
    { 'E' - '@', K_EREOL }, { 'F' - '@', K_EREOF }, { 'X' - '@', K_EREOS },
    { 'R' - '@', K_RESET }, { 0, 0 } };

static void ds_repaint(void)
{
memset(ds_shown, 0xFF, sizeof(ds_shown));               /* matches nothing */
ds_shown_mode = ~0u;
ds_out_len = ds_out_pos = 0;
}

static void ds_typed(int c)
{
uint32 i, partial = 0;
uint8 e;

if (ds_seq_len) {                                       /* in a sequence */
    if ((ds_seq_len == 1) && (c == 033)) {              /* ESC ESC */
        ds_key(K_ATTN);
        return;
        }
    if (ds_seq_len < sizeof(ds_seq) - 1)
        ds_seq[ds_seq_len++] = (char)c;
    ds_seq[ds_seq_len] = 0;
    for (i = 0; ds_seqs[i].seq; i++) {
        if (strcmp(ds_seqs[i].seq, ds_seq + 1) == 0) {
            ds_seq_len = 0;
            ds_key(ds_seqs[i].key);
            return;
            }
        if (strncmp(ds_seqs[i].seq, ds_seq + 1, ds_seq_len - 1) == 0)
            partial = 1;
        }
    if (partial)
        return;
    if ((ds_seq[1] == '[') && ((c < 0x40) || (ds_seq_len == 2)))
        return;                                         /* unknown: wait for its end */
    i = ds_seq_len;
    ds_seq_len = 0;
    if ((i > 2) || (ds_seq[1] == '[') || (ds_seq[1] == 'O'))
        return;
    ds_key(K_ATTN);                                     /* ESC, then an ordinary key */
    }
if (c == 033) {
    ds_seq[0] = 033;
    ds_seq_len = 1;
    return;
    }
if (c == 'L' - '@') {
    ds_repaint();
    return;
    }
for (i = 0; ds_ctrls[i].c; i++)
    if (c == ds_ctrls[i].c) {
        ds_key(ds_ctrls[i].key);
        return;
        }
if (c == 0xC2)                                          /* first byte of UTF-8 cent, NOT */
    return;
if (c == 0xA2) c = 0x80;
else if (c == 0xAC) c = 0x81;
else if (c >= 0x80) return;
if (!ds_locked && (e = ds_from_ascii(c)))
    ds_put(e);
}

static void ds_emit(const char *s)
{
size_t n = strlen(s);

if (ds_out_len + n < sizeof(ds_out)) {
    memcpy(ds_out + ds_out_len, s, n);
    ds_out_len += (uint32)n;
    }
}

/* Bring the terminal up to date.  Unprotected characters are brighter - p.2-1. */

static void ds_paint(void)
{
uint32 i, at = DS_SIZE, bright = 2, mode, moved = 0;
uint16 want;
char s[24];
int a;

if (ds_shown_mode == ~0u)
    ds_emit("\033[0m\033[2J\033[?7l");                  /* clear, no wrap */
for (i = 0; i < DS_SIZE; i++) {
    a = ds_blank ? ' ' : ds_to_ascii(ds_buf[i]);
    want = (uint16)(a | (((a != ' ') && !ds_prot[i]) ? 0x100 : 0));
    if (ds_shown[i] == want)
        continue;
    ds_shown[i] = want;
    if (!moved)
        ds_emit("\033[?25l");
    moved = 1;
    if ((at != i) || ((i % DS_COLS) == 0)) {
        sprintf(s, "\033[%d;%dH", (int)(i / DS_COLS) + 1, (int)(i % DS_COLS) + 1);
        ds_emit(s);
        }
    at = i + 1;
    if (bright != (uint32)(want >> 8)) {
        bright = want >> 8;
        ds_emit(bright ? "\033[0;1m" : "\033[0m");
        }
    if (a == 0x80) ds_emit("\302\242");
    else if (a == 0x81) ds_emit("\302\254");
    else {
        s[0] = (char)a;
        s[1] = 0;
        ds_emit(s);
        }
    }
if (moved)
    ds_emit("\033[0m");
mode = ((ds_locked || ds_blank) ? 1 : 0) | (ds_insert ? 2 : 0);
if (moved || (mode != ds_shown_mode) || (ds_cursor != ds_shown_cursor)) {
    sprintf(s, "\033[%d;%dH", (int)(ds_cursor / DS_COLS) + 1, (int)(ds_cursor % DS_COLS) + 1);
    ds_emit(s);
    ds_emit((mode & 2) ? "\033[3 q" : "\033[4 q");      /* flashing underline when inserting */
    ds_emit((mode & 1) ? "\033[?25l" : "\033[?25h");
    ds_shown_mode = mode;
    ds_shown_cursor = ds_cursor;
    }
}

t_stat ds_poll_svc(UNIT *uptr)
{
int32 c;

if (!(uptr->flags & UNIT_ATT))
    return SCPE_OK;
if (tmxr_poll_conn(&ds_mux) >= 0) {
    ds_ldsc.rcve = 1;
    ds_seq_len = 0;
    ds_repaint();
    }
if (ds_ldsc.conn) {
    tmxr_poll_rx(&ds_mux);
    if (!ds_busy) {
        int any = 0;
        while (!ds_is_busy() &&
               ((c = tmxr_getc_ln(&ds_ldsc)) & TMXR_VALID)) {
            any = 1;
            if (!(c & SCPE_BREAK))
                ds_typed(c & 0xFF);
            }
        if (!any && (ds_seq_len == 1)) {                /* ESC on its own */
            ds_seq_len = 0;
            ds_key(K_ATTN);
            }
        }
    if (ds_out_pos >= ds_out_len) {
        ds_out_pos = ds_out_len = 0;
        ds_paint();
        }
    while ((ds_out_pos < ds_out_len) &&
           (tmxr_putc_ln(&ds_ldsc, ds_out[ds_out_pos]) == SCPE_OK))
        ds_out_pos++;
    tmxr_poll_tx(&ds_mux);
    }
sim_activate_after(uptr, DS_POLL_USEC);
return SCPE_OK;
}

/* --- SIMH interface --- */

t_stat ds_reset(DEVICE *dptr)
{
ds_halt();
ds_level = ds_armed = 0;
if (sim_switches & SWMASK('P')) {                       /* power on clears the screen */
    memset(ds_buf, 0, sizeof(ds_buf));
    memset(ds_prot, 0, sizeof(ds_prot));
    }
if (ds_unit[0].flags & UNIT_ATT)
    sim_activate_after(&ds_unit[0], DS_POLL_USEC);
else sim_cancel(&ds_unit[0]);
return SCPE_OK;
}

t_stat ds_attach(UNIT *uptr, CONST char *cptr)
{
t_stat r;

ds_mux.uptr = uptr;
r = tmxr_attach(&ds_mux, uptr, cptr);
if (r == SCPE_OK)
    sim_activate_after(uptr, DS_POLL_USEC);
return r;
}

t_stat ds_detach(UNIT *uptr)
{
sim_cancel(uptr);
return tmxr_detach(&ds_mux, uptr);
}

static t_stat ds_can_type(void)
{
if (ds_dev.flags & DEV_DIS)
    return sim_messagef(SCPE_UDIS, "DS is disabled\n");
if (ds_locked || ds_is_busy())
    return sim_messagef(SCPE_ARG, "The keyboard is locked\n");
return SCPE_OK;
}

t_stat ds_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
t_stat r;
size_t n;
uint8 c;

if ((cptr == NULL) || (*cptr == 0))
    return SCPE_ARG;
if ((r = ds_can_type()))
    return r;
n = strlen(cptr);
if ((n >= 2) && ((*cptr == '"') || (*cptr == '\'')) && (cptr[n - 1] == *cptr)) {
    cptr++;
    n -= 2;
    }
while (n--)
    if ((c = ds_from_ascii(*cptr++)))
        ds_put(c);
return SCPE_OK;
}

t_stat ds_set_key(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
t_stat r;
uint32 i;

if (cptr == NULL)
    return SCPE_ARG;
for (i = 0; ds_key_name[i]; i++)
    if (strcmp(cptr, ds_key_name[i]) == 0) {
        if ((r = ds_can_type()))
            return r;
        ds_key(i);
        return SCPE_OK;
        }
return SCPE_ARG;
}

/* The screen as text; trailing blanks are dropped */

t_stat ds_show_screen(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
uint32 l, i, n;
int a;

fprintf(st, "cursor line %d column %d%s%s%s\n", (int)(ds_cursor / DS_COLS) + 1,
        (int)(ds_cursor % DS_COLS) + 1, ds_locked ? ", keyboard locked" : "",
        ds_blank ? ", screen blanked" : "", ds_insert ? ", insert mode" : "");
for (l = 0; l < DS_LINES; l++) {
    const uint8 *b = &ds_buf[l * DS_COLS];
    for (n = DS_COLS; (n > 0) && (ds_to_ascii(b[n - 1]) == ' '); n--) ;
    fputc('|', st);
    for (i = 0; i < n; i++) {
        a = ds_to_ascii(b[i]);
        if (a == 0x80) fputs("\302\242", st);
        else if (a == 0x81) fputs("\302\254", st);
        else fputc(a, st);
        }
    fputc('\n', st);
    }
return SCPE_OK;
}

const char *ds_description(DEVICE *dptr)
{
return "4979 Display Station";
}

t_stat ds_help(FILE *st, DEVICE *dptr, UNIT *uptr, int32 flag, const char *cptr)
{
fprintf(st, "4979 Display Station (DS), device address %02X\n\n", DS_DEVADDR);
fprintf(st, "ATTACH DS <port> shows the screen on a telnet session, which must be an ANSI\n");
fprintf(st, "terminal of at least 80 x 24.  Its keys:\n\n");
fprintf(st, "    Enter         ENTER             Esc           ATTN\n");
fprintf(st, "    F1 to F6      PF1 to PF6        Ctrl-R        RESET\n");
fprintf(st, "    Tab           tab forward       Shift-Tab     tab backward\n");
fprintf(st, "    arrows        move the cursor   Backspace     cursor left\n");
fprintf(st, "    Ctrl-N        new line          Ctrl-E        erase to end of line\n");
fprintf(st, "    Ctrl-F        erase field       Ctrl-X        erase to end of screen\n");
fprintf(st, "    Insert        insert mode       Delete        delete character\n");
fprintf(st, "    Ctrl-D        duplicate char    Ctrl-U        duplicate from line above\n");
fprintf(st, "    ^             logical NOT       [             cent sign\n");
fprintf(st, "    Ctrl-L        repaint the terminal\n\n");
fprintf(st, "Keys do nothing while the keyboard is locked, which hides the cursor.\n");
fprintf(st, "Without a session: SHOW DS SCREEN, SET DS TYPE=\"text\", SET DS KEY=ENTER.\n");
fprint_set_help(st, dptr);
fprint_show_help(st, dptr);
return SCPE_OK;
}
