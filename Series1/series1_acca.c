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

#include "series1_3101.h"
#include "sim_tmxr.h"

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
#define W0_CHAIN        0x8000
#define W0_INPUT        0x2000
#define W0_ZERO         0x58C0
#define W0_KEY(w)       (((w) >> 8) & 7)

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

/* Interrupt status byte - pp.2-34, 2-35 */
#define ISB_STATUS      0x80
#define ISB_REJECT      0x40
#define ISB_LENGTH      0x20
#define ISB_SPEC        0x10
#define ISB_ADDR        0x04

/* Status word 1 - pp.2-37, 2-38 */
#define S1_TIMEOUT      0x4000
#define S1_REJECT       0x1000
#define S1_BREAK        0x0200
#define S1_STOP         0x0100
#define S1_MODEM        0x0040

/* Status word 2 - p.2-39 */
#define S2_DTR          0x8000
#define S2_DSR          0x4000
#define S2_RTS          0x2000
#define S2_CTS          0x1000

/* Interrupt condition codes - p.2-43 */
#define INTCC_EXCEPTION 2
#define INTCC_DEVEND    3

#define DBG_CMD         0x01
#define DBG_INT         0x02
#define DBG_DAT         0x04

enum { U_LINE, U_OP, U_TIMER };
enum { TERM_3101, TERM_TTY };
enum { PAR_SPACE, PAR_MARK, PAR_ODD, PAR_EVEN };

uint32 acca_io(uint32 dev, uint32 cmd, uint16 *data);
t_stat acca_line_svc(UNIT *uptr);
t_stat acca_op_svc(UNIT *uptr);
t_stat acca_timer_svc(UNIT *uptr);
t_stat acca_reset(DEVICE *dptr);
t_stat acca_attach(UNIT *uptr, CONST char *cptr);
t_stat acca_detach(UNIT *uptr);
t_stat acca_set_term(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat acca_show_term(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
t_stat acca_set_switch(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat acca_set_parity(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat acca_show_parity(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
t_stat acca_show_screen(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
t_stat acca_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat acca_set_key(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat acca_help(FILE *st, DEVICE *dptr, UNIT *uptr, int32 flag, const char *cptr);
const char *acca_description(DEVICE *dptr);

static uint32 acca_term = TERM_3101;
static uint32 acca_parity = PAR_SPACE;                  /* what the terminal sends */

static uint32 acca_level = 0;
static uint32 acca_armed = 0;
static uint32 acca_busy = 0;
static uint32 acca_held = 0;                            /* interrupt not yet enabled */
static uint32 acca_held_cc = 0, acca_held_iib = 0;
static double acca_reset_end = 0;
static uint32 acca_cmd = 0;
static uint32 acca_dcb_addr = 0;
static uint16 acca_dcb[8];
static uint32 acca_active = 0;                          /* acca_dcb is being executed */
static uint32 acca_done = 0;                            /* it ends when the unit is due */
static uint32 acca_isb = 0;
static uint32 acca_residual = 0;                        /* status word 0 */
static uint32 acca_error = 0;                           /* status word 1 */
static uint32 acca_sending = 0;                         /* transmit mode */
static uint32 acca_left = 0, acca_addr = 0;             /* receive: bytes left, next address */
static uint8 acca_cod[7];                               /* line control characters */
static uint32 acca_rate = 0;                            /* bit-rate constant */
static uint32 acca_break = 0;                           /* BREAK on the telnet session */

static TMLN acca_ldsc = { 0 };
static TMXR acca_mux = { 1, 0, 0, &acca_ldsc };
static const char *acca_text = "";                      /* waiting to go to the session */

static S1_DIB acca_dib = { ACCA_DEVADDR, 1, &acca_io };

static UNIT acca_unit[] = {
    { UDATA (&acca_line_svc, UNIT_ATTABLE, 0) },
    { UDATA (&acca_op_svc, UNIT_DIS, 0) },
    { UDATA (&acca_timer_svc, UNIT_DIS, 0) }
    };

static REG acca_reg[] = {
    { HRDATAD (ACCALVL, acca_level, 4, "prepared interrupt level") },
    { FLDATAD (ACCAARM, acca_armed, 0, "interrupts enabled") },
    { FLDATAD (ACCABSY, acca_busy, 0, "operation in progress") },
    { FLDATAD (ACCAHLD, acca_held, 0, "interrupt held until enabled") },
    { HRDATAD (ACCAHCC, acca_held_cc, 3, "its condition code") },
    { HRDATAD (ACCAHIB, acca_held_iib, 8, "its status byte") },
    { HRDATAD (ACCACMD, acca_cmd, 8, "command") },
    { HRDATAD (ACCADCB, acca_dcb_addr, 16, "DCB address") },
    { BRDATAD (ACCAWRD, acca_dcb, 16, 16, 8, "DCB") },
    { FLDATAD (ACCAACT, acca_active, 0, "DCB in progress") },
    { FLDATAD (ACCADON, acca_done, 0, "DCB about to end") },
    { HRDATAD (ACCAISB, acca_isb, 8, "status byte") },
    { HRDATAD (ACCARES, acca_residual, 16, "status word 0: residual address") },
    { HRDATAD (ACCAERR, acca_error, 16, "status word 1: errors") },
    { FLDATAD (ACCASND, acca_sending, 0, "transmit mode") },
    { HRDATAD (ACCALFT, acca_left, 16, "bytes left to receive") },
    { HRDATAD (ACCAADR, acca_addr, 16, "address of the next one") },
    { BRDATAD (ACCACOD, acca_cod, 16, 8, 7, "line control characters") },
    { HRDATAD (ACCARAT, acca_rate, 8, "bit-rate constant") },
    { FLDATAD (ACCABRK, acca_break, 0, "break received") },
    { HRDATAD (ACCATRM, acca_term, 1, "terminal type"), REG_HRO },
    { FLDATAD (ACCACHR, t31_char_mode, 0, "3101 in character mode"), REG_HRO },
    { FLDATAD (ACCADUA, t31_dual, 0, "3101 with dual case"), REG_HRO },
    { ORDATAD (ACCAPAR, acca_parity, 2, "parity from the terminal"), REG_HRO },
    { FLDATAD (ACCALF,  t31_auto_lf, 0, "3101 with AUTO LF on"), REG_HRO },
    { NULL }
    };

static MTAB acca_mod[] = {
    { MTAB_XTD|MTAB_VDV, TERM_3101, "TERMINAL", "3101",
      &acca_set_term, &acca_show_term, NULL, "3101 display terminal on the line" },
    { MTAB_XTD|MTAB_VDV, TERM_TTY, NULL, "TTY",
      &acca_set_term, NULL, NULL, "The telnet session is the terminal" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "BLOCK",
      &acca_set_switch, NULL, NULL, "3101 in block mode" },
    { MTAB_XTD|MTAB_VDV, 1, NULL, "CHARACTER",
      &acca_set_switch, NULL, NULL, "3101 in character mode" },
    { MTAB_XTD|MTAB_VDV, 2, NULL, "MONO",
      &acca_set_switch, NULL, NULL, "3101 with capitals only" },
    { MTAB_XTD|MTAB_VDV, 3, NULL, "DUAL",
      &acca_set_switch, NULL, NULL, "3101 with capitals and small letters" },
    { MTAB_XTD|MTAB_VDV, 4, NULL, "NOAUTOLF",
      &acca_set_switch, NULL, NULL, "AUTO LF off, as EDX wants" },
    { MTAB_XTD|MTAB_VDV, 5, NULL, "AUTOLF",
      &acca_set_switch, NULL, NULL, "AUTO LF on, as IBM's diagnostics want" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, "PARITY", "PARITY",
      &acca_set_parity, &acca_show_parity, NULL, "Parity from the terminal: SPACE, MARK, ODD, EVEN" },
    { MTAB_XTD|MTAB_VDV|MTAB_NMO, 0, "SCREEN", NULL,
      NULL, &acca_show_screen, NULL, "Display the 3101's screen" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR|MTAB_QUOTE, 0, NULL, "TYPE",
      &acca_set_type, NULL, NULL, "Type characters on the 3101" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, NULL, "KEY",
      &acca_set_key, NULL, NULL, "Press a key on the 3101 (SEND, PF1-PF8, TAB, ...)" },
    { 0 }
    };

static DEBTAB acca_debug[] = {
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
    acca_debug, NULL, NULL, &acca_help, NULL, (void *)&acca_mux,
    &acca_description
    };

/* --- Interrupts and cycle stealing --- */

/* An interrupt that Prepare has not enabled is held - p.2-13 */

static void acca_present(void)
{
if (!acca_held || !acca_armed)
    return;
acca_held = 0;
dev_int[ACCA_DEVADDR].pending = 1;
dev_int[ACCA_DEVADDR].level = acca_level;
dev_int[ACCA_DEVADDR].cc = acca_held_cc;
dev_int[ACCA_DEVADDR].devaddr = ACCA_DEVADDR;
dev_int[ACCA_DEVADDR].iib = acca_held_iib;
io_set_int(acca_level);
sim_debug(DBG_INT, &acca_dev, "interrupt level=%d cc=%d iib=%02X error=%04X\n",
          acca_level, acca_held_cc, acca_held_iib, acca_error);
}

static uint32 acca_withdraw(void)                       /* take back one not accepted */
{
if (!dev_int[ACCA_DEVADDR].pending)
    return 0;
dev_int[ACCA_DEVADDR].pending = 0;
recompute_int_level(dev_int[ACCA_DEVADDR].level);
return 1;
}

static uint32 acca_is_busy(void)
{
return acca_busy || acca_held || dev_int[ACCA_DEVADDR].pending;
}

static uint32 acca_steal(uint32 addr, uint32 key, int write, uint8 *byte)
{
uint32 pa = xlat_io((uint16)addr, key);

acca_residual = addr & AMASK;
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
    if ((isb = acca_steal(acca_dcb_addr + 2 * i, 0, 0, &hi)) ||
        (isb = acca_steal(acca_dcb_addr + 2 * i + 1, 0, 0, &lo)))
        return isb;
    acca_dcb[i] = (hi << 8) | lo;
    }
sim_debug(DBG_CMD, &acca_dev, "DCB@%04X %04X %04X %04X %04X %04X %04X %04X %04X\n",
          acca_dcb_addr, acca_dcb[0], acca_dcb[1], acca_dcb[2], acca_dcb[3],
          acca_dcb[4], acca_dcb[5], acca_dcb[6], acca_dcb[7]);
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

/* A 3101 is always there; anything else has to be attached */

static uint32 acca_dsr(void)
{
return (acca_term == TERM_3101) || (acca_unit[U_LINE].flags & UNIT_ATT);
}

static void acca_to_session(int32 c)
{
if (tmxr_putc_ln(&acca_ldsc, c) == SCPE_STALL) {
    tmxr_poll_tx(&acca_mux);
    tmxr_putc_ln(&acca_ldsc, c);
    }
}

static void acca_to_line(uint8 byte)
{
uint8 c = acca_reverse(byte);

sim_debug(DBG_DAT, &acca_dev, "> %02X (%02X)\n", byte, c);
if (acca_term == TERM_3101)
    t31_receive(c);
else {
    acca_to_session(c & 0x7F);
    if (t31_auto_lf && ((c & 0x7F) == '\r'))
        acca_to_session('\n');
    }
}

static uint8 acca_add_parity(uint8 c)                   /* GA18-2033 p.3-7 */
{
uint32 i, ones = 0;

for (i = 0; i < 7; i++)
    ones += (c >> i) & 1;
c &= 0x7F;
switch (acca_parity) {
    case PAR_MARK: return c | 0x80;
    case PAR_ODD:  return (ones & 1) ? c : (c | 0x80);
    case PAR_EVEN: return (ones & 1) ? (c | 0x80) : c;
    default:       return c;
    }
}

static int32 acca_from_line(void)                       /* a byte as in storage, or -1 */
{
int32 c;

if (acca_term == TERM_3101)
    c = t31_next();
else {
    c = tmxr_getc_ln(&acca_ldsc);
    if (c & SCPE_BREAK) {
        acca_break = 1;
        return -1;
        }
    c = (c & TMXR_VALID) ? (c & 0x7F) : -1;
    }
if (c < 0)
    return -1;
c = acca_add_parity((uint8)c);
sim_debug(DBG_DAT, &acca_dev, "< %02X (%02X)\n", acca_reverse(c), c);
return acca_reverse(c);
}

static uint32 acca_take_break(void)
{
uint32 b = acca_break | t31_take_break();

acca_break = 0;
return b;
}

/* --- Operations --- */

/* With a line attached the time is real.  Without one the timer counts instructions,
   1 us each, so that programs run alike on any host. */

static void acca_start_timer(uint32 ticks)
{
sim_cancel(&acca_unit[U_TIMER]);                        /* it may be running */
if (acca_unit[U_LINE].flags & UNIT_ATT)
    sim_activate_after(&acca_unit[U_TIMER], (ticks + 1) * TICK_USEC);
else sim_activate(&acca_unit[U_TIMER], (ticks + 1) * TICK_USEC);
}

/* End the DCB: chain, or interrupt */

static void acca_end(uint32 isb)
{
sim_cancel(&acca_unit[U_TIMER]);
acca_active = acca_done = 0;
acca_isb = isb;
if (!isb && (acca_cmd == 0x70) && (acca_dcb[0] & W0_CHAIN)) {
    acca_dcb_addr = acca_dcb[5];
    sim_activate(&acca_unit[U_OP], OP_TIME);
    return;
    }
acca_busy = 0;
acca_held = 1;
acca_held_cc = isb ? INTCC_EXCEPTION : INTCC_DEVEND;
acca_held_iib = isb;
acca_present();
}

static void acca_fail(uint32 error)                     /* status available */
{
acca_error |= error;
acca_end(ISB_STATUS);
}

static void acca_end_later(uint32 instructions)
{
acca_done = 1;
sim_activate(&acca_unit[U_OP], instructions);
}

static uint32 acca_is_cod(uint8 c)
{
uint32 i;

for (i = 0; i < 7; i++)
    if (acca_cod[i] == c)
        return 1;
return 0;
}

/* Store what has arrived.  The endings are those of the chart on p.2-27. */

static void acca_receive(void)
{
int32 c;
uint8 byte;
uint32 isb, cod;

if (!acca_active || acca_done || ((acca_dcb[0] & 0xC) != F_RECEIVE) || ((acca_dcb[0] & 0xF) >= F_RING))
    return;
if (!acca_dsr()) {
    acca_fail(S1_MODEM);
    return;
    }
for (;;) {
    if ((c = acca_from_line()) < 0) {
        if (!acca_take_break())
            return;
        c = 0;                                          /* a space: no stop bit - p.2-38 */
        acca_error |= S1_STOP;
        }
    byte = (uint8)c;
    if ((isb = acca_steal(acca_addr, W0_KEY(acca_dcb[0]), 1, &byte))) {
        acca_end(isb);
        return;
        }
    acca_addr = (acca_addr + 1) & AMASK;
    acca_left--;
    cod = acca_is_cod(byte);
    if (acca_left && cod) {
        acca_end(ISB_STATUS | ISB_LENGTH);
        return;
        }
    if (acca_left == 0) {
        if (acca_error)
            acca_end(ISB_STATUS | (cod ? 0 : ISB_LENGTH));
        else if (cod || (acca_dcb[0] & W0_CHAIN))
            acca_end(0);
        else acca_end(ISB_LENGTH);
        return;
        }
    if (acca_dcb[0] & F_TIMEOUT)                        /* between characters too */
        acca_start_timer(acca_dcb[2]);
    }
}

static void acca_transmit(void)
{
uint32 i, isb, n = acca_dcb[6];
uint8 c;

if (acca_dcb[0] & F_ALLOW_BREAK) {
    if (acca_take_break()) {
        acca_sending = 0;
        acca_fail(S1_BREAK);
        return;
        }
    }
acca_sending = 1;
t31_lost();
for (i = 0; i < n; i++) {
    if ((isb = acca_steal(acca_dcb[7] + i, W0_KEY(acca_dcb[0]), 0, &c))) {
        acca_end(isb);
        return;
        }
    acca_to_line(c);
    }
if (acca_dcb[0] & F_TRANSMIT_END)
    acca_sending = 0;
acca_end_later(OP_TIME + n * CHAR_TIME);
}

static void acca_execute(void)
{
uint32 w0 = acca_dcb[0], f = w0 & 0xF, i;
uint32 data = (f < F_RING), input = data && (f & F_RECEIVE);

if ((w0 & W0_ZERO) || (acca_dcb[5] & 1) || (!(w0 & W0_INPUT) != !input) ||
    (data && (acca_dcb[6] == 0))) {
    acca_end(ISB_SPEC);                                 /* p.2-34 */
    return;
    }
if (data && !acca_dsr()) {
    acca_fail(S1_MODEM);
    return;
    }
switch (f) {
    case 0x0: case 0x1: case 0x2: case 0x3:
        acca_transmit();
        break;

    case F_RECEIVE:
    case F_RECEIVE | F_TIMEOUT:
        if (acca_sending) {                             /* p.2-37 */
            acca_fail(S1_REJECT);
            break;
            }
        acca_left = acca_dcb[6];
        acca_addr = acca_dcb[7];
        if (f & F_TIMEOUT)
            acca_start_timer(acca_dcb[2]);
        acca_receive();
        break;

    case F_RING:                                        /* nobody calls */
        break;

    case F_RING | F_TIMEOUT:
        acca_start_timer(acca_dcb[3]);
        break;

    case F_DTR_ON:
    case F_DTR_ON | F_TIMEOUT:
    case F_DTR_TONE:
    case F_DTR_TONE | F_TIMEOUT:
        if (acca_dsr()) {
            if ((f & F_DTR_TONE) == F_DTR_TONE)
                acca_start_timer(acca_dcb[2]);
            else acca_end_later(OP_TIME);
            }
        else if (f & F_TIMEOUT)
            acca_start_timer(acca_dcb[3]);
        break;                                          /* else wait for DSR */

    case F_DTR_OFF:                                     /* the jumper keeps DTR on */
    case F_DELAY:
        acca_start_timer(acca_dcb[3]);
        break;

    case F_CONTROL:                                     /* p.2-30 */
        acca_rate = acca_dcb[1] >> 8;
        acca_cod[0] = acca_dcb[1] & 0xFF;
        for (i = 0; i < 6; i++)
            acca_cod[i + 1] = (acca_dcb[2 + i / 2] >> ((i & 1) ? 0 : 8)) & 0xFF;
        acca_end_later(OP_TIME);
        break;

    case F_RESET:
        acca_sending = 0;
        acca_error = 0;
        acca_end_later(OP_TIME);
        break;
    }
}

/* Status word 2 - p.2-39.  Receive mode, bit 5, ends with the receive operation: IBM's
   diagnostic E801 finds it off after one. */

static uint32 acca_lines(void)
{
return S2_DTR | S2_RTS | (acca_dsr() ? S2_DSR | S2_CTS : 0);
}

/* Start Cycle Steal Status - p.2-36 */

static uint32 acca_status(uint32 residual)
{
uint32 i, isb;
uint16 s[3];
uint8 b;

if (((acca_dcb[0] & ~0x0700) != W0_INPUT) || (acca_dcb[5] & 1) ||
    (acca_dcb[6] != 6) || (acca_dcb[7] & 1))
    return ISB_SPEC;
s[1] = (uint16)acca_error;
s[2] = (uint16)acca_lines();
s[0] = (uint16)residual;
for (i = 0; i < 6; i++) {
    b = (uint8)((i & 1) ? s[i / 2] : s[i / 2] >> 8);
    if ((isb = acca_steal(acca_dcb[7] + i, W0_KEY(acca_dcb[0]), 1, &b)))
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

if (!(acca_dcb[0] & W0_INPUT) || (acca_dcb[6] != 2 * DIAG1_WORDS) || (acca_dcb[7] & 1))
    return ISB_SPEC;
for (i = 0; i < 6; i++)
    w[4 + i] = acca_dcb[i];
w[10] = acca_dcb[6] - 20;
w[11] = acca_dcb[7] + 22;
w[12] = acca_dsr() ? DIAG1_CARRIER : 0;
w[14] = (uint16)(acca_lines() | 0x00FF);
w[16] = 0x00FF;
w[17] = 0x0030;
for (i = 0; i < 2 * DIAG1_WORDS; i++) {
    b = (uint8)((i & 1) ? w[i / 2] : w[i / 2] >> 8);
    if ((isb = acca_steal(acca_dcb[7] + i, W0_KEY(acca_dcb[0]), 1, &b)))
        return isb;
    }
return 0;
}

/* Fetch the DCB and begin it, or end the one that is done */

t_stat acca_op_svc(UNIT *uptr)
{
uint32 isb, residual = acca_residual;

if (acca_done) {
    if ((acca_term == TERM_TTY) && acca_ldsc.conn) {    /* until the session has taken it all */
        tmxr_poll_tx(&acca_mux);
        if (tmxr_tqln(&acca_ldsc) > 0) {
            sim_activate_after(uptr, POLL_USEC);
            return SCPE_OK;
            }
        }
    acca_end(0);
    return SCPE_OK;
    }
acca_active = 1;
if ((isb = acca_fetch_dcb())) {
    acca_end(isb);
    return SCPE_OK;
    }
if (acca_cmd == 0x7F)
    acca_end(acca_status(residual));
else if (acca_cmd == 0x70)
    acca_execute();
else acca_end((acca_cmd == 0x7D) ? acca_diagnose1() : 0);
return SCPE_OK;
}

t_stat acca_timer_svc(UNIT *uptr)
{
uint32 f = acca_dcb[0] & 0xF;

if (!acca_active)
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
sim_cancel(&acca_unit[U_OP]);
sim_cancel(&acca_unit[U_TIMER]);
acca_busy = acca_held = acca_active = acca_done = acca_sending = 0;
acca_isb = acca_error = 0;
acca_withdraw();
}

uint32 acca_io(uint32 dev, uint32 cmd, uint16 *data)
{
switch (cmd) {

    case 0x20:                                          /* Read ID: not refused as busy, as IBM's
                                                           diagnostics read it from their own console
                                                           while they wait for a reply */
        if (sim_gtime() < acca_reset_end)               /* IBM's diagnostic E800 checks that */
            return IOCC_BUSY_RESET;
        *data = ACCA_DEVID;
        sim_debug(DBG_CMD, &acca_dev, "Read ID\n");
        return IOCC_SATISFACTORY;

    case 0x60:                                          /* Prepare */
        acca_held |= acca_withdraw();
        acca_level = IO_PREP_LEVEL(*data) & (NUM_LEVELS - 1);
        acca_armed = IO_PREP_IENABLE(*data);
        sim_debug(DBG_CMD, &acca_dev, "Prepare level=%d enable=%d\n", acca_level, acca_armed);
        acca_present();
        return IOCC_SATISFACTORY;

    case 0x6F:                                          /* Device Reset */
    case 0xF0:                                          /* Halt I/O */
        sim_debug(DBG_CMD, &acca_dev, "Reset\n");
        acca_halt();
        acca_reset_end = sim_gtime() + RESET_TIME;
        return IOCC_SATISFACTORY;

    default:
        if (acca_is_busy())
            return IOCC_BUSY;
        if ((cmd & 0xF0) != 0x70)
            return IOCC_CMD_REJECT;
        if (sim_gtime() < acca_reset_end)
            return IOCC_BUSY_RESET;
        sim_debug(DBG_CMD, &acca_dev, "Start %02X DCB=%04X\n", cmd, *data);
        acca_cmd = cmd;
        acca_dcb_addr = *data;
        acca_busy = 1;
        if (cmd != 0x7F)                                /* status is about the operation before */
            acca_error = 0;
        if (((cmd != 0x70) && (cmd < 0x7D)) || (*data & 1))
            acca_end(ISB_REJECT);
        else sim_activate(&acca_unit[U_OP], OP_TIME);
        return IOCC_SATISFACTORY;
    }
}

/* --- Telnet session --- */

t_stat acca_line_svc(UNIT *uptr)
{
int32 c;
uint32 any = 0;

if (!(uptr->flags & UNIT_ATT))
    return SCPE_OK;
if (tmxr_poll_conn(&acca_mux) >= 0) {
    acca_ldsc.rcve = 1;
    acca_text = "";
    t31_repaint();
    }
if (acca_ldsc.conn) {
    tmxr_poll_rx(&acca_mux);
    if (acca_term == TERM_3101) {
        while (!t31_waiting() && ((c = tmxr_getc_ln(&acca_ldsc)) & TMXR_VALID)) {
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
if (acca_ldsc.conn) {
    if (acca_term == TERM_3101) {
        if (*acca_text == 0)
            acca_text = t31_paint();
        while (*acca_text && (tmxr_putc_ln(&acca_ldsc, *acca_text) == SCPE_OK))
            acca_text++;
        }
    tmxr_poll_tx(&acca_mux);
    }
sim_activate_after(uptr, POLL_USEC);
return SCPE_OK;
}

/* --- SIMH interface --- */

t_stat acca_reset(DEVICE *dptr)
{
acca_halt();
acca_level = acca_armed = 0;
acca_reset_end = 0;
if (sim_switches & SWMASK('P')) {
    memset(acca_cod, 0, sizeof(acca_cod));
    acca_rate = acca_residual = acca_left = acca_break = 0;
    t31_power_on();
    }
if (acca_unit[U_LINE].flags & UNIT_ATT)
    sim_activate_after(&acca_unit[U_LINE], POLL_USEC);
else sim_cancel(&acca_unit[U_LINE]);
return SCPE_OK;
}

t_stat acca_attach(UNIT *uptr, CONST char *cptr)
{
t_stat r;

acca_mux.uptr = uptr;
r = tmxr_attach(&acca_mux, uptr, cptr);
if (r == SCPE_OK) {
    sim_activate_after(uptr, POLL_USEC);
    if (acca_active && !acca_done && ((acca_dcb[0] & 0xF) >= F_DTR_ON) && ((acca_dcb[0] & 0xF) < F_DTR_OFF))
        acca_execute();                                 /* DSR comes on */
    }
return r;
}

t_stat acca_detach(UNIT *uptr)
{
t_stat r = tmxr_detach(&acca_mux, uptr);

sim_cancel(uptr);
acca_text = "";
acca_receive();                                         /* a receive may lose DSR */
return r;
}

t_stat acca_set_term(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
if (cptr)
    return SCPE_ARG;
acca_term = val;
acca_text = "";
t31_power_on();
t31_repaint();
return SCPE_OK;
}

t_stat acca_show_term(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
if (acca_term == TERM_TTY)
    fprintf(st, "TTY");
else fprintf(st, "3101, %s mode, %s case", t31_char_mode ? "character" : "block",
             t31_dual ? "dual" : "mono");
if (t31_auto_lf)
    fprintf(st, ", auto LF");
return SCPE_OK;
}

t_stat acca_set_switch(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
if (cptr)
    return SCPE_ARG;
if (val < 2)
    t31_char_mode = val;
else if (val < 4)
    t31_dual = val - 2;
else t31_auto_lf = val - 4;
return SCPE_OK;
}

static const char *acca_parity_name[] = { "SPACE", "MARK", "ODD", "EVEN", NULL };

t_stat acca_set_parity(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
uint32 i;

if ((cptr == NULL) || (*cptr == 0))
    return SCPE_ARG;
for (i = 0; acca_parity_name[i]; i++)
    if (sim_strcasecmp(cptr, acca_parity_name[i]) == 0) {
        acca_parity = i;
        return SCPE_OK;
        }
return SCPE_ARG;
}

t_stat acca_show_parity(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
fprintf(st, "parity=%s", acca_parity_name[acca_parity]);
return SCPE_OK;
}

static t_stat acca_has_3101(void)
{
if (acca_dev.flags & DEV_DIS)
    return sim_messagef(SCPE_UDIS, "ACCA is disabled\n");
if (acca_term != TERM_3101)
    return sim_messagef(SCPE_NOFNC, "There is no 3101 on the line\n");
return SCPE_OK;
}

t_stat acca_show_screen(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
if (acca_term != TERM_3101)
    return SCPE_NOFNC;
t31_show(st);
return SCPE_OK;
}

t_stat acca_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
t_stat r;
size_t n;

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

t_stat acca_help(FILE *st, DEVICE *dptr, UNIT *uptr, int32 flag, const char *cptr)
{
fprintf(st, "Asynchronous Communications Single-Line Control, feature 1610 (ACCA), device\n");
fprintf(st, "address %02X, with an IBM 3101 display terminal\n\n", ACCA_DEVADDR);
fprintf(st, "ATTACH ACCA <port> shows the 3101's screen on a telnet session, which must be\n");
fprintf(st, "an ANSI terminal of at least 80 x 24.  Its keys in block mode:\n\n");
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
fprintf(st, "Without a session: SHOW ACCA SCREEN, SET ACCA TYPE=\"text\", SET ACCA KEY=SEND.\n\n");
fprintf(st, "SET ACCA TTY removes the 3101: characters go to the session unchanged.\n");
fprintf(st, "EDX wants BLOCK and NOAUTOLF, IBM's diagnostics CHARACTER and AUTOLF.\n\n");
fprint_set_help(st, dptr);
fprint_show_help(st, dptr);
return SCPE_OK;
}
