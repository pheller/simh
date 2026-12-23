/* series1_sys.c: IBM Series/1 simulator interface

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
*/

#include "series1_defs.h"

/* These are not declared in series1_defs.h */
extern DEVICE cpu_dev;
extern DEVICE tty_dev;
extern DEVICE ds_dev;
extern DEVICE lpt_dev;
extern DEVICE acca_dev;
extern DEVICE mt_dev;
extern DEVICE sl_dev;
extern DEVICE mfa_dev;
extern UNIT cpu_unit;
extern REG cpu_reg[];
extern uint8 M[];
extern uint16 seg_reg[];

/* DUMPMEM command - write raw memory to a binary file */

t_stat series1_dumpmem(int32 flag, CONST char *cptr)
{
FILE *f;

if ((cptr == NULL) || (*cptr == 0))
    return SCPE_2FARG;
f = fopen(cptr, "wb");
if (f == NULL)
    return SCPE_OPENERR;
if (fwrite(M, 1, cpu_unit.capac, f) != (size_t)cpu_unit.capac) {
    fclose(f);
    return sim_messagef(SCPE_IOERR, "Write error during DUMPMEM\n");
    }
fclose(f);
sim_printf("Wrote %u bytes to %s\n", (uint32)cpu_unit.capac, cptr);
return SCPE_OK;
}

/* XLAT command - translate a virtual address through the segment registers */

t_stat series1_xlat(int32 flag, CONST char *cptr)
{
uint32 key, addr, pa, seg, off, idx;
uint16 sr, val;
t_stat r;
char gbuf[CBUFSIZE];

if ((cptr == NULL) || (*cptr == 0))
    return SCPE_2FARG;
cptr = get_glyph(cptr, gbuf, 0);
key = (uint32)get_uint(gbuf, 16, 0x1F, &r);
if (r != SCPE_OK) {
    sim_printf("Invalid key (0-1F)\n");
    return r;
    }
if (*cptr == 0) {
    sim_printf("Usage: xlat <key> <addr>\n");
    return SCPE_2FARG;
    }
cptr = get_glyph(cptr, gbuf, 0);
addr = (uint32)get_uint(gbuf, 16, 0xFFFF, &r);
if (r != SCPE_OK) {
    sim_printf("Invalid address (0-FFFF)\n");
    return r;
    }

if (!(PSW & 0x0002)) {                                 /* translator disabled? */
    val = (uint16)((M[addr & 0xFFFF] << 8) | M[(addr + 1) & 0xFFFF]);
    sim_printf("Virtual 0x%04X key=%X -> translator OFF -> physical 0x%04X: %04X\n",
               addr, key, addr, val);
    return SCPE_OK;
    }

seg = (addr >> 11) & 0x1F;
off = addr & 0x07FF;
idx = key * 32 + seg;
if (idx >= SEG_IO_BASE) {
    sim_printf("Segment register index %u out of range\n", idx);
    return SCPE_ARG;
    }
sr = seg_reg[idx];
if (!(sr & 0x0004)) {                                  /* SEG_VALID */
    sim_printf("Virtual 0x%04X key=%X -> seg[%u]=0x%04X -> INVALID (valid bit clear)\n",
               addr, key, idx, sr);
    return SCPE_OK;
    }
pa = ((uint32)(sr & 0xFFF8) << 8) | off;               /* SEG_PHYS_MASK */
if (pa < cpu_unit.capac)
    val = (uint16)((M[pa] << 8) | M[pa + 1]);
else
    val = 0xDEAD;
sim_printf("Virtual 0x%04X key=%X -> seg[%u]=0x%04X -> physical 0x%05X: %04X\n",
           addr, key, idx, sr, pa, val);
return SCPE_OK;
}

/* IPL command: boot from configured IPL source.
   Usage: IPL              — boot from current IPL source (primary or alternate)
          IPL PRIMARY      — boot from primary IPL device
          IPL ALTERNATE    — boot from alternate IPL device
   Sets mode to AUTO when used from an ini file. */

static t_stat series1_ipl_cmd(int32 flag, CONST char *cptr)
{
const char *devname;
uint32 source = con_ipl_source;                         /* default: current switch position */
char gbuf[CBUFSIZE];

if (cptr && *cptr) {
    cptr = get_glyph(cptr, gbuf, 0);
    if (strcmp(gbuf, "PRIMARY") == 0)
        source = 0;
    else if (strcmp(gbuf, "ALTERNATE") == 0)
        source = 1;
    else
        return sim_messagef(SCPE_ARG, "Usage: IPL {PRIMARY|ALTERNATE}\n");
    }

devname = s1_get_ipl_device(source);
if (devname == NULL)
    return sim_messagef(SCPE_ARG, "No IPL %s device configured\n",
                        source ? "alternate" : "primary");

return run_cmd(RU_BOOT, devname);
}

/* CONINT command: press the Console Interrupt key.  The key does nothing while
   the processor is stopped, so the request applies when execution resumes. */

static t_stat series1_conint_cmd(int32 flag, CONST char *cptr)
{
if (cptr && *cptr)
    return SCPE_2MARG;
con_intr_req = 1;
return SCPE_OK;
}

CTAB series1_cmd[] = {
    { "DUMPMEM", &series1_dumpmem, 0,
      "du{mpmem} <file>    Write raw memory contents to binary file\n" },
    { "XLAT", &series1_xlat, 0,
      "xl{at} <key> <addr> Translate virtual address through segment registers\n" },
    { "IPL", &series1_ipl_cmd, 0,
      "ipl {primary|alternate}  Boot from configured IPL device\n" },
    { "CONINT", &series1_conint_cmd, 0,
      "conint              Press Console Interrupt as execution resumes\n" },
    { NULL }
    };

/* SCP data structures

   sim_name             simulator name string
   sim_PC               pointer to saved PC register descriptor
   sim_emax             maximum number of words for examine/deposit
   sim_devices          array of pointers to simulated devices
   sim_stop_messages    array of pointers to stop messages
*/

char sim_name[] = "IBM Series/1";

REG *sim_PC = &cpu_reg[0];                              /* IAR is the PC */

int32 sim_emax = 6;                                     /* max bytes in instruction
                                                           (3 words × 2 bytes = 6) */

DEVICE *sim_devices[] = {
    &cpu_dev,
    &tty_dev,
    &ds_dev,
    &lpt_dev,
    &mt_dev,
    &sl_dev,
    &acca_dev,
    &mfa_dev,
    &dk_dev,
    &hd_dev,
    NULL
    };

const char *sim_stop_messages[SCPE_BASE] = {
    "Unknown error",
    "STOP instruction",
    "Breakpoint",
    "Unimplemented opcode",
    "Odd address fault",
    "I/O error",
    "Stop-on-address"
    };

/* Binary loader

   For now, a simple raw binary loader: reads bytes sequentially into memory
   starting at the specified address (default 0).
*/

t_stat sim_load(FILE *fileref, CONST char *cptr, CONST char *fnam, int flag)
{
t_addr addr;
int32 c;
t_stat r;
char gbuf[CBUFSIZE];

if (flag != 0)                                          /* dump not supported */
    return SCPE_NOFNC;

if (*cptr != 0) {                                       /* address specified? */
    cptr = get_glyph(cptr, gbuf, 0);
    addr = (t_addr)get_uint(gbuf, 16, AMASK, &r);
    if (r != SCPE_OK)
        return r;
    }
else addr = 0;                                          /* default to 0 */

while ((c = getc(fileref)) != EOF) {
    if (addr >= MAXMEMSIZE)
        return SCPE_NXM;
    M[addr] = (uint8)(c & BMASK);
    MC_CLEAR(addr);
    addr++;
    }
return SCPE_OK;
}

/* Instruction disassembler — mnemonic lookup tables
   See GA34-0152 Appendix A for opcode map */

#define VAL_W(v,i) (((v)[(i)] << 8) | (v)[(i)+1])

static const char *rr_mnemonics[16] = {
    "RBTW", "OW", "SCY", "XW", "MVW", "CW", "CMR", "IR",
    "AW", "AWCY", "SW", "SWCY", "ACY", "VR", "CPLSR", "SEIND"
    };

static const char *shift_mnemonics[8] = {
    "SLC", "SLL", "SRL", "SRA", "SLCD", "SLLD", "SRLD", "SRAD"
    };

static const char *bf_mnemonics[16] = {
    "MVFD", NULL, "CFNED", "CFED", "MVFN", NULL, "CFNEN", "CFEN",
    "FFD", NULL, "SFNED", "SFED", "FFN", NULL, "SFNEN", "SFEN"
    };

static const char *cc_names[8] = {
    "Z", "P", "N", "E", "arLT", "arLE", "lgLE", "C"
    };

static const char *bl_mnemonics[16] = {
    "BC", "BNC", "B", "BAL", "BCC", "BNCC", "BOV", "BNOV",
    "MVW", "OW", "RBTW", "XW", "IO", "MVW", "AW", "SW"
    };

static const char *ri_mnemonics[32] = {
    "NWI", "AWI", "SWI", "OWI", "RBTWI", "XWI", "CWI", "TWI",
    NULL, NULL, NULL, NULL, NULL, NULL, "ARIBON", "ARIB",
    "SECON", NULL, "SEAKR", NULL, "SECLK", "SECMP", NULL, NULL,
    "CPCON", "CPCL", "CPAKR", NULL, "CPCLK", "CPCMP", NULL, NULL
    };

static const char *param_mnemonics[7] = {
    "SVC", "LEX", "EN", "DIS", "STOP", "DIAG", "IOPK"
    };

static const char *sys_mnemonics[16] = {
    "SEIMR", "SESR", "SEAKR", "SEFLB", "SESK", NULL, "SELB", NULL,
    "CPIMR", "CPSR", "CPAKR", "CPFLB", "CPSK", "CPIPF", "CPLB", "CPPSR"
    };

static const char *fp_mnemonics[16] = {                 /* storage format */
    "FA", "FAD", "FS", "FSD", "FM", "FMD", "FD", "FDD",
    "FMVC", "FMVCD", "FMV", "FMVD", "FMVC", "FMVCD", "FMV", "FMVD"
    };

static const char *fp_reg_mnemonics[16] = {             /* register format */
    "FA", "FAD", "FS", "FSD", "FM", "FMD", "FD", "FDD",
    "FMV", "FMVD", "FC", "FCD", NULL, NULL, NULL, NULL
    };

static const char *si_mnemonics[16] = {
    "MVWI", NULL, NULL, NULL, "MVA", NULL, NULL, NULL,
    "STM", "AWI", "LMB", "TWI", "OWI", "RBTWI", "SWI", "CWI"
    };

static const char *rs_byte_ops[8] = {
    "MVB", "OB", "RBTB", "XB", "CB", "MVBZ", "AB", "SB"
    };

static const char *rs_word_ops[8] = {
    "MVW", "OW", "RBTW", "XW", "CW", "MVZ", "AW", "SW"
    };

static const char *rs_dword_ops[8] = {
    "MVD", "OD", "RBTD", "XD", "CD", "MVDZ", "AD", "SD"
    };

static const char *ppmd_mnemonics[12] = {
    "PSB", "MB", "DB", "PB", "PSW", "MW", "DW", "PW",
    "PSD", "MD", "DD", "PD"
    };

static const char *tbt_suffixes[4] = { "", "S", "R", "I" };

static const char *ss_byte_ops[4] = { "MVB", "OB", "RBTB", "CB" };
static const char *ss_word_ops[4] = { "MVW", "OW", "RBTW", "CW" };
static const char *ss_dword_ops[4] = { "MVD", "OD", "RBTD", "CD" };
static const char *ss_arith_ops[4] = { "AW", "SW", "AD", "SD" };

/* Format RS/System/StorImm/PPMD effective address into buffer.
   Returns 1 if an appended address word was consumed, 0 otherwise. */

static int fmt_ea(char *buf, uint32 rb, uint32 am, uint16 addr_word)
{
switch (am) {
    case AM_DIRECT:
        sprintf(buf, "(R%u)", rb);
        return 0;
    case AM_POSTINCR:
        sprintf(buf, "(R%u)+", rb);
        return 0;
    case AM_EXTENDED:
        if (rb == 0)
            sprintf(buf, "0x%04X", addr_word);
        else
            sprintf(buf, "0x%04X(R%u)", addr_word, rb);
        return 1;
    case AM_INDIRECT:
        if (rb == 0)
            sprintf(buf, "@0x%04X", addr_word);
        else
            sprintf(buf, "@0x%04X(R%u)", addr_word, rb);
        return 1;
    }
return 0;
}

/* Format Branch Long effective address into buffer */

static void fmt_bl_ea(char *buf, uint16 addr_field, uint32 r2, int indirect)
{
if (indirect) {
    if (r2 == 0)
        sprintf(buf, "@0x%04X", addr_field);
    else
        sprintf(buf, "@0x%04X(R%u)", addr_field, r2);
    }
else {
    if (r2 == 0)
        sprintf(buf, "0x%04X", addr_field);
    else
        sprintf(buf, "0x%04X(R%u)", addr_field, r2);
    }
}

/* Disassemble one instruction starting at addr from val[].
   Returns -(nbytes-1): -1 for 2-byte, -3 for 4-byte, -5 for 6-byte. */

/* Disassemble one instruction into a string buffer.
   Core disassembly logic — writes to buf via snprintf, no FILE* or fprintf.
   Returns -(total_bytes - 1) per SIMH convention.
   addr = instruction address; val = byte array (big-endian, up to 6 bytes). */

static t_stat disasm_one_str(char *buf, size_t len, t_addr addr, t_value *val)
{
uint16 inst = (uint16)VAL_W(val, 0);
uint32 opcode = OPCODE(inst);
uint32 r1 = INST_R1(inst);
uint32 r2 = INST_R2(inst);
uint32 func, rb, am;
int32 disp;
uint16 target;
char ea_buf[64];
int extra_words = 0;                                    /* additional 16-bit words consumed */

#define EMIT(...) snprintf(buf, len, __VA_ARGS__)

switch (opcode) {

    case OP_ABI:                                        /* ABI R,imm8 */
        EMIT("ABI R%u,0x%02X", r1, INST_WD(inst));
        break;

    case OP_MVBI:                                       /* MVBI R,imm8 */
        EMIT("MVBI R%u,0x%02X", r1, INST_WD(inst));
        break;

    case OP_JC:                                         /* JC cc,target */
        disp = (int32)(INST_WD(inst));
        if (disp & 0x80) disp -= 256;
        target = (uint16)((addr + 2 + (disp << 1)) & AMASK);
        EMIT("JC %s,0x%04X", cc_names[r1], target);
        break;

    case OP_JNC:                                        /* JNC cc,target */
        disp = (int32)(INST_WD(inst));
        if (disp & 0x80) disp -= 256;
        target = (uint16)((addr + 2 + (disp << 1)) & AMASK);
        EMIT("JNC %s,0x%04X", cc_names[r1], target);
        break;

    case OP_FP:                                         /* Floating point */
        func = inst & 0x0F;
        if (inst & 0x0400) {                            /* register to register */
            if (fp_reg_mnemonics[func])
                EMIT("%s FR%u,FR%u", fp_reg_mnemonics[func],
                    (inst >> 8) & 3, (inst >> 6) & 3);
            else
                EMIT("DW 0x%04X", inst);
            break;
            }
        extra_words = fmt_ea(ea_buf, RS_RB(inst), RS_AM(inst), (uint16)VAL_W(val, 2));
        if (func >= 0x0C)                               /* register to storage */
            EMIT("%s FR%u,%s", fp_mnemonics[func], (inst >> 8) & 3, ea_buf);
        else
            EMIT("%s %s,FR%u", fp_mnemonics[func], ea_buf, (inst >> 8) & 3);
        break;

    case OP_BYTEFIELD: {                                /* Byte field ops */
        uint32 bf_ind = INST_GRP(inst);
        func = INST_FUNC(inst);
        if (bf_mnemonics[func])
            EMIT("%s R%u,R%u%s", bf_mnemonics[func], r1, r2,
                 bf_ind ? ",I" : "");
        else
            EMIT("DW 0x%04X", inst);
        break;
        }

    case OP_SHIFT_IMM: {                                /* Shift immediate */
        uint32 count = SHIFT_COUNT(inst);
        func = SHIFT_FUNC(inst);
        EMIT("%s R%u,%u", shift_mnemonics[func], r1, count);
        break;
        }

    case OP_STOR_IMM: {                                 /* Storage Immediate */
        uint16 addr_word = (uint16)VAL_W(val, 2);
        uint16 imm_word;
        int addr_consumed;

        func = SI_FUNC(inst);
        rb = SI_RB(inst);
        am = SI_AM(inst);

        if (si_mnemonics[func] == NULL) {
            EMIT("DW 0x%04X", inst);
            break;
            }

        addr_consumed = fmt_ea(ea_buf, rb, am, addr_word);
        extra_words += addr_consumed;

        if (func == SI_MVA) {                           /* MVA: no immediate word */
            EMIT("MVA R%u,%s", SI_R(inst), ea_buf);
            }
        else if (func == SI_LMB) {                      /* LMB: no immediate word */
            EMIT("LMB R%u,%s", SI_R(inst), ea_buf);
            }
        else {                                          /* all others have imm16 */
            imm_word = (uint16)VAL_W(val, 2 + addr_consumed * 2);
            extra_words++;
            EMIT("%s %s,0x%04X", si_mnemonics[func], ea_buf, imm_word);
            }
        break;
        }

    case OP_TBT: {                                      /* TBT / TBTS / TBTR / TBTI */
        func = TBT_FUNC(inst);
        EMIT("TBT%s R%u,%u", tbt_suffixes[func], r1, TBT_DISP(inst));
        break;
        }

    case OP_J:                                          /* J / NOP / BXS */
        if (r1 == 0) {
            disp = (int32)(INST_WD(inst));
            if (disp & 0x80) disp -= 256;
            if (disp == 0)
                EMIT("NOP");
            else {
                target = (uint16)((addr + 2 + (disp << 1)) & AMASK);
                EMIT("J 0x%04X", target);
                }
            }
        else {
            disp = (int32)(INST_WD(inst));
            if (disp & 0x80) disp -= 256;
            disp <<= 1;                                /* word to byte displacement */
            if (disp >= 0)
                EMIT("BXS R%u,+0x%X", r1, disp);
            else
                EMIT("BXS R%u,-0x%X", r1, -disp);
            }
        break;

    case OP_SYSTEM: {                                   /* System instructions */
        uint16 addr_word = (uint16)VAL_W(val, 2);
        int addr_consumed;

        func = RS_FUNC(inst);
        rb = RS_RB(inst);
        am = RS_AM(inst);

        if (sys_mnemonics[func] == NULL) {
            EMIT("DW 0x%04X", inst);
            break;
            }

        addr_consumed = fmt_ea(ea_buf, rb, am, addr_word);
        extra_words += addr_consumed;

        EMIT("%s R%u,%s", sys_mnemonics[func], r1, ea_buf);
        break;
        }

    case OP_PARAM: {                                    /* Parametric instructions */
        func = r1;                                      /* bits 5-7 = function */
        if (func < 7 && param_mnemonics[func]) {
            uint32 p = inst & 0xFF;                     /* bits 8-15: parameter byte */
            if (func == PF_EN || func == PF_DIS) {
                /* EN/DIS: decode parameter bits */
                char params[32];
                snprintf(params, sizeof(params), "%s%s%s%s",
                         (p & PF_PROT)    ? " PROT"  : "",
                         (p & PF_EQUATE)  ? " EQ"    : "",
                         (p & PF_TRANS)   ? " TRANS"  : "",
                         (p & PF_SUMMASK) ? " SM"    : "");
                if (params[0])
                    EMIT("%s%s", param_mnemonics[func], params);
                else
                    EMIT("%s 0x%02X", param_mnemonics[func], p);
                }
            else if (func == PF_DIAG && (p & 0xC5) == 0x80) { /* local storage: 2 more words */
                EMIT("DIAG 0x%02X,0x%04X,0x%04X", p,
                     (uint16)VAL_W(val, 2), (uint16)VAL_W(val, 4));
                extra_words = 2;
                }
            else
                EMIT("%s 0x%02X", param_mnemonics[func], p);
            }
        else
            EMIT("DW 0x%04X", inst);
        break;
        }

    case OP_BRANCH_LONG: {                              /* Branch Long (2-word) */
        uint16 addr_field = (uint16)VAL_W(val, 2);
        uint32 r2_bl = INST_R2(inst);
        int indirect = INST_GRP(inst);

        func = INST_FUNC(inst);
        extra_words = 1;

        fmt_bl_ea(ea_buf, addr_field, r2_bl, indirect);

        switch (func) {
        case BL_BC:                                     /* BC cc,ea */
            EMIT("BC %s,%s", cc_names[r1], ea_buf);
            break;
        case BL_BNC:                                    /* BNC cc,ea */
            EMIT("BNC %s,%s", cc_names[r1], ea_buf);
            break;
        case BL_B:                                      /* B ea */
            EMIT("B %s", ea_buf);
            break;
        case BL_BAL:                                    /* BAL R,ea */
            EMIT("BAL R%u,%s", r1, ea_buf);
            break;
        case BL_BCC:                                    /* BCC cc,ea */
            EMIT("BCC %u,%s", r1, ea_buf);
            break;
        case BL_BNCC:                                   /* BNCC cc,ea */
            EMIT("BNCC %u,%s", r1, ea_buf);
            break;
        case BL_BOV:                                    /* BOV ea */
            EMIT("BOV %s", ea_buf);
            break;
        case BL_BNOV:                                   /* BNOV ea */
            EMIT("BNOV %s", ea_buf);
            break;
        case BL_IO:                                     /* IO ea */
            EMIT("IO %s", ea_buf);
            break;
        case BL_MVW_LD:                                 /* MVW R,ea (load) */
            EMIT("MVW R%u,%s", r1, ea_buf);
            break;
        case BL_MVW_ST:                                 /* MVW ea,R (store) */
            EMIT("MVW %s,R%u", ea_buf, r1);
            break;
        case BL_OW:                                     /* OW R,ea */
            EMIT("OW R%u,%s", r1, ea_buf);
            break;
        case BL_RBTW:                                   /* RBTW R,ea */
            EMIT("RBTW R%u,%s", r1, ea_buf);
            break;
        case BL_XW:                                     /* XW R,ea */
            EMIT("XW R%u,%s", r1, ea_buf);
            break;
        case BL_AW:                                     /* AW R,ea */
            EMIT("AW R%u,%s", r1, ea_buf);
            break;
        case BL_SW:                                     /* SW R,ea */
            EMIT("SW R%u,%s", r1, ea_buf);
            break;
        default:
            EMIT("BL? func=%X %s", func, ea_buf);
            break;
            }
        break;
        }

    case OP_RR:                                         /* Register/Register */
        if (INST_GRP(inst) == 0) {                      /* group 0: RR ops */
            func = INST_FUNC(inst);
            EMIT("%s R%u,R%u", rr_mnemonics[func], r1, r2);
            }
        else {                                          /* group 1: shift by register */
            func = INST_FUNC(inst);
            if (func == RSF_SLT || func == RSF_SLTD)
                EMIT("%s R%u,R%u", (func == RSF_SLT) ? "SLT" : "SLTD", r1, r2);
            else if (func > SF_SRAD)
                EMIT("DW 0x%04X", inst);
            else
                EMIT("%s R%u,R%u", shift_mnemonics[func], r1, r2);
            }
        break;

    case OP_RR_IMM: {                                   /* Register Immediate Long */
        func = RI_FUNC(inst);
        if (func == RI_ARIB) {                          /* ARIB: 3-word instruction */
            uint16 imm = (uint16)VAL_W(val, 2);
            uint16 tbladdr = (uint16)VAL_W(val, 4);
            extra_words = 2;
            EMIT("ARIB D1=0x%02X,D2=0x%02X,TBL=0x%04X",
                 (imm >> 8) & 0xFF, imm & 0xFF, tbladdr);
            }
        else if (func == RI_ARIBON) {                   /* ARIBON/ARIBOFF: 2-word */
            uint16 imm = (uint16)VAL_W(val, 2);
            extra_words = 1;
            EMIT("%s", (imm & 1) ? "ARIBON" : "ARIBOFF");
            }
        else if (func < 0x10) {                         /* immediate operand form */
            uint16 imm = (uint16)VAL_W(val, 2);
            extra_words = 1;
            if (ri_mnemonics[func]) {
                if (r1 == r2)
                    EMIT("%s R%u,0x%04X", ri_mnemonics[func], r2, imm);
                else
                    EMIT("%s R%u,R%u,0x%04X", ri_mnemonics[func], r1, r2, imm);
                }
            else
                EMIT("DW 0x%04X", inst);
            }
        else {                                          /* register form (no imm word) */
            if (ri_mnemonics[func])
                EMIT("%s R%u,R%u", ri_mnemonics[func], r1, r2);
            else
                EMIT("DW 0x%04X", inst);
            }
        break;
        }

    case OP_SS_BYTE:
    case OP_SS_WORD:
    case OP_SS_DWORD:
    case OP_SS_ARITH: {                                 /* SS format instructions */
        uint32 rb1 = SS_RB1(inst);
        uint32 rb2_ss = SS_RB2(inst);
        uint32 am1 = SS_AM1(inst);
        uint32 am2 = SS_AM2(inst);
        uint32 ss_func = SS_FUNC(inst);
        char ea1_buf[64], ea2_buf[64];
        const char *mnem;
        int consumed1, consumed2;
        uint16 aw1, aw2;

        /* First appended word is for AM1/op1 (GA34-0152 p. 2-28), second for AM2/op2 */
        consumed1 = (am1 >= AM_EXTENDED) ? 1 : 0;
        consumed2 = (am2 >= AM_EXTENDED) ? 1 : 0;
        aw1 = (uint16)VAL_W(val, 2);
        aw2 = (uint16)VAL_W(val, 2 + consumed1 * 2);

        fmt_ea(ea2_buf, rb2_ss, am2, aw2);
        fmt_ea(ea1_buf, rb1, am1, aw1);
        extra_words = consumed1 + consumed2;

        if (opcode == OP_SS_BYTE)
            mnem = ss_byte_ops[ss_func];
        else if (opcode == OP_SS_WORD)
            mnem = ss_word_ops[ss_func];
        else if (opcode == OP_SS_DWORD)
            mnem = ss_dword_ops[ss_func];
        else
            mnem = ss_arith_ops[ss_func];

        EMIT("%s %s,%s", mnem, ea1_buf, ea2_buf);
        break;
        }

    case OP_JAL:                                        /* JAL R,target */
        disp = (int32)(INST_WD(inst));
        if (disp & 0x80) disp -= 256;
        target = (uint16)((addr + 2 + (disp << 1)) & AMASK);
        EMIT("JAL R%u,0x%04X", r1, target);
        break;

    case OP_JCT:                                        /* JCT R,target */
        disp = (int32)(INST_WD(inst));
        if (disp & 0x80) disp -= 256;
        target = (uint16)((addr + 2 + (disp << 1)) & AMASK);
        EMIT("JCT R%u,0x%04X", r1, target);
        break;

    case OP_BALS:                                       /* BALS R,target */
        disp = (int32)(INST_WD(inst));
        if (disp & 0x80) disp -= 256;
        target = (uint16)((addr + 2 + (disp << 1)) & AMASK);
        EMIT("BALS R%u,0x%04X", r1, target);
        break;

    case OP_MVWS_ST:                                    /* MVWS store */
    case OP_MVWS_LD: {                                  /* MVWS load */
        uint32 mvws_rb = MVWS_RB(inst);
        int mvws_ind = MVWS_IND(inst);
        uint32 wd = MVWS_WD(inst);
        if (mvws_ind)
            EMIT("MVWS R%u,@0x%02X(R%u)", r1, wd * 2, mvws_rb);
        else
            EMIT("MVWS R%u,0x%02X(R%u)", r1, wd * 2, mvws_rb);
        break;
        }

    case OP_RS_BYTE: {                                  /* RS byte operations */
        uint16 addr_word = (uint16)VAL_W(val, 2);
        int addr_consumed;
        uint32 rs_func, op, dir;
        const char *mnem;

        rs_func = RS_FUNC(inst);
        rb = RS_RB(inst);
        am = RS_AM(inst);
        op = RS_OP(rs_func);
        dir = RS_DIR(rs_func);

        mnem = rs_byte_ops[op];
        if (mnem == NULL) {
            EMIT("DW 0x%04X", inst);
            break;
            }

        addr_consumed = fmt_ea(ea_buf, rb, am, addr_word);
        extra_words += addr_consumed;

        if (dir == 0)                                   /* load: R = op(R, M[EA]) */
            EMIT("%s R%u,%s", mnem, r1, ea_buf);
        else                                            /* store: M[EA] = op(M[EA], R) */
            EMIT("%s %s,R%u", mnem, ea_buf, r1);
        break;
        }

    case OP_RS_WORD: {                                  /* RS word operations */
        uint16 addr_word = (uint16)VAL_W(val, 2);
        int addr_consumed;
        uint32 rs_func, op, dir;
        const char *mnem;

        rs_func = RS_FUNC(inst);
        rb = RS_RB(inst);
        am = RS_AM(inst);
        op = RS_OP(rs_func);
        dir = RS_DIR(rs_func);

        mnem = rs_word_ops[op];
        if (mnem == NULL) {
            EMIT("DW 0x%04X", inst);
            break;
            }

        addr_consumed = fmt_ea(ea_buf, rb, am, addr_word);
        extra_words += addr_consumed;

        if (dir == 0)
            EMIT("%s R%u,%s", mnem, r1, ea_buf);
        else
            EMIT("%s %s,R%u", mnem, ea_buf, r1);
        break;
        }

    case OP_RS_DWORD: {                                 /* RS doubleword operations */
        uint16 addr_word = (uint16)VAL_W(val, 2);
        int addr_consumed;
        uint32 rs_func, op, dir;
        const char *mnem;

        rs_func = RS_FUNC(inst);
        rb = RS_RB(inst);
        am = RS_AM(inst);
        op = RS_OP(rs_func);
        dir = RS_DIR(rs_func);

        mnem = rs_dword_ops[op];
        if (mnem == NULL) {
            EMIT("DW 0x%04X", inst);
            break;
            }

        addr_consumed = fmt_ea(ea_buf, rb, am, addr_word);
        extra_words += addr_consumed;

        if (dir == 0)
            EMIT("%s R%u,%s", mnem, r1, ea_buf);
        else
            EMIT("%s %s,R%u", mnem, ea_buf, r1);
        break;
        }

    case OP_PPMD: {                                     /* Push/Pop/Multiply/Divide */
        uint16 addr_word = (uint16)VAL_W(val, 2);
        int addr_consumed;

        func = RS_FUNC(inst);
        rb = RS_RB(inst);
        am = RS_AM(inst);

        if (func < 12 && ppmd_mnemonics[func]) {
            addr_consumed = fmt_ea(ea_buf, rb, am, addr_word);
            extra_words += addr_consumed;
            EMIT("%s R%u,%s", ppmd_mnemonics[func], r1, ea_buf);
            }
        else
            EMIT("DW 0x%04X", inst);
        break;
        }

    case OP_CBI:                                        /* CBI R,imm8 */
        EMIT("CBI R%u,0x%02X", r1, INST_WD(inst));
        break;

    default:                                            /* unknown opcode */
        EMIT("DW 0x%04X", inst);
        break;
    }

#undef EMIT

return -(int32)(1 + extra_words * 2);                   /* -(total_bytes - 1) */
}

/* Wrapper: disassemble one instruction to a FILE* (for SIMH examine -m).
   Calls the string-based core and writes the result. */

t_stat disasm_one(FILE *of, t_addr addr, t_value *val)
{
char buf[128];
t_stat r;

buf[0] = '\0';
r = disasm_one_str(buf, sizeof(buf), addr, val);
fprintf(of, "%s", buf);
return r;
}

/* Disassemble an instruction into a string buffer (for ITRACE).
   addr = instruction address, inst/appended/appended2 = up to 3 instruction words. */

void disasm_to_str(char *buf, size_t len, uint16 addr, uint16 inst,
                   uint16 appended, uint16 appended2)
{
t_value val[6];

val[0] = (inst >> 8) & 0xFF;   val[1] = inst & 0xFF;
val[2] = (appended >> 8) & 0xFF;   val[3] = appended & 0xFF;
val[4] = (appended2 >> 8) & 0xFF;  val[5] = appended2 & 0xFF;
disasm_one_str(buf, len, (t_addr)addr, val);
}

/* Symbol tables and instruction decode/print

   fprint_sym: print a value in symbolic format
   parse_sym: parse a string into a value
*/

t_stat fprint_sym(FILE *of, t_addr addr, t_value *val, UNIT *uptr, int32 sw)
{
if (sw & SWMASK('M')) {                                 /* mnemonic disassembly? */
    if (addr & 1)                                       /* must be even */
        return SCPE_ARG;
    return disasm_one(of, addr, val);
    }
if (sw & SWMASK('A')) {                                 /* ASCII? */
    if (val[0] > 0xFF)
        return SCPE_ARG;
    fprintf(of, (val[0] >= 0x20 && val[0] < 0x7F) ? "%c" : "<%02X>",
            (int)(val[0] & 0x7F));
    return SCPE_OK;
    }
if (sw & SWMASK('C')) {                                 /* characters (2 bytes)? */
    uint32 hi = (val[0] >> 8) & 0x7F;
    uint32 lo = val[0] & 0x7F;
    fprintf(of, (hi >= 0x20 && hi < 0x7F) ? "%c" : "<%02X>", hi);
    fprintf(of, (lo >= 0x20 && lo < 0x7F) ? "%c" : "<%02X>", lo);
    return SCPE_OK;
    }
if (sw & SWMASK('W')) {                                 /* word (16-bit)? */
    if (addr & 1)                                       /* must be even */
        return SCPE_ARG;
    fprintf(of, "%04X", (uint32)((val[0] << 8) | val[1]));
    return -1;                                          /* consumed 2 bytes */
    }
/* Default: single byte hex */
return SCPE_ARG;
}

t_stat parse_sym(CONST char *cptr, t_addr addr, UNIT *uptr, t_value *val, int32 sw)
{
t_stat r;
t_value d;

while (isspace(*cptr)) cptr++;

if (sw & SWMASK('A')) {                                 /* ASCII? */
    if (cptr[0] == 0)
        return SCPE_ARG;
    val[0] = (t_value)cptr[0] & 0x7F;
    return SCPE_OK;
    }
if (sw & SWMASK('W')) {                                 /* word? */
    d = get_uint(cptr, 16, WMASK, &r);
    if (r != SCPE_OK)
        return r;
    val[0] = (d >> 8) & BMASK;
    val[1] = d & BMASK;
    return -1;                                          /* consumed 2 bytes */
    }
return SCPE_ARG;
}
