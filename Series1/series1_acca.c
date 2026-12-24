/* series1_acca.c: Asynchronous Communications Single-Line Control (feature 1610)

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



   Feature 1610 - GA34-0028-3 chapter 2 (page references below are to it)
   Device address: 0x08 (where the EDX starter system looks for it)
   Device ID:      0x100E

   Commands:
     0x20  Read ID
     0x60  Prepare
     0x6F  Device Reset
     0x70  Start
     0x7D  Start Diagnostic 1
     0x7E  Start Diagnostic 2
     0x7F  Start Cycle Steal Status

   What is on the line is a 3101 display terminal (series1_3101.c) or, with
   SET ACCA TTY, whatever is on the telnet session.  The jumpers are the ones for a
   terminal without a modem: request to send and data terminal ready are always on.

   The line sends the high-order bit of a byte first.  An ASCII terminal wants the
   low-order bit first, so its characters are bit-reversed in storage: "A" is 82.

   Characters take no line time.  A character that arrives while no receive operation
   is in progress waits for the next one, but what a 3101's key sends is lost if a
   transmit operation comes first.  Only eight-bit data interchange code has
   its line control; with PTTC (2741 terminals) there is no parity or LRC.
*/

#include "series1_acca.h"

extern uint8 M[];

#define ACCA_DEVADDR    0x08
#define ACCA_DEVID      0x100E                          /* p.2-14 */
#define OP_TIME         200                             /* instructions per DCB */
#define CHAR_TIME       4                               /* and per character */
#define RESET_TIME      20                              /* busy after reset, instructions: IBM's
                                                           E800 wants it at once, and its 3101
                                                           console starts the card after 39 */
#define TICK_USEC       3333                            /* timer unit - p.2-21 */
#define POLL_USEC       10000

/* DCB word 0 - pp.2-22, 2-23 */
#define W0_ZERO         0x58C0

/* Operations, bits 12-15 */
#define F_TRANSMIT_END  0x1
#define F_ALLOW_BREAK   0x2
#define F_RECEIVE       0x4
#define F_RING          0x6
#define F_DTR_ON        0x8
#define F_DTR_TONE      0xA
#define F_DTR_OFF       0xC
#define F_CONTROL       0xD
#define F_DELAY         0xE
#define F_RESET         0xF
#define F_TIMEOUT       0x1                             /* with the four above it */

/* MFA only: bits 9-11 go with the operation, and bit 8 is set mode - SY34-0609 pp.3-55, 3-56 */
#define W0_ZERO_MFA     0x1800
#define W0_SETMODE      0x80
#define X_PRE_RECEIVE   0x10                            /* with transmit end */
#define X_BLOCK_CHECK   0x10                            /* with receive */
#define X_ECHOPLEX      0x20
#define X_TRANSPARENT   0x40
#define X_READ_BUFFER   0x74
#define X_CONTROL       0x1D

/* Set mode, bits 8-15 - GA34-0028-3 p.5-45 */
#define MODE_SYNC       0x40
#define MODE_BITS(m)    ((((m) >> 4) & 3) + 5)
#define MODE_STOP       0x04                            /* must be on for one or two stop bits */
#define MODE_EVEN       0x02
#define MODE_PARITY     0x01
#define MODE_CONTROL    0xBC                            /* what set control means: 8 bits, 2 stop */

/* Set expanded mode, Y field - GA34-0028-3 p.5-26 */
#define Y_CHECK2        0x40                            /* two block check characters */
#define Y_COD2          0x20                            /* a delimiter before the COD */
#define Y_NO_ZERO       0x10                            /* keep a character with bad parity */
#define Y_CHECK4        0x08                            /* CODs 4 to 7 have a block check */
#define Y_ECHO          0x04
#define Y_ATTENTION     0x02
#define Y_CONTINUOUS    0x01
#define BUFFER_SIZE     15                              /* p.5-36 */

/* Status word 1 - pp.2-37, 2-38 */
#define S1_TIMEOUT      0x4000
#define S1_REJECT       0x1000
#define S1_PARITY       0x0400                          /* MFA only */
#define S1_BREAK        0x0200
#define S1_STOP         0x0100
#define S1_MODEM        0x0040

/* Status word 2 - p.2-39 */
#define S2_DTR          0x8000
#define S2_DSR          0x4000
#define S2_RTS          0x2000
#define S2_CTS          0x1000
#define S2_ECHO         0x0200                          /* MFA only */

/* Interrupt condition codes - p.2-43 */
#define INTCC_PCI       1                               /* MFA only */
#define INTCC_EXCEPTION 2
#define INTCC_DEVEND    3
#define INTCC_ATTENTION 4                               /* MFA only */
#define INTCC_ATTNEXC   6                               /* MFA only */

enum { U_LINE, U_OP, U_TIMER };
enum { PAR_SPACE, PAR_MARK, PAR_ODD, PAR_EVEN };

uint32 acca_io(uint32 dev, uint32 cmd, uint16 *data);
t_stat acca_reset(DEVICE *dptr);
t_stat acca_help(FILE *st, DEVICE *dptr, UNIT *uptr, int32 flag, const char *cptr);
const char *acca_description(DEVICE *dptr);

extern UNIT acca_unit[];
extern DEVICE acca_dev;

static ACCA_LINE acca_one = {
    &acca_dev, &acca_unit[U_LINE], &acca_unit[U_OP], &acca_unit[U_TIMER],
    &t31_term[0], ACCA_DEVADDR, ACCA_DEVID
    };
ACCA_LINE *L = &acca_one;

static S1_DIB acca_dib = { ACCA_DEVADDR, 1, &acca_io };

UNIT acca_unit[] = {
    { UDATA (&acca_line_svc, UNIT_ATTABLE, 0) },
    { UDATA (&acca_op_svc, UNIT_DIS, 0) },
    { UDATA (&acca_timer_svc, UNIT_DIS, 0) }
    };

static REG acca_reg[] = {
    { HRDATAD (ACCALVL, acca_one.level, 4, "prepared interrupt level") },
    { FLDATAD (ACCAARM, acca_one.armed, 0, "interrupts enabled") },
    { FLDATAD (ACCABSY, acca_one.busy, 0, "operation in progress") },
    { FLDATAD (ACCAHLD, acca_one.held, 0, "interrupt held until enabled") },
    { HRDATAD (ACCAHCC, acca_one.held_cc, 3, "its condition code") },
    { HRDATAD (ACCAHIB, acca_one.held_iib, 8, "its status byte") },
    { HRDATAD (ACCACMD, acca_one.cmd, 8, "command") },
    { HRDATAD (ACCADCB, acca_one.dcb_addr, 16, "DCB address") },
    { BRDATAD (ACCAWRD, acca_one.dcb, 16, 16, 8, "DCB") },
    { FLDATAD (ACCAACT, acca_one.active, 0, "DCB in progress") },
    { FLDATAD (ACCADON, acca_one.done, 0, "DCB about to end") },
    { HRDATAD (ACCAISB, acca_one.isb, 8, "status byte") },
    { HRDATAD (ACCARES, acca_one.residual, 16, "status word 0: residual address") },
    { HRDATAD (ACCAERR, acca_one.error, 16, "status word 1: errors") },
    { FLDATAD (ACCASND, acca_one.sending, 0, "transmit mode") },
    { HRDATAD (ACCALFT, acca_one.left, 16, "bytes left to receive") },
    { HRDATAD (ACCAADR, acca_one.addr, 16, "address of the next one") },
    { BRDATAD (ACCACOD, acca_one.cod, 16, 8, 7, "line control characters") },
    { HRDATAD (ACCARAT, acca_one.rate, 8, "bit-rate constant") },
    { FLDATAD (ACCABRK, acca_one.brk, 0, "break received") },
    { HRDATAD (ACCATRM, acca_one.term, 1, "terminal type"), REG_HRO },
    { FLDATAD (ACCACHR, t31_term[0].char_mode, 0, "3101 in character mode"), REG_HRO },
    { FLDATAD (ACCADUA, t31_term[0].dual, 0, "3101 with dual case"), REG_HRO },
    { ORDATAD (ACCAPAR, acca_one.parity, 2, "parity from the terminal"), REG_HRO },
    { FLDATAD (ACCALF,  t31_term[0].auto_lf, 0, "3101 with AUTO LF on"), REG_HRO },
    { NULL }
    };

static MTAB acca_mod[] = {
    ACCA_MODS (MTAB_VDV)
    { 0 }
    };

DEBTAB acca_debug[] = {
    { "CMD", DBG_CMD, "commands and DCBs" },
    { "INT", DBG_INT, "interrupts" },
    { "DATA", DBG_DAT, "characters on the line" },
    { NULL, 0 }
    };

DEVICE acca_dev = {
    "ACCA", acca_unit, acca_reg, acca_mod,
    3, 16, 16, 1, 16, 8,
    NULL, NULL, &acca_reset,
    NULL, &acca_attach, &acca_detach,
    &acca_dib, DEV_DISABLE | DEV_DIS | DEV_DEBUG | DEV_MUX, 0,
    acca_debug, NULL, NULL, &acca_help, NULL, (void *)&acca_one.mux,
    &acca_description
    };

/* --- Lines --- */

/* A unit knows its line (up8); L and the 3101 functions then work on that one */

void acca_select(ACCA_LINE *line)
{
L = line;
L->line_unit->up8 = L->op_unit->up8 = L->timer_unit->up8 = (void *)L;
L->mux.lines = 1;
L->mux.ldsc = &L->ldsc;
L->mux.dptr = L->dev;
if (L->text == NULL)
    L->text = "";
t31_select(L->crt);
}

static void acca_of_unit(UNIT *uptr)
{
acca_select((uptr && uptr->up8) ? (ACCA_LINE *)uptr->up8 : &acca_one);
}

/* --- Interrupts and cycle stealing --- */

/* An interrupt that Prepare has not enabled is held - p.2-13 */

static void acca_present(void)
{
if (!L->held || !L->armed)
    return;
if (dev_int[L->devaddr].pending) {                      /* an attention goes first */
    if (!sim_is_active(L->op_unit))
        sim_activate(L->op_unit, OP_TIME);
    return;
    }
L->held = 0;
dev_int[L->devaddr].pending = 1;
dev_int[L->devaddr].level = L->level;
dev_int[L->devaddr].cc = L->held_cc;
dev_int[L->devaddr].devaddr = L->devaddr;
dev_int[L->devaddr].iib = L->held_iib;
io_set_int(L->level);
sim_debug(DBG_INT, L->dev, "%02X interrupt level=%d cc=%d iib=%02X error=%04X\n", L->devaddr, L->level, L->held_cc, L->held_iib, L->error);
}

static uint32 acca_withdraw(void)                       /* take back one not accepted */
{
if (!dev_int[L->devaddr].pending)
    return 0;
dev_int[L->devaddr].pending = 0;
recompute_int_level(dev_int[L->devaddr].level);
return 1;
}

static void acca_interrupt(uint32 cc, uint32 iib)
{
L->held = 1;
L->held_cc = cc;
L->held_iib = iib;
acca_present();
}

static uint32 acca_is_busy(void)
{
return L->busy || L->held || dev_int[L->devaddr].pending;
}

uint32 acca_steal(uint32 addr, uint32 key, int write, uint8 *byte)
{
uint32 pa = xlat_io((uint16)addr, key);

L->residual = addr & AMASK;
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

static uint32 acca_fetch_dcb(void)
{
uint32 i, isb;
uint8 hi, lo;

for (i = 0; i < 8; i++) {
    if ((isb = acca_steal(L->dcb_addr + 2 * i, 0, 0, &hi)) ||
        (isb = acca_steal(L->dcb_addr + 2 * i + 1, 0, 0, &lo)))
        return isb;
    L->dcb[i] = (hi << 8) | lo;
    }
sim_debug(DBG_CMD, L->dev, "%02X DCB@%04X %04X %04X %04X %04X %04X %04X %04X %04X\n",
          L->devaddr, L->dcb_addr, L->dcb[0], L->dcb[1], L->dcb[2], L->dcb[3],
          L->dcb[4], L->dcb[5], L->dcb[6], L->dcb[7]);
return 0;
}

/* --- Line --- */

static uint8 acca_reverse(uint32 c)
{
uint32 i, r = 0;

for (i = 0; i < 8; i++)
    r |= ((c >> i) & 1) << (7 - i);
return (uint8)r;
}

static uint32 acca_mask(void)                           /* the data bits of a character */
{
return (1u << MODE_BITS(L->mode)) - 1;
}

/* A 3101 is always there; anything else has to be attached */

static uint32 acca_dsr(void)
{
return (L->term == TERM_3101) || (L->line_unit->flags & UNIT_ATT);
}

static void acca_to_session(int32 c)
{
if (tmxr_putc_ln(&L->ldsc, c) == SCPE_STALL) {
    tmxr_poll_tx(&L->mux);
    tmxr_putc_ln(&L->ldsc, c);
    }
}

static void acca_to_line(uint8 byte)
{
uint8 c = L->mfa ? (byte & acca_mask()) : acca_reverse(byte);

sim_debug(DBG_DAT, L->dev, "%02X > %02X (%02X)\n", L->devaddr, byte, c);
if (L->term == TERM_3101)
    t31_receive(c);
else {
    acca_to_session(c & 0x7F);
    if (L->crt->auto_lf && ((c & 0x7F) == '\r'))
        acca_to_session('\n');
    }
}

static uint8 acca_add_parity(uint8 c)                   /* GA18-2033 p.3-7 */
{
uint32 i, ones = 0;

for (i = 0; i < 7; i++)
    ones += (c >> i) & 1;
c &= 0x7F;
switch (L->parity) {
    case PAR_MARK: return c | 0x80;
    case PAR_ODD:  return (ones & 1) ? c : (c | 0x80);
    case PAR_EVEN: return (ones & 1) ? (c | 0x80) : c;
    default:       return c;
    }
}

/* The MFA checks parity if set mode says so, and stores a zero for a bad character -
   GA34-0028-3 p.5-39.  The terminal sends seven bits and parity. */

static uint8 acca_check_parity(uint8 c)
{
uint32 i, ones = 0;

if (L->mode & MODE_PARITY) {
    for (i = 0; i < 8; i++)
        ones += (c >> i) & 1;
    if ((ones & 1) == ((L->mode & MODE_EVEN) ? 1 : 0)) {
        L->error |= S1_PARITY;
        if (!(L->xmode & Y_NO_ZERO))
            return 0;
        }
    }
return c & acca_mask();
}

static int32 acca_from_line(void)                       /* a byte as in storage, or -1 */
{
int32 c;

if (L->term == TERM_3101)
    c = t31_next();
else {
    c = tmxr_getc_ln(&L->ldsc);
    if (c & SCPE_BREAK) {
        L->brk = 1;
        return -1;
        }
    c = (c & TMXR_VALID) ? (c & 0x7F) : -1;
    }
if (c < 0)
    return -1;
c = acca_add_parity((uint8)c);
sim_debug(DBG_DAT, L->dev, "%02X < %02X\n", L->devaddr, c);
return L->mfa ? acca_check_parity((uint8)c) : acca_reverse(c);
}

static uint32 acca_take_break(void)
{
uint32 b = L->brk | t31_take_break();

L->brk = 0;
return b;
}

/* --- Operations --- */

/* With a line attached the time is real.  Without one the timer counts instructions,
   1 us each, so that programs run alike on any host. */

static void acca_start_timer(uint32 ticks)
{
sim_cancel(L->timer_unit);                        /* it may be running */
if (L->line_unit->flags & UNIT_ATT)
    sim_activate_after(L->timer_unit, (ticks + 1) * TICK_USEC);
else sim_activate(L->timer_unit, (ticks + 1) * TICK_USEC);
}

/* End the DCB: chain, or interrupt */

static void acca_end(uint32 isb)
{
sim_cancel(L->timer_unit);
L->active = L->done = 0;
L->isb = isb;
if (!isb && ((L->cmd == 0x70) || (L->mfa && (L->cmd == 0x7C))) && (L->dcb[0] & W0_CHAIN)) {
    L->dcb_addr = L->dcb[5];
    sim_activate(L->op_unit, OP_TIME);
    return;
    }
L->busy = 0;
if (dev_int[L->devaddr].pending && (dev_int[L->devaddr].cc == INTCC_PCI))
    acca_withdraw();                                    /* GA34-0028-3 p.5-30 */
acca_interrupt(isb ? INTCC_EXCEPTION : INTCC_DEVEND, isb);
}

static void acca_fail(uint32 error)                     /* status available */
{
L->error |= error;
acca_end(ISB_STATUS);
}

static void acca_end_later(uint32 instructions)
{
L->done = 1;
sim_activate(L->op_unit, instructions);
}

static uint32 acca_is_cod(uint8 c)
{
uint32 i;

for (i = 0; i < 7; i++)
    if (L->cod[i] == c)
        return 1;
return 0;
}

/* Does the character end a receive operation?  The MFA has two-character CODs and block
   check characters - GA34-0028-3 pp.5-38, 5-40 */

static uint32 acca_ends(uint8 c)
{
uint32 op = L->dcb[0], i, first;

if (!L->mfa)
    return acca_is_cod(c);
if (op & X_TRANSPARENT)
    return 0;
if (L->lrc)                                             /* a block check character */
    return --L->lrc == 0;
if (L->xmode & Y_COD2) {
    if (c == L->xdelim) {
        L->delim = !L->delim;
        return 0;
        }
    i = L->delim;
    L->delim = 0;
    if (!i)
        return 0;
    }
if (!acca_is_cod(c))
    return 0;
if (op & X_BLOCK_CHECK) {
    first = (L->xmode & Y_CHECK4) ? 3 : 5;              /* COD 4 or COD 6 */
    for (i = first; i < 7; i++)
        if (L->cod[i] == c) {
            L->lrc = (L->xmode & Y_CHECK2) ? 2 : 1;
            return 0;
            }
    }
return 1;
}

static uint32 acca_is_receiving(void)
{
return L->active && !L->done && (L->cmd == 0x70) && !(L->mfa && (L->dcb[0] & W0_SETMODE)) &&
       ((L->dcb[0] & 0xC) == F_RECEIVE) && ((L->dcb[0] & 0xF) < F_RING);
}

/* MFA: attention interrupts, one per character that no receive operation takes -
   GA34-0028-3 pp.5-36, 5-37, SY34-0609 pp.3-60, 3-75 */

static void acca_attend(void)
{
int32 c;
uint32 b = 0;

if (((L->xmode & (Y_ATTENTION | Y_CONTINUOUS)) != (Y_ATTENTION | Y_CONTINUOUS)) ||
    L->attn_off || acca_is_receiving() || L->held)
    return;
if (dev_int[L->devaddr].pending) {
    if (!sim_is_active(L->op_unit))
        sim_activate(L->op_unit, OP_TIME);
    return;
    }
if (((c = acca_from_line()) < 0) && !(b = acca_take_break()))
    return;
if (!b && (L->xmode & Y_ECHO) && !L->active)            /* not during a transmit - p.5-37 */
    acca_to_line((uint8)c);
if (b || (L->error & S1_PARITY)) {
    L->attn_off = 1;
    if (b)
        L->error |= S1_BREAK;
    }
if (L->busy && L->active && L->done && ((L->dcb[0] & 0x8E) == F_ALLOW_BREAK) &&
    (L->attn_off || acca_is_cod((uint8)c))) {           /* it stops the transmit */
    L->sending = 0;
    acca_interrupt(L->attn_off ? INTCC_ATTNEXC : INTCC_ATTENTION, b ? 0 : (uint32)c);
    sim_cancel(L->op_unit);
    acca_end(ISB_STATUS);
    return;
    }
acca_interrupt(L->attn_off ? INTCC_ATTNEXC : INTCC_ATTENTION, b ? 0 : (uint32)c);
if (!sim_is_active(L->op_unit))
    sim_activate(L->op_unit, OP_TIME);
}

/* Read attachment buffer: a count and then the characters - GA34-0028-3 p.5-42 */

static void acca_read_buffer(void)
{
uint8 b[BUFFER_SIZE + 1];
uint32 i, n, isb;
int32 c;

for (n = 1; (n <= BUFFER_SIZE) && ((c = acca_from_line()) >= 0); n++)
    b[n] = (uint8)c;
b[0] = (uint8)(n - 1);
L->attn_off = 0;
L->error = 0;
for (i = 0; (i < n) && (i < L->dcb[6]); i++)
    if ((isb = acca_steal(L->dcb[7] + i, W0_KEY(L->dcb[0]), 1, &b[i]))) {
        acca_end(isb);
        return;
        }
acca_end_later(OP_TIME);
}

/* Store what has arrived.  The endings are those of the chart on p.2-27 (MFA: the same,
   GA34-0028-3 p.5-39). */

static void acca_receive(void)
{
int32 c;
uint8 byte;
uint32 isb, cod;

if (!acca_is_receiving()) {
    acca_attend();
    return;
    }
if (!acca_dsr()) {
    acca_fail(S1_MODEM);
    return;
    }
for (;;) {
    if ((c = acca_from_line()) < 0) {
        if (!acca_take_break())
            return;
        c = 0;                                          /* a space: no stop bit - p.2-38 */
        L->error |= S1_STOP;
        }
    byte = (uint8)c;
    if (L->mfa && ((L->dcb[0] & X_ECHOPLEX) || (L->xmode & Y_ECHO)))
        acca_to_line(byte);
    if ((isb = acca_steal(L->addr, W0_KEY(L->dcb[0]), 1, &byte))) {
        acca_end(isb);
        return;
        }
    L->addr = (L->addr + 1) & AMASK;
    L->left--;
    cod = acca_ends(byte);
    if (L->left && cod) {
        acca_end(ISB_STATUS | ISB_LENGTH);
        return;
        }
    if (L->left == 0) {
        if (L->error)
            acca_end(ISB_STATUS | (cod ? 0 : ISB_LENGTH));
        else if (cod || (L->dcb[0] & W0_CHAIN) ||
                 (L->mfa && (L->dcb[0] & X_TRANSPARENT)))
            acca_end(0);
        else acca_end(ISB_LENGTH);
        return;
        }
    if (L->dcb[0] & F_TIMEOUT)                        /* between characters too */
        acca_start_timer(L->dcb[2]);
    }
}

static void acca_transmit(void)
{
uint32 i, isb, n = L->dcb[6];
uint8 c;

if ((L->dcb[0] & F_ALLOW_BREAK) && !L->attn_off) {
    if (acca_take_break()) {
        L->sending = 0;
        acca_fail(S1_BREAK);
        return;
        }
    }
L->sending = 1;
if (!(L->xmode & Y_CONTINUOUS))
    t31_lost();
for (i = 0; i < n; i++) {
    if ((isb = acca_steal(L->dcb[7] + i, W0_KEY(L->dcb[0]), 0, &c))) {
        acca_end(isb);
        return;
        }
    acca_to_line(c);
    }
if (L->dcb[0] & F_TRANSMIT_END)
    L->sending = 0;
acca_end_later(OP_TIME + n * CHAR_TIME);
}

static void acca_set_control(void)                      /* p.2-30 */
{
uint32 i;

L->rate = L->dcb[1] >> 8;
L->cod[0] = L->dcb[1] & 0xFF;
for (i = 0; i < 6; i++)
    L->cod[i + 1] = (L->dcb[2 + i / 2] >> ((i & 1) ? 0 : 8)) & 0xFF;
if (L->mfa)                                             /* GA34-0028-3 p.5-36 */
    t31_lost();
acca_end_later(OP_TIME);
}

/* The MFA's operations.  Returns 1 if there is nothing more to do for this one. */

static uint32 acca_execute_mfa(void)
{
uint32 w0 = L->dcb[0], op = w0 & 0x7F, f = w0 & 0xF;
uint32 data = (f < F_RING), input = data && (f & F_RECEIVE), bad;

if (w0 & W0_SETMODE) {
    if ((w0 & (W0_ZERO_MFA | W0_PCI | W0_INPUT | MODE_SYNC)) || !(w0 & MODE_STOP) || (L->dcb[5] & 1))
        acca_end(ISB_SPEC);                             /* synchronous only for BSC, on port 0 */
    else {
        L->mode = w0 & 0xFF;
        acca_set_control();
        }
    return 1;
    }
if (op == X_READ_BUFFER)
    bad = 0;
else if (input)                                         /* transparent has no block check */
    bad = ((op & X_TRANSPARENT) && (op & X_BLOCK_CHECK));
else if (data)
    bad = (op & ~0x13) || ((op & X_PRE_RECEIVE) && !(op & F_TRANSMIT_END));
else bad = (op & ~0xF) && (op != X_CONTROL) && (op != (0x10 | F_RESET));
if (!bad && (op & X_PRE_RECEIVE) && data && !input)     /* a receive must follow */
    bad = !(w0 & W0_CHAIN);
if (bad || (w0 & W0_ZERO_MFA) || ((w0 & W0_PCI) && !data)) {
    acca_end(ISB_SPEC);
    return 1;
    }
if (f == F_CONTROL)
    L->mode = MODE_CONTROL;
if (w0 & W0_PCI)
    acca_interrupt(INTCC_PCI, L->dcb[3] & 0xFF);
if (input || (f == F_RESET))
    L->attn_off = 0;
L->lrc = L->delim = 0;
return 0;
}

static void acca_execute(void)
{
uint32 w0 = L->dcb[0], f = w0 & 0xF;
uint32 data = (f < F_RING), input = data && (f & F_RECEIVE);

if (L->mfa) {
    if (acca_execute_mfa())
        return;
    w0 &= ~(uint32)W0_PCI & ~0x70u;
    }
if ((w0 & W0_ZERO) || (L->dcb[5] & 1) || (!(w0 & W0_INPUT) != !input) ||
    (data && (L->dcb[6] == 0))) {
    acca_end(ISB_SPEC);                                 /* p.2-34 */
    return;
    }
if (data && !acca_dsr()) {
    acca_fail(S1_MODEM);
    return;
    }
if (L->mfa && ((L->dcb[0] & 0x7F) == X_READ_BUFFER)) {
    acca_read_buffer();
    return;
    }
switch (f) {
    case 0x0: case 0x1: case 0x2: case 0x3:
        acca_transmit();
        break;

    case F_RECEIVE:
    case F_RECEIVE | F_TIMEOUT:
        if (L->sending) {                             /* p.2-37 */
            acca_fail(S1_REJECT);
            break;
            }
        L->echo = L->mfa && (L->dcb[0] & X_ECHOPLEX);
        L->left = L->dcb[6];
        L->addr = L->dcb[7];
        if (f & F_TIMEOUT)
            acca_start_timer(L->dcb[2]);
        acca_receive();
        break;

    case F_RING:                                        /* nobody calls */
        break;

    case F_RING | F_TIMEOUT:
        acca_start_timer(L->dcb[3]);
        break;

    case F_DTR_ON:
    case F_DTR_ON | F_TIMEOUT:
    case F_DTR_TONE:
    case F_DTR_TONE | F_TIMEOUT:
        if (acca_dsr()) {
            if ((f & F_DTR_TONE) == F_DTR_TONE)
                acca_start_timer(L->dcb[2]);
            else acca_end_later(OP_TIME);
            }
        else if (f & F_TIMEOUT)
            acca_start_timer(L->dcb[3]);
        break;                                          /* else wait for DSR */

    case F_DTR_OFF:                                     /* the jumper keeps DTR on */
    case F_DELAY:
        acca_start_timer(L->dcb[3]);
        break;

    case F_CONTROL:
        acca_set_control();
        break;

    case F_RESET:
        L->sending = 0;
        L->error = 0;
        acca_end_later(OP_TIME);
        break;
    }
}

/* Status word 2 - p.2-39.  Receive mode, bit 5, ends with the receive operation: IBM's
   diagnostic E801 finds it off after one. */

static uint32 acca_is_echo(void)                        /* the last receive had echoplex */
{
return (L->xmode & Y_ECHO) || L->echo;
}

static uint32 acca_lines(void)
{
return S2_DTR | S2_RTS | (acca_dsr() ? S2_DSR | S2_CTS : 0) |
       ((L->mfa && acca_is_echo()) ? S2_ECHO : 0);
}

/* Start Cycle Steal Status - p.2-36 */

static uint32 acca_status(uint32 residual)
{
uint32 i, isb;
uint16 s[3];
uint8 b;

if (((L->dcb[0] & ~0x0700) != W0_INPUT) || (L->dcb[5] & 1) ||
    (L->dcb[6] != 6) || (L->dcb[7] & 1))
    return ISB_SPEC;
s[1] = (uint16)L->error;
s[2] = (uint16)acca_lines();
s[0] = (uint16)residual;
for (i = 0; i < 6; i++) {
    b = (uint8)((i & 1) ? s[i / 2] : s[i / 2] >> 8);
    if ((isb = acca_steal(L->dcb[7] + i, W0_KEY(L->dcb[0]), 1, &b)))
        return isb;
    }
return 0;
}

/* Start Diagnostic 1.  The manual only says that there is one; the 18 words are what IBM's
   diagnostic E801 checks (nothing we have says what Start Diagnostic 2 does; it only ends):
   two pairs of complements, the DCB as the card holds it, with the
   byte count and address at that moment, and then registers. */

#define DIAG1_WORDS     18
#define DIAG1_CARRIER   0x1000                          /* carrier detect is on */

static uint32 acca_diagnose1(void)
{
uint32 i, isb;
uint16 w[DIAG1_WORDS] = { 0x5555, 0xAAAA, 0x3333, 0xCCCC };
uint8 b;

if (!(L->dcb[0] & W0_INPUT) || (L->dcb[6] != 2 * DIAG1_WORDS) || (L->dcb[7] & 1))
    return ISB_SPEC;
for (i = 0; i < 6; i++)
    w[4 + i] = L->dcb[i];
w[10] = L->dcb[6] - 20;
w[11] = L->dcb[7] + 22;
w[12] = acca_dsr() ? DIAG1_CARRIER : 0;
w[14] = (uint16)(acca_lines() | 0x00FF);
w[16] = 0x00FF;
w[17] = 0x0030;
for (i = 0; i < 2 * DIAG1_WORDS; i++) {
    b = (uint8)((i & 1) ? w[i / 2] : w[i / 2] >> 8);
    if ((isb = acca_steal(L->dcb[7] + i, W0_KEY(L->dcb[0]), 1, &b)))
        return isb;
    }
return 0;
}

/* MFA: Start Control.  Set expanded mode is the line's - GA34-0028-3 p.5-26; the others are
   the attachment's (series1_mfa.c). */

static void acca_control(void)
{
if ((L->dcb[0] & 0xFF) != 0x01) {
    acca_end(L->control ? L->control() : ISB_SPEC);
    return;
    }
if (L->off || (L->dcb[0] != 0x0001) || L->dcb[6]) {
    acca_end(ISB_SPEC);
    return;
    }
L->xmode = L->dcb[3] & 0x7F;
L->xdelim = L->dcb[3] >> 8;
L->attn_off = L->delim = 0;
acca_end(0);
}

/* Fetch the DCB and begin it, or end the one that is done */

t_stat acca_op_svc(UNIT *uptr)
{
uint32 isb, residual;

acca_of_unit(uptr);
L->last = residual = L->residual;
if (!L->busy) {                                         /* interrupts wait for each other */
    acca_present();
    acca_attend();
    return SCPE_OK;
    }
if (L->done) {
    if ((L->term == TERM_TTY) && L->ldsc.conn) {    /* until the session has taken it all */
        tmxr_poll_tx(&L->mux);
        if (tmxr_tqln(&L->ldsc) > 0) {
            sim_activate_after(uptr, POLL_USEC);
            return SCPE_OK;
            }
        }
    acca_end(0);
    return SCPE_OK;
    }
L->active = 1;
if ((isb = acca_fetch_dcb())) {
    acca_end(isb);
    return SCPE_OK;
    }
if (L->cmd == 0x7F)
    acca_end(acca_status(residual));
else if (L->cmd == 0x70)
    acca_execute();
else if (L->cmd == 0x7C)
    acca_control();
else acca_end((L->cmd == 0x7D) ? acca_diagnose1() : 0);
return SCPE_OK;
}

t_stat acca_timer_svc(UNIT *uptr)
{
uint32 f;

acca_of_unit(uptr);
f = L->dcb[0] & 0xF;
if (!L->active)
    return SCPE_OK;
if ((f == (F_RECEIVE | F_TIMEOUT)) || (f == (F_RING | F_TIMEOUT)))
    acca_fail(S1_TIMEOUT);
else if ((f >= F_DTR_ON) && (f < F_DTR_OFF) && !acca_dsr())
    acca_fail(S1_MODEM);
else acca_end(0);
return SCPE_OK;
}

/* --- Commands - pp.2-13 to 2-19, 2-40 --- */

static void acca_halt(void)
{
sim_cancel(L->op_unit);
sim_cancel(L->timer_unit);
L->busy = L->held = L->active = L->done = L->sending = 0;
L->isb = L->error = 0;
L->xmode = L->xdelim = L->attn_off = L->delim = L->lrc = L->echo = 0;
acca_withdraw();
}

uint32 acca_io(uint32 dev, uint32 cmd, uint16 *data)
{
acca_select(&acca_one);
return acca_command(cmd, data);
}

uint32 acca_command(uint32 cmd, uint16 *data)
{
switch (cmd) {

    case 0x20:                                          /* Read ID: not refused as busy, as IBM's
                                                           diagnostics read it from their own console
                                                           while they wait for a reply */
        if (sim_gtime() < L->reset_end)               /* IBM's diagnostic E800 checks that */
            return IOCC_BUSY_RESET;
        *data = L->devid;
        sim_debug(DBG_CMD, L->dev, "%02X Read ID\n", L->devaddr);
        return IOCC_SATISFACTORY;

    case 0x60:                                          /* Prepare */
        L->held |= acca_withdraw();
        L->level = IO_PREP_LEVEL(*data) & (NUM_LEVELS - 1);
        L->armed = IO_PREP_IENABLE(*data);
        sim_debug(DBG_CMD, L->dev, "%02X Prepare level=%d enable=%d\n", L->devaddr, L->level, L->armed);
        acca_present();
        return IOCC_SATISFACTORY;

    case 0x6F:                                          /* Device Reset */
    case 0xF0:                                          /* Halt I/O */
        sim_debug(DBG_CMD, L->dev, "%02X Reset\n", L->devaddr);
        acca_halt();
        L->reset_end = sim_gtime() + RESET_TIME;
        return IOCC_SATISFACTORY;

    default:
        if (acca_is_busy())
            return IOCC_BUSY;
        if ((cmd & 0xF0) != 0x70)
            return IOCC_CMD_REJECT;
        if (sim_gtime() < L->reset_end)
            return IOCC_BUSY_RESET;
        sim_debug(DBG_CMD, L->dev, "%02X Start %02X DCB=%04X\n", L->devaddr, cmd, *data);
        L->cmd = cmd;
        L->dcb_addr = *data;
        L->busy = 1;
        if (cmd != 0x7F)                                /* status is about the operation before */
            L->error = 0;
        sim_cancel(L->op_unit);
        if (L->mfa ? ((cmd != 0x70) || L->off) && (cmd != 0x7C) && (cmd != 0x7F)
                   : (cmd != 0x70) && (cmd < 0x7D))
            acca_end(ISB_REJECT);
        else if (*data & 1)
            acca_end(ISB_REJECT);
        else sim_activate(L->op_unit, OP_TIME);
        return IOCC_SATISFACTORY;
    }
}

/* --- Telnet session --- */

t_stat acca_line_svc(UNIT *uptr)
{
int32 c;
uint32 any = 0;

acca_of_unit(uptr);
if (!(uptr->flags & UNIT_ATT))
    return SCPE_OK;
if (tmxr_poll_conn(&L->mux) >= 0) {
    L->ldsc.rcve = 1;
    L->text = "";
    t31_repaint();
    }
if (L->ldsc.conn) {
    tmxr_poll_rx(&L->mux);
    if (L->term == TERM_3101) {
        while (!t31_waiting() && ((c = tmxr_getc_ln(&L->ldsc)) & TMXR_VALID)) {
            any = 1;
            if (c & SCPE_BREAK)
                t31_key(T31_BREAK);
            else t31_typed(c & 0xFF);
            }
        if (!any)
            t31_typed_idle();
        }
    }
acca_receive();
if (L->ldsc.conn) {
    if (L->term == TERM_3101) {
        if (*L->text == 0)
            L->text = t31_paint();
        while (*L->text && (tmxr_putc_ln(&L->ldsc, *L->text) == SCPE_OK))
            L->text++;
        }
    tmxr_poll_tx(&L->mux);
    }
sim_activate_after(uptr, POLL_USEC);
return SCPE_OK;
}

/* --- SIMH interface --- */

void acca_line_reset(uint32 power)
{
acca_halt();
L->level = L->armed = 0;
L->reset_end = 0;
if (power) {
    memset(L->cod, 0, sizeof(L->cod));
    L->mode = MODE_CONTROL;
    L->rate = L->residual = L->left = L->brk = 0;
    t31_power_on();
    }
if (L->line_unit->flags & UNIT_ATT)
    sim_activate_after(L->line_unit, POLL_USEC);
else sim_cancel(L->line_unit);
}

t_stat acca_reset(DEVICE *dptr)
{
acca_select(&acca_one);
acca_line_reset(sim_switches & SWMASK('P'));
return SCPE_OK;
}

t_stat acca_attach(UNIT *uptr, CONST char *cptr)
{
t_stat r;

acca_of_unit(uptr);
L->mux.uptr = uptr;
r = tmxr_attach(&L->mux, uptr, cptr);
if (r == SCPE_OK) {
    sim_activate_after(uptr, POLL_USEC);
    if (L->active && !L->done && ((L->dcb[0] & 0xF) >= F_DTR_ON) && ((L->dcb[0] & 0xF) < F_DTR_OFF))
        acca_execute();                                 /* DSR comes on */
    }
return r;
}

t_stat acca_detach(UNIT *uptr)
{
t_stat r;

acca_of_unit(uptr);
r = tmxr_detach(&L->mux, uptr);
sim_cancel(uptr);
L->text = "";
acca_receive();                                         /* a receive may lose DSR */
return r;
}

t_stat acca_set_term(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
acca_of_unit(uptr);
if (cptr)
    return SCPE_ARG;
L->term = val;
L->text = "";
t31_power_on();
t31_repaint();
return SCPE_OK;
}

t_stat acca_show_term(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
acca_of_unit(uptr);
if (L->term == TERM_TTY)
    fprintf(st, "TTY");
else fprintf(st, "3101, %s mode, %s case", L->crt->char_mode ? "character" : "block",
             L->crt->dual ? "dual" : "mono");
if (L->crt->auto_lf)
    fprintf(st, ", auto LF");
return SCPE_OK;
}

t_stat acca_set_switch(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
acca_of_unit(uptr);
if (cptr)
    return SCPE_ARG;
if (val < 2)
    L->crt->char_mode = val;
else if (val < 4)
    L->crt->dual = val - 2;
else L->crt->auto_lf = val - 4;
return SCPE_OK;
}

static const char *acca_parity_name[] = { "SPACE", "MARK", "ODD", "EVEN", NULL };

t_stat acca_set_parity(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
uint32 i;

acca_of_unit(uptr);
if ((cptr == NULL) || (*cptr == 0))
    return SCPE_ARG;
for (i = 0; acca_parity_name[i]; i++)
    if (sim_strcasecmp(cptr, acca_parity_name[i]) == 0) {
        L->parity = i;
        return SCPE_OK;
        }
return SCPE_ARG;
}

t_stat acca_show_parity(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
acca_of_unit(uptr);
fprintf(st, "parity=%s", acca_parity_name[L->parity]);
return SCPE_OK;
}

static t_stat acca_has_3101(void)
{
if (L->dev->flags & DEV_DIS)
    return sim_messagef(SCPE_UDIS, "%s is disabled\n", sim_dname(L->dev));
if (L->term != TERM_3101)
    return sim_messagef(SCPE_NOFNC, "There is no 3101 on the line\n");
return SCPE_OK;
}

t_stat acca_show_screen(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
acca_of_unit(uptr);
if (L->term != TERM_3101)
    return SCPE_NOFNC;
t31_show(st);
return SCPE_OK;
}

t_stat acca_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
t_stat r;
size_t n;

acca_of_unit(uptr);
if ((cptr == NULL) || (*cptr == 0))
    return SCPE_ARG;
if ((r = acca_has_3101()))
    return r;
n = strlen(cptr);
if ((n >= 2) && ((*cptr == '"') || (*cptr == '\'')) && (cptr[n - 1] == *cptr)) {
    cptr++;
    n -= 2;
    }
for (; n--; cptr++)
    if ((*cptr >= 0x20) && (*cptr < 0x7F))
        t31_graphic((uint8)*cptr);
acca_receive();
return SCPE_OK;
}

t_stat acca_set_key(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
t_stat r;
uint32 i;

acca_of_unit(uptr);
if (cptr == NULL)
    return SCPE_ARG;
if ((r = acca_has_3101()))
    return r;
for (i = 0; t31_key_name[i]; i++)
    if (strcmp(cptr, t31_key_name[i]) == 0) {
        t31_key(i);
        acca_receive();
        return SCPE_OK;
        }
return SCPE_ARG;
}

const char *acca_description(DEVICE *dptr)
{
return "Asynchronous line (1610) with a 3101 display terminal";
}

void acca_key_help(FILE *st)
{
fprintf(st, "    Enter         SEND              Esc           PF8 (EDX: attention)\n");
fprintf(st, "    F1 to F8      PF1 to PF8        F12           send the whole page\n");
fprintf(st, "    Tab           tab forward       Shift-Tab     tab backward\n");
fprintf(st, "    arrows, Home  move the cursor   Backspace     cursor left\n");
fprintf(st, "    Insert        insert mode       Delete        delete character\n");
fprintf(st, "    F9            insert line       F10           delete line\n");
fprintf(st, "    Ctrl-N        new line          Ctrl-F        erase to end of field\n");
fprintf(st, "    Ctrl-X        erase to end      Ctrl-K        erase input\n");
fprintf(st, "    Ctrl-W        clear             Ctrl-R        RESET (unlock the keyboard)\n");
fprintf(st, "    Ctrl-B        BREAK             Ctrl-L        repaint the terminal\n\n");
fprintf(st, "A mistake, such as typing in a protected field, rings the bell and locks the\n");
fprintf(st, "keyboard until RESET.  A locked keyboard hides the cursor.\n");
}

t_stat acca_help(FILE *st, DEVICE *dptr, UNIT *uptr, int32 flag, const char *cptr)
{
fprintf(st, "Asynchronous Communications Single-Line Control, feature 1610 (ACCA), device\n");
fprintf(st, "address %02X, with an IBM 3101 display terminal\n\n", L->devaddr);
fprintf(st, "ATTACH ACCA <port> shows the 3101's screen on a telnet session, which must be\n");
fprintf(st, "an ANSI terminal of at least 80 x 24.  Its keys in block mode:\n\n");
acca_key_help(st);
fprintf(st, "Without a session: SHOW ACCA SCREEN, SET ACCA TYPE=\"text\", SET ACCA KEY=SEND.\n\n");
fprintf(st, "SET ACCA TTY removes the 3101: characters go to the session unchanged.\n");
fprintf(st, "EDX wants BLOCK and NOAUTOLF, IBM's diagnostics CHARACTER and AUTOLF.\n\n");
fprint_set_help(st, dptr);
fprint_show_help(st, dptr);
return SCPE_OK;
}
