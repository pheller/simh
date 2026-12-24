/* series1_mfa.c: IBM Series/1 Multifunction Attachment with 3101 display terminals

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



   Feature 1310.  Sources:
     [U] GA34-0147-0  Initialization User's Guide
     [T] SY34-0609-0  Theory Diagrams, the update of August 1981
     [R] GA34-0034-5  Reference summary, pp.3-26 to 3-29
     [C] GA34-0028-3  chapter 5, the Feature-Programmable card, whose asynchronous
                      operations [T] lists for the MFA
   The card's own description, GA34-0144, has not been found.  Where IBM's diagnostics or
   EDX had to stand in for it, the comment says so.

   Device addresses: 0x58 to 0x5B, ports 0 to 3; 0x58 is also the attachment's address
   Device ID:        0x3236 at every port: EDX compares the ID of 0x59 with that.  IBM's
                     configuration program prints 3X36; X is the code for four devices in the
                     list of IDs, [R] p.2-5.

   Commands:
     0x20  Read ID
     0x60  Prepare
     0x6F  Device Reset
     0x70  Start (a port)
     0x7C  Start Control (the attachment, through any port; or set expanded mode)
     0x7F  Start Cycle Steal Status

   Before a program has loaded and initialized the attachment storage, a port rejects Start,
   but it answers Read ID: IBM's exerciser E6E5 wants that.
   The load is a checked copy of what a port has on it, and of additions to the program in
   the card's microprocessor.  That program is not available, so nothing in the load is
   run: the behaviour is the manuals', for asynchronous ports only.  A port that the load
   gives to a 4975 printer or a BSC line does not answer.

   A port works like the 1610 (series1_acca.c), which has the code for both.  Unlike on
   that card, characters have the low-order bit first, as ASCII.
*/

#include "series1_acca.h"

#define MFA_BASE        0x58
#define MFA_PORTS       4
#define MFA_DEVID       0x3236

/* Attachment storage - [U] chapters 3 and 4, [T] pp.3-10 to 3-12 */
#define STO_BASE        0x4080
#define STO_SIZE        0x0F00
#define STO_SUM         0x4F7E                          /* checksum */
#define STO_TYPE(p)     (0x4100 + 0x100 * (p))          /* what port p has on it */
#define TYPE_ASYNC      0x2016

/* Attachment operations, DCB word 0 bits 8-15 - [R] p.3-27 */
#define A_READ_ID       0xFF
#define A_STATUS        0xFD
#define A_EXECUTE       0xEC
#define A_LOAD_INIT     0xEA
#define A_LOAD          0xE8
#define A_READ          0xE4
#define A_INIT          0xE2
#define A_DIAGNOSTIC    0xD0
#define A_ZERO          0x5800                          /* bits 1, 3 and 4 */

enum { U_LINE = 0, U_OP = MFA_PORTS, U_TIMER = 2 * MFA_PORTS, U_COUNT = 3 * MFA_PORTS };

uint32 mfa_io(uint32 dev, uint32 cmd, uint16 *data);
t_stat mfa_reset(DEVICE *dptr);
t_stat mfa_show_ports(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
t_stat mfa_help(FILE *st, DEVICE *dptr, UNIT *uptr, int32 flag, const char *cptr);
const char *mfa_description(DEVICE *dptr);
static uint32 mfa_control(void);

extern UNIT mfa_unit[];
extern DEVICE mfa_dev;

static uint8 mfa_sto[STO_SIZE];
static uint32 mfa_ready;                                /* initialized */

#define PORT(p) { &mfa_dev, &mfa_unit[U_LINE + (p)], &mfa_unit[U_OP + (p)], \
                  &mfa_unit[U_TIMER + (p)], &t31_term[1 + (p)], MFA_BASE + (p), MFA_DEVID, 1, 1, \
                  &mfa_control }

static ACCA_LINE mfa_line[MFA_PORTS] = { PORT (0), PORT (1), PORT (2), PORT (3) };

static S1_DIB mfa_dib = { MFA_BASE, MFA_PORTS, &mfa_io };

UNIT mfa_unit[U_COUNT] = {
    { UDATA (&acca_line_svc, UNIT_ATTABLE, 0) },
    { UDATA (&acca_line_svc, UNIT_ATTABLE, 0) },
    { UDATA (&acca_line_svc, UNIT_ATTABLE, 0) },
    { UDATA (&acca_line_svc, UNIT_ATTABLE, 0) },
    { UDATA (&acca_op_svc, UNIT_DIS, 0) },
    { UDATA (&acca_op_svc, UNIT_DIS, 0) },
    { UDATA (&acca_op_svc, UNIT_DIS, 0) },
    { UDATA (&acca_op_svc, UNIT_DIS, 0) },
    { UDATA (&acca_timer_svc, UNIT_DIS, 0) },
    { UDATA (&acca_timer_svc, UNIT_DIS, 0) },
    { UDATA (&acca_timer_svc, UNIT_DIS, 0) },
    { UDATA (&acca_timer_svc, UNIT_DIS, 0) }
    };

#define PORT_REGS(p) \
    { HRDATAD (MFA##p##LVL, mfa_line[p].level, 4, "prepared interrupt level") }, \
    { FLDATAD (MFA##p##ARM, mfa_line[p].armed, 0, "interrupts enabled") }, \
    { FLDATAD (MFA##p##BSY, mfa_line[p].busy, 0, "operation in progress") }, \
    { FLDATAD (MFA##p##HLD, mfa_line[p].held, 0, "interrupt held") }, \
    { HRDATAD (MFA##p##HCC, mfa_line[p].held_cc, 3, "its condition code") }, \
    { HRDATAD (MFA##p##HIB, mfa_line[p].held_iib, 8, "its information byte") }, \
    { HRDATAD (MFA##p##CMD, mfa_line[p].cmd, 8, "command") }, \
    { HRDATAD (MFA##p##DCB, mfa_line[p].dcb_addr, 16, "DCB address") }, \
    { BRDATAD (MFA##p##DCW, mfa_line[p].dcb, 16, 16, 8, "DCB") }, \
    { FLDATAD (MFA##p##ACT, mfa_line[p].active, 0, "the DCB is being executed") }, \
    { FLDATAD (MFA##p##DON, mfa_line[p].done, 0, "it ends next") }, \
    { HRDATAD (MFA##p##ISB, mfa_line[p].isb, 8, "interrupt status byte") }, \
    { HRDATAD (MFA##p##SW0, mfa_line[p].residual, 16, "residual address") }, \
    { HRDATAD (MFA##p##SW1, mfa_line[p].error, 16, "status word 1") }, \
    { FLDATAD (MFA##p##SND, mfa_line[p].sending, 0, "transmit mode") }, \
    { HRDATAD (MFA##p##LEF, mfa_line[p].left, 16, "bytes left to receive") }, \
    { HRDATAD (MFA##p##ADR, mfa_line[p].addr, 16, "address for the next") }, \
    { HRDATAD (MFA##p##MOD, mfa_line[p].mode, 8, "set mode") }, \
    { HRDATAD (MFA##p##EXP, mfa_line[p].xmode, 8, "set expanded mode") }, \
    { HRDATAD (MFA##p##DLM, mfa_line[p].xdelim, 8, "delimiter") }, \
    { HRDATAD (MFA##p##RAT, mfa_line[p].rate, 8, "bit-rate constant") }, \
    { BRDATAD (MFA##p##COD, mfa_line[p].cod, 16, 8, 7, "change-of-direction characters") },

static REG mfa_reg[] = {
    { FLDATAD (MFARDY, mfa_ready, 0, "attachment initialized") },
    { BRDATAD (MFASTO, mfa_sto, 16, 8, STO_SIZE, "attachment storage from 4080") },
    PORT_REGS (0)
    PORT_REGS (1)
    PORT_REGS (2)
    PORT_REGS (3)
    { NULL }
    };

static MTAB mfa_mod[] = {
    { MTAB_XTD|MTAB_VDV|MTAB_NMO, 0, "PORTS", NULL,
      NULL, &mfa_show_ports, NULL, "Display what each port has on it" },
    ACCA_MODS (MTAB_VUN)
    { 0 }
    };

DEVICE mfa_dev = {
    "MFA", mfa_unit, mfa_reg, mfa_mod,
    U_COUNT, 16, 16, 1, 16, 8,
    NULL, NULL, &mfa_reset,
    NULL, &acca_attach, &acca_detach,
    &mfa_dib, DEV_DISABLE | DEV_DIS | DEV_DEBUG | DEV_MUX, 0,
    acca_debug, NULL, NULL, &mfa_help, NULL, NULL,
    &mfa_description
    };

/* --- Attachment storage --- */

static uint32 mfa_word(uint32 addr)
{
return (mfa_sto[addr - STO_BASE] << 8) | mfa_sto[addr - STO_BASE + 1];
}

/* IBM's checksum routine - [T] p.3-10: subtract each word plus one, and the borrow; at the
   end one more.  All loads on the EDX diskettes agree with it. */

static uint32 mfa_checksum(void)
{
uint32 a, w, sum = 0;

for (a = STO_BASE; a < STO_SUM; a += 2) {
    w = (mfa_word(a) + 1) & 0xFFFF;
    sum = (sum >= w) ? sum - w : ((sum - w) & 0xFFFF) - 1;
    sum &= 0xFFFF;
    }
return (sum - 1) & 0xFFFF;
}

static uint32 mfa_type(uint32 port)
{
return mfa_ready ? mfa_word(STO_TYPE(port)) : 0xFFFF;
}

static void mfa_set_ready(uint32 ready)
{
uint32 p;

mfa_ready = ready;
for (p = 0; p < MFA_PORTS; p++)
    mfa_line[p].off = (mfa_type(p) != TYPE_ASYNC);
}

/* Move words of a reply, or attachment storage, to or from the DCB's data area */

static uint32 mfa_move(uint8 *b, uint32 n, int write)
{
uint32 i, isb;

for (i = 0; i < n; i++)
    if ((isb = acca_steal((L->dcb[7] + i) & AMASK, W0_KEY (L->dcb[0]), write, b + i)))
        return isb;
return 0;
}

/* Start diagnostic.  The manuals only name it.  EDX's INITMFA and IBM's diagnostics ask for
   ten bytes and compare the first eight with the signatures of the engineering levels
   that they have a load for.  This is the last of the three levels that EDX 6.1 has.  They
   do not look at the last two bytes. */

static const uint8 mfa_level[10] = { 0x5D, 0xA2, 0xA7, 0x49, 0x51, 0x2F, 0x3F, 0xB5 };

/* Start Control for the attachment: the result is the interrupt status byte.  Every port
   takes it: IBM's exerciser E6E5 reads the level and loads the storage through the port of
   the terminal that it tests. */

static uint32 mfa_control(void)
{
uint32 op = L->dcb[0] & 0xFF, input = L->dcb[0] & W0_INPUT;
uint32 at = L->dcb[1], n = L->dcb[6], isb;
uint8 b[12];

if ((L->dcb[0] & A_ZERO) || ((L->dcb[0] & W0_CHAIN) && (L->dcb[5] & 1)))
    return ISB_SPEC;
switch (op) {

    case A_LOAD:                                        /* [U] pp.4-3, 4-4, 4-8 */
    case A_LOAD_INIT:
    case A_READ:
        if ((!input != (op != A_READ)) || (n > STO_SIZE) ||
            (at < STO_BASE) || (at + n > STO_BASE + STO_SIZE))
            return ISB_SPEC;
        if (op != A_READ)
            mfa_set_ready(0);
        if ((isb = mfa_move(&mfa_sto[at - STO_BASE], n, op == A_READ)) || (op != A_LOAD_INIT))
            return isb;
        break;

    case A_INIT:                                        /* [T] p.3-12 */
        if (input || n)
            return ISB_SPEC;
        break;

    case A_STATUS:                                      /* [R] p.3-27: the residual address.  IBM's
                                                           configuration program asks for six words */
        if (!input || (n > sizeof(b)) || (L->dcb[7] & 1))
            return ISB_SPEC;
        memset(b, 0, sizeof(b));
        b[0] = (uint8)(L->last >> 8);
        b[1] = (uint8)L->last;
        return mfa_move(b, n, 1);

    case A_DIAGNOSTIC:                                  /* cannot be chained - [R] p.3-27 */
        if (!input || (L->dcb[0] & W0_CHAIN) || (n > sizeof(mfa_level)) || (L->dcb[7] & 1))
            return ISB_SPEC;
        memcpy(b, mfa_level, sizeof(mfa_level));
        return mfa_move(b, n, 1);

    case A_READ_ID:                                     /* no program that we have uses it: the ID
                                                           that Read ID gives */
        if (!input || (n > 2) || (L->dcb[7] & 1))
            return ISB_SPEC;
        b[0] = MFA_DEVID >> 8;
        b[1] = MFA_DEVID & 0xFF;
        return mfa_move(b, n, 1);

    case A_EXECUTE:                                     /* runs code for the card's microprocessor,
                                                           which is not emulated */
        return ISB_STATUS;

    default:
        return ISB_SPEC;
    }

mfa_set_ready(mfa_checksum() == mfa_word(STO_SUM));     /* initialize */
return mfa_ready ? 0 : ISB_STATUS;
}

/* --- Commands --- */

uint32 mfa_io(uint32 dev, uint32 cmd, uint16 *data)
{
uint32 port = dev - MFA_BASE, p;

if (cmd == 0xF0) {                                      /* Halt I/O is for all */
    for (p = 0; p < MFA_PORTS; p++) {
        acca_select(&mfa_line[p]);
        acca_command(cmd, data);
        }
    return IOCC_SATISFACTORY;
    }
if (port && mfa_ready && mfa_line[port].off)
    return IOCC_NOT_ATTACHED;
acca_select(&mfa_line[port]);
return acca_command(cmd, data);
}

t_stat mfa_reset(DEVICE *dptr)
{
uint32 p, power = sim_switches & SWMASK ('P');

if (power)                                              /* a system reset keeps it initialized */
    memset(mfa_sto, 0, sizeof(mfa_sto));
mfa_set_ready(mfa_ready && !power);
for (p = 0; p < MFA_PORTS; p++) {
    acca_select(&mfa_line[p]);
    acca_line_reset(power);
    }
return SCPE_OK;
}

/* --- SIMH interface --- */

t_stat mfa_show_ports(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
uint32 p, t;

if (!mfa_ready) {
    fprintf(st, "not initialized\n");
    return SCPE_OK;
    }
for (p = 0; p < MFA_PORTS; p++) {
    t = mfa_type(p);
    fprintf(st, "%s%02X=%04X%s", p ? ", " : "", MFA_BASE + p, t,
            (t == TYPE_ASYNC) ? " terminal" : (t == 0xFFFF) ? "" : " (not emulated)");
    }
fprintf(st, "\n");
return SCPE_OK;
}

const char *mfa_description(DEVICE *dptr)
{
return "Multifunction Attachment (1310) with 3101 display terminals";
}

t_stat mfa_help(FILE *st, DEVICE *dptr, UNIT *uptr, int32 flag, const char *cptr)
{
fprintf(st, "Multifunction Attachment, feature 1310 (MFA), with up to four IBM 3101 display\n");
fprintf(st, "terminals.  Unit MFAn is port n, at device address 58 + n; 58 is also the\n");
fprintf(st, "attachment's own address.\n\n");
fprintf(st, "The program in the Series/1 has to load the attachment first, and its load says\n");
fprintf(st, "which ports have a terminal: SHOW MFA PORTS.  4975 printers and BSC lines are not\n");
fprintf(st, "emulated.  The EDX 6.1 starter system has its terminal on MFA1.\n\n");
fprintf(st, "ATTACH MFAn <port> shows the 3101's screen on a telnet session, which must be\n");
fprintf(st, "an ANSI terminal of at least 80 x 24.  Its keys in block mode:\n\n");
acca_key_help(st);
fprintf(st, "Without a session: SHOW MFAn SCREEN, SET MFAn TYPE=\"text\", SET MFAn KEY=SEND.\n");
fprintf(st, "SET MFAn TTY removes the 3101: characters go to the session unchanged.\n\n");
fprint_set_help(st, dptr);
fprint_show_help(st, dptr);
return SCPE_OK;
}
