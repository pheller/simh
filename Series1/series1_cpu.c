/* series1_cpu.c: IBM Series/1 CPU simulator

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

   IBM Series/1 Principles of Operation: GA34-0152-0
   IBM 4956 Model K00 Description: GA34-0851-0

   The IBM Series/1 is a 16-bit minicomputer with:
   - Byte-addressable memory (64KB direct, big-endian)
   - 4 priority interrupt levels, each with 8 GPRs, IAR, LSR, AKR
   - System registers: PSW, Mask, Clock, Comparator
   - ~100+ instructions with 4 addressing modes
   - Instructions must be on even-byte boundaries

   This module implements the CPU execution engine.
*/

#include "series1_defs.h"

extern CTAB series1_cmd[];

/* CPU state */

uint8   M[MAXMEMSIZE] = { 0 };                         /* main storage (bytes) */
uint8   MC[MAXMEMSIZE] = { 0 };                        /* storage error patterns, see series1_defs.h */
uint32  mc_errs = 0;                                    /* bytes with an error pattern */
uint16  R[NUM_LEVELS][8] = {{ 0 }};                     /* general registers R0-R7 per level */
uint16  IAR[NUM_LEVELS] = { 0 };                        /* instruction address register per level */
uint16  LSR[NUM_LEVELS] = { 0 };                        /* level status register per level */
uint16  AKR[NUM_LEVELS] = { 0 };                        /* address key register per level */
uint16  PSW = 0;                                        /* processor status word (system) */
uint8   mask_reg = 0;                                   /* interrupt mask register (4 bits) */
uint32  clk_reg = 0;                                    /* clock register (32-bit) */
uint32  cmp_reg = 0;                                    /* comparator register (32-bit) */
uint16  con_data = 0;                                   /* console data buffer (keys, CPCON) */
uint16  con_lights = 0;                                 /* data lights message (SECON) */
uint32  con_show_lights = 0;                            /* display shows con_lights, not con_data */
uint32  con_intr_req = 0;                               /* Console Interrupt key pressed */
uint32  trace_inhibit = 0;                              /* skip one trace interrupt - GA34-0152 p.3-16 */
uint32  fpr[NUM_LEVELS * 8] = { 0 };                      /* floating-point registers: level, register, half */
uint32  arib_mode = 0;                                  /* ARIB mode flag (K00) - GA34-0851 p.1-30 */
uint16  con_sar = 0;                                    /* console storage address register */
uint16  con_ciar = 0;                                   /* console IAR (last-executed addr) */
uint32  con_display_sel = CON_SEL_IAR;                  /* display source selector */
uint32  con_display_level = 0;                          /* display register level (0-3) */
uint16  con_hex_buf = 0;                                /* hex keypad accumulator */
uint32  con_ipl_source = 0;                             /* 0=primary, 1=alternate */
uint32  con_mode = CON_MODE_NORMAL;                     /* 0=auto, 1=normal, 2=diagnostic */
uint32  con_stop_on_addr = 0;                           /* stop-on-address enabled */
uint16  con_soa_addr = 0;                               /* stop-on-address target */
uint32  con_instruct_step = 0;                          /* single-step mode */
uint32  con_stop_on_error = 0;                          /* stop on error enabled */
uint32  con_stop_request = 0;                            /* panel Stop button pressed */
uint32  con_check = 0;                                  /* check indicator (machine/program check) */
uint32  con_check_restart = 0;                          /* check restart mode */
uint32  con_loading = 0;                                /* IPL in progress */
uint32  con_level_select = 0;                           /* level select mode (next hex 0-3 sets level) */
uint32  con_start_request = 0;                          /* panel Start button pressed */
uint32  con_ipl_pending = 0;                            /* deferred IPL request (1=primary, 2=alternate) */
uint32  current_level = 0;                              /* current interrupt level */
uint32  stop_opr = 1;                                   /* stop on unimplemented opcode */
uint32  io_trace = 0;                                   /* trace I/O instructions */
uint32  boot_trace = 0;                                 /* trace every instruction */
uint32  itrace = 0;                                     /* instruction trace enable */
uint32  itrace_lo = 0;                                  /* instruction trace IAR low bound (0=no filter) */
uint32  itrace_hi = 0;                                  /* instruction trace IAR high bound (0=no filter) */
uint32  int_req = 0;                                    /* pending interrupt bitmap (bit per level) */
uint32  wait_state = 0;                                 /* 1 = CPU in wait state (from LEX) */
uint32  xlat_fault = 0;                                 /* 0=no fault, PSW_INV_ADDR or PSW_PROT_CHK */
uint16  watchpoint_iar = 0;                             /* current IAR for watchpoint debug */
uint32  xlat_data_key = 0;                              /* current data translation key (OP2K) */
uint16  xlat_fault_addr = 0;                            /* logical address that caused last xlat_fault */
uint16  cpu_last_pc = 0;                                 /* last instruction PC for watchpoint context */
uint32  watch_addr = 0xFFFFFFFF;                         /* memory write watchpoint address (0xFFFFFFFF=disabled) */
uint32  xlat_op1_key = 0;                               /* operand 1 translation key (OP1K, or OP2K if EOS) */
uint32  clk_enabled = 0;                                /* clock interrupt enabled (by SECMP) */
uint32  clk_pending = 0;                                /* clock class interrupt pending */

/* Segmentation registers — 8 stacks × 32 segments = 256 entries
   See GA34-0152 page 8-150, GA34-0851 pages 1-19..1-20 */

uint16  seg_reg[NUM_SEG_REGS] = { 0 };                 /* segmentation register file */

/* IPL source configuration — primary and alternate
   Stores device name + unit number; resolved at IPL time */

static char ipl_devname[2][32] = { "", "" };            /* "DK0", "DK1", etc. */

/* I/O device dispatch table - indexed by device address (0x00-0xFF) */

uint32 (*dev_tab[DEVNO])(uint32 dev, uint32 cmd, uint16 *data) = { NULL };

/* Per-device interrupt tracking - parallel to dev_tab[]
   See GA34-0152 Chapter 3 (pages 44-67) for interrupt architecture */

S1_INT dev_int[DEVNO] = {{ 0 }};

/* Forward declarations */

t_stat cpu_ex(t_value *vptr, t_addr addr, UNIT *uptr, int32 sw);
t_stat cpu_dep(t_value val, t_addr addr, UNIT *uptr, int32 sw);
t_stat cpu_reset(DEVICE *dptr);
t_stat cpu_set_size(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat s1_ipl(uint32 source);
t_stat clk_svc(UNIT *uptr);
t_stat s1_set_mode(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat s1_show_mode(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
t_stat s1_set_iplsource(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat s1_show_iplsource(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
t_stat s1_set_ipl(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat s1_show_ipl(FILE *st, UNIT *uptr, int32 val, CONST void *desc);

/* CPU units: [0] = main CPU, [1] = clock tick timer
   The clock increments clk_reg at 1ms intervals — GA34-0152 Chapter 6 */

#define CLK_TICK_INTERVAL   1000                        /* instructions per 1ms tick */

#define UNIT_V_FPU      (UNIT_V_UF + 0)                 /* floating point installed */
#define UNIT_FPU        (1 << UNIT_V_FPU)

UNIT cpu_unit[] = {
    { UDATA(NULL, UNIT_FIX + UNIT_BINK + UNIT_FPU, MAXMEMSIZE) }, /* CPU */
    { UDATA(&clk_svc, UNIT_IDLE, 0), CLK_TICK_INTERVAL } /* clock */
    };

/* CPU registers - exposed to SIMH examine/deposit
   First entry must be the PC equivalent (sim_PC points here) */

REG cpu_reg[] = {
    { HRDATA (IAR,  IAR[0],  16) },                     /* instruction address register */
    { HRDATA (LSR,  LSR[0],  16) },                     /* level status register */
    { HRDATA (AKR,  AKR[0],  16) },                     /* address key register */
    { HRDATA (R0,   R[0][0], 16) },                     /* general registers (level 0) */
    { HRDATA (R1,   R[0][1], 16) },
    { HRDATA (R2,   R[0][2], 16) },
    { HRDATA (R3,   R[0][3], 16) },
    { HRDATA (R4,   R[0][4], 16) },
    { HRDATA (R5,   R[0][5], 16) },
    { HRDATA (R6,   R[0][6], 16) },
    { HRDATA (R7,   R[0][7], 16) },
    { HRDATA (FR0H, fpr[0], 32) },                    /* floating-point registers (level 0) */
    { HRDATA (FR0L, fpr[1], 32) },
    { HRDATA (FR1H, fpr[2], 32) },
    { HRDATA (FR1L, fpr[3], 32) },
    { HRDATA (FR2H, fpr[4], 32) },
    { HRDATA (FR2L, fpr[5], 32) },
    { HRDATA (FR3H, fpr[6], 32) },
    { HRDATA (FR3L, fpr[7], 32) },
    { HRDATA (PSW,  PSW,     16) },                     /* processor status word */
    { HRDATA (MASK, mask_reg, 4) },                     /* interrupt mask */
    { HRDATA (CLK,  clk_reg, 32) },                     /* clock register */
    { HRDATA (CMP,  cmp_reg, 32) },                     /* comparator register */
    { HRDATA (CONDATA, con_data, 16) },                 /* console data buffer */
    { HRDATA (LIGHTS,  con_lights, 16) },               /* data lights set by SECON */
    { HRDATA (SAR,     con_sar, 16) },                  /* console storage address reg */
    { HRDATA (CIAR,    con_ciar, 16) },                 /* console IAR */
    { HRDATA (HEXBUF,  con_hex_buf, 16) },              /* hex keypad buffer */
    { DRDATA (IPLSRC,  con_ipl_source, 1) },            /* IPL source */
    { DRDATA (CONMODE, con_mode, 2) },                  /* console mode */
    { DRDATA (CONSEL,  con_display_sel, 5) },           /* display selector */
    { DRDATA (CONLEV,  con_display_level, 2) },         /* display level */
    { FLDATA (SOADDR,  con_stop_on_addr, 0) },         /* stop-on-address enable */
    { HRDATA (SOAVAL,  con_soa_addr, 16) },             /* stop-on-address value */
    { FLDATA (ISTEP,   con_instruct_step, 0) },         /* instruction step */
    { FLDATA (SOERR,   con_stop_on_error, 0) },        /* stop on error */
    { DRDATA (LEVEL, current_level, 2) },                /* current interrupt level */
    { FLDATA (STOP_OPR, stop_opr, 0) },                /* stop on unimp opcode */
    { FLDATA (IOTRACE, io_trace, 0) },                 /* trace I/O instructions */
    { FLDATA (BOOTTRACE, boot_trace, 0) },             /* trace every instruction */
    { FLDATA (ITRACE, itrace, 0) },                    /* instruction trace to debug log */
    { HRDATA (ITRACE_LO, itrace_lo, 16) },             /* instruction trace IAR low bound */
    { HRDATA (ITRACE_HI, itrace_hi, 16) },             /* instruction trace IAR high bound */
    { HRDATA (INTREQ, int_req, 4) },                    /* interrupt request bitmap */
    { FLDATA (WAIT, wait_state, 0) },                   /* CPU wait state */
    { FLDATA (CLKEN, clk_enabled, 0) },                /* clock interrupt enabled */
    { FLDATA (CLKPEND, clk_pending, 0) },              /* clock interrupt pending */
    { BRDATA (SEGREG, seg_reg, 16, 16, NUM_SEG_REGS) }, /* segmentation registers */
    { HRDATA (WATCHADDR, watch_addr, 32) },            /* memory write watchpoint address */
    { HRDATA (IAR1, IAR[1], 16) },                     /* level 1 IAR */
    { HRDATA (IAR2, IAR[2], 16) },                     /* level 2 IAR */
    { HRDATA (IAR3, IAR[3], 16) },                     /* level 3 IAR */
    { HRDATA (LSR1, LSR[1], 16) },                     /* level 1 LSR */
    { HRDATA (LSR2, LSR[2], 16) },                     /* level 2 LSR */
    { HRDATA (LSR3, LSR[3], 16) },                     /* level 3 LSR */
    { HRDATA (AKR1, AKR[1], 16) },                     /* level 1 AKR */
    { HRDATA (AKR2, AKR[2], 16) },                     /* level 2 AKR */
    { HRDATA (AKR3, AKR[3], 16) },                     /* level 3 AKR */
    { BRDATA (FPR, fpr, 16, 32, NUM_LEVELS * 8) },     /* floating-point registers: 8 halves for each level */
    { NULL }
    };

/* CPU modifiers */

MTAB cpu_mod[] = {
    { MTAB_XTD|MTAB_VDV, 16384,   NULL, "16K",   &cpu_set_size },
    { MTAB_XTD|MTAB_VDV, 32768,   NULL, "32K",   &cpu_set_size },
    { MTAB_XTD|MTAB_VDV, 49152,   NULL, "48K",   &cpu_set_size },
    { MTAB_XTD|MTAB_VDV, 65536,   NULL, "64K",   &cpu_set_size },
    { MTAB_XTD|MTAB_VDV, 131072,  NULL, "128K",  &cpu_set_size },
    { MTAB_XTD|MTAB_VDV, 262144,  NULL, "256K",  &cpu_set_size },
    { MTAB_XTD|MTAB_VDV, 524288,  NULL, "512K",  &cpu_set_size },
    { MTAB_XTD|MTAB_VDV, 1048576, NULL, "1024K", &cpu_set_size },
    { MTAB_XTD|MTAB_VDV, 2097152, NULL, "2048K", &cpu_set_size },
    { UNIT_FPU, UNIT_FPU, "FPU", "FPU", NULL, NULL, NULL,
        "Floating point installed" },
    { UNIT_FPU, 0, "no FPU", "NOFPU", NULL, NULL, NULL,
        "Floating point not installed" },
    { MTAB_XTD|MTAB_VDV, 0, "MODE", "MODE",
        &s1_set_mode, &s1_show_mode, NULL,
        "Set console mode (DIAGNOSTIC, NORMAL, AUTO)" },
    { MTAB_XTD|MTAB_VDV, 0, "IPLSOURCE", "IPLSOURCE",
        &s1_set_iplsource, &s1_show_iplsource, NULL,
        "Set IPL source (PRIMARY, ALTERNATE)" },
    { MTAB_XTD|MTAB_VDV, 0, "IPLPRIMARY", "IPLPRIMARY",
        &s1_set_ipl, &s1_show_ipl, NULL,
        "Set primary IPL device (e.g. DK0)" },
    { MTAB_XTD|MTAB_VDV, 1, "IPLALTERNATE", "IPLALTERNATE",
        &s1_set_ipl, &s1_show_ipl, NULL,
        "Set alternate IPL device (e.g. DK1)" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALO, 0, "PANEL", "PANEL",
        &s1_panel_init, &s1_panel_show, NULL,
        "Enable graphical programmer console panel {height}" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "NOPANEL",
        &s1_panel_close, NULL, NULL,
        "Disable graphical programmer console panel" },
    { 0 }
    };

/* CPU device */

/* CPU debug flags — used with sim_debug() */
#define DBG_IO          0x01                             /* I/O instructions */
#define DBG_INT         0x02                             /* interrupt dispatch */
#define DBG_PCHK        0x04                             /* program check */
#define DBG_SELB        0x08                             /* SELB/CPLB level operations */
#define DBG_TRACE       0x10                             /* per-instruction trace */
#define DBG_WATCH       0x20                             /* memory write watchpoint */

DEBTAB cpu_debug[] = {
    { "IO",    DBG_IO },
    { "INT",   DBG_INT },
    { "PCHK",  DBG_PCHK },
    { "SELB",  DBG_SELB },
    { "TRACE", DBG_TRACE },
    { "WATCH", DBG_WATCH },
    { NULL, 0 }
    };

DEVICE cpu_dev = {
    "CPU",                                              /* name */
    cpu_unit,                                           /* units */
    cpu_reg,                                            /* registers */
    cpu_mod,                                            /* modifiers */
    2,                                                  /* numunits */
    16,                                                 /* aradix (hex) */
    21,                                                 /* awidth (21-bit phys addresses) */
    1,                                                  /* aincr (byte addressable) */
    16,                                                 /* dradix (hex) */
    8,                                                  /* dwidth (8-bit bytes) */
    &cpu_ex,                                            /* examine */
    &cpu_dep,                                           /* deposit */
    &cpu_reset,                                         /* reset */
    NULL,                                               /* boot */
    NULL,                                               /* attach */
    NULL,                                               /* detach */
    NULL,                                               /* ctxt */
    DEV_DEBUG,                                          /* flags */
    0,                                                  /* dctrl */
    cpu_debug                                           /* debflags */
    };

/* Set LSR indicators from a 16-bit result
   See GA34-0152 pages 2-5 to 2-8 */

static void set_indicators(uint16 result, int carry, int overflow)
{
uint16 old_lsr = ACTIVE_LSR;
uint16 lsr = old_lsr & ~LSR_INDICATORS;

if (result & SIGN16)    lsr |= LSR_N;                  /* bit 0: negative */
if (overflow)           lsr |= LSR_O;                  /* bit 1: overflow */
if (result == 0)        lsr |= LSR_Z;                  /* bit 2: zero */
if (carry)              lsr |= LSR_C;                  /* bit 3: carry */
if (!(result & 1))      lsr |= LSR_E;                  /* bit 4: even */
ACTIVE_LSR = lsr;
}

/* Set LSR indicators for logic operations (no carry/overflow change)
   Used by OW, XW, RBTW, VR, IR - see GA34-0152 various instruction pages */

static void set_indicators_logic(uint16 result)
{
uint16 old_lsr = ACTIVE_LSR;
uint16 lsr = old_lsr & ~(LSR_N | LSR_Z | LSR_E);   /* keep C, O */

if (result & SIGN16)    lsr |= LSR_N;
if (result == 0)        lsr |= LSR_Z;
if (!(result & 1))      lsr |= LSR_E;
ACTIVE_LSR = lsr;
}

/* Set LSR indicators for multi-precision operations (AWCY, SWCY, ACY, SCY)
   Even is NOT changed; Zero is "sticky" - only cleared, never set if off at entry.
   See GA34-0152 pages 8-5 (ACY), 8-11 (AWCY), 8-139 (SCY), 8-170 (SWCY) */

static void set_indicators_multiprecision(uint16 result, int carry, int overflow)
{
uint16 lsr = ACTIVE_LSR;

lsr &= ~(LSR_N | LSR_O | LSR_C);                      /* clear N, O, C */
if (result & SIGN16)    lsr |= LSR_N;                  /* N from result */
if (overflow)           lsr |= LSR_O;                  /* O as computed */
if (carry)              lsr |= LSR_C;                  /* C as computed */
/* E: not changed */
/* Z: if on at entry, cleared if result nonzero; if off, stays off */
if ((lsr & LSR_Z) && (result != 0))
    lsr &= ~LSR_Z;
ACTIVE_LSR = lsr;
}

/* Evaluate JC/JNC condition code against current indicators
   See GA34-0152 page 8-81 */

static int eval_condition(uint32 cc, uint16 lsr)
{
int n = (lsr & LSR_N) != 0;
int o = (lsr & LSR_O) != 0;
int z = (lsr & LSR_Z) != 0;
int c = (lsr & LSR_C) != 0;
int e = (lsr & LSR_E) != 0;

switch (cc) {
    case 0: return z;                                   /* Zero */
    case 1: return !n && !z;                            /* Positive */
    case 2: return n;                                   /* Negative */
    case 3: return e;                                   /* Even */
    case 4: return n ^ o;                               /* Arith LT: N xor O */
    case 5: return (n ^ o) | z;                         /* Arith LE: (N xor O) | Z */
    case 6: return c | z;                               /* Logical LE: C | Z */
    case 7: return c;                                   /* Carry */
    }
return 0;
}

/* Sign-extend 8-bit word displacement and convert to byte displacement
   See GA34-0152 page 8-80: bit 8 sign-extended, 0 appended at low-order */

static int32 calc_branch_disp(uint32 wd8)
{
int32 wd = wd8 & 0xFF;

if (wd & 0x80)
    wd -= 256;                                          /* sign extend to 32 bits */
return wd << 1;                                         /* word to byte displacement */
}

/* Set LSR indicators for 8-bit logic operations (no carry/overflow change)
   Used by OB, XB, RBTB - operates on low byte only
   See GA34-0152 pages 8-107 (OB), 8-131 (RBTB), 8-189 (XB) */

static void set_indicators_byte_logic(uint8 result)
{
uint16 lsr = ACTIVE_LSR & ~(LSR_N | LSR_Z | LSR_E);   /* keep C, O */

if (result & 0x80)          lsr |= LSR_N;              /* bit 0 of byte */
if (result == 0)            lsr |= LSR_Z;
if (!(result & 1))          lsr |= LSR_E;
ACTIVE_LSR = lsr;
}

/* Set LSR indicators for 8-bit arithmetic (all 5 from byte result)
   Used by AB, SB, CB - 8-bit carry/overflow
   See GA34-0152 pages 8-3 (AB), 8-29 (CB), 8-137 (SB) */

static void set_indicators_byte(uint8 result, int carry, int overflow)
{
uint16 lsr = ACTIVE_LSR & ~LSR_INDICATORS;

if (result & 0x80)          lsr |= LSR_N;
if (overflow)               lsr |= LSR_O;
if (result == 0)            lsr |= LSR_Z;
if (carry)                  lsr |= LSR_C;
if (!(result & 1))          lsr |= LSR_E;
ACTIVE_LSR = lsr;
}

/* Set LSR indicators for 32-bit doubleword logic operations (no carry/overflow change)
   Used by MVD, OD, RBTD, XD - see GA34-0152 various doubleword instruction pages */

static void set_indicators_dword_logic(uint32 result)
{
uint16 lsr = ACTIVE_LSR & ~(LSR_N | LSR_Z | LSR_E);   /* keep C, O */

if (result & 0x80000000)    lsr |= LSR_N;              /* bit 0 of high word */
if (result == 0)            lsr |= LSR_Z;
if (!(result & 1))          lsr |= LSR_E;              /* bit 31 (low bit of R+1) */
ACTIVE_LSR = lsr;
}

/* Set LSR indicators for 32-bit doubleword arithmetic (all 5 indicators)
   Used by AD, SD, CD - see GA34-0152 doubleword arithmetic pages */

static void set_indicators_dword(uint32 result, int carry, int overflow)
{
uint16 lsr = ACTIVE_LSR & ~LSR_INDICATORS;

if (result & 0x80000000)    lsr |= LSR_N;
if (overflow)               lsr |= LSR_O;
if (result == 0)            lsr |= LSR_Z;
if (carry)                  lsr |= LSR_C;
if (!(result & 1))          lsr |= LSR_E;
ACTIVE_LSR = lsr;
}

/* Is this instruction reserved for supervisor state?
   GA34-0152 pages 2-32 and 2-33; ARIBOFF is checked where its second word is read */

static int is_privileged(uint32 inst)
{
uint32 func;

switch (OPCODE(inst)) {

    case OP_SYSTEM:                                     /* all but the invalid functions */
        func = RS_FUNC(inst);
        return (func != 0x05) && (func != 0x07);

    case OP_PARAM:                                      /* all but SVC and STOP */
        func = INST_R1(inst);
        return (func == PF_LEX) || (func == PF_EN) || (func == PF_DIS) ||
            (func == PF_DIAG) || (func == PF_IOPK);

    case OP_RR_IMM:                                     /* CPCLK and CPCMP are allowed */
        func = RI_FUNC(inst);
        return (func == RI_CPCL) || (func == RI_SECLK) || (func == RI_SECMP) ||
            (func == RI_SECON) || (func == RI_CPCON) || (func == RI_SEAKR) ||
            (func == RI_CPAKR);

    case OP_BRANCH_LONG:
        return INST_FUNC(inst) == BL_IO;
        }
return 0;
}

/* Set an address key register field - GA34-0851 pages 1-12 to 1-15
   k: 0 = ISK, 1 = OP2K, 2 = OP1K, 3 = the whole register.
   In 3-bit mode the manual describes only operand bits 13-15; bit 12 lands in a
   reserved bit.  IBM's diagnostic 2605, in its path for processor ID 0306,
   expects bits 11 and 12 to be stored in either mode, with bit 11 going to
   AKR bit 3, 2 or 1.  Only the bits of the current mode are used as a key, see
   akr_key(). */

static void set_akr_field(uint32 k, uint16 val)
{
uint32 shift, ext;

k = k & 3;
if (k == 3) {
    ACTIVE_AKR = val;
    return;
    }
shift = k * 4;
ext = 0x1000 << k;
ACTIVE_AKR = (uint16)((ACTIVE_AKR & ~((0x000F << shift) | ext)) |
    ((val & 0x000F) << shift) | ((val & 0x0010) ? ext : 0));
}

/* Shift a register, or the pair r:r+1 for the double forms.
   Used by both the immediate and the register count formats.
   GA34-0152 pages 8-153 to 8-164: only SLL and SLLD change carry and overflow */

static void shift_reg(uint32 r, uint32 cnt, uint32 func)
{
int dbl = (func >= SF_SLCD);
uint32 bits = dbl ? 32 : 16;
uint32 rn = (r + 1) & 7;                                /* R7 pairs with R0 */
uint32 mask = dbl ? DMASK : WMASK;
uint32 sign = dbl ? SIGN32 : SIGN16;
uint32 val = dbl ? (((uint32)ACTIVE_R(r) << 16) | ACTIVE_R(rn)) : ACTIVE_R(r);
uint32 res = val, fill;
int carry = 0, ovf = 0;

switch (func) {

    case SF_SLC: case SF_SLCD:                          /* circular: count modulo width */
        cnt = cnt % bits;
        if (cnt != 0)
            res = ((val << cnt) | (val >> (bits - cnt))) & mask;
        break;

    case SF_SLL: case SF_SLLD:
        for (cnt = (cnt > bits + 1) ? bits + 1 : cnt; cnt > 0; cnt--) {
            carry = (res & sign) != 0;                  /* last bit shifted out */
            res = (res << 1) & mask;
            if (carry != ((res & sign) != 0))           /* sign changed at any step */
                ovf = 1;
            }
        break;

    case SF_SRL: case SF_SRLD:
        res = (cnt >= bits) ? 0 : (val >> cnt);
        break;

    case SF_SRA: case SF_SRAD:
        fill = (val & sign) ? mask : 0;
        if (cnt >= bits)
            res = fill;
        else if (cnt != 0)
            res = ((val >> cnt) | (fill << (bits - cnt))) & mask;
        break;
    }

if (dbl) {
    ACTIVE_R(r) = (uint16)(res >> 16);
    ACTIVE_R(rn) = (uint16)(res & WMASK);
    }
else
    ACTIVE_R(r) = (uint16)res;

if (func == SF_SLL)
    set_indicators((uint16)res, carry, ovf);
else if (func == SF_SLLD)
    set_indicators_dword(res, carry, ovf);
else if (dbl)
    set_indicators_dword_logic(res);
else
    set_indicators_logic((uint16)res);
}

/* Shift Left and Test (SLT, SLTD) - GA34-0152 pages 8-159, 8-160
   Shifts until a 1 enters carry or the count in bits 8-15 of rc runs out, then
   puts the remaining count back there.  E, N and Z describe that count byte. */

static void shift_test(uint32 r, uint32 rc, int dbl)
{
uint32 rn = (r + 1) & 7;
uint32 mask = dbl ? DMASK : WMASK;
uint32 sign = dbl ? SIGN32 : SIGN16;
uint32 val = dbl ? (((uint32)ACTIVE_R(r) << 16) | ACTIVE_R(rn)) : ACTIVE_R(r);
uint32 cnt = ACTIVE_R(rc) & BMASK;
uint16 high = ACTIVE_R(rc) & 0xFF00;                    /* bits 0-7 not changed */
int carry = 0, ovf = 0;

while (cnt > 0 && !carry) {
    carry = (val & sign) != 0;
    val = (val << 1) & mask;
    if (carry != ((val & sign) != 0))
        ovf = 1;
    cnt--;
    }
if (dbl) {
    ACTIVE_R(r) = (uint16)(val >> 16);
    ACTIVE_R(rn) = (uint16)(val & WMASK);
    }
else
    ACTIVE_R(r) = (uint16)val;
if (rc == r || (dbl && rc == rn))
    high = 0;                                           /* count replaces the result */
ACTIVE_R(rc) = high | (uint16)cnt;
set_indicators_byte((uint8)cnt, carry, ovf);
}

/* Save current level's hardware LSB to memory - GA34-0152 Chapter 3
   Layout: IAR(+0), AKR(+2), LSR(+4), R0(+6), R1(+8), ..., R7(+20)
   Uses key 0 through translator — GA34-0851 p.2-12.
   Used by SVC, class interrupts, SELB.
   Note: save_lsb/load_lsb are forward-declared to use WriteW_key0/ReadW_key0
   which are defined after xlat_addr.  The actual bodies are placed after
   xlat_addr so that the key-0 helpers are available. */

static void save_lsb(uint16 addr, uint16 iar_val);
static uint16 load_lsb(uint16 addr);

/* KEY_MASK: 0x0F in 4-bit key mode, 0x07 in 3-bit mode — GA34-0851 p.1-9 */
#define KEY_MASK  ((PSW & PSW_4BIT_KEY) ? 0x0F : 0x07)

/* Read one key from an AKR - GA34-0851 p.1-9
   In 4-bit mode the bit the manual calls reserved (AKR bit 3 for the ISK, 2 for
   OP2K, 1 for OP1K) is a fifth, high-order key bit.  IBM's diagnostic 2606 uses
   keys 16 to 23 when the processor ID is 0306: all 2 MB of the Model K00 needs
   32 address spaces, and the manual describes 16. */

static uint32 akr_key(uint16 akr, uint32 shift)
{
uint32 key = (akr >> shift) & KEY_MASK;

if ((PSW & PSW_4BIT_KEY) && (akr & (0x1000 << (shift / 4))))
    key |= 0x10;
return key;
}

/* The AKR a class interrupt loads: OP1K is the key given, the rest is 0 */

static uint16 akr_op1k(uint32 key)
{
return (uint16)(((key & 0x0F) << AKR_OP1K_SHIFT) | ((key & 0x10) ? 0x4000 : 0));
}

/* First segmentation register named by an SESR or CPSR selector -
   GA34-0851 pages 1-19 to 1-23.  Bits 0-4 are the segment and 5-7 the key.
   In 4-bit mode bit 8 is the high-order key bit and bit 15 selects the I/O
   translator.  Bit 9, which the manual calls reserved, is a fifth key bit, see
   akr_key(). */

static uint32 seg_index(uint16 sel)
{
uint32 idx = (((sel >> 8) & 0x07) << 5) | ((sel >> 11) & 0x1F);

if (PSW & PSW_4BIT_KEY) {
    if (sel & 0x0080) idx |= 256;
    if (sel & 0x0040) idx |= 512;
    if (sel & 0x0001) idx |= SEG_IO_BASE;
    }
return idx;
}

/* Address translation through segment registers - GA34-0152 Chapter 4
   Translates a 16-bit logical address to a physical address using the
   segment register file.  Sets xlat_fault on invalid/protected access.
   When translator is disabled, returns the logical address unchanged. */

uint32 xlat_addr(uint16 laddr, uint32 key, int is_write)
{
uint32 seg, off, idx;
uint16 sr;

if (!(PSW & PSW_TRANSLATOR)) {
    if (laddr >= MEMSIZE) {                             /* less than 64KB installed */
        xlat_fault = PSW_INV_ADDR;
        xlat_fault_addr = laddr;
        return 0;
        }
    return (uint32)laddr;
    }
seg = (laddr >> 11) & 0x1F;                            /* bits 0-4: segment */
off = laddr & 0x07FF;                                  /* bits 5-15: offset */
idx = key * 32 + seg;
if (idx >= NUM_SEG_REGS) {
    xlat_fault = PSW_INV_ADDR;
    xlat_fault_addr = laddr;
    return 0;
    }
sr = seg_reg[idx];
if (!(sr & SEG_VALID)) {
    xlat_fault = PSW_INV_ADDR;
    xlat_fault_addr = laddr;
    return 0;
    }
if (is_write && (sr & SEG_RDONLY) && !(ACTIVE_LSR & LSR_SUPERVISOR)) {
    xlat_fault = PSW_PROT_CHK;
    xlat_fault_addr = laddr;
    return 0;
    }
{
uint32 pa = ((uint32)(sr & SEG_PHYS_MASK) << 8) | off;
if (pa >= MEMSIZE) {
    xlat_fault = PSW_INV_ADDR;
    xlat_fault_addr = laddr;
    return 0;
    }
return pa;
}
}

/* Address translation for cycle steal - GA34-0851 pages 1-9 and 2-6
   In 4-bit mode devices use the I/O translator's own registers.  The
   read-only bit is ignored. */

uint32 xlat_io(uint16 laddr, uint32 key)
{
uint32 pa;
uint16 sr;

if (!(PSW & PSW_TRANSLATOR))
    return (uint32)laddr;
sr = seg_reg[((PSW & PSW_4BIT_KEY) ? SEG_IO_BASE : 0) +
    (key & 0x07) * 32 + ((laddr >> 11) & 0x1F)];
pa = ((uint32)(sr & SEG_PHYS_MASK) << 8) | (laddr & 0x07FF);
if (!(sr & SEG_VALID) || pa >= MEMSIZE) {
    xlat_fault = PSW_INV_ADDR;
    xlat_fault_addr = laddr;
    return 0;
    }
return pa;
}

/* Read/Write word through translator with key 0 — for interrupt processing.
   GA34-0851 p.2-12: "Class interrupts...uses address key 0"
   All reserved storage access during interrupt dispatch goes through the
   translator with key 0 when the translator is enabled.
   Falls back to raw physical access when translator is disabled.
   If translation faults (double-fault), clears xlat_fault and returns 0. */

static uint16 ReadW_key0(uint16 laddr)
{
if (PSW & PSW_TRANSLATOR) {
    uint32 pa = xlat_addr(laddr, 0, 0);
    if (xlat_fault) {
        xlat_fault = 0;                                 /* can't double-fault during interrupt */
        return 0;
        }
    return (uint16)((M[pa & PAMASK] << 8) | M[(pa + 1) & PAMASK]);
    }
return ReadW(laddr);                                    /* raw physical when translator off */
}

static void WriteW_key0(uint16 laddr, uint16 val)
{
if (PSW & PSW_TRANSLATOR) {
    uint32 pa = xlat_addr(laddr, 0, 1);
    if (xlat_fault) {
        xlat_fault = 0;                                 /* can't double-fault during interrupt */
        return;
        }
    {
    uint32 wpa = pa & PAMASK;
    if (watch_addr != 0xFFFFFFFF && (wpa == watch_addr || ((wpa + 1) & PAMASK) == watch_addr))
        sim_debug(DBG_WATCH, &cpu_dev, "WATCH-W(key0): pa=%06X val=%04X la=%04X pc=%04X\n",
                  wpa, (uint32)val, (uint32)laddr, (uint32)cpu_last_pc);
    M[wpa] = (uint8)((val >> 8) & BMASK);
    M[(wpa + 1) & PAMASK] = (uint8)(val & BMASK);
    MC_CLEAR(wpa);
    MC_CLEAR((wpa + 1) & PAMASK);
    return;
    }
    }
WriteW(laddr, val);                                     /* raw physical when translator off */
}

/* Save current level's hardware LSB to memory - GA34-0152 Chapter 3
   Layout: IAR(+0), AKR(+2), LSR(+4), R0(+6), R1(+8), ..., R7(+20)
   Uses key 0 through translator — GA34-0851 p.2-12.
   Used by SVC, class interrupts, SELB */

static void save_lsb(uint16 addr, uint16 iar_val)
{
uint32 i;

WriteW_key0(addr + LSB_IAR, iar_val);
WriteW_key0(addr + LSB_AKR, ACTIVE_AKR);
WriteW_key0(addr + LSB_LSR, ACTIVE_LSR);
for (i = 0; i < 8; i++)
    WriteW_key0(addr + LSB_R0 + i * 2, ACTIVE_R(i));
}

/* Load hardware LSB from memory into current level's registers
   Uses key 0 through translator — GA34-0851 p.2-12.
   Returns the IAR value (caller decides whether to use it) */

static uint16 load_lsb(uint16 addr)
{
uint32 i;
uint16 iar_val;

iar_val = ReadW_key0(addr + LSB_IAR);
ACTIVE_AKR = ReadW_key0(addr + LSB_AKR);
ACTIVE_LSR = ReadW_key0(addr + LSB_LSR);
for (i = 0; i < 8; i++)
    ACTIVE_R(i) = ReadW_key0(addr + LSB_R0 + i * 2);
return iar_val;
}

/* Program check class interrupt dispatch - GA34-0152 pages 82-83
   Sets PSW status bits, saves LSB, loads SIA from reserved storage.
   Reserved storage access uses key 0 through translator — GA34-0851 p.2-12.
   Returns new IAR value. */

#define ODDV_PCHK       1                               /* odd program or machine check SIA */
#define ODDV_SFTX       2                               /* odd soft exception SIA */
static uint32 odd_vector = 0;

static uint16 program_check_dispatch(uint16 iar_val, uint16 psw_bits, uint32 fault_key, uint16 sar_val)
{
uint16 lsb_ptr, sia;

xlat_fault = 0;                                         /* clear stale fault — type already in psw_bits */
PSW |= psw_bits;
/* Read reserved storage using key 0 through translator — GA34-0851 p.2-12 */
if (psw_bits == PSW_STG_PARITY) {                       /* machine check: same except the vector, p.3-12 */
    lsb_ptr = ReadW_key0(RSV_MCHK_LSB);
    sia = ReadW_key0(RSV_MCHK_SIA);
    }
else {
    lsb_ptr = ReadW_key0(RSV_PCHK_LSB);
    sia = ReadW_key0(RSV_PCHK_SIA);
    }
sim_debug(DBG_PCHK, &cpu_dev,
          "PCHK-DIAG: lsb_ptr=%04X sia=%04X phys_000E=%04X xlat_fault=%04X SEGREG0=%04X PSW=%04X SAR=%04X\n",
          lsb_ptr, sia,
          (uint16)((M[0x000E] << 8) | M[0x000F]),
          xlat_fault, seg_reg[0], PSW, sar_val);
/* Save current LSB BEFORE modifying AKR/LSR — GA34-0152 p.3-13 */
save_lsb(lsb_ptr, iar_val);
/* R7 = SAR (faulting address) — AFTER LSB save — GA34-0152 p.3-13 */
ACTIVE_R(7) = sar_val;
/* AKR: OP1K = fault key, OP2K=0, ISK=0, EOS=0 — GA34-0851 p.2-12 */
ACTIVE_AKR = akr_op1k(fault_key);
/* LSR: supervisor on, trace/summarymask off */
ACTIVE_LSR = (ACTIVE_LSR & ~(LSR_TRACE | LSR_SUMMARYMASK)) | LSR_SUPERVISOR;
if (cpu_dev.dctrl & DBG_PCHK) {
    /* Translate IAR to physical address for accurate instruction display.
       xlat_addr uses ISK from AKR, but we already zeroed ISK above,
       so we must do our own segment register lookup using fault_key. */
    uint32 pa_log;
    uint16 phys_inst;
    if (PSW & PSW_TRANSLATOR) {
        uint32 seg = (iar_val >> 11) & 0x1F;
        uint32 off = iar_val & 0x07FF;
        uint32 idx = fault_key * 32 + seg;
        uint16 sr = (idx < NUM_SEG_REGS) ? seg_reg[idx] : 0;
        pa_log = ((uint32)(sr & SEG_PHYS_MASK) << 8) | off;
        phys_inst = (pa_log < MEMSIZE) ?
            (uint16)((M[pa_log & PAMASK] << 8) | M[(pa_log + 1) & PAMASK]) : 0xDEAD;
    } else {
        pa_log = (uint32)iar_val;
        phys_inst = ReadW(iar_val);
    }
    sim_debug(DBG_PCHK, &cpu_dev,
              "PCHK: IAR=%04X fault=%04X PSW=%04X key=%d LSB=%04X SIA=%04X pa=%06X inst=%04X\n",
              iar_val, psw_bits, PSW, fault_key, lsb_ptr, sia, pa_log, phys_inst);
    }
if (sia & 1)
    odd_vector = ODDV_PCHK;
return sia;
}

/* Soft-exception trap dispatch — GA34-0152 page 74 (3-15)
   Used for: FP-not-installed (PSW bit 4), FP exception (PSW bit 5),
   stack exception (PSW bit 6).
   Same as program_check_dispatch EXCEPT:
   - Uses RSV_SFTX_LSB/SIA (0x0020/0x0022) instead of PCHK
   - OP1K = OP2K (not last active processor key) — GA34-0152 p.3-15
   Returns new IAR (the soft-exception trap SIA). */

static uint16 soft_exception_dispatch(uint16 iar_val, uint16 psw_bits, uint16 sar_val)
{
uint16 lsb_ptr, sia;
uint32 op2k;

xlat_fault = 0;
PSW |= psw_bits;
/* Read soft-exception trap pointers using key 0 — GA34-0851 p.2-12 */
lsb_ptr = ReadW_key0(RSV_SFTX_LSB);
sia = ReadW_key0(RSV_SFTX_SIA);
sim_debug(DBG_PCHK, &cpu_dev,
          "SFTX-DIAG: lsb_ptr=%04X sia=%04X phys_0022=%04X PSW=%04X SAR=%04X\n",
          lsb_ptr, sia,
          (uint16)((M[0x0022] << 8) | M[0x0023]),
          PSW, sar_val);
/* Save current LSB BEFORE modifying AKR/LSR — GA34-0152 p.3-15 */
save_lsb(lsb_ptr, iar_val);
/* R7 = SAR — AFTER LSB save */
ACTIVE_R(7) = sar_val;
/* AKR: OP1K = OP2K, then OP2K=0, ISK=0, EOS=0 — GA34-0152 p.3-15 */
op2k = akr_key(ACTIVE_AKR, AKR_OP2K_SHIFT);
ACTIVE_AKR = akr_op1k(op2k);
/* LSR: supervisor on, trace/summarymask off */
ACTIVE_LSR = (ACTIVE_LSR & ~(LSR_TRACE | LSR_SUMMARYMASK)) | LSR_SUPERVISOR;
sim_debug(DBG_PCHK, &cpu_dev,
          "SFTX: IAR=%04X fault=%04X PSW=%04X LSB=%04X SIA=%04X\n",
          iar_val, psw_bits, PSW, lsb_ptr, sia);
if (sia & 1)
    odd_vector = ODDV_SFTX;
return sia;
}

/* Clock class interrupt dispatch — GA34-0152 page 75 (3-16)
   Saves current level's LSB, enters supervisor state, jumps to Clock SIA.
   If in wait state, forces level 0 active.
   Returns new IAR value for the clock service routine. */

static uint16 dispatch_clk_int(uint16 iar_val)
{
uint16 lsb_ptr, sia;

/* If in wait state, force level 0 active (GA34-0152 p.75) */
if (wait_state) {
    current_level = 0;
    wait_state = 0;
    }

lsb_ptr = ReadW_key0(RSV_CLK_LSB);
sia = ReadW_key0(RSV_CLK_SIA);

/* Save current level's LSB.  In wait state the stored in-process bit
   must be 0 (GA34-0152 p.75).  Since wait_state means LEX already
   cleared in-process, the LSR should already have it clear. */
save_lsb(lsb_ptr, iar_val);

/* LSR: supervisor on, in-process on, trace off, summary mask off
   GA34-0152 p.75: same as other class interrupts */
ACTIVE_LSR = (ACTIVE_LSR & ~(LSR_TRACE | LSR_SUMMARYMASK | LSR_INDICATORS))
             | LSR_SUPERVISOR | LSR_INPROCESS;

/* AKR: set to 0 (GA34-0152 p.75) */
ACTIVE_AKR = 0;

/* PSW: unchanged (GA34-0152 p.75) */

/* Block further clock interrupts until next SECMP */
clk_enabled = 0;
clk_pending = 0;

sim_debug(DBG_INT, &cpu_dev,
          "CLK INT: IAR=%04X LSB=%04X SIA=%04X clk=%08X cmp=%08X lvl=%d\n",
          iar_val, lsb_ptr, sia, clk_reg, cmp_reg, current_level);

return sia;
}

/* Console class interrupt dispatch - GA34-0152 p.3-17
   Saves current level's LSB, enters supervisor state, jumps to Console SIA.
   If in wait state, the interrupt is serviced on level 0.
   Returns new IAR value for the console service routine. */

static uint16 dispatch_con_int(uint16 iar_val)
{
uint16 lsb_ptr, sia;

if (wait_state) {
    current_level = 0;
    wait_state = 0;
    }
lsb_ptr = ReadW_key0(RSV_CONS_LSB);
sia = ReadW_key0(RSV_CONS_SIA);
save_lsb(lsb_ptr, iar_val);
ACTIVE_LSR = (ACTIVE_LSR & ~(LSR_TRACE | LSR_SUMMARYMASK))
             | LSR_SUPERVISOR | LSR_INPROCESS;
ACTIVE_AKR = 0;                                         /* EOS and all keys = 0 */
sim_debug(DBG_INT, &cpu_dev, "CONSOLE INT: IAR=%04X LSB=%04X SIA=%04X lvl=%d\n",
          iar_val, lsb_ptr, sia, current_level);
return sia;
}

/* Trace class interrupt dispatch - GA34-0152 pages 3-15, 3-16
   Taken before each instruction while LSR bit 10 is on.
   Returns new IAR value for the trace routine. */

static uint16 dispatch_trace_int(uint16 iar_val)
{
uint16 lsb_ptr = ReadW_key0(RSV_TRACE_LSB);
uint16 sia = ReadW_key0(RSV_TRACE_SIA);

save_lsb(lsb_ptr, iar_val);
/* OP1K = ISK, then EOS, OP2K and ISK = 0 */
ACTIVE_AKR = akr_op1k(akr_key(ACTIVE_AKR, AKR_ISK_SHIFT));
ACTIVE_LSR = (ACTIVE_LSR & ~(LSR_TRACE | LSR_SUMMARYMASK)) | LSR_SUPERVISOR;
sim_debug(DBG_INT, &cpu_dev, "TRACE INT: IAR=%04X LSB=%04X SIA=%04X lvl=%d\n",
          iar_val, lsb_ptr, sia, current_level);
return sia;
}

/* Clock tick service — increments clk_reg and checks comparator.
   Scheduled at CLK_TICK_INTERVAL instruction intervals (~1ms simulated).
   GA34-0152 Chapter 6: clock increments at 1ms intervals, continuously. */

t_stat clk_svc(UNIT *uptr)
{
clk_reg++;                                              /* 1ms tick */
if (clk_enabled && clk_reg >= cmp_reg)
    clk_pending = 1;                                    /* latch condition */
sim_activate(uptr, CLK_TICK_INTERVAL);                  /* reschedule */
return SCPE_OK;
}

/* Initialize device dispatch table from sim_devices[] DIBs
   Called at the start of sim_instr() */

extern DEVICE *sim_devices[];

static void devtab_init(void)
{
uint32 i, j;
DEVICE *dptr;
S1_DIB *dibp;

for (i = 0; i < DEVNO; i++)                             /* clear table */
    dev_tab[i] = NULL;

for (i = 0; (dptr = sim_devices[i]) != NULL; i++) {
    if (dptr->flags & DEV_DIS)                           /* disabled? skip */
        continue;
    if ((dibp = (S1_DIB *)dptr->ctxt) == NULL)           /* no DIB? skip */
        continue;
    for (j = 0; j < dibp->ndev; j++) {                  /* populate all addresses */
        uint32 da = (dibp->dno + j) & DEV_MAX;
        dev_tab[da] = dibp->io;
        }
    }
}

/* Set E/C/O indicators from 3-bit I/O condition code
   See GA34-0152 page 8-65 */

static void set_io_cc(uint32 cc)
{
uint16 lsr = ACTIVE_LSR & ~(LSR_E | LSR_C | LSR_O);     /* clear E/C/O */

if (cc & 4) lsr |= LSR_E;
if (cc & 2) lsr |= LSR_C;
if (cc & 1) lsr |= LSR_O;
ACTIVE_LSR = lsr;
}

/* Set/clear interrupt request for a level
   Called by device service routines when interrupts are raised/cleared.
   See GA34-0152 page 83 (3-40) for interrupt request mechanism */

void io_set_int(uint32 level)
{
int_req |= (1u << level);
}

void io_clr_int(uint32 level)
{
int_req &= ~(1u << level);
}

/* Recompute int_req for a specific level by scanning dev_int[].
   Called after clearing a single device's pending flag to see if
   any other devices at the same level still have pending interrupts. */

void recompute_int_level(uint32 level)
{
uint32 i;

for (i = 0; i < DEVNO; i++) {
    if (dev_int[i].pending && dev_int[i].level == level)
        return;                                         /* still pending */
    }
int_req &= ~(1u << level);                             /* no more pending at this level */
}

/* Find highest-priority pending interrupt level that can be dispatched.
   Returns level (0-3) or -1 if none dispatchable.
   See GA34-0152 pages 60, 83-87 for three-tier masking:
     1. Summary mask (LSR bit 11) on current level must be enabled
     2. Level mask bit for target level must be enabled
     3. Target level's in-process bit must NOT be set
   Lower level number = higher priority.
   If lex_mode is set, skip the summary mask check (LEX always checks). */

static int find_pending_int(int lex_mode)
{
uint32 level;

/* Check summary mask on current level (unless LEX overrides) */
if (!lex_mode && !(ACTIVE_LSR & LSR_SUMMARYMASK))
    return -1;

for (level = 0; level < NUM_LEVELS; level++) {
    if (!(int_req & (1u << level)))                     /* no request at this level */
        continue;
    if (!(mask_reg & (0x08 >> level)))                  /* level mask disabled */
        continue;
    if (LSR[level] & LSR_INPROCESS)                     /* level already in process */
        continue;
    /* In normal (non-LEX) mode, only higher-priority levels can preempt.
       Lower number = higher priority, so target must be < current_level. */
    if (!lex_mode && level >= current_level)
        continue;
    return (int)level;
    }
return -1;
}

/* Find the first pending device at a given interrupt level.
   Returns device address (0-255) or -1 if none found.
   Assumption I6: scan from device address 0 upward for deterministic ordering. */

static int find_pending_device(uint32 level)
{
uint32 i;

for (i = 0; i < DEVNO; i++) {
    if (dev_int[i].pending && dev_int[i].level == level)
        return (int)i;
    }
return -1;
}

/* Dispatch I/O interrupt to a given level.
   Performs the GA34-0152 pages 65-67 (Figure 3-3) hardware sequence:
     A. Switch register set to target level (hardware switch, no LSB save — I1)
     B. R7 = (IIB << 8) | devaddr
     C/D. R1 = DDB pointer from reserved storage
     E/F. IAR = SIA (first word of DDB)
   Sets LSR: supervisor=1, in-process=1, summary mask=1 (ENABLED), trace=0.
   Sets E/C/O from device condition code.
   Returns new IAR value.

   Assumptions documented in IO_ASSUMPTIONS.md:
     I1: No LSB save for I/O interrupts (pure hardware register-set switch)
     I2: IIB = 0x00 for all MFA interrupts
     I3: DDB word 0 = SIA, DDB word 1 high byte = IIB */

static uint16 dispatch_io_int(int devaddr_idx)
{
uint32 target_level = dev_int[devaddr_idx].level;
uint32 cc = dev_int[devaddr_idx].cc;
uint32 devaddr = dev_int[devaddr_idx].devaddr;
uint16 ddb_ptr, sia;
uint32 iib = dev_int[devaddr_idx].iib;

/* Step A: switch register set (GA34-0152 p.66) */
current_level = target_level;

/* Set LSR on target level: supervisor, in-process, summary mask ENABLED, trace cleared
   GA34-0152 p.65: "The interrupted-to level is set to supervisor state"
   GA34-0152 p.83: I/O interrupts ENABLE summary mask (unlike class interrupts) */
ACTIVE_LSR = (ACTIVE_LSR & ~(LSR_TRACE | LSR_INDICATORS)) |
             LSR_SUPERVISOR | LSR_INPROCESS | LSR_SUMMARYMASK;

/* EOS and all keys = 0: interrupt routines run in address space 0 (GA34-0152 p.5-8) */
ACTIVE_AKR = 0;

/* The sequence indicator (PSW bit 12) is not set here.  It qualifies an I/O
   check (GA34-0152 p.3-22), which this simulator never raises.  IBM's processor
   diagnostic (2000, step 44) runs just after diskette interrupts and requires
   CPPSR to store zero, so it cannot stay on by itself. */

/* Set E/C/O from device condition code (GA34-0152 p.65) */
set_io_cc(cc);

/* Step C/D: get DDB pointer from reserved storage at 0x0030 + devaddr*2
   Uses key 0 through translator — GA34-0851 p.2-12 */
ddb_ptr = ReadW_key0((RSV_DDB_BASE + devaddr * 2) & AMASK);

/* Step B: R7 = interrupt ID word = (IIB << 8) | devaddr
   GA34-0152 p.3-6: IIB comes from the device, NOT from the DDB.
   CC0: IIB=0. CC1/CC5: IIB=DCB identifier. CC2/CC6: IIB=ISB.
   CC3/CC7: bit 0=suppress exception, other bits device-dependent. */
ACTIVE_R(7) = ((iib & 0xFF) << 8) | (devaddr & 0xFF);

/* Step C: R1 = DDB pointer */
ACTIVE_R(1) = ddb_ptr;

/* Step E/F: IAR = SIA (first word of DDB)
   DDB is in supervisor address space (key 0) — GA34-0152 p.5-4 */
sia = ReadW_key0(ddb_ptr);

/* Clear this device's pending flag and recompute level */
dev_int[devaddr_idx].pending = 0;
recompute_int_level(target_level);

sim_debug(DBG_INT, &cpu_dev,
          "INT: dev=%02X cc=%d iib=%02X lvl=%d DDB=%04X SIA=%04X "
          "R0=%04X R1=%04X R2=%04X R3=%04X R4=%04X R5=%04X R6=%04X R7=%04X "
          "LSR=%04X AKR=%04X\n",
          devaddr, cc, iib, target_level, ddb_ptr, sia,
          ACTIVE_R(0), ACTIVE_R(1), ACTIVE_R(2), ACTIVE_R(3),
          ACTIVE_R(4), ACTIVE_R(5), ACTIVE_R(6), ACTIVE_R(7),
          ACTIVE_LSR, ACTIVE_AKR);

return sia;
}

/* --- Translated memory access ---
   All code above this point (save_lsb, load_lsb, program_check_dispatch,
   dispatch_io_int) uses raw physical ReadB/ReadW/WriteB/WriteW from the
   header.  All code below (calc_ea_rs, calc_ea_bl, sim_instr and
   instruction handlers) uses translated versions.  When translator is
   disabled, xlat_addr returns the logical address unchanged (zero
   overhead). */

/* Physical access macros — explicit raw access (use PAMASK for >64KB physical memory) */
#define PhysReadB(a)    (M[(uint32)(a) & PAMASK])
#define PhysReadW(a)    ((uint16)((M[(uint32)(a) & PAMASK] << 8) | M[((uint32)(a) + 1) & PAMASK]))
#define PhysWriteB(a,v) do { \
    uint32 _pwba = (uint32)(a) & PAMASK; \
    uint8 _pwbv = (uint8)((v) & BMASK); \
    if (watch_addr != 0xFFFFFFFF && _pwba == watch_addr) \
        sim_debug(DBG_WATCH, &cpu_dev, "WATCH-B: pa=%06X val=%02X key=%d pc=%04X\n", \
                  _pwba, (uint32)_pwbv, xlat_data_key, (uint32)cpu_last_pc); \
    M[_pwba] = _pwbv; \
    MC_CLEAR(_pwba); } while (0)
#define PhysWriteW(a,v) do { \
    uint32 _pwwa = (uint32)(a) & PAMASK; \
    uint16 _pwwv = (uint16)(v); \
    if (watch_addr != 0xFFFFFFFF && (_pwwa == watch_addr || ((_pwwa + 1) & PAMASK) == watch_addr)) \
        sim_debug(DBG_WATCH, &cpu_dev, "WATCH-W: pa=%06X val=%04X key=%d pc=%04X\n", \
                  _pwwa, (uint32)_pwwv, xlat_data_key, (uint32)cpu_last_pc); \
    M[_pwwa] = (uint8)((_pwwv >> 8) & BMASK); \
    M[(_pwwa + 1) & PAMASK] = (uint8)(_pwwv & BMASK); \
    MC_CLEAR(_pwwa); \
    MC_CLEAR((_pwwa + 1) & PAMASK); } while (0)

/* Check bits for a byte - bits 0-4 of the result.
   GA34-0851 p.4-3 says there are five for each byte but not what they are.
   This is the code IBM's diagnostic 2600 expects from a 4956 K00: its tables
   of valid words, correctable words and words with two errors. */

static uint8 ecc_code(uint8 data)
{
static const uint8 col[8] = {                           /* for data bits 7 (low) to 0 */
    0x68, 0xB0, 0x98, 0x58, 0x38, 0xC8, 0xD0, 0xE0
    };
uint8 code = 0xF8;
int i;

for (i = 0; i < 8; i++) {
    if (data & (1 << i))
        code ^= col[i];
    }
return code;
}

/* Read a byte that has an error pattern: correct one wrong bit, or return the
   storage parity fault.  laddr is the address to report. */

static uint8 ecc_read(uint32 pa, uint16 laddr)
{
uint8 err = MC[pa];
int i;

if (err == 0)
    return M[pa];
for (i = 0; i < 8; i++) {                               /* one data bit */
    if ((ecc_code((uint8)(1 << i)) ^ 0xF8) == err)
        return (uint8)(M[pa] ^ (1 << i));
    }
if ((err & (err - 1)) == 0)                             /* one check bit */
    return M[pa];
xlat_fault = PSW_STG_PARITY;
xlat_fault_addr = laddr;
return 0;
}

static uint16 ecc_read_word(uint32 pa, uint16 laddr)
{
uint16 hi = ecc_read(pa & PAMASK, laddr);

return (uint16)((hi << 8) | ecc_read((pa + 1) & PAMASK, laddr));
}

#undef ReadB
#undef ReadW
#undef WriteB
#undef WriteW

/* Translate the address of a word.  An odd address is a specification check,
   reported together with an invalid storage address or protect check -
   GA34-0152 p.3-10 */

static uint32 xlat_word(uint16 a, uint32 key, int is_write)
{
uint32 pa = xlat_addr(a, key, is_write);

if (a & 1) {
    xlat_fault |= PSW_SPEC_CHK;
    xlat_fault_addr = a;
    }
return pa;
}

static inline uint8  _TReadB(uint16 a)  { uint32 pa = xlat_addr(a, xlat_data_key, 0); return xlat_fault ? 0 : mc_errs ? ecc_read(pa & PAMASK, a) : PhysReadB(pa); }
static inline uint16 _TReadW(uint16 a)  {
    uint32 pa = xlat_word(a, xlat_data_key, 0);
    return xlat_fault ? 0 : mc_errs ? ecc_read_word(pa, a) : PhysReadW(pa);
}
static inline void   _TWriteB(uint16 a, uint8 v)  {
    uint32 pa = xlat_addr(a, xlat_data_key, 1);
    if (!xlat_fault) PhysWriteB(pa, v);
}
static inline void   _TWriteW(uint16 a, uint16 v) {
    uint32 pa = xlat_word(a, xlat_data_key, 1);
    if (!xlat_fault) PhysWriteW(pa, v);
}

static inline uint16 FetchW(uint16 a) {
    uint32 pa = xlat_word(a, akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), 0);
    return xlat_fault ? 0 : mc_errs ? ecc_read_word(pa, a) : PhysReadW(pa);
}

#define ReadB(a)    _TReadB((uint16)(a))
#define ReadW(a)    _TReadW((uint16)(a))
#define WriteB(a,v) _TWriteB((uint16)(a), (uint8)(v))
#define WriteW(a,v) _TWriteW((uint16)(a), (uint16)(v))

/* Calculate effective address for RS-format instructions
   op_size: 1 for byte, 2 for word (used by AM=01 post-increment)
   See GA34-0152 Chapter 2 pages 2-21 to 2-29 (effective address generation)

   Appended words (AM=10, AM=11) are part of the instruction stream and
   are fetched with FetchW (ISK).  AM=11 indirect dereference and
   directorized lookup use ReadW (current xlat_data_key, set by caller).
   NOTE: For branch/jump instructions, use calc_ea_bl which reads through
   ISK per GA34-0152 p.5-7. */

static uint16 calc_ea_rs(uint16 *pc_ptr, uint32 rb, uint32 am, uint32 op_size, t_stat *reason)
{
uint16 appended, ea;

switch (am) {
    case AM_DIRECT:                                     /* AM=00: EA = R[RB] */
        return ACTIVE_R(rb);

    case AM_POSTINCR:                                   /* AM=01: EA = R[RB], then R[RB] += size */
        ea = ACTIVE_R(rb);
        ACTIVE_R(rb) = (ea + op_size) & AMASK;         /* post-increment by operand size */
        return ea;

    case AM_EXTENDED:                                   /* AM=10: appended word */
        appended = FetchW(*pc_ptr);                     /* instruction stream: use ISK */
        *pc_ptr = (*pc_ptr + 2) & AMASK;
        if (rb == 0)
            return appended;                            /* RB=0: EA = appended */
        return (ACTIVE_R(rb) + appended) & AMASK;       /* RB!=0: EA = R[RB] + appended */

    case AM_INDIRECT:                                   /* AM=11: indirect addressing */
        appended = FetchW(*pc_ptr);                     /* instruction stream: use ISK */
        *pc_ptr = (*pc_ptr + 2) & AMASK;
        if (rb == 0)
            return ReadW(appended);                     /* RB=0: EA = M[appended] (data: OP2K) */
        {                                               /* RB!=0: directorized data */
        uint32 disp1 = (appended >> 8) & 0xFF;         /* high byte: displacement 1 */
        uint32 disp2 = appended & 0xFF;                 /* low byte: displacement 2 */
        ea = ReadW((ACTIVE_R(rb) + disp2) & AMASK);    /* read directory entry (data: OP2K) */
        return (ea + disp1) & AMASK;                    /* add displacement 1 */
        }
    }
return 0;
}

/* Floating-point registers of the current level */

#define FP_REG(n)       (&fpr[(current_level * 8) + ((n) * 2)])

static t_uint64 fp_get(uint32 n)
{
return (((t_uint64)FP_REG(n)[0]) << 32) | FP_REG(n)[1];
}

static void fp_put(uint32 n, t_uint64 val)
{
FP_REG(n)[0] = (uint32)(val >> 32);
FP_REG(n)[1] = (uint32)val;
}

/* Execute a floating-point instruction, and return the next IAR.
   See GA34-0152 chapter 7, and pages 8-52 to 8-77.
   Storage format:   00100 0 R(2) RB(2) AM(2) func(3) P(1) [+ appended word]
   Register format:  00100 1 R1(2) R2(2) 00 func(3) P(1)
   P is 1 for double precision.  A function is numbered here with its P bit.

   Storage format              Register format
   0 FA    1 FAD               0 FA    1 FAD
   2 FS    3 FSD               2 FS    3 FSD
   4 FM    5 FMD               4 FM    5 FMD
   6 FD    7 FDD               6 FD    7 FDD
   8 FMVC  9 FMVCD  load       8 FMV   9 FMVD
   A FMV   B FMVD   load       A FC    B FCD
   C FMVC  D FMVCD  store      C, D act as FMV, FMVD
   E FMV   F FMVD   store      E, F only reset the indicators (p.A-4) */

static uint16 exec_fp(uint16 inst_pc, uint16 inst, uint16 pc)
{
const t_uint64 high = ((t_uint64)0xFFFFFFFF) << 32;
const t_uint64 sign = ((t_uint64)1) << 63;
int reg_form = (inst >> 10) & 1;
uint32 func = inst & 0x0F;
int dbl = inst & 1;
uint32 op = func >> 1;                                  /* without the P bit */
uint32 dst, words = 0, i, exc = 0, ival;
uint16 ea = inst_pc, lsr;
int store = 0, integer = 0;
t_uint64 a, src = 0, res = 0;

if (reg_form) {
    dst = (inst >> 6) & 3;                              /* R2 is changed by R1 */
    src = fp_get((inst >> 8) & 3);
    }
else {
    uint32 rb = RS_RB(inst), am = RS_AM(inst);
    uint16 base = ACTIVE_R(rb);

    dst = (inst >> 8) & 3;
    store = (op >= 6);
    integer = (op == 4) || (op == 6);                   /* FMVC, FMVCD */
    words = (integer ? 1 : 2) << dbl;
    ea = calc_ea_rs(&pc, rb, am, words * 2, NULL);
    if (!xlat_fault && (ea & 1))
        (void)ReadW(ea);                                /* odd: specification check, before
                                                           "not installed" - pp.7-3, 7-4 */
    if (!xlat_fault && !store && (cpu_unit[0].flags & UNIT_FPU))
        for (i = 0; i < words; i++)
            src = (src << 16) | ReadW((ea + 2 * i) & AMASK);
    if (xlat_fault) {
        if (am == AM_POSTINCR)
            ACTIVE_R(rb) = base + 1;                    /* p.7-8 */
        return pc;                                      /* caller takes the program check */
        }
    }
if (!(cpu_unit[0].flags & UNIT_FPU))
    return soft_exception_dispatch(inst_pc, PSW_INVALID_FUNC, ea);

lsr = ACTIVE_LSR & ~LSR_INDICATORS;                     /* all are reset or set */
if (reg_form && (op == 7)) {
    ACTIVE_LSR = lsr;
    return pc;
    }
if (!reg_form && !dbl && !integer)
    src = src << 32;                                    /* single: high-order half */
a = fp_get(dst);
if (!dbl && !integer)
    src = src & high;

if (store) {
    if (integer) {
        exc = fp_to_int(a, dbl, words * 16, &ival);
        res = ival;
        }
    else
        res = dbl ? a : a >> 32;
    for (i = 0; i < words; i++)
        WriteW((ea + 2 * i) & AMASK, (uint16)(res >> (16 * (words - 1 - i))));
    if (xlat_fault) {
        if (RS_AM(inst) == AM_POSTINCR)
            ACTIVE_R(RS_RB(inst)) -= (uint16)(words * 2 - 1);
        return pc;
        }
    if (exc)                                            /* indicator only: no exception */
        lsr |= LSR_O;
    exc = 0;
    if (integer) {
        if (res == 0)
            lsr |= LSR_Z;
        if ((res >> (words * 16 - 1)) & 1)
            lsr |= LSR_N;
        ACTIVE_LSR = lsr;
        return pc;
        }
    res = dbl ? a : a & high;                           /* for the indicators */
    }
else {
    switch (op) {

    case 1:                                             /* FS */
        src = src ^ sign;
        /* fall through */
    case 0:                                             /* FA */
        exc = fp_add(dbl ? a : a & high, src, dbl, &res);
        break;

    case 2:                                             /* FM: a single product fills the register */
        exc = fp_mul(dbl ? a : a & high, src, dbl, &res);
        break;

    case 3:                                             /* FD */
        exc = fp_div(dbl ? a : a & high, src, dbl, &res);
        break;

    case 4:                                             /* FMVC from storage, or FMV */
        if (integer)
            res = fp_from_int(dbl ? (int32)(uint32)src : (int32)(int16)src);
        else
            res = src;
        break;

    case 5:                                             /* FMV from storage, or FC */
        if (reg_form)
            exc = fp_add(dbl ? a : a & high, src ^ sign, dbl, &res);
        else
            res = src;
        break;

    default:                                            /* register format C and D: FMV */
        res = src;
        break;
        }
    if (!(reg_form && (op == 5))) {                     /* a compare changes no register */
        if (!dbl && ((op == 0) || (op == 1) || (op == 3)))
            fp_put(dst, (res & high) | (a & ~high));    /* low-order half is kept - p.7-1 */
        else
            fp_put(dst, res);
        }
    }

if (exc)
    lsr |= LSR_O;
if (exc & FPX_UNDERFLOW)
    lsr |= LSR_E;
if (exc & FPX_DIVIDE)
    lsr |= LSR_C;                                       /* N and Z stay 0 - p.8-57 */
else {
    if (res & sign)
        lsr |= LSR_N;
    if ((res & ((((t_uint64)1) << 56) - 1)) == 0)
        lsr |= LSR_Z;
    }
ACTIVE_LSR = lsr;
if (exc && !(reg_form && (op == 5)))                    /* no exception from a compare - p.7-4 */
    return soft_exception_dispatch(inst_pc, PSW_FP_EXCEPTION, ea);
return pc;
}

/* Calculate effective address for Branch Long instructions (opcode 0x0D)
   Format: R2(3) I(1) + addr(16)
   See GA34-0152 Chapter 2 pages 2-27 to 2-28

   The addr field is already fetched (part of the instruction stream via
   FetchW in the main loop).

   use_isk: controls which key indirect dereference uses.
     1 = ISK (for branch targets) — GA34-0152 p.5-7: "All indirect
         access for branching uses the ISK."
     0 = OP2K (for data operations like MVW, CW, OW, etc.) — GA34-0152
         p.8-100: indirect reads "the main storage location that contains
         the effective address" (data access, not instruction fetch). */

static uint16 calc_ea_bl(uint16 addr_field, uint32 r2, int indirect, int use_isk)
{
uint16 ea;

if (r2 == 0)
    ea = addr_field;                                    /* R2=0: absolute address */
else
    ea = (ACTIVE_R(r2) + addr_field) & AMASK;           /* R2!=0: base + displacement */
if (indirect) {
    if (use_isk)
        ea = FetchW(ea);                                /* branch: indirect via ISK */
    else
        ea = ReadW(ea);                                 /* data op: indirect via OP2K */
}
return ea;
}

/* Main instruction execution loop

   Called by the SIMH control program to execute instructions.
   Returns when a stop condition occurs (HALT, breakpoint, error).

   Instruction decode is based on the 5-bit opcode field (bits 0-4).
   See GA34-0152 Chapter 8 for instruction descriptions,
   Appendix A (pages A-1 to A-22) for the complete opcode map.
*/

t_stat sim_instr(void)
{
uint16 pc, inst_pc;
uint16 inst;
uint32 opcode, r1, r2, func;
uint16 val1, val2, ea;
uint32 result;
int32 disp;
t_stat reason;
int32 panel_countdown = PANEL_REFRESH_INTERVAL;


devtab_init();                                          /* build I/O dispatch table */
pc = ACTIVE_IAR;                                        /* load local PC */
reason = 0;

while (reason == 0) {                                   /* loop until stop */

    if (sim_interval <= 0) {                            /* check clock queue */
        if ((reason = sim_process_event()))
            break;
        }

    /* Panel refresh: pump SDL events and redraw periodically */
    if (sdl_initialized && (--panel_countdown <= 0)) {
        s1_panel_draw(0);
        panel_countdown = PANEL_REFRESH_INTERVAL;
        }

    /* Panel Stop button: halt after current instruction */
    if (con_stop_request) {
        con_stop_request = 0;
        reason = STOP_HALT;
        break;
        }

    /* Console Interrupt key - GA34-0152 p.3-17.  Not buffered: if the
       summary mask is off the request is dropped. */
    if (con_intr_req) {
        con_intr_req = 0;
        if (ACTIVE_LSR & LSR_SUMMARYMASK)
            pc = dispatch_con_int(pc);
        }

    /* Wait state: CPU idles until an interrupt can be dispatched.
       See GA34-0152 page 44: exits on I/O interrupt or class interrupt.
       Assumption I4: consume sim_interval ticks, keep event processing alive. */

    if (wait_state) {
        /* Check clock class interrupt — GA34-0152 p.75 */
        if (clk_pending && (ACTIVE_LSR & LSR_SUMMARYMASK)) { /* mask of the level that was exited */
            pc = dispatch_clk_int(pc);                  /* forces level 0, clears wait */
            }
        /* Check I/O interrupts */
        else if (int_req && (ACTIVE_LSR & LSR_SUMMARYMASK)) {
            int target = find_pending_int(1);           /* any level */
            if (target >= 0) {
                int dev_idx = find_pending_device((uint32)target);
                if (dev_idx >= 0) {
                    wait_state = 0;
                    pc = dispatch_io_int(dev_idx);
                    }
                }
            }
        if (wait_state) {                               /* still waiting */
            sim_interval = sim_interval - 1;
            continue;
            }
        }

    /* Check for clock class interrupt — GA34-0152 p.75
       Recognized in run state when summary mask is enabled. */

    if (clk_pending && (ACTIVE_LSR & LSR_SUMMARYMASK)) {
        ACTIVE_IAR = pc;
        pc = dispatch_clk_int(pc);
        }

    /* Check for pending I/O interrupts (preemption).
       See GA34-0152 pages 60, 83-87 for interrupt acceptance conditions. */

    if (int_req) {
        int target = find_pending_int(0);               /* normal mode */
        if (target >= 0) {
            int dev_idx = find_pending_device((uint32)target);
            if (dev_idx >= 0) {
                ACTIVE_IAR = pc;                        /* save current PC */
                pc = dispatch_io_int(dev_idx);
                }
            }
        else if (!(ACTIVE_LSR & LSR_SUMMARYMASK))
            sim_debug(DBG_SELB, &cpu_dev,
                      "PREEMPT-BLOCKED: int_req=%X level=%d LSR=%04X SM=OFF pc=%04X\n",
                      int_req, current_level, ACTIVE_LSR, pc);
        }

    /* An odd instruction address is a specification check, raised by the
       fetch below - GA34-0152 p.2-2.  If the program check SIA itself is odd
       that would never end, so stop. */
    if ((pc & 1) && odd_vector == ODDV_PCHK) {
        reason = STOP_ODDADDR;
        break;
        }
    odd_vector = 0;

    if (sim_brk_summ && sim_brk_test(pc, SWMASK('E'))) { /* breakpoint? */
        reason = STOP_IBKPT;
        break;
        }

    if (con_stop_on_addr && (pc == con_soa_addr)) {     /* stop-on-address? */
        reason = STOP_STOPONADDR;
        break;
        }

    con_ciar = pc;                                      /* track console IAR */

    /* Trace class interrupt.  An inhibit lasts for one instruction on any level. */
    if ((ACTIVE_LSR & LSR_TRACE) && !trace_inhibit)
        pc = dispatch_trace_int(pc);
    trace_inhibit = 0;

    inst_pc = pc;                                       /* after a trace interrupt: its routine */
    watchpoint_iar = pc;
    cpu_last_pc = pc;
    xlat_data_key = akr_key(ACTIVE_AKR, AKR_OP2K_SHIFT);
    if (ACTIVE_AKR & AKR_EQUATE)                        /* EOS=1: OP1K uses OP2K space */
        xlat_op1_key = xlat_data_key;
    else
        xlat_op1_key = akr_key(ACTIVE_AKR, AKR_OP1K_SHIFT);
    inst = FetchW(pc);                                  /* fetch instruction word */
    if (xlat_fault) {
        sim_debug(DBG_PCHK, &cpu_dev,
                  "XLAT_FAULT: pc=%04X fault=%04X ISK=%d\n",
                  inst_pc, xlat_fault, akr_key(ACTIVE_AKR, AKR_ISK_SHIFT));
        pc = program_check_dispatch(inst_pc, xlat_fault, akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), xlat_fault_addr);
        xlat_fault = 0;
        sim_interval = sim_interval - 1;                /* must decrement so sim_process_event fires */
        continue;
        }
    sim_interval = sim_interval - 1;
    pc = (pc + 2) & AMASK;                              /* advance PC past instruction */

    /* Instruction trace — see GA34-0152 for register/key semantics.
       Enable: dep ITRACE 1; filter: dep ITRACE_LO xxxx; dep ITRACE_HI xxxx
       Output: sim_debug DBG_TRACE → set debug <file>; set cpu debug=trace */
    if (itrace || boot_trace) {
        int in_range = (itrace_lo == 0 && itrace_hi == 0) ||
                       (inst_pc >= itrace_lo && inst_pc <= itrace_hi);
        if (in_range) {
            uint32 isk  = akr_key(ACTIVE_AKR, AKR_ISK_SHIFT);
            uint32 op1k = akr_key(ACTIVE_AKR, AKR_OP1K_SHIFT);
            uint32 op2k = akr_key(ACTIVE_AKR, AKR_OP2K_SHIFT);
            char disasm_buf[64];
            uint16 app1, app2;
            uint32 saved_xf = xlat_fault;
            app1 = FetchW(pc);
            if (xlat_fault) { xlat_fault = 0; app1 = 0; }
            app2 = FetchW((pc + 2) & AMASK);
            if (xlat_fault) xlat_fault = 0;
            xlat_fault = saved_xf;
            disasm_to_str(disasm_buf, sizeof(disasm_buf), inst_pc, inst, app1, app2);
            sim_debug(DBG_TRACE, &cpu_dev,
                      "IAR=%04X L%d %04X [%-24s] "
                      "R0=%04X R1=%04X R2=%04X R3=%04X R4=%04X R5=%04X R6=%04X R7=%04X "
                      "AKR=%04X[I%d O1:%d O2:%d] LSR=%04X PSW=%04X\n",
                      inst_pc, current_level, inst, disasm_buf,
                      ACTIVE_R(0), ACTIVE_R(1), ACTIVE_R(2), ACTIVE_R(3),
                      ACTIVE_R(4), ACTIVE_R(5), ACTIVE_R(6), ACTIVE_R(7),
                      ACTIVE_AKR, isk, op1k, op2k,
                      ACTIVE_LSR, PSW);
            }
        }

    opcode = OPCODE(inst);                              /* extract 5-bit opcode */

    /* Problem state: a privileged instruction is suppressed - GA34-0152 p.2-33 */
    if (!(ACTIVE_LSR & LSR_SUPERVISOR) && is_privileged(inst)) {
        pc = program_check_dispatch(inst_pc, PSW_PRIV_VIOL,
            akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
        continue;
        }

    switch (opcode) {

    /* ABI - Add Byte Immediate - GA34-0152 page 8-5
       Format: 00000 R(3) IMM(8)
       R = R + sign_ext(IMM), all 5 indicators set */

    case OP_ABI:
        r1 = INST_R1(inst);
        val1 = ACTIVE_R(r1);
        val2 = INST_WD(inst);                           /* 8-bit immediate */
        if (val2 & 0x80) val2 |= 0xFF00;               /* sign extend to 16 bits */
        result = (uint32)val1 + (uint32)val2;
        ACTIVE_R(r1) = result & WMASK;
        set_indicators(result & WMASK,
                      (result >> 16) & 1,
                      ((~(val1 ^ val2)) & (val1 ^ (result & WMASK)) & SIGN16) != 0);
        break;

    /* MVBI - Move Byte Immediate - GA34-0152 page 8-94
       Format: 00001 R(3) IMM(8)
       R = sign_ext(IMM), N/Z/E set, C/O unchanged */

    case OP_MVBI:
        r1 = INST_R1(inst);
        val1 = INST_WD(inst);                           /* 8-bit immediate */
        if (val1 & 0x80) val1 |= 0xFF00;               /* sign extend to 16 bits */
        ACTIVE_R(r1) = val1;
        set_indicators_logic(val1);
        break;

    /* JC - Jump on Condition - GA34-0152 page 8-81
       Format: 00010 CC(3) WD(8)
       Branch if condition CC is true */

    case OP_JC:
        if (eval_condition(INST_R1(inst), ACTIVE_LSR)) {
            disp = calc_branch_disp(INST_WD(inst));
            pc = (pc + disp) & AMASK;
            }
        break;

    /* JNC - Jump on NOT Condition - GA34-0152 page 8-81
       Format: 00011 CC(3) WD(8)
       Branch if condition CC is false */

    case OP_JNC:
        if (!eval_condition(INST_R1(inst), ACTIVE_LSR)) {
            disp = calc_branch_disp(INST_WD(inst));
            pc = (pc + disp) & AMASK;
            }
        break;

    /* J/NOP/BXS - GA34-0152 page 8-80
       Format: 01010 R1(3) WD(8)
       R1=0: J (unconditional jump) or NOP (WD=0)
       R1=1: BXS (branch and index short) */

    case OP_J:
        r1 = INST_R1(inst);
        if (r1 == 0) {                                  /* J or NOP */
            disp = calc_branch_disp(INST_WD(inst));
            if (disp != 0)                              /* WD=0 is NOP */
                pc = (pc + disp) & AMASK;
            }
        else {                                          /* BXS - page 8-24 */
            disp = calc_branch_disp(INST_WD(inst));
            pc = (ACTIVE_R(r1) + disp) & AMASK;        /* IAR = R + disp */
            }
        break;

    /* TBT - Test Bit - GA34-0152 pages 8-173 to 8-176
       Format: 01001 R(3) func(2) bitdisp(6)
       Effective bit address = R[R] + bitdisp
       Byte = M[R[R] + bitdisp/8], bit = bitdisp % 8 (IBM: 0=MSB)
       N=1 if bit is 1, Z=1 if bit is 0; E,C,O unchanged
       func: 0=test, 1=test+set, 2=test+reset, 3=test+invert */

    case OP_TBT: {
        uint32 tbt_func, bitdisp, byte_addr, bit_num;
        uint8 byte_val, bit_mask;

        r1 = INST_R1(inst);
        tbt_func = TBT_FUNC(inst);
        bitdisp = TBT_DISP(inst);

        byte_addr = (ACTIVE_R(r1) + (bitdisp >> 3)) & AMASK;
        bit_num = bitdisp & 0x07;                       /* 0=MSB per IBM convention */
        bit_mask = 0x80 >> bit_num;

        byte_val = ReadB(byte_addr);

        /* Test the bit and set N/Z indicators */
        {
        uint16 lsr = ACTIVE_LSR & ~(LSR_N | LSR_Z);    /* keep E, C, O */
        if (byte_val & bit_mask)
            lsr |= LSR_N;                              /* bit is 1 => Negative */
        else
            lsr |= LSR_Z;                              /* bit is 0 => Zero */
        ACTIVE_LSR = lsr;
        }

        /* Modify the bit based on function */
        switch (tbt_func) {
        case TBT_TEST:                                  /* no modification */
            break;
        case TBT_SET:                                   /* set bit to 1 */
            WriteB(byte_addr, byte_val | bit_mask);
            break;
        case TBT_RESET:                                 /* reset bit to 0 */
            WriteB(byte_addr, byte_val & ~bit_mask);
            break;
        case TBT_INVERT:                                /* invert bit */
            WriteB(byte_addr, byte_val ^ bit_mask);
            break;
            }
        break;
        }

    /* System instructions - GA34-0152 Appendix A page A-8
       Format: 01011 R(3) RB(2) AM(2) func(4) [+ appended word]
       Same field layout as RS format. All are privileged.
       Implements: SEIMR, CPIMR, SELB, CPLB, CPIPF, CPPSR */

    case OP_SYSTEM: {
        uint32 sys_func, sys_rb, sys_am, sys_r;
        uint16 sys_ea, inst_pc;

        inst_pc = (pc - 2) & AMASK;                     /* save start of instruction */
        sys_r = INST_R1(inst);                          /* bits 5-7: R/K field */
        sys_rb = RS_RB(inst);                           /* bits 8-9: base register */
        sys_am = RS_AM(inst);                           /* bits 10-11: addressing mode */
        sys_func = RS_FUNC(inst);                       /* bits 12-15: function code */

        /* EA calculation - same as RS format */
        sys_ea = calc_ea_rs(&pc, sys_rb, sys_am, 2, &reason);
        if (reason != 0)
            break;

        switch (sys_func) {

        case SYS_SEIMR:                                 /* Set Interrupt Mask Register - page 8-146 */
            mask_reg = (ReadW(sys_ea) >> 12) & 0x0F;   /* bits 0-3 of memory word */
            break;

        case SYS_CPIMR:                                 /* Copy Interrupt Mask Register - page 8-38 */
            WriteW(sys_ea, ((uint16)mask_reg) << 12);   /* bits 0-3, rest zeroed */
            break;

        case SYS_SELB: {                                /* Set (Load) Level Block - page 8-147 */
            /* Bits 14-15 of register specified by R field = level */
            uint32 level = ACTIVE_R(sys_r) & 0x03;     /* register contents bits 14-15 */
            uint32 i;
            int selb_inprocess;
            int selb_it = (ACTIVE_R(sys_r) & 0x8000) != 0;  /* inhibit trace, p.8-152 */
            if (cpu_dev.dctrl & DBG_SELB) {
                uint32 saved_xf = xlat_fault;
                uint32 pa_iar = xlat_addr(sys_ea + LSB_IAR, xlat_data_key, 0);
                sim_debug(DBG_SELB, &cpu_dev,
                          "SELB: EA=%04X key=%d level=%d pa_IAR=%05X raw=%04X\n",
                          sys_ea, xlat_data_key, level,
                          pa_iar, PhysReadW(pa_iar));
                xlat_fault = saved_xf;
                }
            /* Load main storage LSB into hardware LSB for selected level */
            IAR[level] = ReadW(sys_ea + LSB_IAR);
            AKR[level] = ReadW(sys_ea + LSB_AKR);
            LSR[level] = ReadW(sys_ea + LSB_LSR);
            for (i = 0; i < 8; i++)
                R[level][i] = ReadW(sys_ea + LSB_R0 + i * 2);
            selb_inprocess = (LSR[level] & LSR_INPROCESS) != 0;
            sim_debug(DBG_SELB, &cpu_dev,
                      "SELB: IAR=%04X EA=%04X lvl=%d load_IAR=%04X AKR=%04X LSR=%04X R0=%04X\n",
                      pc, sys_ea, level, IAR[level], AKR[level], LSR[level], R[level][0]);
            /* Program-controlled level switching — GA34-0152 pages 3-26..3-28
               Six cases based on selected vs current level and in-process bit:
               "Higher"/"Lower" refer to priority (level 0 = highest priority) */
            if (level == current_level) {
                if (selb_inprocess) {
                    /* Case 2: same level, in-process ON — task switch, no level change */
                    pc = IAR[level];
                    trace_inhibit = selb_it;
                    }
                else {
                    /* Case 5: same level, in-process OFF — like LEX (exit current level)
                       "This exit is identical to executing a LEX instruction except that
                       the main storage LSB is loaded" — GA34-0152 p.3-28 */
                    int pending_level = -1;
                    int s_io_level = -1;
                    int s_dev_idx = -1;
                    int s_summary_on = (LSR[level] & LSR_SUMMARYMASK) != 0;
                    uint32 lev;
                    /* In-process already OFF from loaded LSR; IAR already loaded from LSB.
                       Find highest-priority in-process level */
                    for (lev = 0; lev < NUM_LEVELS; lev++) {
                        if (LSR[lev] & LSR_INPROCESS) {
                            pending_level = (int)lev;
                            break;
                            }
                        }
                    if (s_summary_on) {
                        int target = find_pending_int(1);
                        if (target >= 0) {
                            int didx = find_pending_device((uint32)target);
                            if (didx >= 0) {
                                s_io_level = target;
                                s_dev_idx = didx;
                                }
                            }
                        }
                    if (s_io_level >= 0 && (pending_level < 0 || s_io_level <= pending_level)) {
                        pc = dispatch_io_int(s_dev_idx);
                        }
                    else if (pending_level >= 0) {
                        current_level = pending_level;
                        trace_inhibit = 1;              /* its next instruction is not traced */
                        pc = ACTIVE_IAR;
                        sim_debug(DBG_SELB, &cpu_dev,
                                  "SELB Case5: exit level %d -> pending level %d IAR=%04X\n",
                                  level, pending_level, pc);
                        }
                    else {
                        wait_state = 1;
                        sim_debug(DBG_SELB, &cpu_dev,
                                  "SELB Case5: exit level %d -> WAIT\n", level);
                        }
                    }
                }
            else if (level < current_level) {
                /* Selected level has higher priority (lower number) than current */
                if (selb_inprocess) {
                    /* Case 3: level switch to higher-priority level
                       "causes the selected level to become the current level ...
                       causes the lower level to be pending" — GA34-0152 p.3-27 */
                    IAR[current_level] = pc;            /* save return address for old level */
                    sim_debug(DBG_SELB, &cpu_dev,
                              "SELB Case3: switch level %d->%d saved_IAR=%04X new_IAR=%04X\n",
                              current_level, level, pc, IAR[level]);
                    current_level = level;
                    pc = IAR[level];
                    trace_inhibit = selb_it;
                    }
                /* Case 4 (in-process OFF): just loads LSB, resets pending — already done */
                }
            else {
                /* level > current_level: selected has lower priority (higher number) */
                /* Case 1 (in-process ON): selected becomes pending — already loaded */
                /* Case 6 (in-process OFF): just loads LSB — already done */
                }
            break;
            }

        case SYS_CPLB: {                               /* Copy Level Block - page 8-39 */
            /* Bits 14-15 of register specified by R field = level */
            uint32 level = ACTIVE_R(sys_r) & 0x03;
            uint32 i;
            /* If copying current level, save current pc as IAR */
            if (level == current_level)
                IAR[level] = pc;
            sim_debug(DBG_SELB, &cpu_dev,
                      "CPLB: IAR=%04X EA=%04X lvl=%d save_IAR=%04X AKR=%04X LSR=%04X R0=%04X\n",
                      pc, sys_ea, level, IAR[level], AKR[level], LSR[level], R[level][0]);
            WriteW(sys_ea + LSB_IAR, IAR[level]);
            WriteW(sys_ea + LSB_AKR, AKR[level]);
            WriteW(sys_ea + LSB_LSR, LSR[level]);
            for (i = 0; i < 8; i++)
                WriteW(sys_ea + LSB_R0 + i * 2, R[level][i]);
            break;
            }

        case SYS_CPIPF: {                              /* Copy In-Process Flags - page 8-38 */
            /* Store in-process flags for all levels: bit 0=L0, bit 1=L1, etc. */
            uint16 ipf = 0;
            uint32 lv;
            for (lv = 0; lv < NUM_LEVELS; lv++) {
                if (LSR[lv] & LSR_INPROCESS)
                    ipf |= (0x8000 >> lv);              /* bit 0=L0, bit 1=L1, etc. */
            }
            WriteW(sys_ea, ipf);
            break;
            }

        case SYS_CPPSR:                                /* Copy PSR and Reset - GA34-0851 p.1-25 */
            WriteW(sys_ea, PSW);                        /* store PSW */
            PSW &= 0x0107;                              /* K00: reset bits 0-6,8-12; keep bit 7 (4-bit key) and bits 13-15 */
            break;

        case SYS_SESR: {                               /* Set Segmentation Register - GA34-0851 p.1-19 */
            uint16 rval = ACTIVE_R(sys_r);
            uint32 idx = seg_index(rval);
            uint32 step = 0;
            uint32 count = ((rval >> 1) & 0x1F) + 1;    /* bits 10-14: count + 1 */
            for (; count > 0; count--) {
                step += 4;
                seg_reg[idx] = ReadW(sys_ea);           /* second word is not used */
                sim_debug(DBG_SELB, &cpu_dev, "SESR: sel=%04X ea=%04X -> seg_reg[%d]=%04X (pa=%05X)\n",
                    rval, sys_ea, idx, seg_reg[idx],
                    (uint32)(seg_reg[idx] & SEG_PHYS_MASK) << 8);
                if ((idx & 0x1F) == 0x1F)               /* stop after segment 31 */
                    break;
                idx++;
                sys_ea = (sys_ea + 4) & AMASK;
                }
            if (sys_am == 1)                            /* +4 for each register, not +2 */
                ACTIVE_R(sys_rb) += (uint16)(step - 2);
            break;
            }
        case SYS_CPSR: {                               /* Copy Segmentation Register - GA34-0851 p.1-22 */
            uint16 rval = ACTIVE_R(sys_r);
            uint32 idx = seg_index(rval);
            uint32 step = 0;
            uint32 count = ((rval >> 1) & 0x1F) + 1;    /* bits 10-14: count + 1 */
            for (; count > 0; count--) {
                step += 4;
                /* The second word is left alone: diagnostic 2605 keeps data there */
                WriteW(sys_ea, seg_reg[idx]);
                if ((idx & 0x1F) == 0x1F)               /* stop after segment 31 */
                    break;
                idx++;
                sys_ea = (sys_ea + 4) & AMASK;
                }
            if (sys_am == 1)                            /* +4 for each register, not +2 */
                ACTIVE_R(sys_rb) += (uint16)(step - 2);
            break;
            }

        case SYS_SEAKR: {                             /* Set Address Key Register - GA34-0851 p.1-14 */
            /* K-field (bits 5-7 = sys_r) selects AKR field:
               0=ISK, 1=OP2K, 2=OP1K, 3=entire */
            uint16 mval = ReadW(sys_ea);
            uint16 old_akr = ACTIVE_AKR;
            set_akr_field(sys_r, mval);
            sim_debug(DBG_SELB, &cpu_dev,
                "SEAKR(mem): k=%d level=%d mval=%04X AKR=%04X->%04X\n",
                sys_r & 0x03, current_level, mval, old_akr, AKR[current_level]);
            break;
            }

        case SYS_CPAKR: {                             /* Copy Address Key Register - page 8-33 */
            /* K-field (sys_r) selects AKR field, store to memory */
            switch (sys_r & 0x03) {
            case 0:                                     /* CPISK */
                WriteW(sys_ea, (uint16)akr_key(ACTIVE_AKR, AKR_ISK_SHIFT));
                break;
            case 1:                                     /* CPOTK */
                WriteW(sys_ea, (uint16)akr_key(ACTIVE_AKR, AKR_OP2K_SHIFT));
                break;
            case 2:                                     /* CPOOK */
                WriteW(sys_ea, (uint16)akr_key(ACTIVE_AKR, AKR_OP1K_SHIFT));
                break;
            case 3:                                     /* CPAKR: entire AKR */
                WriteW(sys_ea, AKR[current_level]);
                break;
                }
            break;
            }

        case SYS_SESK:                                /* Set Storage Key, Copy Storage Key */
        case SYS_CPSK:
            /* The 4956 has no storage keys; both are a program check -
               GA34-0851 pp.1-7, B-1.  Its only protection is the read-only bit
               of the segmentation registers. */
            pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
            break;

        case SYS_SEFLB:                                /* Set Floating Level Block - page 8-145 */
        case SYS_CPFLB:                                /* Copy Floating Level Block - page 8-37 */
            /* An odd address is reported first, as a program check -
               GA34-0152 pp.7-3, 7-4.  Bits 8-11 of the register must be 0 to
               select floating point; bits 14-15 are the level. */
            if (sys_ea & 1)
                pc = program_check_dispatch(inst_pc, PSW_SPEC_CHK,
                    akr_key(ACTIVE_AKR, AKR_OP2K_SHIFT), sys_ea);
            else if (!(cpu_unit[0].flags & UNIT_FPU) || (ACTIVE_R(sys_r) & 0x00F0))
                pc = soft_exception_dispatch(inst_pc, PSW_INVALID_FUNC, sys_ea);
            else {
                uint32 *fp = &fpr[(ACTIVE_R(sys_r) & 3) * 8];
                uint32 i;

                for (i = 0; (i < 8) && !xlat_fault; i++) {
                    uint16 a = (sys_ea + 4 * i) & AMASK;

                    if (sys_func == SYS_CPFLB) {
                        WriteW(a, (uint16)(fp[i] >> 16));
                        WriteW((a + 2) & AMASK, (uint16)fp[i]);
                        }
                    else {
                        uint32 hi = ReadW(a), lo = ReadW((a + 2) & AMASK);
                        if (!xlat_fault)
                            fp[i] = (hi << 16) | lo;
                        }
                    }
                }
            break;

        default:                                    /* invalid system func - program check */
            pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
            break;
            }
        break;
        }

    /* Parametric instructions - GA34-0152 Appendix A page A-11
       Format: 01100 func(3) param(8)
       func: 0=SVC, 1=LEX, 2=EN, 3=DIS, 4=STOP, 5=DIAG, 6=IOPK */

    case OP_PARAM: {
        uint32 param;

        func = INST_R1(inst);                           /* bits 5-7: function */
        param = inst & 0xFF;                            /* bits 8-15: parameter byte */

        switch (func) {

        case PF_STOP:                                   /* STOP - page 8-160 */
            if (con_mode != CON_MODE_DIAG)              /* Normal/Auto: STOP is NOP */
                break;                                  /* GA34-0851 p.33 */
            pc = (pc - 2) & AMASK;                      /* point PC at STOP inst */
            trace_inhibit = 1;                          /* Start does not trace at once - p.3-16 */
            reason = STOP_HALT;
            break;

        case PF_EN:                                     /* Enable - page 8-51 */
            if (param & PF_ER)                          /* bit 10: enable extended registers (4-bit keys) - GA34-0851 p.1-9 */
                PSW |= PSW_4BIT_KEY;
            if (param & PF_PROT) {                      /* bit 12: enable storage protect */
                /* The 4956 has no storage protect feature, but this still turns
                   the translator off, whatever bit 14 says - GA34-0851 p.1-26 */
                PSW &= ~PSW_TRANSLATOR;
                }
            else if (param & PF_TRANS) {                /* bit 14: enable translator */
                /* Translator enabled, storage protect disabled */
                PSW |= PSW_TRANSLATOR;
                }
            if (param & PF_EQUATE)                      /* bit 13: equate operand spaces */
                ACTIVE_AKR |= AKR_EQUATE;
            if (param & PF_SUMMASK)                     /* bit 15: enable summary mask */
                ACTIVE_LSR |= LSR_SUMMARYMASK;
            break;

        case PF_DIS:                                    /* Disable - GA34-0851 p.1-27 */
            if (param & PF_ER) {                        /* bit 10: disable extended registers */
                PSW &= ~PSW_4BIT_KEY;
                if (PSW & PSW_TRANSLATOR)               /* K00: DIS ER also disables translator */
                    PSW &= ~PSW_TRANSLATOR;             /* if translator was on — GA34-0851 p.1-27 */
                }
            if (param & PF_TRANS)                       /* bit 14: disable translator */
                PSW &= ~PSW_TRANSLATOR;
            if (param & PF_EQUATE)                      /* bit 13: clear equate operand spaces */
                ACTIVE_AKR &= ~AKR_EQUATE;
            if (param & PF_SUMMASK)                     /* bit 15: disable summary mask */
                ACTIVE_LSR &= ~LSR_SUMMARYMASK;
            break;

        case PF_SVC: {                                  /* Supervisor Call - GA34-0152 p.8-166 */
            /* SVC is a class interrupt: save LSB, modify AKR/LSR, branch to SIA */
            uint16 saved_key = xlat_data_key;
            uint16 old_op2k;
            uint16 lsb_ptr, sia;

            /* Class interrupt reserved storage reads use key 0 — GA34-0851 p.2-12 */
            xlat_data_key = 0;
            lsb_ptr = ReadW(RSV_SVC_LSB);              /* where to save LSB */
            sia = ReadW(RSV_SVC_SIA);                   /* handler address */

            /* Save current level LSB BEFORE modifying AKR/LSR — GA34-0152 p.8-166 */
            save_lsb(lsb_ptr, pc);

            /* Capture old OP2K before modifying AKR */
            old_op2k = akr_key(ACTIVE_AKR, AKR_OP2K_SHIFT);

            /* Modify AKR: EOS=0, OP1K=old_OP2K, OP2K=0, ISK=0
               "All interrupt service routines reside in address space 0"
               — GA34-0152 p.8-166, GA34-0851 p.2-12 */
            ACTIVE_AKR = akr_op1k(old_op2k);

            /* Modify LSR: set supervisor, clear trace, clear summary mask */
            ACTIVE_LSR = (ACTIVE_LSR & ~(LSR_TRACE | LSR_SUMMARYMASK)) | LSR_SUPERVISOR;

            /* Load parameter byte into R1 (high byte zeroed) */
            ACTIVE_R(1) = param;

            /* xlat_data_key will be recalculated from new AKR at top of next cycle */
            xlat_data_key = 0;                          /* OP2K is now 0 */

            /* Branch to SVC handler */
            pc = sia;
            break;
            }

        case PF_LEX: {                                  /* Level Exit - GA34-0152 page 229 (8-86) */
            int pending_level = -1;
            int io_level = -1;
            int dev_idx = -1;
            int summary_on;
            uint32 lev;
            uint32 lex_level = current_level;           /* save for logging */

            /* 1. Clear in-process bit for current level */
            summary_on = (ACTIVE_LSR & LSR_SUMMARYMASK) != 0;
            ACTIVE_LSR &= ~LSR_INPROCESS;
            ACTIVE_IAR = pc;                            /* save current PC to level's IAR */

            /* 2. Find highest-priority pending level (in-process set) */
            for (lev = 0; lev < NUM_LEVELS; lev++) {
                if (LSR[lev] & LSR_INPROCESS) {
                    pending_level = (int)lev;
                    break;                              /* level 0 = highest priority */
                    }
                }

            /* 3. Find highest-priority I/O request (only if summary mask on) */
            if (summary_on) {
                int target = find_pending_int(1);
                if (target >= 0) {
                    int didx = find_pending_device((uint32)target);
                    if (didx >= 0) {
                        io_level = target;
                        dev_idx = didx;
                        }
                    }
                }

            /* 4. Dispatch to highest-priority pending or requesting level
               Lower level number = higher priority (level 0 is highest) */
            if (io_level >= 0 && (pending_level < 0 || io_level <= pending_level)) {
                sim_debug(DBG_SELB, &cpu_dev,
                          "LEX: level %d IAR=%04X SM=%d -> IO int level %d\n",
                          lex_level, pc, summary_on, io_level);
                pc = dispatch_io_int(dev_idx);          /* I/O request wins */
                }
            else if (pending_level >= 0) {
                uint16 tgt_lsr = LSR[pending_level];    /* capture before switch */
                current_level = pending_level;           /* switch to pending level */
                trace_inhibit = 1;                      /* its next instruction is not traced */
                pc = ACTIVE_IAR;                        /* resume at pending level's IAR */
                sim_debug(DBG_SELB, &cpu_dev,
                          "LEX: level %d SM=%d -> pending level %d IAR=%04X LSR=%04X (SM=%d)\n",
                          lex_level, summary_on, pending_level, pc, tgt_lsr,
                          (tgt_lsr & LSR_SUMMARYMASK) != 0);
                }
            else {
                sim_debug(DBG_SELB, &cpu_dev,
                          "LEX: level %d IAR=%04X SM=%d -> WAIT\n",
                          lex_level, pc, summary_on);
                wait_state = 1;                         /* nothing pending — wait */
                }
            break;
            }

        case PF_IOPK: {                                 /* Interchange Operand Keys - GA34-0152 p.8-79 */
            /* Swap OP1K and OP2K in AKR, preserving EOS and ISK */
            uint16 mask = (PSW & PSW_4BIT_KEY) ? 0x6FF0 : 0x0770;
            uint32 op1k = akr_key(ACTIVE_AKR, AKR_OP1K_SHIFT);
            uint32 op2k = akr_key(ACTIVE_AKR, AKR_OP2K_SHIFT);
            ACTIVE_AKR = (uint16)((ACTIVE_AKR & ~mask) | akr_op1k(op2k) |
                ((op1k & 0x0F) << AKR_OP2K_SHIFT) | ((op1k & 0x10) ? 0x2000 : 0));
            break;
            }

        case PF_DIAG:                                   /* Diagnose - GA34-0851 pages 82-90 */
            /* Bit 13 selects Set System ID and disables all other functions.
               Bits 8-9 select: 00 storage, 01 self-modifying code detector,
               10 local storage, 11 channel.  Storage and local storage are
               implemented. */
            if (param & 0x04)
                ACTIVE_R(0) = 0x0306;                   /* 4956 Model K00 processor ID */
            else if ((param & 0xC1) == 0x80) {          /* local storage select, p.4-6 */
                uint16 lsa = FetchW(pc);                /* register address, in both bytes */
                uint32 lvl = (lsa >> 5) & 3;
                /* The manual gives no address map.  IBM's diagnostic 2601 uses
                   level * 20 + n for Rn.  Bits 16 and 24 select other registers,
                   which are not modelled. */
                int gpr = ((lsa & 0x8080) == 0) && ((lsa & 0x18) == 0);
                pc = (pc + 2) & AMASK;
                if (param & 0x08) {                     /* bit 12: register to storage */
                    if (gpr)
                        WriteW(pc, R[lvl][lsa & 7]);
                    }
                else {                                  /* storage to register */
                    uint16 data = FetchW(pc);
                    if (gpr)
                        R[lvl][lsa & 7] = data;
                    }
                pc = (pc + 2) & AMASK;
                }
            else if ((param & 0xC1) == 0) {             /* storage select word, p.4-4 */
                /* R7 is the address, R1 the data and R0 the check bits, five
                   for each byte in bits 0-4 and 8-12 */
                uint16 sa = ACTIVE_R(7);

                if (param & 0x02) {                     /* bit 14: ECC on, a normal read or write */
                    if (param & 0x08)
                        WriteW(sa, ACTIVE_R(1));
                    else {
                        uint16 data = ReadW(sa);
                        if (!xlat_fault)
                            ACTIVE_R(1) = data;
                        }
                    }
                else {
                    uint32 pa = xlat_word(sa, xlat_data_key, (param & 0x08) != 0) & PAMASK;
                    if (xlat_fault)
                        ;                               /* nothing is transferred */
                    else if (param & 0x08) {            /* bit 12: write storage */
                        uint16 chk = ACTIVE_R(0) & 0xF8F8;
                        PhysWriteW(pa, ACTIVE_R(1));    /* this clears both error patterns */
                        MC[pa] = (uint8)(chk >> 8) ^ ecc_code(M[pa]);
                        MC[pa | 1] = (uint8)(chk & BMASK) ^ ecc_code(M[pa | 1]);
                        mc_errs += (MC[pa] != 0) + (MC[pa | 1] != 0);
                        }
                    else {                              /* read storage */
                        ACTIVE_R(1) = PhysReadW(pa);
                        ACTIVE_R(0) = (uint16)(((MC[pa] ^ ecc_code(M[pa])) << 8) |
                            (MC[pa | 1] ^ ecc_code(M[pa | 1])));
                        }
                    }
                }
            /* Indicators unchanged - GA34-0851 p.4-9 */
            break;

        default:                                        /* invalid parametric func - program check */
            pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
            break;
            }
        break;
        }

    /* Register/Register operations - GA34-0152 Appendix A pages A-13 to A-15
       Format: 01110 R1(3) R2(3) grp(1) func(4)
       grp=0: arithmetic/logical, grp=1: shifts */

    case OP_RR:
        r1 = INST_R1(inst);
        r2 = INST_R2(inst);
        func = INST_FUNC(inst);

        if (INST_GRP(inst)) {                           /* group 1: register shifts */
            uint32 cnt = ACTIVE_R(r2) & BMASK;          /* count from bits 8-15 */
            if (func <= SF_SRAD)
                shift_reg(r1, cnt, func);
            else if (func == RSF_SLT || func == RSF_SLTD)
                shift_test(r1, r2, func == RSF_SLTD);
            else                                        /* invalid - GA34-0152 Appendix A */
                pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                    akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
            break;
            }

        val1 = ACTIVE_R(r1);
        val2 = ACTIVE_R(r2);

        switch (func) {

        case RR_RBTW:                                   /* Reset Bits Word - page 8-131 */
            result = val2 & (~val1 & WMASK);            /* R2 = R2 AND NOT(R1) */
            ACTIVE_R(r2) = result & WMASK;
            set_indicators_logic(result & WMASK);       /* C,O unchanged; N,Z,E from result */
            break;

        case RR_OW:                                     /* OR Word / Set Bits - page 8-109 */
            result = val2 | val1;                       /* R2 = R2 OR R1 */
            ACTIVE_R(r2) = result & WMASK;
            set_indicators_logic(result & WMASK);
            break;

        case RR_SCY:                                    /* Subtract Carry - page 8-139 */
            {                                           /* R2 = R2 - borrow: C=1 means borrow */
            int carry_in = (ACTIVE_LSR & LSR_C) ? 1 : 0;  /* borrow value to subtract */
            result = (uint32)val2 + (uint32)(~carry_in & WMASK) + 1;
            ACTIVE_R(r2) = result & WMASK;
            set_indicators_multiprecision(result & WMASK,
                          !((result >> 16) & 1),        /* carry = borrow per GA34-0152 */
                          ((val2 ^ carry_in) & (val2 ^ (result & WMASK)) & SIGN16) != 0);
            }
            break;

        case RR_XW:                                     /* Exclusive OR Word - page 8-190 */
            result = val2 ^ val1;                       /* R2 = R2 XOR R1 */
            ACTIVE_R(r2) = result & WMASK;
            set_indicators_logic(result & WMASK);
            break;

        case RR_MVW:                                    /* Move Word - page 8-104 */
            ACTIVE_R(r2) = val1;                        /* R2 = R1 */
            set_indicators(val1, 0, 0);                 /* N,Z,E from val; O,C reset */
            break;

        case RR_CW:                                     /* Compare Word - page 8-34 */
            result = (uint32)val2 + (uint32)(~val1 & WMASK) + 1;
            set_indicators(result & WMASK,              /* indicators as for subtract */
                          !((result >> 16) & 1),        /* carry = borrow per GA34-0152 p.8-168 */
                          ((val2 ^ val1) & (val2 ^ (result & WMASK)) & SIGN16) != 0);
            break;

        case RR_CMR:                                    /* Complement Register - page 8-33 */
            result = (uint32)(~val1 & WMASK) + 1;      /* R2 = -R1 (two's complement) */
            ACTIVE_R(r2) = result & WMASK;
            set_indicators(result & WMASK,
                          val1 == 0,                    /* carry only for 0 */
                          (val1 == SIGN16) ? 1 : 0);   /* overflow only for 0x8000 */
            break;

        case RR_IR:                                     /* Interchange Registers - page 8-79 */
            ACTIVE_R(r1) = val2;                        /* swap R1 and R2 */
            ACTIVE_R(r2) = val1;
            set_indicators_logic(val1);                 /* C,O unchanged; N,Z,E from result in R2 */
            break;

        case RR_AW:                                     /* Add Word - page 8-8 */
            result = (uint32)val1 + (uint32)val2;       /* R2 = R1 + R2 */
            ACTIVE_R(r2) = result & WMASK;
            set_indicators(result & WMASK,
                          (result >> 16) & 1,           /* carry out of bit 0 */
                          ((~(val1 ^ val2)) & (val1 ^ (result & WMASK)) & SIGN16) != 0);
            break;

        case RR_AWCY:                                   /* Add Word with Carry - page 8-11 */
            {                                           /* R2 = R1 + R2 + carry_at_entry */
            int carry_in = (ACTIVE_LSR & LSR_C) ? 1 : 0;
            result = (uint32)val1 + (uint32)val2 + carry_in;
            ACTIVE_R(r2) = result & WMASK;
            set_indicators_multiprecision(result & WMASK,
                          (result >> 16) & 1,
                          ((~(val1 ^ val2)) & (val1 ^ (result & WMASK)) & SIGN16) != 0);
            }
            break;

        case RR_SW:                                     /* Subtract Word - page 8-167 */
            result = (uint32)val2 + (uint32)(~val1 & WMASK) + 1;  /* R2 = R2 - R1 */
            ACTIVE_R(r2) = result & WMASK;
            set_indicators(result & WMASK,
                          !((result >> 16) & 1),        /* carry = borrow per GA34-0152 p.8-168 */
                          ((val2 ^ val1) & (val2 ^ (result & WMASK)) & SIGN16) != 0);
            break;

        case RR_SWCY:                                   /* Subtract Word with Carry - page 8-170 */
            {                                           /* C=1 means borrow: R2 = R2 - R1 - C */
            int carry_in = (ACTIVE_LSR & LSR_C) ? 0 : 1;  /* borrow→0, no borrow→1 */
            result = (uint32)val2 + (uint32)(~val1 & WMASK) + carry_in;
            ACTIVE_R(r2) = result & WMASK;
            set_indicators_multiprecision(result & WMASK,
                          !((result >> 16) & 1),        /* carry = borrow per GA34-0152 p.8-170 */
                          ((val2 ^ val1) & (val2 ^ (result & WMASK)) & SIGN16) != 0);
            }
            break;

        case RR_ACY:                                    /* Add Carry - page 8-5 */
            {                                           /* R2 = R2 + carry_at_entry */
            int carry_in = (ACTIVE_LSR & LSR_C) ? 1 : 0;
            result = (uint32)val2 + carry_in;
            ACTIVE_R(r2) = result & WMASK;
            set_indicators_multiprecision(result & WMASK,
                          (result >> 16) & 1,
                          ((~(0 ^ val2)) & (val2 ^ (result & WMASK)) & SIGN16) != 0);
            }
            break;

        case RR_VR:                                     /* Invert Register - page 8-176 */
            result = ~val1 & WMASK;                     /* R2 = NOT(R1) (one's complement) */
            ACTIVE_R(r2) = result;
            set_indicators_logic(result);               /* C,O unchanged; N,Z,E from result */
            break;

        case RR_CPLSR:                                  /* Copy LSR - page 8-36 */
            ACTIVE_R(r2) = ACTIVE_LSR;                  /* R2 = LSR, indicators unchanged */
            break;

        case RR_SEIND:                                  /* Set Indicators - page 8-146 */
            ACTIVE_LSR = (ACTIVE_LSR & 0x00FF) | (ACTIVE_R(r2) & 0xFF00);
            break;                                      /* bits 0-7 of R2 -> bits 0-7 of LSR */

        default:                                    /* invalid TBT func - program check */
            pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
            break;
            }
        break;

    /* Shift Immediate - GA34-0152 Appendix A pages A-8 to A-10
       Format: 00110 R(3) count(5) func(3)
       func 0-3: single-word shifts, func 4-7: doubleword shifts (R:R+1 pair) */

    case OP_SHIFT_IMM:
        shift_reg(INST_R1(inst), SHIFT_COUNT(inst), SHIFT_FUNC(inst));
        break;

    /* Register Immediate Long - GA34-0152 Appendix A pages A-14 to A-16
       Format: 01111 R1(3) R2(3) func(5) + imm16
       3-operand: R2 = R1 op imm (result in R2, R1 is source) */

    case OP_RR_IMM:
        r1 = INST_R1(inst);
        r2 = INST_R2(inst);
        func = RI_FUNC(inst);                           /* 5-bit function code */
        val1 = ACTIVE_R(r1);                            /* source register */
        if (func < 0x10) {                              /* arithmetic: 2-word with immediate */
            val2 = FetchW(pc);                          /* fetch immediate word (instruction stream: ISK) */
            pc = (pc + 2) & AMASK;                      /* advance past immediate */
            }
        switch (func) {

        case RI_NWI:                                    /* AND Word Immediate */
            result = val1 & val2;                       /* R2 = R1 AND imm */
            ACTIVE_R(r2) = result & WMASK;
            set_indicators_logic(result & WMASK);
            break;

        case RI_AWI:                                    /* Add Word Immediate - page 8-14 */
            result = (uint32)val1 + (uint32)val2;       /* R2 = R1 + imm */
            ACTIVE_R(r2) = result & WMASK;
            set_indicators(result & WMASK,
                          (result >> 16) & 1,
                          ((~(val1 ^ val2)) & (val1 ^ (result & WMASK)) & SIGN16) != 0);
            break;

        case RI_SWI:                                    /* Subtract Word Immediate - page 8-172 */
            result = (uint32)val1 + (uint32)(~val2 & WMASK) + 1;  /* R2 = R1 - imm */
            ACTIVE_R(r2) = result & WMASK;
            set_indicators(result & WMASK,
                          !((result >> 16) & 1),        /* carry = borrow per GA34-0152 */
                          ((val1 ^ val2) & (val1 ^ (result & WMASK)) & SIGN16) != 0);
            break;

        case RI_OWI:                                    /* OR Word Immediate */
            result = val1 | val2;                       /* R2 = R1 OR imm */
            ACTIVE_R(r2) = result & WMASK;
            set_indicators_logic(result & WMASK);
            break;

        case RI_RBTWI:                                  /* Reset Bits Word Immediate */
            result = val1 & (~val2 & WMASK);            /* R2 = R1 AND NOT(imm) */
            ACTIVE_R(r2) = result & WMASK;
            set_indicators_logic(result & WMASK);
            break;

        case RI_XWI:                                    /* XOR Word Immediate */
            result = val1 ^ val2;                       /* R2 = R1 XOR imm */
            ACTIVE_R(r2) = result & WMASK;
            set_indicators_logic(result & WMASK);
            break;

        case RI_CWI:                                    /* Compare Word Immediate - page 8-37 */
            result = (uint32)val1 + (uint32)(~val2 & WMASK) + 1;  /* R1 - imm */
            set_indicators(result & WMASK,              /* no store */
                          !((result >> 16) & 1),        /* carry = borrow per GA34-0152 */
                          ((val1 ^ val2) & (val1 ^ (result & WMASK)) & SIGN16) != 0);
            break;

        case RI_TWI:                                    /* Test Word Immediate - GA34-0152 p.318 */
            result = val1 & val2;                       /* R1 AND imm (no store) */
            {                                           /* TWI has special indicator semantics */
            uint16 lsr = ACTIVE_LSR & ~(LSR_N | LSR_Z | LSR_E);
            if ((result & WMASK) == val2)               /* all tested bits on => N */
                lsr |= LSR_N;
            if ((result & WMASK) == 0)                  /* all tested bits off => Z */
                lsr |= LSR_Z;
            if (!((result & WMASK) & 1))
                lsr |= LSR_E;
            ACTIVE_LSR = lsr;
            }
            break;

        case RI_CPCL:                                   /* Copy Current Level - page 8-35 */
            ACTIVE_R(r2) = (uint16)current_level;       /* bits 12-15 = level, rest 0 */
            break;

        case RI_SECLK:                                  /* Set Clock - page 8-143 */
            clk_reg = ((uint32)ACTIVE_R(r2) << 16) |    /* R2:R2+1 doubleword */
                      ACTIVE_R((r2 + 1) & 7);
            break;

        case RI_CPCLK:                                  /* Copy Clock - page 8-35 */
            ACTIVE_R(r2) = (uint16)(clk_reg >> 16);     /* high word */
            ACTIVE_R((r2 + 1) & 7) = (uint16)(clk_reg & WMASK);  /* low word */
            break;

        case RI_SECMP:                                  /* Set Comparator - page 8-144 */
            cmp_reg = ((uint32)ACTIVE_R(r2) << 16) |    /* R2:R2+1 doubleword */
                      ACTIVE_R((r2 + 1) & 7);
            clk_enabled = 1;                            /* GA34-0152 p.133: SECMP enables clock int */
            clk_pending = 0;                            /* clear any stale pending */
            break;

        case RI_CPCMP:                                  /* Copy Comparator - page 8-36 */
            ACTIVE_R(r2) = (uint16)(cmp_reg >> 16);     /* high word */
            ACTIVE_R((r2 + 1) & 7) = (uint16)(cmp_reg & WMASK);  /* low word */
            break;

        case RI_SECON:                                  /* Set Console Data Lights - GA34-0152 p.287 */
            con_lights = ACTIVE_R(r2);                  /* data lights = R2 value */
            con_show_lights = 1;                        /* data buffer unchanged - GA34-0851 p.3-5 */
            break;

        case RI_CPCON:                                  /* Copy Console Data Buffer - GA34-0152 p.179 */
            ACTIVE_R(r2) = con_data;
            set_indicators_logic(con_data);
            break;

        case RI_SEAKR: {                               /* Set AKR (register form) - GA34-0851 p.1-14 */
            /* R1 field = K (AKR field selector), R2 = source register */
            uint16 kval = ACTIVE_R(r2);
            uint16 old_akr_ri = ACTIVE_AKR;
            set_akr_field(r1, kval);
            sim_debug(DBG_SELB, &cpu_dev,
                "SEAKR(reg): k=%d level=%d kval=%04X AKR=%04X->%04X\n",
                r1 & 0x03, current_level, kval, old_akr_ri, AKR[current_level]);
            break;
            }

        case RI_CPAKR: {                               /* Copy AKR (register form) - page 8-33 */
            /* R1 field = K (AKR field selector), R2 = destination register */
            switch (r1 & 0x03) {
            case 0:                                     /* CPISK */
                ACTIVE_R(r2) = (uint16)akr_key(ACTIVE_AKR, AKR_ISK_SHIFT);
                break;
            case 1:                                     /* CPOTK */
                ACTIVE_R(r2) = (uint16)akr_key(ACTIVE_AKR, AKR_OP2K_SHIFT);
                break;
            case 2:                                     /* CPOOK */
                ACTIVE_R(r2) = (uint16)akr_key(ACTIVE_AKR, AKR_OP1K_SHIFT);
                break;
            case 3:                                     /* CPAKR: entire AKR */
                ACTIVE_R(r2) = AKR[current_level];
                break;
                }
            break;
            }

        case RI_ARIBON: {                               /* ARIBON/ARIBOFF - GA34-0851 p.1-30 */
            /* 2-word instruction: word 2 bit 15 = 1 -> ARIBON, word 2 = 0 -> ARIBOFF */
            /* val2 already fetched as the immediate word */
            if (val2 > 1) {                                 /* bits 0-14 must be 0 */
                pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                    akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
                break;
                }
            if (val2 == 0 && !(ACTIVE_LSR & LSR_SUPERVISOR)) {  /* ARIBOFF is privileged */
                pc = program_check_dispatch(inst_pc, PSW_PRIV_VIOL,
                    akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
                break;
                }
            if (val2 & 1)                                   /* bit 15 = LSB */
                arib_mode = 1;                              /* enable ARIB mode */
            else
                arib_mode = 0;                              /* disable ARIB mode */
            break;
            }

        case RI_ARIB: {                                     /* ARIB - GA34-0851 p.1-28 */
            uint16 tbladdr, cmd, op1_addr, op2_addr;
            uint16 disp1_b, disp2_b, opr1, opr2, opcode, i_bit;
            uint16 store_ea, index_ptr, branch_ea;

            if (!arib_mode) {                               /* mode must be on */
                pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                    akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
                break;
            }

            /* Fetch word 3 (TBLADDR) from instruction stream using ISK */
            tbladdr = FetchW(pc);
            if (xlat_fault) { pc = program_check_dispatch(inst_pc, xlat_fault, akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), xlat_fault_addr); break; }
            pc = (pc + 2) & AMASK;

            /* Extract displacements from word 2 (already fetched as val2) */
            disp1_b = (val2 >> 8) & 0xFF;                  /* displacement 1 = high byte */
            disp2_b = val2 & 0xFF;                          /* displacement 2 = low byte */

            /* Setup: M[R2 + disp2] = R1 (using OP2K) — GA34-0851 p.1-31 */
            store_ea = (ACTIVE_R(2) + disp2_b) & AMASK;
            WriteW(store_ea, ACTIVE_R(1));
            if (xlat_fault) { pc = program_check_dispatch(inst_pc, xlat_fault, xlat_data_key, xlat_fault_addr); break; }

            /* Command: R5 = M[R1] (using OP2K) — GA34-0851 p.1-31 */
            cmd = ReadW(ACTIVE_R(1));
            if (xlat_fault) { pc = program_check_dispatch(inst_pc, xlat_fault, xlat_data_key, xlat_fault_addr); break; }
            ACTIVE_R(5) = cmd;

            /* Parse command word — GA34-0851 p.1-31 */
            i_bit  = (cmd >> 15) & 1;                       /* bit 0: I-field (1=constant, 0=address) */
            opr2   = (cmd >> 10) & 0x03;                    /* bits 4-5: register flag for operand 2 */
            opr1   = (cmd >> 8)  & 0x03;                    /* bits 6-7: register flag for operand 1 */
            opcode = cmd & 0xFF;                            /* bits 8-15: op code function */

            /* R6 = opcode * 2 (table index) — GA34-0851 p.1-32 */
            ACTIVE_R(6) = (opcode << 1) & 0xFFFF;

            /* Operand 1: R3 = M[R1+2] (using OP2K) — GA34-0851 p.1-32 */
            op1_addr = (ACTIVE_R(1) + 2) & AMASK;
            ACTIVE_R(3) = ReadW(op1_addr);
            if (xlat_fault) { pc = program_check_dispatch(inst_pc, xlat_fault, xlat_data_key, xlat_fault_addr); break; }

            /* Operand 2: R4 = M[R1+4] or R1+4 if constant — GA34-0851 p.1-32 */
            op2_addr = (ACTIVE_R(1) + 4) & AMASK;
            if (i_bit) {
                ACTIVE_R(4) = op2_addr;                     /* constant: R4 = pointer to value */
            } else {
                ACTIVE_R(4) = ReadW(op2_addr);              /* address: R4 = M[R1+4] */
                if (xlat_fault) { pc = program_check_dispatch(inst_pc, xlat_fault, xlat_data_key, xlat_fault_addr); break; }
            }

            /* Indexed addressing — GA34-0851 p.1-32 */
            if (opr1 || opr2) {
                /* Fetch index pointer: M[R2 + disp1] (using OP2K) */
                index_ptr = ReadW((ACTIVE_R(2) + disp1_b) & AMASK);
                if (xlat_fault) { pc = program_check_dispatch(inst_pc, xlat_fault, xlat_data_key, xlat_fault_addr); break; }

                if (opr1) {
                    uint16 idx_val = ReadW((index_ptr + (opr1 << 1)) & AMASK);
                    if (xlat_fault) { pc = program_check_dispatch(inst_pc, xlat_fault, xlat_data_key, xlat_fault_addr); break; }
                    ACTIVE_R(3) = (ACTIVE_R(3) + idx_val) & 0xFFFF;
                }
                if (opr2) {
                    uint16 idx_val = ReadW((index_ptr + (opr2 << 1)) & AMASK);
                    if (xlat_fault) { pc = program_check_dispatch(inst_pc, xlat_fault, xlat_data_key, xlat_fault_addr); break; }
                    ACTIVE_R(4) = (ACTIVE_R(4) + idx_val) & 0xFFFF;
                }
            }

            /* Branch: IAR = M[TBLADDR + R6] (using ISK) — GA34-0851 p.1-32 */
            branch_ea = (tbladdr + ACTIVE_R(6)) & AMASK;
            pc = FetchW(branch_ea);
            if (xlat_fault) { pc = program_check_dispatch(inst_pc, xlat_fault, akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), xlat_fault_addr); break; }
            /* Indicators are not changed */
            break;
            }

        default:                                    /* invalid RR_IMM func - program check */
            pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
            break;
            }
        break;

    /* MVWS Store - GA34-0152 page 8-103
       Format: 10100 R1(3) RB(2) I(1) WD(5)
       Register to storage: M[EA] = R1 */

    case OP_MVWS_ST:
        r1 = INST_R1(inst);
        ea = (ACTIVE_R(MVWS_RB(inst)) + (MVWS_WD(inst) << 1)) & AMASK;
        if (MVWS_IND(inst))                             /* indirect: dereference pointer */
            ea = ReadW(ea);
        val1 = ACTIVE_R(r1);
        WriteW(ea, val1);
        set_indicators_logic(val1);                     /* N,Z,E from value; C,O unchanged */
        break;

    /* JAL - Jump and Link - GA34-0152 page 8-80
       Format: 10011 R(3) WD(8)
       R = IAR (return address), then IAR = IAR + disp.  No indicator change. */

    case OP_JAL:
        r1 = INST_R1(inst);
        disp = calc_branch_disp(INST_WD(inst));
        ACTIVE_R(r1) = pc;                              /* save return address */
        pc = (pc + disp) & AMASK;                       /* branch (IAR-relative) */
        break;

    /* JCT - Jump on Count - GA34-0152 page 8-83
       Format: 10111 R(3) WD(8)
       If R!=0: R=R-1; if R still !=0: branch.  No indicator change. */

    case OP_JCT:
        r1 = INST_R1(inst);
        val1 = ACTIVE_R(r1);
        if (val1 != 0) {
            val1 = (val1 - 1) & WMASK;
            ACTIVE_R(r1) = val1;
            if (val1 != 0) {
                disp = calc_branch_disp(INST_WD(inst));
                pc = (pc + disp) & AMASK;
                }
            }
        break;

    /* MVWS Load - GA34-0152 page 8-104
       Format: 11100 R1(3) RB(2) I(1) WD(5)
       Storage to register: R1 = M[EA] */

    case OP_MVWS_LD:
        r1 = INST_R1(inst);
        ea = (ACTIVE_R(MVWS_RB(inst)) + (MVWS_WD(inst) << 1)) & AMASK;
        if (MVWS_IND(inst))                             /* indirect: dereference pointer */
            ea = ReadW(ea);
        val1 = ReadW(ea);
        ACTIVE_R(r1) = val1;
        set_indicators_logic(val1);                     /* N,Z,E from value; C,O unchanged */
        break;

    /* RS Byte operations - GA34-0152 Appendix A page A-18
       Format: 11000 R(3) RB(2) AM(2) func(4) [+ appended word]
       func bit 3: 0=storage-to-register (load), 1=register-to-storage (store)
       func bits 0-2: operation (MVB/OB/RBTB/XB/CB/AB/SB)
       MVB load sign-extends byte to 16 bits; other loads modify low byte only */

    case OP_RS_BYTE: {
        uint16 saved_pc = pc;
        uint32 rb, am;
        uint8 bval1, bval2;
        uint32 bresult;

        r1 = INST_R1(inst);
        rb = RS_RB(inst);
        am = RS_AM(inst);
        func = RS_FUNC(inst);

        /* C and D are invalid, which is recognized ahead of any address
           error, and suppresses the instruction - GA34-0152 pp.3-10, A-18 */
        if (func == 0xC || func == 0xD) {
            pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
            break;
            }

        ea = calc_ea_rs(&pc, rb, am, 1, &reason);      /* op_size=1 for byte */
        if (reason != 0) {
            pc = (saved_pc - 2) & AMASK;
            break;
            }

        if (RS_DIR(func) == 0) {                        /* load direction: storage to register */
            bval1 = ACTIVE_R(r1) & BMASK;               /* register low byte */
            bval2 = ReadB(ea);                           /* storage byte */
            switch (RS_OP(func)) {

            case RS_MVB:                                /* R = sign_ext(M[EA]) - page 8-93 */
                val1 = bval2;
                if (val1 & 0x80) val1 |= 0xFF00;       /* sign extend to 16 bits */
                ACTIVE_R(r1) = val1;
                set_indicators_logic(val1);             /* N,Z,E from 16-bit result */
                break;

            case RS_OB:                                 /* R.lo = R.lo OR M[EA] - page 8-107 */
                bresult = bval1 | bval2;
                ACTIVE_R(r1) = (ACTIVE_R(r1) & 0xFF00) | (bresult & BMASK);
                set_indicators_byte_logic(bresult & BMASK);
                break;

            case RS_RBTB:                               /* R.lo = R.lo AND NOT(M[EA]) - page 8-131 */
                bresult = bval1 & (~bval2 & BMASK);
                ACTIVE_R(r1) = (ACTIVE_R(r1) & 0xFF00) | (bresult & BMASK);
                set_indicators_byte_logic(bresult & BMASK);
                break;

            case RS_XB:                                 /* R.lo = R.lo XOR M[EA] - page 8-189 */
                bresult = bval1 ^ bval2;
                ACTIVE_R(r1) = (ACTIVE_R(r1) & 0xFF00) | (bresult & BMASK);
                set_indicators_byte_logic(bresult & BMASK);
                break;

            case RS_CB:                                 /* R.lo - M[EA], no store - page 8-29 */
                bresult = (uint32)bval1 + (uint32)(~bval2 & BMASK) + 1;
                set_indicators_byte(bresult & BMASK,
                                   !((bresult >> 8) & 1),  /* carry = borrow per GA34-0152 */
                                   ((bval1 ^ bval2) & (bval1 ^ (bresult & BMASK)) & 0x80) != 0);
                break;

            case RS_AB:                                 /* R.lo = R.lo + M[EA] - page 8-3 */
                bresult = (uint32)bval1 + (uint32)bval2;
                ACTIVE_R(r1) = (ACTIVE_R(r1) & 0xFF00) | (bresult & BMASK);
                set_indicators_byte(bresult & BMASK,
                                   (bresult >> 8) & 1,
                                   ((~(bval1 ^ bval2)) & (bval1 ^ (bresult & BMASK)) & 0x80) != 0);
                break;

            case RS_SB:                                 /* R.lo = R.lo - M[EA] - page 8-137 */
                bresult = (uint32)bval1 + (uint32)(~bval2 & BMASK) + 1;
                ACTIVE_R(r1) = (ACTIVE_R(r1) & 0xFF00) | (bresult & BMASK);
                set_indicators_byte(bresult & BMASK,
                                   !((bresult >> 8) & 1),  /* carry = borrow per GA34-0152 */
                                   ((bval1 ^ bval2) & (bval1 ^ (bresult & BMASK)) & 0x80) != 0);
                break;

            case RS_MVZ:                                /* MVBZ: R = sign_ext(M[EA]); M[EA] = 0 */
                val1 = bval2;
                if (val1 & 0x80) val1 |= 0xFF00;       /* sign extend to 16 bits */
                ACTIVE_R(r1) = val1;
                WriteB(ea, 0);                          /* zero source */
                set_indicators_logic(val1);             /* N,Z,E from 16-bit result */
                break;

            default:                            /* invalid RS byte load func - program check */
                pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                    akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
                break;
                }
            }
        else {                                          /* store direction: register to storage */
            bval1 = ACTIVE_R(r1) & BMASK;               /* register low byte */
            bval2 = 0;
            if (RS_OP(func) != RS_MVB)
                bval2 = ReadB(ea);                      /* storage byte; a plain store does not read */
            switch (RS_OP(func)) {

            case RS_MVB:                                /* M[EA] = R.lo - page 8-93 */
                WriteB(ea, bval1);
                set_indicators_byte_logic(bval1);
                break;

            case RS_OB:                                 /* M[EA] = M[EA] OR R.lo - page 8-107 */
                bresult = bval2 | bval1;
                WriteB(ea, bresult & BMASK);
                set_indicators_byte_logic(bresult & BMASK);
                break;

            case RS_RBTB:                               /* M[EA] = M[EA] AND NOT(R.lo) - page 8-131 */
                bresult = bval2 & (~bval1 & BMASK);
                WriteB(ea, bresult & BMASK);
                set_indicators_byte_logic(bresult & BMASK);
                break;

            case RS_XB:                                 /* M[EA] = M[EA] XOR R.lo - page 8-189 */
                bresult = bval2 ^ bval1;
                WriteB(ea, bresult & BMASK);
                set_indicators_byte_logic(bresult & BMASK);
                break;

            case RS_AB:                                 /* M[EA] = M[EA] + R.lo - page 8-3 */
                bresult = (uint32)bval2 + (uint32)bval1;
                WriteB(ea, bresult & BMASK);
                set_indicators_byte(bresult & BMASK,
                                   (bresult >> 8) & 1,
                                   ((~(bval2 ^ bval1)) & (bval2 ^ (bresult & BMASK)) & 0x80) != 0);
                break;

            case RS_SB:                                 /* M[EA] = M[EA] - R.lo - page 8-137 */
                bresult = (uint32)bval2 + (uint32)(~bval1 & BMASK) + 1;
                WriteB(ea, bresult & BMASK);
                set_indicators_byte(bresult & BMASK,
                                   !((bresult >> 8) & 1),  /* carry = borrow per GA34-0152 */
                                   ((bval2 ^ bval1) & (bval2 ^ (bresult & BMASK)) & 0x80) != 0);
                break;

            default:                            /* invalid RS byte store func - program check */
                pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                    akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
                break;
                }
            }
        break;
        }

    /* RS Word operations - GA34-0152 Appendix A page A-19
       Format: 11001 R(3) RB(2) AM(2) func(4) [+ appended word]
       func bit 3: 0=storage-to-register (load), 1=register-to-storage (store)
       func bits 0-2: operation (MVW/OW/RBTW/XW/CW/AW/SW) */

    case OP_RS_WORD: {
        uint16 saved_pc = pc;
        uint32 rb, am;

        r1 = INST_R1(inst);
        rb = RS_RB(inst);
        am = RS_AM(inst);
        func = RS_FUNC(inst);

        /* C and D are invalid, which is recognized ahead of any address
           error, and suppresses the instruction - GA34-0152 pp.3-10, A-18 */
        if (func == 0xC || func == 0xD) {
            pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
            break;
            }

        ea = calc_ea_rs(&pc, rb, am, 2, &reason);
        if (reason != 0) {                              /* deferred addressing mode */
            pc = (saved_pc - 2) & AMASK;                /* back up to instruction */
            break;
            }

        if (RS_DIR(func) == 0) {                        /* load direction: storage to register */
            val1 = ACTIVE_R(r1);                        /* register value */
            val2 = ReadW(ea);                           /* storage value */
            switch (RS_OP(func)) {

            case RS_MVW:                                /* R = M[EA] - page 8-100 */
                ACTIVE_R(r1) = val2;
                set_indicators_logic(val2);
                break;

            case RS_OW:                                 /* R = R OR M[EA] - page 8-109 */
                result = val1 | val2;
                ACTIVE_R(r1) = result & WMASK;
                set_indicators_logic(result & WMASK);
                break;

            case RS_RBTW:                               /* R = R AND NOT(M[EA]) - page 8-131 */
                result = val1 & (~val2 & WMASK);
                ACTIVE_R(r1) = result & WMASK;
                set_indicators_logic(result & WMASK);
                break;

            case RS_XW:                                 /* R = R XOR M[EA] - page 8-190 */
                result = val1 ^ val2;
                ACTIVE_R(r1) = result & WMASK;
                set_indicators_logic(result & WMASK);
                break;

            case RS_CW:                                 /* R - M[EA], no store - page 8-34 */
                result = (uint32)val1 + (uint32)(~val2 & WMASK) + 1;
                set_indicators(result & WMASK,
                              !((result >> 16) & 1),    /* carry = borrow per GA34-0152 */
                              ((val1 ^ val2) & (val1 ^ (result & WMASK)) & SIGN16) != 0);
                break;

            case RS_AW:                                 /* R = R + M[EA] - page 8-8 */
                result = (uint32)val1 + (uint32)val2;
                ACTIVE_R(r1) = result & WMASK;
                set_indicators(result & WMASK,
                              (result >> 16) & 1,
                              ((~(val1 ^ val2)) & (val1 ^ (result & WMASK)) & SIGN16) != 0);
                break;

            case RS_SW:                                 /* R = R - M[EA] - page 8-167 */
                result = (uint32)val1 + (uint32)(~val2 & WMASK) + 1;
                ACTIVE_R(r1) = result & WMASK;
                set_indicators(result & WMASK,
                              !((result >> 16) & 1),    /* carry = borrow per GA34-0152 p.8-168 */
                              ((val1 ^ val2) & (val1 ^ (result & WMASK)) & SIGN16) != 0);
                break;

            case RS_MVZ:                                /* Move Word and Zero - page 8-105 */
                ACTIVE_R(r1) = val2;                    /* R = M[EA] */
                WriteW(ea, 0);                          /* M[EA] = 0 */
                set_indicators_logic(val2);             /* N,Z,E from original; C,O unchanged */
                break;

            default:                            /* invalid RS word load func - program check */
                pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                    akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
                break;
                }
            }
        else {                                          /* store direction: register to storage */
            val1 = ACTIVE_R(r1);                        /* register value */
            val2 = 0;
            if (RS_OP(func) != RS_MVW)
                val2 = ReadW(ea);                       /* storage value; a plain store does not read */
            switch (RS_OP(func)) {

            case RS_MVW:                                /* M[EA] = R - page 8-100 */
                WriteW(ea, val1);
                set_indicators_logic(val1);
                break;

            case RS_OW:                                 /* M[EA] = M[EA] OR R - page 8-109 */
                result = val2 | val1;
                WriteW(ea, result & WMASK);
                set_indicators_logic(result & WMASK);
                break;

            case RS_RBTW:                               /* M[EA] = M[EA] AND NOT(R) - page 8-131 */
                result = val2 & (~val1 & WMASK);
                WriteW(ea, result & WMASK);
                set_indicators_logic(result & WMASK);
                break;

            case RS_XW:                                 /* M[EA] = M[EA] XOR R - page 8-190 */
                result = val2 ^ val1;
                WriteW(ea, result & WMASK);
                set_indicators_logic(result & WMASK);
                break;

            case RS_AW:                                 /* M[EA] = M[EA] + R - page 8-8 */
                result = (uint32)val2 + (uint32)val1;
                WriteW(ea, result & WMASK);
                set_indicators(result & WMASK,
                              (result >> 16) & 1,
                              ((~(val2 ^ val1)) & (val2 ^ (result & WMASK)) & SIGN16) != 0);
                break;

            case RS_SW:                                 /* M[EA] = M[EA] - R - page 8-167 */
                result = (uint32)val2 + (uint32)(~val1 & WMASK) + 1;
                WriteW(ea, result & WMASK);
                set_indicators(result & WMASK,
                              !((result >> 16) & 1),    /* carry = borrow per GA34-0152 p.8-168 */
                              ((val2 ^ val1) & (val2 ^ (result & WMASK)) & SIGN16) != 0);
                break;

            default:                                    /* invalid RS word store func - program check */
                pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                    akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
                break;
                }
            }
        break;
        }

    /* RS Doubleword operations - GA34-0152 Appendix A page A-20
       Format: 11010 R(3) RB(2) AM(2) func(4) [+ appended word]
       Register pair: R = high word, R+1 = low word (R7+1 wraps to R0).
       Memory doubleword: M[EA] = high, M[EA+2] = low (big-endian).
       func bit 3: 0=load, 1=store. func bits 0-2: operation.
       Operations: MVD(0), OD(1), RBTD(2), XD(3), CD(4), MVDZ(5), AD(6), SD(7) */

    case OP_RS_DWORD: {
        uint16 saved_pc = pc;
        uint32 rb, am, r_next;
        uint32 dval1, dval2, dres;
        uint16 hi1, lo1, hi2, lo2, rhi, rlo;
        uint32 sum_lo, sum_hi;
        int carry_lo, carry_out, ov;

        r1 = INST_R1(inst);
        rb = RS_RB(inst);
        am = RS_AM(inst);
        func = RS_FUNC(inst);

        /* C and D are invalid, which is recognized ahead of any address
           error, and suppresses the instruction - GA34-0152 pp.3-10, A-18 */
        if (func == 0xC || func == 0xD) {
            pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
            break;
            }
        r_next = (r1 + 1) & 0x07;                      /* R+1 wraps R7->R0 */

        ea = calc_ea_rs(&pc, rb, am, 4, &reason);      /* op_size=4 for doubleword */
        if (reason != 0) {
            pc = (saved_pc - 2) & AMASK;
            break;
            }

        if (RS_DIR(func) == 0) {                        /* load: storage to register */
            hi1 = ACTIVE_R(r1);                         /* register pair high */
            lo1 = ACTIVE_R(r_next);                     /* register pair low */
            dval1 = ((uint32)hi1 << 16) | lo1;
            hi2 = ReadW(ea);                            /* memory high word */
            lo2 = ReadW((ea + 2) & AMASK);              /* memory low word */
            dval2 = ((uint32)hi2 << 16) | lo2;

            switch (RS_OP(func)) {

            case RS_MVW:                                /* MVD: (R,R+1) = M[EA] */
                ACTIVE_R(r1) = hi2;
                ACTIVE_R(r_next) = lo2;
                set_indicators_dword_logic(dval2);
                break;

            case RS_OW:                                 /* OD: (R,R+1) |= M[EA] */
                dres = dval1 | dval2;
                ACTIVE_R(r1) = (dres >> 16) & WMASK;
                ACTIVE_R(r_next) = dres & WMASK;
                set_indicators_dword_logic(dres);
                break;

            case RS_RBTW:                               /* RBTD: (R,R+1) &= ~M[EA] */
                dres = dval1 & ~dval2;
                ACTIVE_R(r1) = (dres >> 16) & WMASK;
                ACTIVE_R(r_next) = dres & WMASK;
                set_indicators_dword_logic(dres);
                break;

            case RS_XW:                                 /* XD: (R,R+1) ^= M[EA] */
                dres = dval1 ^ dval2;
                ACTIVE_R(r1) = (dres >> 16) & WMASK;
                ACTIVE_R(r_next) = dres & WMASK;
                set_indicators_dword_logic(dres);
                break;

            case RS_CW:                                 /* CD: (R,R+1) - M[EA], no store */
                sum_lo = (uint32)lo1 + (uint32)(~lo2 & WMASK) + 1;
                carry_lo = (sum_lo >> 16) & 1;          /* internal propagation, not inverted */
                sum_hi = (uint32)hi1 + (uint32)(~hi2 & WMASK) + carry_lo;
                carry_out = !((sum_hi >> 16) & 1);      /* carry = borrow per GA34-0152 */
                rhi = sum_hi & WMASK;
                rlo = sum_lo & WMASK;
                dres = ((uint32)rhi << 16) | rlo;
                ov = ((hi1 ^ hi2) & (hi1 ^ rhi) & SIGN16) != 0;
                set_indicators_dword(dres, carry_out, ov);
                break;

            case RS_MVZ:                                /* MVDZ: (R,R+1) = M[EA], M[EA] = 0 */
                ACTIVE_R(r1) = hi2;
                ACTIVE_R(r_next) = lo2;
                WriteW(ea, 0);
                WriteW((ea + 2) & AMASK, 0);
                set_indicators_dword_logic(dval2);
                break;

            case RS_AW:                                 /* AD: (R,R+1) += M[EA] */
                sum_lo = (uint32)lo1 + (uint32)lo2;
                carry_lo = (sum_lo >> 16) & 1;
                sum_hi = (uint32)hi1 + (uint32)hi2 + carry_lo;
                carry_out = (sum_hi >> 16) & 1;
                rhi = sum_hi & WMASK;
                rlo = sum_lo & WMASK;
                ACTIVE_R(r1) = rhi;
                ACTIVE_R(r_next) = rlo;
                dres = ((uint32)rhi << 16) | rlo;
                ov = ((~(hi1 ^ hi2)) & (hi1 ^ rhi) & SIGN16) != 0;
                set_indicators_dword(dres, carry_out, ov);
                break;

            case RS_SW:                                 /* SD: (R,R+1) -= M[EA] */
                sum_lo = (uint32)lo1 + (uint32)(~lo2 & WMASK) + 1;
                carry_lo = (sum_lo >> 16) & 1;          /* internal propagation, not inverted */
                sum_hi = (uint32)hi1 + (uint32)(~hi2 & WMASK) + carry_lo;
                carry_out = !((sum_hi >> 16) & 1);      /* carry = borrow per GA34-0152 */
                rhi = sum_hi & WMASK;
                rlo = sum_lo & WMASK;
                ACTIVE_R(r1) = rhi;
                ACTIVE_R(r_next) = rlo;
                dres = ((uint32)rhi << 16) | rlo;
                ov = ((hi1 ^ hi2) & (hi1 ^ rhi) & SIGN16) != 0;
                set_indicators_dword(dres, carry_out, ov);
                break;
                }
            }
        else {                                          /* store: register to storage */
            hi1 = ACTIVE_R(r1);                         /* register pair */
            lo1 = ACTIVE_R(r_next);
            dval1 = ((uint32)hi1 << 16) | lo1;
            hi2 = lo2 = 0;
            if (RS_OP(func) != RS_MVW) {
                hi2 = ReadW(ea);                        /* memory doubleword; a plain store does not read */
                lo2 = ReadW((ea + 2) & AMASK);
                }
            dval2 = ((uint32)hi2 << 16) | lo2;

            switch (RS_OP(func)) {

            case RS_MVW:                                /* MVD: M[EA] = (R,R+1) */
                WriteW(ea, hi1);
                WriteW((ea + 2) & AMASK, lo1);
                set_indicators_dword_logic(dval1);
                break;

            case RS_OW:                                 /* OD: M[EA] |= (R,R+1) */
                dres = dval2 | dval1;
                WriteW(ea, (dres >> 16) & WMASK);
                WriteW((ea + 2) & AMASK, dres & WMASK);
                set_indicators_dword_logic(dres);
                break;

            case RS_RBTW:                               /* RBTD: M[EA] &= ~(R,R+1) */
                dres = dval2 & ~dval1;
                WriteW(ea, (dres >> 16) & WMASK);
                WriteW((ea + 2) & AMASK, dres & WMASK);
                set_indicators_dword_logic(dres);
                break;

            case RS_XW:                                 /* XD: M[EA] ^= (R,R+1) */
                dres = dval2 ^ dval1;
                WriteW(ea, (dres >> 16) & WMASK);
                WriteW((ea + 2) & AMASK, dres & WMASK);
                set_indicators_dword_logic(dres);
                break;

            case RS_AW:                                 /* AD: M[EA] += (R,R+1) */
                sum_lo = (uint32)lo2 + (uint32)lo1;
                carry_lo = (sum_lo >> 16) & 1;
                sum_hi = (uint32)hi2 + (uint32)hi1 + carry_lo;
                carry_out = (sum_hi >> 16) & 1;
                rhi = sum_hi & WMASK;
                rlo = sum_lo & WMASK;
                WriteW(ea, rhi);
                WriteW((ea + 2) & AMASK, rlo);
                dres = ((uint32)rhi << 16) | rlo;
                ov = ((~(hi2 ^ hi1)) & (hi2 ^ rhi) & SIGN16) != 0;
                set_indicators_dword(dres, carry_out, ov);
                break;

            case RS_SW:                                 /* SD: M[EA] -= (R,R+1) */
                sum_lo = (uint32)lo2 + (uint32)(~lo1 & WMASK) + 1;
                carry_lo = (sum_lo >> 16) & 1;          /* internal propagation, not inverted */
                sum_hi = (uint32)hi2 + (uint32)(~hi1 & WMASK) + carry_lo;
                carry_out = !((sum_hi >> 16) & 1);      /* carry = borrow per GA34-0152 */
                rhi = sum_hi & WMASK;
                rlo = sum_lo & WMASK;
                WriteW(ea, rhi);
                WriteW((ea + 2) & AMASK, rlo);
                dres = ((uint32)rhi << 16) | rlo;
                ov = ((hi2 ^ hi1) & (hi2 ^ rhi) & SIGN16) != 0;
                set_indicators_dword(dres, carry_out, ov);
                break;

            default:                                    /* invalid RS dword store func - program check */
                pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                    akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
                break;
                }
            }
        break;
        }

    /* Storage Immediate - GA34-0152 Appendix A pages A-6, A-7
       Format: 01000 func(3) RB(2) AM(2) pad(4) [+ AM appended] + imm16
       EA via RS-style addressing, then immediate word follows (except MVA).
       Operations work on storage at EA using immediate operand. */

    case OP_STOR_IMM: {
        uint16 saved_pc = pc;
        uint32 rb, am, si_func;
        uint16 imm, mem_val;

        si_func = SI_FUNC(inst);
        rb = SI_RB(inst);
        am = SI_AM(inst);

        ea = calc_ea_rs(&pc, rb, am, 2, &reason);
        if (reason != 0) {
            pc = (saved_pc - 2) & AMASK;
            break;
            }

        if (si_func == SI_MVA) {                        /* MVA: R = EA (no immediate word) */
            r1 = SI_R(inst);                            /* bits 5-7: destination register */
            ACTIVE_R(r1) = ea;
            set_indicators_logic(ea);
            break;
            }

        if (si_func == SI_LMB) {                       /* LMB: no immediate word - page 8-87 */
            uint16 tea = ReadW(ea);                     /* SCB word 0: TEA */
            uint16 hla = ReadW((ea + 2) & AMASK);       /* SCB word 1: HLA */
            uint16 ctrl;
            uint32 rl, n, num_regs, block_size, addr;

            if (tea >= hla) {                           /* empty - GA34-0152 p.2-38 */
                pc = soft_exception_dispatch(inst_pc, PSW_STK_EXCEPTION, ea);
                break;
                }

            ctrl = ReadW(tea);                          /* control word at TEA */
            rl = (ctrl >> 13) & 0x07;                   /* bits 0-2: last register */
            n = ctrl & 0x1FFF;                          /* bits 3-15: work area words */
            num_regs = (rl == 7) ? 1 : (rl + 2);
            block_size = 1 + n + num_regs;              /* in words */

            /* Restore R7 first */
            addr = (tea + 2 + n * 2) & AMASK;
            ACTIVE_R(7) = ReadW(addr);

            /* Restore R0 through R[RL] if RL < 7 */
            if (rl < 7) {
                uint32 i;
                addr = (addr + 2) & AMASK;
                for (i = 0; i <= rl; i++) {
                    ACTIVE_R(i) = ReadW(addr);
                    addr = (addr + 2) & AMASK;
                    }
                }

            /* Update TEA in SCB */
            WriteW(ea, (tea + block_size * 2) & AMASK);

            /* Branch to R7 (return address) */
            pc = ACTIVE_R(7);
            break;                                      /* indicators not changed */
            }

        imm = FetchW(pc);                               /* fetch immediate operand (instruction stream: ISK) */
        pc = (pc + 2) & AMASK;

        switch (si_func) {

        case SI_STM: {                                  /* Store Multiple - page 8-165 */
            /* imm contains the RL|N word */
            uint32 rl = (imm >> 13) & 0x07;            /* bits 0-2: last register */
            uint32 n = imm & 0x1FFF;                    /* bits 3-15: work area words */
            uint32 num_regs = (rl == 7) ? 1 : (rl + 2);
            uint32 block_size = 1 + n + num_regs;       /* in words */
            uint16 tea = ReadW(ea);                     /* SCB word 0: TEA */
            uint16 lla = ReadW((ea + 4) & AMASK);       /* SCB word 2: LLA */
            uint16 new_tea = (tea - block_size * 2) & AMASK;
            uint16 addr;

            if (tea < lla + block_size * 2) {           /* full - GA34-0152 p.2-36 */
                pc = soft_exception_dispatch(inst_pc, PSW_STK_EXCEPTION, ea);
                break;
                }

            /* Write control word at new_tea */
            WriteW(new_tea, imm);

            /* Store R7 first */
            addr = (new_tea + 2 + n * 2) & AMASK;
            WriteW(addr, ACTIVE_R(7));

            /* Store R0 through R[RL] if RL < 7 */
            if (rl < 7) {
                uint32 i;
                addr = (addr + 2) & AMASK;
                for (i = 0; i <= rl; i++) {
                    WriteW(addr, ACTIVE_R(i));
                    addr = (addr + 2) & AMASK;
                    }
                }

            /* Load R[RL] with pointer to work area */
            ACTIVE_R(rl) = (new_tea + 2) & AMASK;

            /* Update TEA in SCB */
            WriteW(ea, new_tea);
            break;                                      /* indicators not changed */
            }

        case SI_MVWI:                                   /* M[EA] = imm - page 8-105 */
            WriteW(ea, imm);
            set_indicators_logic(imm);
            break;

        case SI_AWI:                                    /* M[EA] = M[EA] + imm - page 8-14 */
            mem_val = ReadW(ea);
            result = (uint32)mem_val + (uint32)imm;
            WriteW(ea, result & WMASK);
            set_indicators(result & WMASK,
                          (result >> 16) & 1,
                          ((~(mem_val ^ imm)) & (mem_val ^ (result & WMASK)) & SIGN16) != 0);
            break;

        case SI_TWI:                                    /* test M[EA] AND imm - page 8-179 */
            mem_val = ReadW(ea);
            result = mem_val & imm;
            {
            uint16 lsr = ACTIVE_LSR & ~(LSR_N | LSR_Z | LSR_E);
            if ((result & WMASK) == imm)                /* all tested bits on => N */
                lsr |= LSR_N;
            if ((result & WMASK) == 0)                  /* all tested bits off => Z */
                lsr |= LSR_Z;
            if (!((result & WMASK) & 1))
                lsr |= LSR_E;
            ACTIVE_LSR = lsr;
            }
            break;

        case SI_OWI:                                    /* M[EA] = M[EA] OR imm - page 8-109 */
            mem_val = ReadW(ea);
            result = mem_val | imm;
            WriteW(ea, result & WMASK);
            set_indicators_logic(result & WMASK);
            break;

        case SI_RBTWI:                                  /* M[EA] = M[EA] AND NOT(imm) - page 8-131 */
            mem_val = ReadW(ea);
            result = mem_val & (~imm & WMASK);
            WriteW(ea, result & WMASK);
            set_indicators_logic(result & WMASK);
            break;

        case SI_SWI:                                    /* M[EA] = M[EA] - imm - page 8-172 */
            mem_val = ReadW(ea);
            result = (uint32)mem_val + (uint32)(~imm & WMASK) + 1;
            WriteW(ea, result & WMASK);
            set_indicators(result & WMASK,
                          !((result >> 16) & 1),        /* carry = borrow per GA34-0152 */
                          ((mem_val ^ imm) & (mem_val ^ (result & WMASK)) & SIGN16) != 0);
            break;

        case SI_CWI:                                    /* M[EA] - imm, no store - page 8-37 */
            mem_val = ReadW(ea);
            result = (uint32)mem_val + (uint32)(~imm & WMASK) + 1;
            set_indicators(result & WMASK,
                          !((result >> 16) & 1),        /* carry = borrow per GA34-0152 */
                          ((mem_val ^ imm) & (mem_val ^ (result & WMASK)) & SIGN16) != 0);
            break;

        default:                                        /* invalid StorImm func - program check */
            pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
            break;
            }
        break;
        }

    /* SS Byte operations - GA34-0152 Appendix A page A-15
       Format: 10000 RB1(3) RB2(2) AM1(2) AM2(2) func(2) [+ addr1] [+ addr2]
       Operand 1 (source/mask): EA via RB1/AM1; Operand 2 (destination): EA via RB2/AM2
       func: 0=MVB, 1=OB/SBTB, 2=RBTB, 3=CB
       Variable length: 1-3 words depending on addressing modes
       Appended word order (GA34-0152 p. A-15): op2 word first, op1 word second */

    case OP_SS_BYTE: {
        uint16 saved_pc = pc;
        uint32 rb1, rb2, am1, am2, ss_func;
        uint16 ea1, ea2;
        uint8 bval1, bval2;
        uint32 bresult;
        uint32 op2k = xlat_data_key;                        /* save OP2K for restore */

        rb1 = SS_RB1(inst);
        rb2 = SS_RB2(inst);
        am1 = SS_AM1(inst);
        am2 = SS_AM2(inst);
        ss_func = SS_FUNC(inst);

        /* EA evaluation: op1 first per GA34-0152 p. 2-28 (appended word and auto-increment) */
        xlat_data_key = xlat_op1_key;                       /* op1 EA uses OP1K — GA34-0152 p.5-7 */
        ea1 = calc_ea_rs(&pc, rb1, am1, 1, &reason);       /* operand 1 (source) */
        if (reason != 0) {
            xlat_data_key = op2k;
            pc = (saved_pc - 2) & AMASK;
            break;
            }

        xlat_data_key = op2k;                               /* op2 EA uses OP2K */
        ea2 = calc_ea_rs(&pc, rb2, am2, 1, &reason);       /* operand 2 (dest) */
        if (reason != 0) {
            pc = (saved_pc - 2) & AMASK;
            break;
            }

        xlat_data_key = xlat_op1_key;                       /* read op1 with OP1K */
        bval1 = ReadB(ea1);                                 /* source byte */
        xlat_data_key = op2k;                               /* read/write op2 with OP2K */
        bval2 = (ss_func == SS_MV) ? 0 : ReadB(ea2);        /* destination byte; a move does not read it */

        switch (ss_func) {

        case SS_MV:                                         /* MVB: op2 = op1 - page 8-93 */
            WriteB(ea2, bval1);
            set_indicators_byte_logic(bval1);
            break;

        case SS_OR:                                         /* OB/SBTB: op2 = op1 OR op2 - page 8-109 */
            bresult = bval1 | bval2;
            WriteB(ea2, bresult & BMASK);
            set_indicators_byte_logic(bresult & BMASK);
            break;

        case SS_RBT:                                        /* RBTB: op2 = op2 AND NOT(op1) - page 8-131 */
            bresult = bval2 & (~bval1 & BMASK);
            WriteB(ea2, bresult & BMASK);
            set_indicators_byte_logic(bresult & BMASK);
            break;

        case SS_CMP:                                        /* CB: op2 - op1, no store - page 8-29 */
            bresult = (uint32)bval2 + (uint32)(~bval1 & BMASK) + 1;
            set_indicators_byte(bresult & BMASK,
                               !((bresult >> 8) & 1),  /* carry = borrow per GA34-0152 */
                               ((bval2 ^ bval1) & (bval2 ^ (bresult & BMASK)) & 0x80) != 0);
            break;
            }
        break;
        }

    /* SS Word operations - GA34-0152 Appendix A page A-16
       Format: 10001 RB1(3) RB2(2) AM1(2) AM2(2) func(2) [+ addr1] [+ addr2]
       Operand 1 (source/mask): EA via RB1/AM1; Operand 2 (destination): EA via RB2/AM2
       func: 0=MVW, 1=OW/SBTW, 2=RBTW, 3=CW
       Variable length: 1-3 words depending on addressing modes
       Appended word order (GA34-0152 p. A-15): op2 word first, op1 word second */

    case OP_SS_WORD: {
        uint16 saved_pc = pc;
        uint32 rb1, rb2, am1, am2, ss_func;
        uint16 ea1, ea2;
        uint32 op2k = xlat_data_key;                        /* save OP2K for restore */

        rb1 = SS_RB1(inst);
        rb2 = SS_RB2(inst);
        am1 = SS_AM1(inst);
        am2 = SS_AM2(inst);
        ss_func = SS_FUNC(inst);

        /* EA evaluation: op1 first per GA34-0152 p. 2-28 (appended word and auto-increment) */
        xlat_data_key = xlat_op1_key;                       /* op1 EA uses OP1K — GA34-0152 p.5-7 */
        ea1 = calc_ea_rs(&pc, rb1, am1, 2, &reason);       /* operand 1 (source) */
        if (reason != 0) {
            xlat_data_key = op2k;
            pc = (saved_pc - 2) & AMASK;
            break;
            }

        xlat_data_key = op2k;                               /* op2 EA uses OP2K */
        ea2 = calc_ea_rs(&pc, rb2, am2, 2, &reason);       /* operand 2 (dest) */
        if (reason != 0) {
            pc = (saved_pc - 2) & AMASK;
            break;
            }

        xlat_data_key = xlat_op1_key;                       /* read op1 with OP1K */
        val1 = ReadW(ea1);                                  /* source word */
        xlat_data_key = op2k;                               /* read/write op2 with OP2K */
        val2 = (ss_func == SS_MV) ? 0 : ReadW(ea2);         /* destination word; a move does not read it */

        switch (ss_func) {

        case SS_MV:                                         /* MVW: op2 = op1 - page 8-100 */
            WriteW(ea2, val1);
            set_indicators_logic(val1);
            break;

        case SS_OR:                                         /* OW/SBTW: op2 = op1 OR op2 - page 8-109 */
            result = val1 | val2;
            WriteW(ea2, result & WMASK);
            set_indicators_logic(result & WMASK);
            break;

        case SS_RBT:                                        /* RBTW: op2 = op2 AND NOT(op1) - page 8-131 */
            result = val2 & (~val1 & WMASK);
            WriteW(ea2, result & WMASK);
            set_indicators_logic(result & WMASK);
            break;

        case SS_CMP:                                        /* CW: op2 - op1, no store - page 8-34 */
            result = (uint32)val2 + (uint32)(~val1 & WMASK) + 1;
            set_indicators(result & WMASK,
                          !((result >> 16) & 1),        /* carry = borrow per GA34-0152 */
                          ((val2 ^ val1) & (val2 ^ (result & WMASK)) & SIGN16) != 0);
            break;
            }
        break;
        }

    /* SS Doubleword operations - GA34-0152 Appendix A page A-16
       Format: 10010 RB1(3) RB2(2) AM1(2) AM2(2) func(2) [+ addr1] [+ addr2]
       Operand 1 (source/mask) and operand 2 (destination) are doublewords.
       func: 0=MVD, 1=OD/SBTD, 2=RBTD, 3=CD
       Appended word order (GA34-0152 p. A-15): op2 word first, op1 word second */

    case OP_SS_DWORD: {
        uint16 saved_pc = pc;
        uint32 rb1, rb2, am1, am2, ss_func;
        uint16 ea1, ea2;
        uint32 dval1, dval2, dres;
        uint16 hi1, lo1, hi2, lo2;
        uint32 sum_lo, sum_hi;
        int carry_lo, carry_out, ov;
        uint32 op2k = xlat_data_key;                        /* save OP2K for restore */

        rb1 = SS_RB1(inst);
        rb2 = SS_RB2(inst);
        am1 = SS_AM1(inst);
        am2 = SS_AM2(inst);
        ss_func = SS_FUNC(inst);

        /* EA evaluation: op1 first per GA34-0152 p. 2-28 (appended word and auto-increment) */
        xlat_data_key = xlat_op1_key;                       /* op1 EA uses OP1K — GA34-0152 p.5-7 */
        ea1 = calc_ea_rs(&pc, rb1, am1, 4, &reason);       /* operand 1 (source) */
        if (reason != 0) {
            xlat_data_key = op2k;
            pc = (saved_pc - 2) & AMASK;
            break;
            }

        xlat_data_key = op2k;                               /* op2 EA uses OP2K */
        ea2 = calc_ea_rs(&pc, rb2, am2, 4, &reason);       /* operand 2 (dest) */
        if (reason != 0) {
            pc = (saved_pc - 2) & AMASK;
            break;
            }

        xlat_data_key = xlat_op1_key;                       /* read op1 with OP1K */
        hi1 = ReadW(ea1);
        lo1 = ReadW((ea1 + 2) & AMASK);
        dval1 = ((uint32)hi1 << 16) | lo1;
        xlat_data_key = op2k;                               /* read/write op2 with OP2K */
        hi2 = (ss_func == SS_MV) ? 0 : ReadW(ea2);          /* a move does not read the destination */
        lo2 = (ss_func == SS_MV) ? 0 : ReadW((ea2 + 2) & AMASK);
        dval2 = ((uint32)hi2 << 16) | lo2;

        switch (ss_func) {

        case SS_MV:                                         /* MVD: op2 = op1 */
            WriteW(ea2, hi1);
            WriteW((ea2 + 2) & AMASK, lo1);
            set_indicators_dword_logic(dval1);
            break;

        case SS_OR:                                         /* OD/SBTD: op2 = op1 OR op2 */
            dres = dval1 | dval2;
            WriteW(ea2, (dres >> 16) & WMASK);
            WriteW((ea2 + 2) & AMASK, dres & WMASK);
            set_indicators_dword_logic(dres);
            break;

        case SS_RBT:                                        /* RBTD: op2 = op2 AND NOT(op1) */
            dres = dval2 & ~dval1;
            WriteW(ea2, (dres >> 16) & WMASK);
            WriteW((ea2 + 2) & AMASK, dres & WMASK);
            set_indicators_dword_logic(dres);
            break;

        case SS_CMP:                                        /* CD: op2 - op1, no store */
            sum_lo = (uint32)lo2 + (uint32)(~lo1 & WMASK) + 1;
            carry_lo = (sum_lo >> 16) & 1;              /* internal propagation, not inverted */
            sum_hi = (uint32)hi2 + (uint32)(~hi1 & WMASK) + carry_lo;
            carry_out = !((sum_hi >> 16) & 1);          /* carry = borrow per GA34-0152 */
            dres = (((uint32)(sum_hi & WMASK)) << 16) | (sum_lo & WMASK);
            ov = ((hi2 ^ hi1) & (hi2 ^ (sum_hi & WMASK)) & SIGN16) != 0;
            set_indicators_dword(dres, carry_out, ov);
            break;
            }
        break;
        }

    /* SS Arithmetic - GA34-0152 Appendix A page A-17
       Format: 10101 RB1(3) RB2(2) AM1(2) AM2(2) func(2) [+ addr1] [+ addr2]
       Operand 1 (source): EA via RB1/AM1; Operand 2 (destination): EA via RB2/AM2
       func: 0=AW, 1=SW, 2=AD, 3=SD
       Result replaces operand 2. All 5 indicators set.
       Appended word order (GA34-0152 p. A-15): op2 word first, op1 word second */

    case OP_SS_ARITH: {
        uint16 saved_pc = pc;
        uint32 rb1, rb2, am1, am2, ss_func, op_size;
        uint16 ea1, ea2;
        uint32 op2k = xlat_data_key;                        /* save OP2K for restore */

        rb1 = SS_RB1(inst);
        rb2 = SS_RB2(inst);
        am1 = SS_AM1(inst);
        am2 = SS_AM2(inst);
        ss_func = SS_FUNC(inst);
        op_size = (ss_func >= SS_AD) ? 4 : 2;              /* doubleword or word */

        /* EA evaluation: op1 first per GA34-0152 p. 2-28 (appended word and auto-increment) */
        xlat_data_key = xlat_op1_key;                       /* op1 EA uses OP1K — GA34-0152 p.5-7 */
        ea1 = calc_ea_rs(&pc, rb1, am1, op_size, &reason);  /* operand 1 (source) */
        if (reason != 0) {
            xlat_data_key = op2k;
            pc = (saved_pc - 2) & AMASK;
            break;
            }

        xlat_data_key = op2k;                               /* op2 EA uses OP2K */
        ea2 = calc_ea_rs(&pc, rb2, am2, op_size, &reason);  /* operand 2 (dest) */
        if (reason != 0) {
            pc = (saved_pc - 2) & AMASK;
            break;
            }

        switch (ss_func) {

        case SS_AW:                                         /* AW: op2 = op1 + op2 - page 8-10 */
            xlat_data_key = xlat_op1_key;                   /* read op1 with OP1K */
            val1 = ReadW(ea1);
            xlat_data_key = op2k;                           /* read/write op2 with OP2K */
            val2 = ReadW(ea2);
            result = (uint32)val1 + (uint32)val2;
            WriteW(ea2, result & WMASK);
            set_indicators(result & WMASK,
                          (result >> 16) & 1,
                          ((~(val1 ^ val2)) & (val1 ^ (result & WMASK)) & SIGN16) != 0);
            break;

        case SS_SW:                                         /* SW: op2 = op2 - op1 - page 8-169 */
            xlat_data_key = xlat_op1_key;                   /* read op1 with OP1K */
            val1 = ReadW(ea1);
            xlat_data_key = op2k;                           /* read/write op2 with OP2K */
            val2 = ReadW(ea2);
            result = (uint32)val2 + (uint32)(~val1 & WMASK) + 1;
            WriteW(ea2, result & WMASK);
            set_indicators(result & WMASK,
                          !((result >> 16) & 1),        /* carry = borrow per GA34-0152 p.8-169 */
                          ((val2 ^ val1) & (val2 ^ (result & WMASK)) & SIGN16) != 0);
            break;

        case SS_AD: {                                       /* AD: op2 = op1 + op2 (doubleword) */
            uint16 hi1, lo1, hi2, lo2, rhi, rlo;
            uint32 dval1, dval2, dres, sum_lo, sum_hi;
            int carry_lo, carry_out, ov;
            xlat_data_key = xlat_op1_key;                   /* read op1 with OP1K */
            hi1 = ReadW(ea1);
            lo1 = ReadW((ea1 + 2) & AMASK);
            dval1 = ((uint32)hi1 << 16) | lo1;
            xlat_data_key = op2k;                           /* read/write op2 with OP2K */
            hi2 = ReadW(ea2);
            lo2 = ReadW((ea2 + 2) & AMASK);
            dval2 = ((uint32)hi2 << 16) | lo2;
            sum_lo = (uint32)lo1 + (uint32)lo2;
            carry_lo = (sum_lo >> 16) & 1;
            sum_hi = (uint32)hi1 + (uint32)hi2 + carry_lo;
            carry_out = (sum_hi >> 16) & 1;
            rhi = sum_hi & WMASK;
            rlo = sum_lo & WMASK;
            WriteW(ea2, rhi);
            WriteW((ea2 + 2) & AMASK, rlo);
            dres = ((uint32)rhi << 16) | rlo;
            ov = ((~(hi1 ^ hi2)) & (hi1 ^ rhi) & SIGN16) != 0;
            set_indicators_dword(dres, carry_out, ov);
            break;
            }

        case SS_SD: {                                       /* SD: op2 = op2 - op1 (doubleword) */
            uint16 hi1, lo1, hi2, lo2, rhi, rlo;
            uint32 dval1, dval2, dres, sum_lo, sum_hi;
            int carry_lo, carry_out, ov;
            xlat_data_key = xlat_op1_key;                   /* read op1 with OP1K */
            hi1 = ReadW(ea1);
            lo1 = ReadW((ea1 + 2) & AMASK);
            dval1 = ((uint32)hi1 << 16) | lo1;
            xlat_data_key = op2k;                           /* read/write op2 with OP2K */
            hi2 = ReadW(ea2);
            lo2 = ReadW((ea2 + 2) & AMASK);
            dval2 = ((uint32)hi2 << 16) | lo2;
            sum_lo = (uint32)lo2 + (uint32)(~lo1 & WMASK) + 1;
            carry_lo = (sum_lo >> 16) & 1;              /* internal propagation, not inverted */
            sum_hi = (uint32)hi2 + (uint32)(~hi1 & WMASK) + carry_lo;
            carry_out = !((sum_hi >> 16) & 1);          /* carry = borrow per GA34-0152 */
            rhi = sum_hi & WMASK;
            rlo = sum_lo & WMASK;
            WriteW(ea2, rhi);
            WriteW((ea2 + 2) & AMASK, rlo);
            dres = ((uint32)rhi << 16) | rlo;
            ov = ((hi2 ^ hi1) & (hi2 ^ rhi) & SIGN16) != 0;
            set_indicators_dword(dres, carry_out, ov);
            break;
            }
            }
        break;
        }

    /* Branch Long - GA34-0152 Appendix A pages A-10, A-11
       Format: 01101 R1(3) R2(3) I(1) func(4) + addr(16)
       R2=base register (0=none), I=indirect, func selects operation.
       Branches (func 0-7): BC/BNC/B/BAL/BCC/BNCC/BOV/BNOV
       Data ops (func 8-F): MVW/OW/RBTW/XW/IO/MVW(st)/AW/SW */

    case OP_BRANCH_LONG: {
        uint16 addr_field;
        uint32 r2_bl;
        int indirect;

        r1 = INST_R1(inst);
        r2_bl = INST_R2(inst);
        indirect = INST_GRP(inst);                      /* bit 11 = indirect flag */
        func = INST_FUNC(inst);
        addr_field = FetchW(pc);                        /* fetch address word (instruction stream: ISK) */
        pc = (pc + 2) & AMASK;

        /* Branches (func 0-7) use ISK for indirect; data ops (func 8-15)
           use OP2K — GA34-0152 p.5-7, p.8-100 */
        ea = calc_ea_bl(addr_field, r2_bl, indirect, (func <= BL_BNOV));

        switch (func) {

        case BL_BC:                                     /* Branch on Condition - page 8-20 */
            if (eval_condition(r1, ACTIVE_LSR))
                pc = ea;
            break;

        case BL_BNC:                                    /* Branch on Not Condition - page 8-22 */
            if (!eval_condition(r1, ACTIVE_LSR))
                pc = ea;
            break;

        case BL_B:                                      /* Branch Unconditional - page 8-16 */
            pc = ea;
            break;

        case BL_BAL:                                    /* Branch and Link - page 8-13 */
            ACTIVE_R(r1) = pc;                          /* save return address */
            pc = ea;                                    /* branch to target */
            break;

        case BL_BOV:                                    /* Branch on Overflow - page 8-25 */
            if (ACTIVE_LSR & LSR_O)
                pc = ea;
            break;

        case BL_BNOV:                                   /* Branch on Not Overflow - page 8-23 */
            if (!(ACTIVE_LSR & LSR_O))
                pc = ea;
            break;

        case BL_MVW_LD:                                 /* Move Word load - page 8-100 */
            val1 = ReadW(ea);
            ACTIVE_R(r1) = val1;
            set_indicators_logic(val1);
            break;

        case BL_OW:                                     /* OR Word - page 8-109 */
            val1 = ACTIVE_R(r1);
            val2 = ReadW(ea);
            result = val1 | val2;
            ACTIVE_R(r1) = result & WMASK;
            set_indicators_logic(result & WMASK);
            break;

        case BL_RBTW:                                   /* Reset Bits Word - page 8-131 */
            val1 = ACTIVE_R(r1);
            val2 = ReadW(ea);
            result = val1 & (~val2 & WMASK);
            ACTIVE_R(r1) = result & WMASK;
            set_indicators_logic(result & WMASK);
            break;

        case BL_XW:                                     /* Exclusive OR Word - page 8-190 */
            val1 = ACTIVE_R(r1);
            val2 = ReadW(ea);
            result = val1 ^ val2;
            ACTIVE_R(r1) = result & WMASK;
            set_indicators_logic(result & WMASK);
            break;

        case BL_MVW_ST:                                 /* Move Word store - page 8-100 */
            val1 = ACTIVE_R(r1);
            WriteW(ea, val1);
            set_indicators_logic(val1);
            break;

        case BL_AW:                                     /* Add Word - page 8-8 */
            val1 = ACTIVE_R(r1);
            val2 = ReadW(ea);
            result = (uint32)val1 + (uint32)val2;
            ACTIVE_R(r1) = result & WMASK;
            set_indicators(result & WMASK,
                          (result >> 16) & 1,
                          ((~(val1 ^ val2)) & (val1 ^ (result & WMASK)) & SIGN16) != 0);
            break;

        case BL_SW:                                     /* Subtract Word - page 8-167 */
            val1 = ACTIVE_R(r1);
            val2 = ReadW(ea);
            result = (uint32)val1 + (uint32)(~val2 & WMASK) + 1;
            ACTIVE_R(r1) = result & WMASK;
            set_indicators(result & WMASK,
                          !((result >> 16) & 1),        /* carry = borrow per GA34-0152 p.8-168 */
                          ((val1 ^ val2) & (val1 ^ (result & WMASK)) & SIGN16) != 0);
            break;

        case BL_BCC: {                                  /* Branch on Condition Code - page 8-18 */
            /* CC field (r1 bits 5-7) compared to Even, Carry, Overflow indicators */
            uint32 cc = ((ACTIVE_LSR & LSR_E) ? 4 : 0) |
                        ((ACTIVE_LSR & LSR_C) ? 2 : 0) |
                        ((ACTIVE_LSR & LSR_O) ? 1 : 0);
            if (r1 == cc)
                pc = ea;
            break;
            }

        case BL_BNCC: {                                 /* Branch on Not Condition Code - page 8-18 */
            uint32 cc = ((ACTIVE_LSR & LSR_E) ? 4 : 0) |
                        ((ACTIVE_LSR & LSR_C) ? 2 : 0) |
                        ((ACTIVE_LSR & LSR_O) ? 1 : 0);
            if (r1 != cc)
                pc = ea;
            break;
            }

        case BL_IO: {                                   /* I/O - page 8-65 */
            uint16 idcb0, idcb1;
            uint32 cmd, devaddr, cc;

            idcb0 = ReadW(ea);                          /* IDCB word 0: cmd | devaddr */
            idcb1 = ReadW((ea + 2) & AMASK);            /* IDCB word 1: data */
            cmd = IO_CMD(idcb0);
            devaddr = IO_DEVADDR(idcb0);

            { uint16 orig_data = idcb1;                     /* save pre-IO data */

            if (dev_tab[devaddr] != NULL) {
                cc = dev_tab[devaddr](devaddr, cmd, &idcb1);
                /* Write back IDCB data word for read-type commands.
                   GA34-0152 p.90: cmd bit 1 = R/W (0=read, 1=write) */
                if (!(cmd & 0x40))
                    WriteW((ea + 2) & AMASK, idcb1);
                }
            else {
                cc = IOCC_NOT_ATTACHED;                 /* no device at this address */
                }

            sim_debug(DBG_IO, &cpu_dev,
                      "IO: IAR=%04X EA=%04X dev=%02X cmd=%02X data=%04X -> cc=%d data=%04X\n",
                      (pc - 4) & AMASK, ea, devaddr, cmd, orig_data, cc, idcb1);
            }

            set_io_cc(cc);
            break;
            }

        default:                                    /* invalid BranchLong func - program check */
            pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
            break;
            }
        break;
        }

    /* Push/Pop/Mul/Div - GA34-0152 Appendix A page A-20
       Format: 11101 R(3) RB(2) AM(2) func(4) [+ appended word]
       Uses RS-format EA generation. Only MW and DW implemented. */

    case OP_PPMD: {
        uint16 saved_pc = pc;
        uint32 rb, am, op_size;

        r1 = INST_R1(inst);
        rb = RS_RB(inst);
        am = RS_AM(inst);
        func = RS_FUNC(inst);

        /* Byte operations (MB/DB) use op_size=1, all others use 2 */
        op_size = (func == PPMD_MB || func == PPMD_DB) ? 1 : 2;
        ea = calc_ea_rs(&pc, rb, am, op_size, &reason);
        if (reason != 0) {
            pc = (saved_pc - 2) & AMASK;
            break;
            }

        switch (func) {

        case PPMD_MB: {                                 /* Multiply Byte - page 8-88 */
            int32 prod;
            int16 s1 = (int16)ACTIVE_R(r1);
            int8 s2 = (int8)ReadB(ea);                  /* byte multiplicand, sign extended */
            prod = (int32)s1 * (int32)s2;
            ACTIVE_R(r1) = (uint16)(prod & WMASK);
            {
            uint16 r16 = (uint16)(prod & WMASK);
            int overflow = (prod != (int32)(int16)r16) ? 1 : 0;
            set_indicators(r16, 0, overflow);            /* C reset */
            }
            break;
            }

        case PPMD_MW: {                                 /* Multiply Word - page 8-96 */
            int32 prod;
            int16 s1 = (int16)ACTIVE_R(r1);
            int16 s2 = (int16)ReadW(ea);
            prod = (int32)s1 * (int32)s2;
            ACTIVE_R(r1) = (uint16)(prod & WMASK);
            {
            int overflow = (prod > 32767 || prod < -32768) ? 1 : 0;
            set_indicators((uint16)(prod & WMASK), 0, overflow);  /* C reset */
            }
            break;
            }

        case PPMD_DW: {                                 /* Divide Word - page 8-50 */
            int16 dividend = (int16)ACTIVE_R(r1);
            int16 divisor = (int16)ReadW(ea);
            uint32 r_next = (r1 + 1) & 0x07;           /* R+1, wraps R7->R0 */
            if (divisor == 0) {                         /* divide by zero */
                set_indicators(ACTIVE_R(r1), 1, 1);    /* C=1, O=1, regs undefined */
                }
            else {
                int32 quotient = (int32)dividend / divisor;
                int32 remainder = (int32)dividend % divisor;
                ACTIVE_R(r1) = (uint16)(quotient & WMASK);
                ACTIVE_R(r_next) = (uint16)(remainder & WMASK);
                set_indicators((uint16)(quotient & WMASK), 0,
                    quotient > 32767);                  /* only 8000 / FFFF does not fit */
                }
            break;
            }

        case PPMD_MD: {                                 /* Multiply Doubleword - page 8-89 */
            uint32 r_next = (r1 + 1) & 0x07;
            int32 multiplier = (int32)(((uint32)ACTIVE_R(r1) << 16) | ACTIVE_R(r_next));
            int16 multiplicand = (int16)ReadW(ea);
            /* Use long long for 48-bit intermediate (C99 guarantees >= 64 bits) */
            long long prod = (long long)multiplier * (long long)multiplicand;
            uint32 dres = (uint32)(prod & DMASK);
            int overflow = (prod != (long long)(int32)dres) ? 1 : 0;
            ACTIVE_R(r1) = (uint16)((dres >> 16) & WMASK);
            ACTIVE_R(r_next) = (uint16)(dres & WMASK);
            set_indicators_dword(dres, 0, overflow);     /* C reset */
            break;
            }

        case PPMD_DB: {                                 /* Divide Byte - page 8-47 */
            int16 dividend = (int16)ACTIVE_R(r1);
            int8 divisor = (int8)ReadB(ea);
            uint32 r_next = (r1 + 1) & 0x07;
            if (divisor == 0) {                         /* divide by zero */
                set_indicators(ACTIVE_R(r1), 1, 1);    /* C=1, O=1, regs undefined */
                }
            else {
                int32 quot = (int32)dividend / (int32)divisor;
                int32 rem = (int32)dividend % (int32)divisor;
                uint16 q16 = (uint16)(quot & WMASK);
                if (quot != (int32)(int16)q16) {        /* quotient overflow */
                    set_indicators(q16, 0, 1);          /* C=0, O=1, regs undefined */
                    }
                else {
                    ACTIVE_R(r1) = q16;
                    ACTIVE_R(r_next) = (uint16)(rem & WMASK);
                    set_indicators(q16, 0, 0);
                    }
                }
            break;
            }

        case PPMD_DD: {                                 /* Divide Doubleword - page 8-48 */
            uint32 r_next = (r1 + 1) & 0x07;
            uint32 r_next2 = (r1 + 2) & 0x07;
            int32 dividend = (int32)(((uint32)ACTIVE_R(r1) << 16) | ACTIVE_R(r_next));
            int16 divisor = (int16)ReadW(ea);
            if (divisor == 0) {                         /* divide by zero */
                uint32 dval = ((uint32)ACTIVE_R(r1) << 16) | ACTIVE_R(r_next);
                set_indicators_dword(dval, 1, 1);       /* C=1, O=1, regs undefined */
                }
            else {
                long long quot = (long long)dividend / (long long)divisor;
                long long rem = (long long)dividend % (long long)divisor;
                uint32 q32 = (uint32)(quot & DMASK);
                if (quot != (long long)(int32)q32) {    /* quotient overflow */
                    set_indicators_dword(q32, 0, 1);    /* C=0, O=1, regs undefined */
                    }
                else {
                    ACTIVE_R(r1) = (uint16)((q32 >> 16) & WMASK);
                    ACTIVE_R(r_next) = (uint16)(q32 & WMASK);
                    ACTIVE_R(r_next2) = (uint16)(rem & WMASK);
                    set_indicators_dword(q32, 0, 0);
                    }
                }
            break;
            }

        case PPMD_PSB: {                                /* Push Byte - page 8-118 */
            uint16 tea = ReadW(ea);                     /* SCB word 0: top element addr */
            uint16 lla = ReadW((ea + 4) & AMASK);       /* SCB word 2: lower limit addr */
            uint16 new_tea = (tea - 1) & AMASK;
            if (tea < (uint32)lla + 1) {                 /* full - GA34-0152 p.2-36 */
                pc = soft_exception_dispatch(inst_pc, PSW_STK_EXCEPTION, ea);
                break;
                }
            WriteW(ea, new_tea);                        /* update TEA */
            WriteB(new_tea, ACTIVE_R(r1) & BMASK);     /* push low byte of register */
            break;
            }

        case PPMD_PB: {                                 /* Pop Byte - page 8-117 */
            uint16 tea = ReadW(ea);                     /* SCB word 0: top element addr */
            uint16 hla = ReadW((ea + 2) & AMASK);       /* SCB word 1: high limit addr */
            if (tea >= hla) {                           /* empty - GA34-0152 p.2-38 */
                pc = soft_exception_dispatch(inst_pc, PSW_STK_EXCEPTION, ea);
                break;
                }
            ACTIVE_R(r1) = (uint16)ReadB(tea);          /* pop byte into low byte of R */
            WriteW(ea, (tea + 1) & AMASK);              /* update TEA */
            break;
            }

        case PPMD_PSW: {                                /* Push Word - page 8-118 */
            uint16 tea = ReadW(ea);                     /* SCB word 0: top element addr */
            uint16 lla = ReadW((ea + 4) & AMASK);       /* SCB word 2: lower limit addr */
            uint16 new_tea = (tea - 2) & AMASK;
            if (tea < (uint32)lla + 2) {                 /* full - GA34-0152 p.2-36 */
                pc = soft_exception_dispatch(inst_pc, PSW_STK_EXCEPTION, ea);
                break;
                }
            WriteW(ea, new_tea);                        /* update TEA */
            WriteW(new_tea, ACTIVE_R(r1));              /* push word */
            break;
            }

        case PPMD_PW: {                                 /* Pop Word - page 8-117 */
            uint16 tea = ReadW(ea);                     /* SCB word 0: top element addr */
            uint16 hla = ReadW((ea + 2) & AMASK);       /* SCB word 1: high limit addr */
            if (tea >= hla) {                           /* empty - GA34-0152 p.2-38 */
                pc = soft_exception_dispatch(inst_pc, PSW_STK_EXCEPTION, ea);
                break;
                }
            ACTIVE_R(r1) = ReadW(tea);                  /* pop word into R */
            WriteW(ea, (tea + 2) & AMASK);              /* update TEA */
            break;
            }

        case PPMD_PSD: {                                /* Push Doubleword - page 8-118 */
            uint16 tea = ReadW(ea);                     /* SCB word 0: top element addr */
            uint16 lla = ReadW((ea + 4) & AMASK);       /* SCB word 2: lower limit addr */
            uint32 r_next = (r1 + 1) & 0x07;
            uint16 new_tea = (tea - 4) & AMASK;
            if (tea < (uint32)lla + 4) {                 /* full - GA34-0152 p.2-36 */
                pc = soft_exception_dispatch(inst_pc, PSW_STK_EXCEPTION, ea);
                break;
                }
            WriteW(ea, new_tea);                        /* update TEA */
            WriteW(new_tea, ACTIVE_R(r1));              /* push high word */
            WriteW((new_tea + 2) & AMASK, ACTIVE_R(r_next));  /* push low word */
            break;
            }

        case PPMD_PD: {                                 /* Pop Doubleword - page 8-117 */
            uint16 tea = ReadW(ea);                     /* SCB word 0: top element addr */
            uint16 hla = ReadW((ea + 2) & AMASK);       /* SCB word 1: high limit addr */
            uint32 r_next = (r1 + 1) & 0x07;
            if (tea >= hla) {                           /* empty - GA34-0152 p.2-38 */
                pc = soft_exception_dispatch(inst_pc, PSW_STK_EXCEPTION, ea);
                break;
                }
            ACTIVE_R(r1) = ReadW(tea);                  /* pop high word */
            ACTIVE_R(r_next) = ReadW((tea + 2) & AMASK); /* pop low word */
            WriteW(ea, (tea + 4) & AMASK);              /* update TEA */
            break;
            }

        default:                                    /* invalid PPMD func - program check */
            pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
            break;
            }
        break;
        }

    /* CBI - Compare Byte Immediate - GA34-0152 page 8-28
       Format: 11110 R(3) IMM(8)
       R - sign_ext(IMM), no store, all 5 indicators set */

    case OP_CBI:
        r1 = INST_R1(inst);
        val1 = ACTIVE_R(r1);
        val2 = INST_WD(inst);                           /* 8-bit immediate */
        if (val2 & 0x80) val2 |= 0xFF00;               /* sign extend to 16 bits */
        result = (uint32)val1 + (uint32)(~val2 & WMASK) + 1;
        set_indicators(result & WMASK,
                      !((result >> 16) & 1),            /* carry = borrow per GA34-0152 */
                      ((val1 ^ val2) & (val1 ^ (result & WMASK)) & SIGN16) != 0);
        break;

    /* BALS - Branch and Link Short - GA34-0152 page 8-15
       Format: 11111 R(3) WD(8)
       R7 = IAR (return addr), then IAR = M[R[R_field] + disp] (indirect).
       No indicator change. */

    case OP_BALS:
        r1 = INST_R1(inst);
        disp = calc_branch_disp(INST_WD(inst));
        ea = (ACTIVE_R(r1) + disp) & AMASK;            /* compute EA using R field */
        val1 = ReadW(ea);                               /* read branch target from memory */
        ACTIVE_R(7) = pc;                               /* save return address to R7 */
        pc = val1;                                      /* branch to indirect target */
        break;

    /* Byte Field instructions - GA34-0152 pages 8-49 to 8-60
       Format: 00101 R1(3) R2(3) I(1) func(4)
       R7 = byte count; R1 = source ptr or byte val; R2 = dest ptr
       Func bit 3: 0=field-to-field, 1=reg-to-field
       Func bit 2: 0=decrement, 1=increment
       Func bits 1-0: 00=move/fill, 10=cmp-ne, 11=cmp-eq */

    case OP_BYTEFIELD: {
        uint32 bf_r1 = INST_R1(inst);
        uint32 bf_r2 = INST_R2(inst);
        uint32 bf_func = INST_FUNC(inst);
        int32 bf_step = (bf_func & 0x04) ? 1 : -1;
        uint32 bf_group = (bf_func >> 3) & 1;           /* 0=field, 1=register */
        uint32 bf_op = bf_func & 0x03;                   /* 00=mv/fill, 10=ne, 11=eq */
        uint16 bf_count, bf_addr1, bf_addr2;
        uint32 bf_i, bresult;
        uint8 bval1, bval2;

        /* Invalid func codes: op==1 (func 1, 5, 9, D) - program check */
        if (bf_op == 1) {
            pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
            break;
            }

        /* R1==7 or R2==7 is invalid - program check */
        if (bf_r1 == 7 || bf_r2 == 7) {
            pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
                akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
            break;
            }

        bf_count = ACTIVE_R(7);
        if (bf_count == 0)                               /* R7=0: no-op */
            break;

        bf_addr1 = ACTIVE_R(bf_r1);
        bf_addr2 = ACTIVE_R(bf_r2);

        if (bf_op == 0) {                                /* Move or Fill */
            if (bf_group == 0) {
                /* MVFD/MVFN: buffer source for overlap safety - page 8-96 */
                static uint8 bf_buf[65536];
                xlat_data_key = xlat_op1_key;            /* op1 source uses OP1K — GA34-0152 p.5-7 */
                for (bf_i = 0; bf_i < bf_count; bf_i++) {
                    bf_buf[bf_i] = ReadB((bf_addr1 + (int32)bf_i * bf_step) & AMASK);
                    if (xlat_fault) {
                        ACTIVE_R(bf_r1) = (bf_addr1 + (int32)bf_i * bf_step) & AMASK;
                        ACTIVE_R(7) = bf_count - bf_i;
                        break;
                        }
                    }
                xlat_data_key = akr_key(ACTIVE_AKR, AKR_OP2K_SHIFT);  /* restore OP2K for write */
                if (!xlat_fault) {
                    bval1 = 0;
                    for (bf_i = 0; bf_i < bf_count; bf_i++) {
                        bval1 = bf_buf[bf_i];
                        WriteB((bf_addr2 + (int32)bf_i * bf_step) & AMASK, bval1);
                        if (xlat_fault) {
                            ACTIVE_R(bf_r2) = (bf_addr2 + (int32)bf_i * bf_step) & AMASK;
                            ACTIVE_R(7) = bf_count - bf_i;
                            break;
                            }
                        }
                    }
                if (!xlat_fault) {
                    ACTIVE_R(bf_r1) = (bf_addr1 + (int32)bf_count * bf_step) & AMASK;
                    ACTIVE_R(bf_r2) = (bf_addr2 + (int32)bf_count * bf_step) & AMASK;
                    ACTIVE_R(7) = 0;
                    set_indicators_byte_logic(bval1);    /* indicators from last byte */
                    }
                }
            else {
                /* FFD/FFN: fill with R1 low byte - page 8-61 */
                bval1 = ACTIVE_R(bf_r1) & BMASK;
                for (bf_i = 0; bf_i < bf_count; bf_i++) {
                    WriteB((bf_addr2 + (int32)bf_i * bf_step) & AMASK, bval1);
                    if (xlat_fault) {
                        ACTIVE_R(bf_r2) = (bf_addr2 + (int32)bf_i * bf_step) & AMASK;
                        ACTIVE_R(7) = bf_count - bf_i;
                        break;
                        }
                    }
                if (!xlat_fault) {
                    ACTIVE_R(bf_r2) = (bf_addr2 + (int32)bf_count * bf_step) & AMASK;
                    ACTIVE_R(7) = 0;
                    set_indicators_byte_logic(bval1);    /* indicators from fill byte */
                    }
                }
            }
        else {                                           /* Compare or Scan (op==2 or 3) */
            uint32 bf_matched = 0;
            uint8 bf_scan_byte = (bf_group == 1) ? (ACTIVE_R(bf_r1) & BMASK) : 0;

            for (bf_i = 0; bf_i < bf_count; bf_i++) {
                if (bf_group == 0) {                     /* CF: compare field bytes */
                    xlat_data_key = xlat_op1_key;        /* op1 uses OP1K — GA34-0152 p.5-7 */
                    bval1 = ReadB((bf_addr1 + (int32)bf_i * bf_step) & AMASK);
                    xlat_data_key = akr_key(ACTIVE_AKR, AKR_OP2K_SHIFT);  /* restore OP2K */
                    if (xlat_fault) {
                        ACTIVE_R(bf_r1) = (bf_addr1 + (int32)bf_i * bf_step) & AMASK;
                        ACTIVE_R(7) = bf_count - bf_i;
                        break;
                        }
                    }
                else                                     /* SF: scan with latched register byte */
                    bval1 = bf_scan_byte;
                bval2 = ReadB((bf_addr2 + (int32)bf_i * bf_step) & AMASK);
                if (xlat_fault) {
                    ACTIVE_R(bf_r2) = (bf_addr2 + (int32)bf_i * bf_step) & AMASK;
                    ACTIVE_R(7) = bf_count - bf_i;
                    break;
                    }

                /* byte subtract: op2 - op1 */
                bresult = (uint32)bval2 + (uint32)(~bval1 & BMASK) + 1;

                set_indicators_byte(bresult & BMASK,
                                   !((bresult >> 8) & 1),  /* carry = borrow per GA34-0152 */
                                   ((bval2 ^ bval1) & (bval2 ^ (bresult & BMASK)) & 0x80) != 0);

                /* Update addresses past this byte */
                if (bf_group == 0)
                    ACTIVE_R(bf_r1) = (bf_addr1 + (int32)(bf_i + 1) * bf_step) & AMASK;
                ACTIVE_R(bf_r2) = (bf_addr2 + (int32)(bf_i + 1) * bf_step) & AMASK;

                /* Check termination condition */
                if (bf_op == 3 && (bresult & BMASK) == 0) {  /* equal: stop on match */
                    bf_matched = 1;
                    break;
                    }
                if (bf_op == 2 && (bresult & BMASK) != 0) {  /* not-equal: stop on mismatch */
                    bf_matched = 1;
                    break;
                    }
                /* No match: decrement R7 */
                ACTIVE_R(7) = ACTIVE_R(7) - 1;
                }
            if (!bf_matched)
                ACTIVE_R(7) = 0;                         /* exhausted: R7=0 */
            }
        break;
        }

    case OP_FP:                                         /* Floating point - GA34-0152 chapter 7 */
        pc = exec_fp(inst_pc, inst, pc);
        break;

    default:                                            /* unimplemented opcode - program check */
        pc = program_check_dispatch(inst_pc, PSW_INVALID_FUNC,
            akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), inst_pc);
        break;
        }

    /* Check for translation fault from any data access during instruction.
       All program checks save the address of the failing instruction (inst_pc)
       in the LSB — GA34-0152 p.3-12: "The address of the failing instruction
       (IAR contents)."  The handler decides whether to retry or skip. */
    if (xlat_fault) {
        pc = program_check_dispatch(inst_pc, xlat_fault, xlat_data_key, xlat_fault_addr);
        xlat_fault = 0;
        }
    /* A branch to an odd address is not taken.  The saved IAR is the branch,
       and a link register keeps its new value - GA34-0152 pp.8-14, 8-15.
       SVC, LEX and SELB load a new IAR instead, and fail at the odd address. */
    else if ((pc & 1) && odd_vector == 0 && reason == SCPE_OK &&
             opcode != OP_SYSTEM && opcode != OP_PARAM)
        pc = program_check_dispatch(inst_pc, PSW_SPEC_CHK,
            akr_key(ACTIVE_AKR, AKR_ISK_SHIFT), pc);
    }

ACTIVE_IAR = pc;                                        /* save PC back */
con_display_sel = CON_SEL_IAR;                          /* GA34-0851 p.3-5: IAR displayed on entering stop */
con_display_level = current_level;                      /* display the interrupted level */
con_hex_buf = IAR[current_level];                       /* hex buffer shows IAR value */
/* Note: panel render happens in sim_vm_read where sim_is_running is FALSE,
   so LEDs correctly show STOP=on, RUN=off. */
return reason;
}

/* Examine memory */

t_stat cpu_ex(t_value *vptr, t_addr addr, UNIT *uptr, int32 sw)
{
if (addr >= MEMSIZE)
    return SCPE_NXM;
if (vptr != NULL)
    *vptr = M[addr];
return SCPE_OK;
}

/* Deposit to memory */

t_stat cpu_dep(t_value val, t_addr addr, UNIT *uptr, int32 sw)
{
if (addr >= MEMSIZE)
    return SCPE_NXM;
M[addr] = (uint8)(val & BMASK);
MC_CLEAR(addr);
return SCPE_OK;
}

/* CPU reset */

t_stat cpu_reset(DEVICE *dptr)
{
int32 i;

/* System reset per GA34-0851 pages 3-14/3-15.
   NOT affected by system reset: general registers (all levels),
   IARs (levels 1-3), AKRs (levels 1-3), main storage,
   console data buffer, segmentation registers, SOA register,
   clock, comparator. */

IAR[0] = 0;                                            /* IAR on level 0 = 0 */
AKR[0] = 0;                                            /* AKR on level 0 = 0 */
for (i = 0; i < NUM_LEVELS; i++)
    LSR[i] = 0;                                         /* all LSRs = 0 */
LSR[0] = LSR_SUPERVISOR | LSR_INPROCESS | LSR_SUMMARYMASK; /* L0: supervisor, in-process, summary mask on */
PSW = PSW & 0x0005;                                     /* retain bits 13 and 15, clear rest */
mask_reg = 0x0F;                                        /* interrupt mask = all levels enabled */
current_level = 0;
int_req = 0;
wait_state = 0;
xlat_fault = 0;
xlat_data_key = 0;
clk_enabled = 0;                                        /* clock class interrupts disabled */
clk_pending = 0;
trace_inhibit = 0;
arib_mode = 0;                                          /* ARIB mode off by reset - GA34-0851 p.1-30 */
con_sar = 0;                                            /* SAR = 0 */
con_ciar = 0;                                           /* CIAR = 0 */
con_hex_buf = 0;                                        /* clear hex accumulator */
con_display_sel = CON_SEL_IAR;                          /* display shows IAR on stop */
con_display_level = 0;                                  /* display level = 0 */
con_check = 0;                                          /* clear check indicator */
con_intr_req = 0;                                       /* drop any Console Interrupt request */
con_show_lights = 0;                                    /* back to showing the data buffer */
con_level_select = 0;                                   /* clear level select mode */
for (i = 0; i < DEVNO; i++) {
    dev_int[i].pending = 0;
    dev_int[i].level = 0;
    dev_int[i].cc = 0;
    dev_int[i].devaddr = 0;
    }
sim_brk_types = sim_brk_dflt = SWMASK('E');
sim_vm_cmd = series1_cmd;
/* Start clock tick timer — GA34-0152 p.132: continuously running */
sim_activate(&cpu_unit[1], CLK_TICK_INTERVAL);
return SCPE_OK;
}

/* Set memory size */

t_stat cpu_set_size(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
int32 mc = 0;
uint32 i;

if ((val <= 0) || ((uint32)val > MAXMEMSIZE))
    return SCPE_ARG;
for (i = val; i < MEMSIZE; i++)
    mc = mc | M[i];
if ((mc != 0) && (!get_yn("Really truncate memory [N]?", FALSE)))
    return SCPE_OK;
MEMSIZE = val;
for (i = MEMSIZE; i < MAXMEMSIZE; i++) {
    M[i] = 0;
    MC_CLEAR(i);
    }
return SCPE_OK;
}

/* Get the current panel display value based on display selector
   See GA34-0851 Chapter 3 for programmer console display sources */

uint16 con_get_display_value(void)
{
uint32 lv = con_display_level;

/* GA34-0851 p.3-5:
   Run/Wait state: data display shows console data buffer (con_data),
   unless SECON has written a message to the lights.  The Data Buffer key
   brings the buffer back.
   Stop state: shows the hex buffer, which reflects the selected
   register value (loaded when the register key was pressed) or
   whatever the operator has typed over it via hex keys. */

if (!sim_is_running) {
    /* Stop state: always show the hex buffer.  This is what the
       operator sees shifting as they type hex digits. */
    return con_hex_buf;
    }

/* Run/Wait state */
return con_show_lights ? con_lights : con_data;
}

/* Programmer console button action dispatcher.
   Shared between graphical panel (series1_panel.c) and future
   blinkenlights driver.  Implements GA34-0851 Chapter 3. */

void s1_console_action(int action)
{
int stopped = !sim_is_running;

/* Level select mode: next hex key 0-3 selects the display level.
   GA34-0851 p.3-16: "press Level Select key first, then 0, 1, 2, or 3" */
if (con_level_select && action >= CON_ACT_HEX0 &&
    action <= CON_ACT_HEX0 + 3) {
    con_display_level = action - CON_ACT_HEX0;
    con_level_select = 0;
    return;
    }
if (con_level_select && action != CON_ACT_LEVEL)
    con_level_select = 0;                               /* cancel level select on any other key */

switch (action) {

    /* --- Register / resource display selection (stop state only) ---
       GA34-0851 p.3-19: pressing a register key displays its contents.
       The value is also loaded into the hex buffer so that subsequent
       hex digit entry and Store operate on a copy. */

    case CON_ACT_PSW:
        if (stopped) {
            con_display_sel = CON_SEL_PSW;
            con_hex_buf = PSW;
            }
        break;
    case CON_ACT_OPREG:
        if (stopped) {
            con_display_sel = CON_SEL_OPREG;
            con_hex_buf = con_data;
            }
        break;
    case CON_ACT_CIAR:
        if (stopped) {
            con_display_sel = CON_SEL_CIAR;
            con_hex_buf = con_ciar;
            }
        break;
    case CON_ACT_SAR:
        if (stopped) {
            con_display_sel = CON_SEL_SAR;
            con_hex_buf = con_sar;
            }
        break;
    case CON_ACT_LSR:
        if (stopped) {
            con_display_sel = CON_SEL_LSR;
            con_hex_buf = LSR[con_display_level];
            }
        break;
    case CON_ACT_AKR:
        if (stopped) {
            con_display_sel = CON_SEL_AKR;
            con_hex_buf = AKR[con_display_level];
            }
        break;
    case CON_ACT_IAR:
        if (stopped) {
            con_display_sel = CON_SEL_IAR;
            con_hex_buf = IAR[con_display_level];
            }
        break;
    case CON_ACT_MAINSTG:
        /* GA34-0851 p.3-24: display memory at SAR, then SAR += 2 */
        if (stopped) {
            con_hex_buf = ReadW(con_sar & AMASK);
            con_display_sel = CON_SEL_MAINSTG;
            con_sar = (con_sar + 2) & AMASK;
            }
        break;
    case CON_ACT_DATABUF:
        con_show_lights = 0;
        con_display_sel = CON_SEL_DATABUF;
        con_hex_buf = con_data;
        break;
    case CON_ACT_SEG_REG:
        if (stopped)
            con_display_sel = CON_SEL_SEGREG;
        break;

    case CON_ACT_R0: case CON_ACT_R0 + 1:
    case CON_ACT_R0 + 2: case CON_ACT_R0 + 3:
    case CON_ACT_R0 + 4: case CON_ACT_R0 + 5:
    case CON_ACT_R0 + 6: case CON_ACT_R0 + 7:
        if (stopped) {
            con_display_sel = CON_SEL_R0 + (action - CON_ACT_R0);
            con_hex_buf = R[con_display_level][(action - CON_ACT_R0) & 7];
            }
        break;

    /* --- Hex data entry keys --- */

    case CON_ACT_HEX0: case CON_ACT_HEX0 + 1:
    case CON_ACT_HEX0 + 2: case CON_ACT_HEX0 + 3:
    case CON_ACT_HEX0 + 4: case CON_ACT_HEX0 + 5:
    case CON_ACT_HEX0 + 6: case CON_ACT_HEX0 + 7:
    case CON_ACT_HEX0 + 8: case CON_ACT_HEX0 + 9:
    case CON_ACT_HEX0 + 10: case CON_ACT_HEX0 + 11:
    case CON_ACT_HEX0 + 12: case CON_ACT_HEX0 + 13:
    case CON_ACT_HEX0 + 14: case CON_ACT_HEX0 + 15: {
        uint16 nibble = (uint16)(action - CON_ACT_HEX0);
        if (stopped) {
            /* GA34-0851 p.3-18: data shifts left through display */
            con_hex_buf = (con_hex_buf << 4) | nibble;
            }
        else {
            /* GA34-0851 p.3-5: in run/wait, hex keys modify the console data
               buffer, but only while the buffer is what is displayed */
            if (!con_show_lights)
                con_data = (con_data << 4) | nibble;
            }
        /* Clear check indicator on any key press in stop state */
        if (stopped)
            con_check = 0;
        break;
        }

    /* --- Store key (stop state only) --- */

    case CON_ACT_STORE:
        if (!stopped)
            break;
        {
        uint32 lv = con_display_level;
        switch (con_display_sel) {
            case CON_SEL_IAR:
                IAR[lv] = con_hex_buf;
                break;
            case CON_SEL_LSR:
                /* GA34-0851 p.3-4: only bits 8 (supervisor) and 11 (summary mask) storable */
                LSR[lv] = (LSR[lv] & ~(LSR_SUPERVISOR | LSR_SUMMARYMASK)) |
                           (con_hex_buf & (LSR_SUPERVISOR | LSR_SUMMARYMASK));
                break;
            case CON_SEL_AKR:
                AKR[lv] = con_hex_buf;
                break;
            case CON_SEL_SAR:
                con_sar = con_hex_buf & 0xFFFE;         /* GA34-0851 p.3-16: bit 15 cannot be set */
                break;
            case CON_SEL_PSW:
                /* GA34-0851 p.3-4: only bits 7 (4-bit key) and 14 (translator) storable */
                PSW = (PSW & ~(PSW_4BIT_KEY | PSW_TRANSLATOR)) |
                       (con_hex_buf & (PSW_4BIT_KEY | PSW_TRANSLATOR));
                break;
            case CON_SEL_MAINSTG:
                /* GA34-0851 p.3-27: store and auto-increment SAR by 2 */
                WriteW(con_sar & AMASK, con_hex_buf);
                con_sar = (con_sar + 2) & AMASK;
                break;
            case CON_SEL_SOA:
                con_soa_addr = con_hex_buf;
                break;
            default:
                if (con_display_sel >= CON_SEL_R0 &&
                    con_display_sel <= CON_SEL_R0 + 7)
                    R[lv][(con_display_sel - CON_SEL_R0) & 7] = con_hex_buf;
                break;
            }
        }
        break;

    /* --- Level select --- */

    case CON_ACT_LEVEL:
        /* GA34-0851 p.3-16: press Level Select, then hex 0-3 */
        if (stopped)
            con_level_select = 1;
        break;

    /* --- Toggle controls --- */

    case CON_ACT_STOP_ADDR:
        /* GA34-0851 p.3-9: toggle SOA mode.  Mutually exclusive with Instruct Step. */
        con_stop_on_addr ^= 1;
        if (con_stop_on_addr) {
            con_instruct_step = 0;                      /* mutual exclusion */
            if (stopped)
                con_display_sel = CON_SEL_SOA;          /* display SOA register for editing */
            }
        break;

    case CON_ACT_INST_STEP:
        /* GA34-0851 p.3-9: toggle instruction step.  Mutually exclusive with SOA.
           If in run/wait state, pressing causes stop. */
        con_instruct_step ^= 1;
        if (con_instruct_step) {
            con_stop_on_addr = 0;                       /* mutual exclusion */
            if (!stopped)
                con_stop_request = 1;                   /* enter stop state from run/wait */
            }
        break;

    case CON_ACT_CHK_RESTART:
        /* GA34-0851 p.3-12: toggle check restart.  Mutually exclusive with Stop On Error. */
        con_check_restart ^= 1;
        if (con_check_restart)
            con_stop_on_error = 0;                      /* mutual exclusion */
        break;

    case CON_ACT_STOP_ERROR:
        /* GA34-0851 p.3-12: toggle stop on error.  Mutually exclusive with Check Restart. */
        con_stop_on_error ^= 1;
        if (con_stop_on_error)
            con_check_restart = 0;                      /* mutual exclusion */
        break;

    /* --- Action buttons --- */

    case CON_ACT_LOAD:
        /* GA34-0851 p.3-2: Load = system reset + IPL + start execution.
           Deferred via con_ipl_pending because this may be called from
           the SDL event thread while the CPU loop is running.  The
           sim_vm_read hook or CPU loop picks it up safely. */
        con_check = 0;                                  /* Load clears check condition */
        con_ipl_pending = con_ipl_source + 1;           /* 1=primary, 2=alternate */
        if (!stopped)
            con_stop_request = 1;                       /* stop first if running */
        break;

    case CON_ACT_START:
        /* GA34-0851 p.3-15: effective in stop state only */
        if (stopped)
            con_start_request = 1;
        break;

    case CON_ACT_STOP_BTN:
        /* GA34-0851 p.3-9: pressing Stop while already stopped restores
           IAR to value at stop entry and reselects original level. */
        if (stopped) {
            con_display_sel = CON_SEL_IAR;
            }
        else {
            con_stop_request = 1;
            }
        break;

    case CON_ACT_RESET:
        con_check = 0;                                  /* Reset clears check condition */
        cpu_reset(&cpu_dev);
        break;

    case CON_ACT_CHECK:
        /* GA34-0851 p.3-6: pressing Check in stop clears the indicator
           (but not the underlying condition — that requires Reset or Load) */
        if (stopped)
            con_check = 0;
        break;

    case CON_ACT_LOCK:
        /* Not yet implemented — placeholder for future lock/unlock */
        break;

    case CON_ACT_CON_INTR:
        /* GA34-0851 p.3-15: no effect in stop/load state.
           In run/wait with summary mask enabled, triggers console class interrupt. */
        if (!stopped)
            con_intr_req = 1;
        break;

    /* --- Switches --- */

    case CON_ACT_IPL_SOURCE:
        con_ipl_source ^= 1;
        break;

    case CON_ACT_MODE:
        con_mode = (con_mode + 1) % 3;
        break;

    default:
        break;
    }
}

/* Set console mode: DIAGNOSTIC, NORMAL, AUTO */

t_stat s1_set_mode(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
if (cptr == NULL)
    return SCPE_ARG;
if (strcmp(cptr, "DIAGNOSTIC") == 0)
    con_mode = CON_MODE_DIAG;
else if (strcmp(cptr, "NORMAL") == 0)
    con_mode = CON_MODE_NORMAL;
else if (strcmp(cptr, "AUTO") == 0)
    con_mode = CON_MODE_AUTO;
else
    return SCPE_ARG;
return SCPE_OK;
}

t_stat s1_show_mode(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
static const char *modes[] = { "AUTO", "NORMAL", "DIAGNOSTIC" };

if (con_mode <= CON_MODE_DIAG)
    fprintf(st, "MODE=%s", modes[con_mode]);
else
    fprintf(st, "MODE=UNKNOWN");
return SCPE_OK;
}

/* Set IPL source: PRIMARY, ALTERNATE */

t_stat s1_set_iplsource(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
if (cptr == NULL)
    return SCPE_ARG;
if (strcmp(cptr, "PRIMARY") == 0)
    con_ipl_source = 0;
else if (strcmp(cptr, "ALTERNATE") == 0)
    con_ipl_source = 1;
else
    return SCPE_ARG;
return SCPE_OK;
}

t_stat s1_show_iplsource(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
fprintf(st, "IPLSOURCE=%s", con_ipl_source ? "ALTERNATE" : "PRIMARY");
return SCPE_OK;
}

/* Set IPL device: SET CPU IPLPRIMARY=DK0 / SET CPU IPLALTERNATE=DK1
   val = 0 for primary, 1 for alternate */

t_stat s1_set_ipl(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
if (cptr == NULL || *cptr == 0)
    return SCPE_ARG;
if (val < 0 || val > 1)
    return SCPE_ARG;
strncpy(ipl_devname[val], cptr, sizeof(ipl_devname[0]) - 1);
ipl_devname[val][sizeof(ipl_devname[0]) - 1] = 0;
return SCPE_OK;
}

t_stat s1_show_ipl(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
const char *label = (val == 0) ? "IPLPRIMARY" : "IPLALTERNATE";

if (ipl_devname[val][0])
    fprintf(st, "%s=%s", label, ipl_devname[val]);
else
    fprintf(st, "%s=NONE", label);
return SCPE_OK;
}

/* Return the configured IPL device name for the given source (0=primary, 1=alternate).
   Returns NULL if no device is configured. */

const char *s1_get_ipl_device(uint32 source)
{
if (source > 1 || ipl_devname[source][0] == 0)
    return NULL;
return ipl_devname[source];
}

/* IPL (Initial Program Load) — GA34-0152 pages 2-33, 2-34
   Resolves the configured IPL device name and calls its boot routine.
   source: 0=primary, 1=alternate (from con_ipl_source) */

extern DEVICE *sim_devices[];

t_stat s1_ipl(uint32 source)
{
char *devname;
char dname[32], *cp;
DEVICE *dptr;
int32 unitno;
uint32 i;

if (source > 1)
    return SCPE_ARG;
devname = ipl_devname[source];
if (devname[0] == 0)
    return sim_messagef(SCPE_ARG, "No IPL %s device configured\n",
                       source ? "alternate" : "primary");

/* Parse "DEVn" into device name + unit number */
strncpy(dname, devname, sizeof(dname) - 1);
dname[sizeof(dname) - 1] = 0;
/* Find trailing digit(s) for unit number */
cp = dname + strlen(dname);
while (cp > dname && isdigit(*(cp - 1)))
    cp--;
unitno = 0;
if (*cp) {
    unitno = atoi(cp);
    *cp = 0;                                            /* truncate to device name only */
    }

/* Find the device */
dptr = NULL;
for (i = 0; sim_devices[i] != NULL; i++) {
    if (strcmp(sim_devices[i]->name, dname) == 0) {
        dptr = sim_devices[i];
        break;
        }
    }
if (dptr == NULL)
    return sim_messagef(SCPE_ARG, "IPL device '%s' not found\n", devname);
if (dptr->boot == NULL)
    return sim_messagef(SCPE_ARG, "Device '%s' does not support boot\n", dname);
if (unitno < 0 || unitno >= (int32)dptr->numunits)
    return sim_messagef(SCPE_ARG, "Invalid unit number %d for device '%s'\n",
                       unitno, dname);

con_loading = 1;
{
t_stat rc = dptr->boot(unitno, dptr);
con_loading = 0;
return rc;
}
}
