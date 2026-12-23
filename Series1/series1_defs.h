/* series1_defs.h: IBM Series/1 simulator definitions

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
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
   THE AUTHOR BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
   IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
   CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

   IBM Series/1 architecture reference: GA34-0152-0 Principles of Operation

   Architecture summary:
   - 16-bit word, byte-addressable, big-endian (bit 0 = MSB)
   - 64KB direct addressing (16-bit addresses)
   - 4 priority interrupt levels, each with independent register set
   - Per-level: 8 GPRs (R0-R7), IAR, LSR, AKR
   - System: PSW, Mask register, Clock, Comparator
   - Two's complement arithmetic
   - Instructions on even-byte boundaries
*/

#ifndef SERIES1_DEFS_H_
#define SERIES1_DEFS_H_     0

#include "sim_defs.h"

#if defined(USE_INT64) || defined(USE_ADDR64)
#error "Series/1 does not support 64b values!"
#endif

/* Simulator stop codes */

#define STOP_HALT       1                               /* STOP instruction */
#define STOP_IBKPT      2                               /* breakpoint */
#define STOP_OPCODE     3                               /* unimplemented opcode */
#define STOP_ODDADDR    4                               /* odd address fault */
#define STOP_IOERR      5                               /* I/O error */
#define STOP_STOPONADDR 6                               /* stop-on-address match */

/* Memory - byte addressable, up to 2MB with K00 relocation */

#define MAXMEMSIZE      2097152                         /* max memory: 2MB (K00) */
#define AMASK           0xFFFF                          /* 16-bit logical address mask */
#define PAMASK          0x1FFFFF                        /* 21-bit physical address mask */
#define MEMSIZE         (cpu_unit[0].capac)              /* actual memory size */
#define MEM_ADDR_OK(x)  (((uint32)(x)) < MEMSIZE)

/* Architectural constants */

#define WMASK           0xFFFF                          /* 16-bit word mask */
#define BMASK           0xFF                            /* 8-bit byte mask */
#define SIGN16          0x8000                          /* 16-bit sign bit */
#define SIGN32          0x80000000                      /* 32-bit sign bit */
#define DMASK           0xFFFFFFFF                      /* 32-bit doubleword mask */

/* Number of interrupt levels */

#define NUM_LEVELS      4

/* Register access macros - per-level registers */

#define ACTIVE_IAR      IAR[current_level]
#define ACTIVE_LSR      LSR[current_level]
#define ACTIVE_AKR      AKR[current_level]
#define ACTIVE_R(n)     R[current_level][(n)]

/* Level Status Register (LSR) indicator bits
   Bit 0 = MSB per IBM convention - see GA34-0152 page 2-9 */

#define LSR_E           0x8000                          /* bit 0: Even */
#define LSR_C           0x4000                          /* bit 1: Carry */
#define LSR_O           0x2000                          /* bit 2: Overflow */
#define LSR_N           0x1000                          /* bit 3: Negative */
#define LSR_Z           0x0800                          /* bit 4: Zero */
#define LSR_INDICATORS  (LSR_N|LSR_O|LSR_Z|LSR_C|LSR_E)

/* LSR additional bits - see GA34-0152 Chapter 2 */

#define LSR_SUPERVISOR  0x0080                          /* bit 8: Supervisor state */
#define LSR_INPROCESS   0x0040                          /* bit 9: In-process */
#define LSR_TRACE       0x0020                          /* bit 10: Trace */
#define LSR_SUMMARYMASK 0x0010                          /* bit 11: Summary mask */
#define LSR_CONTROL     (LSR_SUPERVISOR|LSR_INPROCESS|LSR_TRACE|LSR_SUMMARYMASK)

/* Reserved storage addresses - see GA34-0152 Chapter 3, Figure 3-2 */

#define RSV_RESTART     0x0000                          /* Restart instruction (IPL) */
#define RSV_MCHK_LSB    0x0008                          /* Machine-check LSB pointer */
#define RSV_MCHK_SIA    0x000A                          /* Machine-check SIA */
#define RSV_PCHK_LSB    0x000C                          /* Program-check LSB pointer */
#define RSV_PCHK_SIA    0x000E                          /* Program-check SIA */
#define RSV_SVC_LSB     0x0010                          /* SVC LSB pointer */
#define RSV_SVC_SIA     0x0012                          /* SVC SIA */
#define RSV_PWTH_LSB    0x0014                          /* Power/thermal LSB pointer */
#define RSV_PWTH_SIA    0x0016                          /* Power/thermal SIA */
#define RSV_TRACE_LSB   0x0018                          /* Trace LSB pointer */
#define RSV_TRACE_SIA   0x001A                          /* Trace SIA */
#define RSV_CONS_LSB    0x001C                          /* Console interrupt LSB pointer */
#define RSV_CONS_SIA    0x001E                          /* Console SIA */
#define RSV_SFTX_LSB    0x0020                          /* Soft-exception trap LSB pointer */
#define RSV_SFTX_SIA    0x0022                          /* Soft-exception trap SIA */
#define RSV_CLK_LSB     0x0024                          /* Clock LSB pointer */
#define RSV_CLK_SIA     0x0026                          /* Clock SIA */
#define RSV_DDB_BASE    0x0030                          /* Device 0x00 DDB pointer */

/* LSB layout in memory (11 words = 22 bytes)
   Used by SVC save, class interrupt save, SELB load/store */

#define LSB_IAR         0x00                            /* +0: IAR */
#define LSB_AKR         0x02                            /* +2: AKR */
#define LSB_LSR         0x04                            /* +4: LSR */
#define LSB_R0          0x06                            /* +6: R0 */
#define LSB_R7          0x14                            /* +20: R7 */
#define LSB_SIZE        22                              /* 11 words = 22 bytes */

/* Memory access helpers - Big-endian byte order */

#define ReadB(a)        (M[(a) & AMASK])
#define ReadW(a)        ((uint16)((M[(a) & AMASK] << 8) | M[((a) + 1) & AMASK]))
#define WriteB(a,v)     (M[(a) & AMASK] = (uint8)((v) & BMASK))
#define WriteW(a,v)     do { \
    M[(a) & AMASK] = (uint8)(((v) >> 8) & BMASK); \
    M[((a) + 1) & AMASK] = (uint8)((v) & BMASK); \
    } while (0)

/* Address translation for cycle-steal DMA — GA34-0152 p.4-17
   DCB word 0 bits 5-7 specify the address key for data transfers.
   DCB fetch uses key 0.  Devices use xlat_io.  Both return physical address, or
   sets xlat_fault on translation error. */

#define DCB_ADDR_KEY(w0) (((w0) >> 8) & 0x07)             /* bits 5-7: cycle-steal addr key */

extern uint32 xlat_addr(uint16 laddr, uint32 key, int is_write);
extern uint32 xlat_io(uint16 laddr, uint32 key);        /* for cycle steal */
extern uint32 xlat_fault;

/* Storage error correction.  MC holds each byte's error pattern (stored check
   bits XOR correct check bits); 0 is a good byte.  Only DIAG makes bad ones,
   and any normal write makes the byte good again.  Every store into M must
   use MC_CLEAR.  Devices read bad bytes uncorrected. */
extern uint8 MC[];
extern uint32 mc_errs;                                  /* number of bad bytes */
#define MC_CLEAR(pa) do { \
    if (mc_errs && MC[pa]) { MC[pa] = 0; mc_errs--; } } while (0)

extern uint16 PSW;

/* Floating-point arithmetic, series1_fp.c */

#define FPX_OVERFLOW    1                               /* exception conditions */
#define FPX_UNDERFLOW   2
#define FPX_DIVIDE      4                               /* division by 0 */

extern uint32 fp_add(t_uint64 a, t_uint64 b, int dbl, t_uint64 *res);
extern uint32 fp_mul(t_uint64 a, t_uint64 b, int dbl, t_uint64 *res);
extern uint32 fp_div(t_uint64 a, t_uint64 b, int dbl, t_uint64 *res);
extern t_uint64 fp_from_int(int32 val);
extern uint32 fp_to_int(t_uint64 a, int dbl, uint32 bits, uint32 *res);

/* Instruction field extraction (IBM bit 0 = MSB convention)
   See GA34-0152, Chapter 2 pages 2-16 to 2-20 (instruction formats)
   and Appendix A pages A-1 to A-22 (complete opcode map) */

#define OPCODE(inst)    (((inst) >> 11) & 0x1F)        /* bits 0-4: opcode */
#define INST_R1(inst)   (((inst) >> 8) & 0x07)         /* bits 5-7: R1 / CC / func */
#define INST_R2(inst)   (((inst) >> 5) & 0x07)         /* bits 8-10: R2 */
#define INST_GRP(inst)  (((inst) >> 4) & 0x01)         /* bit 11: group selector */
#define INST_FUNC(inst) ((inst) & 0x0F)                /* bits 12-15: function code */
#define INST_WD(inst)   ((inst) & 0xFF)                /* bits 8-15: word displacement */

/* Opcodes (5-bit, bits 0-4) - see GA34-0152 Appendix A */

#define OP_ABI          0x00                            /* 00000: Add Byte Immediate */
#define OP_MVBI         0x01                            /* 00001: Move Byte Immediate */
#define OP_JC           0x02                            /* 00010: Jump on Condition */
#define OP_JNC          0x03                            /* 00011: Jump on NOT Condition */
#define OP_FP           0x04                            /* 00100: Floating point */
#define OP_BYTEFIELD    0x05                            /* 00101: Byte Field operations */
#define OP_SHIFT_IMM    0x06                            /* 00110: Shifts Immediate */
#define OP_TBT          0x09                            /* 01001: Test Bit */
#define OP_J            0x0A                            /* 01010: Jump / NOP / BXS */
#define OP_SYSTEM       0x0B                            /* 01011: System instructions */
#define OP_PARAM        0x0C                            /* 01100: Parametric (SVC/STOP) */
#define OP_BRANCH_LONG  0x0D                            /* 01101: Branch Long */
#define OP_RR           0x0E                            /* 01110: Register/Register */
#define OP_RR_IMM       0x0F                            /* 01111: Register Immediate Long */
#define OP_JAL          0x13                            /* 10011: Jump and Link */
#define OP_MVWS_ST      0x14                            /* 10100: MVWS store (reg to storage) */
#define OP_JCT          0x17                            /* 10111: Jump on Count */
#define OP_RS_BYTE      0x18                            /* 11000: RS byte operations */
#define OP_RS_WORD      0x19                            /* 11001: RS word operations */
#define OP_RS_DWORD     0x1A                            /* 11010: RS doubleword operations */
#define OP_MVWS_LD      0x1C                            /* 11100: MVWS load (storage to reg) */
#define OP_STOR_IMM     0x08                            /* 01000: Storage Immediate */
#define OP_PPMD         0x1D                            /* 11101: Push/Pop/Mul/Div */
#define OP_CBI          0x1E                            /* 11110: Compare Byte Immediate */
#define OP_BALS         0x1F                            /* 11111: Branch and Link Short */

/* Register/Register function codes (bits 12-15, group 0)
   See GA34-0152 Appendix A pages A-13 to A-15 */

#define RR_RBTW         0x00                            /* Reset Bits: R2 = R2 AND NOT(R1) */
#define RR_OW           0x01                            /* OR Word: R2 = R2 OR R1 (aka SBTW) */
#define RR_SCY          0x02                            /* Subtract Carry: R2 = R2 - carry */
#define RR_XW           0x03                            /* XOR Word: R2 = R2 XOR R1 */
#define RR_MVW          0x04                            /* Move Word: R2 = R1 */
#define RR_CW           0x05                            /* Compare Word: R2 - R1 (no store) */
#define RR_CMR          0x06                            /* Complement: R2 = NOT(R1) */
#define RR_IR           0x07                            /* Interchange: swap R1 and R2 */
#define RR_AW           0x08                            /* Add Word: R2 = R1 + R2 */
#define RR_AWCY         0x09                            /* Add with Carry: R2 = R1 + R2 + C */
#define RR_SW           0x0A                            /* Subtract Word: R2 = R2 - R1 */
#define RR_SWCY         0x0B                            /* Sub with Carry: R2 = R2 - R1 - borrow */
#define RR_ACY          0x0C                            /* Add Carry: R2 = R2 + carry */
#define RR_VR           0x0D                            /* Verify Register: XOR and test */
#define RR_CPLSR        0x0E                            /* Copy Level Status Register: R2 = LSR */
#define RR_SEIND        0x0F                            /* Set Indicators: LSR[0:7] = R2[0:7] */

/* Parametric function codes (bits 5-7)
   See GA34-0152 Appendix A page A-11 */

#define PF_SVC          0x00                            /* Supervisor Call */
#define PF_LEX          0x01                            /* Level Exit (minimal - halts) */
#define PF_EN           0x02                            /* Enable */
#define PF_DIS          0x03                            /* Disable */
#define PF_STOP         0x04                            /* STOP instruction */
#define PF_DIAG         0x05                            /* Diagnose (deferred) */
#define PF_IOPK         0x06                            /* I/O Pause Key */

/* Parametric parameter field bit masks (bits 8-15 of instruction) */

#define PF_ER           0x20                            /* bit 10: Extended registers (4-bit keys) - GA34-0851 p.1-9 */
#define PF_PROT         0x08                            /* bit 12: Storage protect */
#define PF_EQUATE       0x04                            /* bit 13: Equate operand spaces */
#define PF_TRANS        0x02                            /* bit 14: Translator */
#define PF_SUMMASK      0x01                            /* bit 15: Summary mask */

/* PSW bit definitions */

#define PSW_TRANSLATOR  0x0002                          /* bit 14: Translator enable */
#define PSW_4BIT_KEY    0x0100                          /* bit 7: 4-bit key mode (K00 extended registers) - GA34-0851 p.1-20 */
#define PSW_STG_PARITY  0x0080                          /* bit 8: storage parity (machine check) - GA34-0152 p.3-12 */
#define PSW_SEQUENCE    0x0008                          /* bit 12: Sequence indicator (0=IO instr, 1=interrupt/cycle-steal) */
#define PSW_SPEC_CHK    0x8000                          /* bit 0: specification check (boundary) - GA34-0152 p.3-13 */
#define PSW_INV_ADDR    0x4000                          /* bit 1: invalid storage address - GA34-0152 p.3-13 */
#define PSW_PRIV_VIOL   0x2000                          /* bit 2: privilege violation - GA34-0152 p.3-13 */
#define PSW_PROT_CHK    0x1000                          /* bit 3: protect check - GA34-0152 p.3-13 */
#define PSW_INVALID_FUNC 0x0800                         /* bit 4: invalid function (bad opcode) - GA34-0152 p.3-13 */
/* Soft-exception trap also uses PSW bit 4 for FP-not-installed,
   bit 5 for FP exception, bit 6 for stack exception — GA34-0152 p.3-15.
   Same PSW bits, different dispatch path (RSV_SFTX_LSB/SIA). */
#define PSW_FP_EXCEPTION 0x0400                         /* bit 5: floating-point exception - GA34-0152 p.3-15 */
#define PSW_FP_EXCEPTION 0x0400                         /* bit 5: floating-point exception - GA34-0152 p.3-15 */
#define PSW_STK_EXCEPTION 0x0200                        /* bit 6: stack exception - GA34-0152 p.3-15 */
#define PSW_PCHK_MASK   0xFFF8                          /* bits 0-12: program check status */

/* Segment register bit definitions - GA34-0152 page 8-150 */

#define SEG_PHYS_MASK   0xFFF8                          /* bits 0-12: physical segment addr */
#define SEG_VALID       0x0004                          /* bit 13: valid */
#define SEG_RDONLY      0x0002                          /* bit 14: read-only */

/* AKR bit definitions */

#define AKR_EQUATE      0x8000                          /* bit 0: Equate operand spaces */

/* Shift Immediate field extraction (opcode 0x06)
   Format: opcode(5) R(3) count(5) func(3)
   See GA34-0152 Appendix A pages A-8 to A-10 */

#define SHIFT_COUNT(inst)   (((inst) >> 3) & 0x1F)     /* bits 8-12: shift count */
#define SHIFT_FUNC(inst)    ((inst) & 0x07)             /* bits 13-15: shift function */

/* Shift function codes (bits 13-15)
   Used by both immediate (opcode 0x06) and register (opcode 0x0E grp 1) shifts */

#define SF_SLC              0                           /* Shift Left Circular */
#define SF_SLL              1                           /* Shift Left Logical */
#define SF_SRL              2                           /* Shift Right Logical */
#define SF_SRA              3                           /* Shift Right Arithmetic */
#define SF_SLCD             4                           /* Shift Left Circular Double */
#define SF_SLLD             5                           /* Shift Left Logical Double */
#define SF_SRLD             6                           /* Shift Right Logical Double */
#define SF_SRAD             7                           /* Shift Right Arithmetic Double */
#define RSF_SLT             9                           /* Shift Left and Test (register format only) */
#define RSF_SLTD            13                          /* Shift Left and Test Double (register format only) */

/* Register Immediate Long field extraction (opcode 0x0F)
   Format: opcode(5) R1(3) R2(3) func(5)  +  imm16
   See GA34-0152 Appendix A pages A-14 to A-16 */

#define RI_FUNC(inst)       ((inst) & 0x1F)             /* bits 11-15: function code */

/* Register Immediate Long function codes */

#define RI_NWI              0x00                         /* AND Word Immediate */
#define RI_AWI              0x01                         /* Add Word Immediate */
#define RI_SWI              0x02                         /* Subtract Word Immediate */
#define RI_OWI              0x03                         /* OR Word Immediate */
#define RI_RBTWI            0x04                         /* Reset Bits Word Immediate */
#define RI_XWI              0x05                         /* XOR Word Immediate */
#define RI_CWI              0x06                         /* Compare Word Immediate */
#define RI_TWI              0x07                         /* Test Word Immediate */

/* RR_IMM system function codes (opcode 0x0F, bits 11-15, bit 11=1)
   See GA34-0152 Appendix A pages A-15, A-16 */

#define RI_SECON            0x10                         /* Set Console Data Lights */
#define RI_SEAKR            0x12                         /* Set Address Key Register (reg form) */
#define RI_SECLK            0x14                         /* Set Clock */
#define RI_SECMP            0x15                         /* Set Comparator */
#define RI_CPCON            0x18                         /* Copy Console Data Buffer */
#define RI_CPCL             0x19                         /* Copy Current Level */
#define RI_CPAKR            0x1A                         /* Copy Address Key Register (reg form) */
#define RI_CPCLK            0x1C                         /* Copy Clock */
#define RI_CPCMP            0x1D                         /* Copy Comparator */
#define RI_ARIBON           0x0E                         /* ARIBON/ARIBOFF - GA34-0851 p.1-30 */
#define RI_ARIB             0x0F                         /* ARIB - GA34-0851 p.1-28 */

/* System instruction function codes (opcode 0x0B, bits 12-15)
   Format: 01011 R(3) RB(2) AM(2) func(4)
   Uses same field layout as RS format (R, RB, AM, func)
   See GA34-0152 Appendix A page A-8 */

#define SYS_SEIMR           0x00                         /* Set Interrupt Mask Register */
#define SYS_SESR            0x01                         /* Set Segmentation Register */
#define SYS_SEAKR           0x02                         /* Set Address Key Register */
#define SYS_SEFLB           0x03                         /* Set Floating Level Block */
#define SYS_SESK            0x04                         /* Set Storage Key */
#define SYS_SELB            0x06                         /* Set (Load) Level Block */
#define SYS_CPIMR           0x08                         /* Copy Interrupt Mask Register */
#define SYS_CPSR            0x09                         /* Copy Segmentation Register */
#define SYS_CPAKR           0x0A                         /* Copy Address Key Register */
#define SYS_CPFLB           0x0B                         /* Copy Floating Level Block */
#define SYS_CPSK            0x0C                         /* Copy Storage Key */
#define SYS_CPIPF           0x0D                         /* Copy In-Process Flags */
#define SYS_CPLB            0x0E                         /* Copy Level Block */
#define SYS_CPPSR           0x0F                         /* Copy PSR and Reset */

/* Segmentation registers — K00 supports 16 stacks × 32 segments = 512 entries
   (3-bit mode: 8 stacks = 256; 4-bit mode: 16 stacks = 512)
   Each entry is a 16-bit word: bits 0-12 = physical segment address,
   bit 13 = valid, bit 14 = read-only, bit 15 = 0.
   See GA34-0152 page 8-150, GA34-0851 pages 1-19..1-20. */

#define NUM_SEG_REGS        2048                          /* see seg_index() */
#define SEG_IO_BASE         1024                          /* start of the I/O translator's registers */

/* AKR field masks (IBM bit numbering: bit 0 = MSB = 0x8000)
   3-bit mode: OP1K bits 5-7, OP2K bits 9-11, ISK bits 13-15
   4-bit mode: OP1K bits 4-7, OP2K bits 8-11, ISK bits 12-15
   Same shift values, wider mask in 4-bit mode. See GA34-0851 p.1-14. */

#define AKR_ISK_MASK        0x0007                       /* instruction space key (3-bit) */
#define AKR_OP2K_MASK       0x0070                       /* operand 2 key (3-bit) */
#define AKR_OP1K_MASK       0x0700                       /* operand 1 key (3-bit) */
#define AKR_ISK_SHIFT       0
#define AKR_OP2K_SHIFT      4
#define AKR_OP1K_SHIFT      8

/* MVWS field extraction (opcodes 0x14, 0x1C)
   Format: opcode(5) R1(3) RB(2) I(1) WD(5)
   See GA34-0152 pages 8-103, 8-104 */

#define MVWS_RB(inst)   (((inst) >> 6) & 0x03)          /* bits 8-9: base register */
#define MVWS_IND(inst)  (((inst) >> 5) & 0x01)          /* bit 10: indirect flag */
#define MVWS_WD(inst)   ((inst) & 0x1F)                 /* bits 11-15: word displacement */

/* RS format field extraction (opcodes 0x18, 0x19, 0x1A)
   Format: opcode(5) R(3) RB(2) AM(2) func(4)
   See GA34-0152 Appendix A pages A-18, A-19 */

#define RS_RB(inst)     (((inst) >> 6) & 0x03)          /* bits 8-9: base register */
#define RS_AM(inst)     (((inst) >> 4) & 0x03)          /* bits 10-11: addressing mode */
#define RS_FUNC(inst)   ((inst) & 0x0F)                 /* bits 12-15: function code */
#define RS_DIR(func)    (((func) >> 3) & 0x01)          /* 0=load, 1=store */
#define RS_OP(func)     ((func) & 0x07)                 /* operation code */

/* RS function codes (op field, bits 0-2 of func)
   See GA34-0152 Appendix A page A-19 */

#define RS_MVW          0x00                            /* Move Word */
#define RS_OW           0x01                            /* OR Word */
#define RS_RBTW         0x02                            /* Reset Bits Word */
#define RS_XW           0x03                            /* Exclusive OR Word */
#define RS_CW           0x04                            /* Compare Word */
#define RS_MVZ          0x05                            /* Move and Zero (load only) */
#define RS_AW           0x06                            /* Add Word */
#define RS_SW           0x07                            /* Subtract Word */

/* RS byte function codes (same encoding as word, op field bits 0-2 of func)
   See GA34-0152 Appendix A page A-18 */

#define RS_MVB          0x00                            /* Move Byte */
#define RS_OB           0x01                            /* OR Byte */
#define RS_RBTB         0x02                            /* Reset Bits Byte */
#define RS_XB           0x03                            /* Exclusive OR Byte */
#define RS_CB           0x04                            /* Compare Byte */
#define RS_AB           0x06                            /* Add Byte */
#define RS_SB           0x07                            /* Subtract Byte */

/* Storage Immediate function codes (opcode 0x08)
   Format: opcode(5) R(3) RB(2) AM(2) func(4) [+AM appended] [+imm16]
   See GA34-0152 Appendix A page A-6 */

#define SI_MVWI         0x00                            /* Move Word Immediate: M[EA] = imm */
#define SI_MVA          0x04                            /* Move Address: R = EA (no imm word) */
#define SI_STM          0x08                            /* Store Multiple: push regs to stack */
#define SI_AWI          0x09                            /* Add Word Immediate: M[EA] += imm */
#define SI_LMB          0x0A                            /* Load Multiple and Branch: pop regs, branch R7 */
#define SI_TWI          0x0B                            /* Test Word Immediate: M[EA] AND imm */
#define SI_OWI          0x0C                            /* OR Word Immediate: M[EA] |= imm */
#define SI_RBTWI        0x0D                            /* Reset Bits: M[EA] &= ~imm */
#define SI_SWI          0x0E                            /* Subtract Word Immediate: M[EA] -= imm */
#define SI_CWI          0x0F                            /* Compare Word Immediate: M[EA] - imm */

/* Storage Immediate field extraction (opcode 0x08)
   Format: opcode(5) R(3) RB(2) AM(2) func(4) */

#define SI_FUNC(inst)   INST_FUNC(inst)                 /* bits 12-15: function code */
#define SI_R(inst)      INST_R1(inst)                   /* bits 5-7: register operand */
#define SI_RB(inst)     (((inst) >> 6) & 0x03)          /* bits 8-9: base register */
#define SI_AM(inst)     (((inst) >> 4) & 0x03)          /* bits 10-11: addressing mode */

/* Push/Pop/Mul/Div function codes (opcode 0x1D)
   Uses RS format: opcode(5) R(3) RB(2) AM(2) func(4)
   See GA34-0152 Appendix A page A-20 */

#define PPMD_PSB        0x00                            /* Push Byte (to stack) */
#define PPMD_MB         0x01                            /* Multiply Byte (signed 16x8->16) */
#define PPMD_DB         0x02                            /* Divide Byte (signed 16/8) */
#define PPMD_PB         0x03                            /* Pop Byte (from stack) */
#define PPMD_PSW        0x04                            /* Push Word (to stack) */
#define PPMD_MW         0x05                            /* Multiply Word (signed 16x16->16) */
#define PPMD_DW         0x06                            /* Divide Word (signed 16/16) */
#define PPMD_PW         0x07                            /* Pop Word (from stack) */
#define PPMD_PSD        0x08                            /* Push Doubleword (to stack) */
#define PPMD_MD         0x09                            /* Multiply Doubleword (signed 32x16->32) */
#define PPMD_DD         0x0A                            /* Divide Doubleword (signed 32/16) */
#define PPMD_PD         0x0B                            /* Pop Doubleword (from stack) */

/* TBT field extraction (opcode 0x09)
   Format: opcode(5) R(3) func(2) bitdisp(6)
   See GA34-0152 Appendix A page A-7, instruction pages 8-173+ */

#define TBT_FUNC(inst)  (((inst) >> 6) & 0x03)         /* bits 8-9: function code */
#define TBT_DISP(inst)  ((inst) & 0x3F)                 /* bits 10-15: bit displacement */

#define TBT_TEST        0                               /* Test Bit (no modify) */
#define TBT_SET         1                               /* Test Bit and Set */
#define TBT_RESET       2                               /* Test Bit and Reset */
#define TBT_INVERT      3                               /* Test Bit and Invert */

/* SS format field extraction (opcodes 0x10, 0x11)
   Format: opcode(5) RB1(3) RB2(2) AM1(2) AM2(2) func(2) [+ addr1] [+ addr2]
   Address words present only when respective AM=10 or AM=11.
   See GA34-0152 Appendix A pages A-15, A-16 */

#define OP_SS_BYTE      0x10                            /* 10000: SS byte operations */
#define OP_SS_WORD      0x11                            /* 10001: SS word operations */
#define OP_SS_DWORD     0x12                            /* 10010: SS doubleword operations */

#define SS_RB1(inst)    INST_R1(inst)                   /* bits 5-7: base register 1 (R0-R7) */
#define SS_RB2(inst)    (((inst) >> 6) & 0x03)          /* bits 8-9: base register 2 (R0-R3) */
#define SS_AM1(inst)    (((inst) >> 4) & 0x03)          /* bits 10-11: addressing mode 1 */
#define SS_AM2(inst)    (((inst) >> 2) & 0x03)          /* bits 12-13: addressing mode 2 */
#define SS_FUNC(inst)   ((inst) & 0x03)                 /* bits 14-15: function code */

/* SS function codes (2 bits, bits 14-15) */

#define SS_MV           0                               /* Move (MVB/MVW) */
#define SS_OR           1                               /* OR / Set Bits (OB/OW/SBTB/SBTW) */
#define SS_RBT          2                               /* Reset Bits (RBTB/RBTW) */
#define SS_CMP          3                               /* Compare (CB/CW) */

/* SS Arithmetic (opcode 0x15) - same format as SS byte/word
   See GA34-0152 Appendix A page A-17 */

#define OP_SS_ARITH     0x15                            /* 10101: SS arithmetic */

/* SS Arithmetic function codes (2 bits, bits 14-15) */

#define SS_AW           0                               /* Add Word */
#define SS_SW           1                               /* Subtract Word */
#define SS_AD           2                               /* Add Doubleword */
#define SS_SD           3                               /* Subtract Doubleword */

/* Byte Field function codes (opcode 0x05)
   Format: opcode(5) R1(3) R2(3) I(1) func(4)
   See GA34-0152 Appendix A page A-5 */

#define BF_MVFD         0x00                            /* Move Byte Field, Decrement */
#define BF_CFNED        0x02                            /* Compare Not Equal, Decrement */
#define BF_CFED         0x03                            /* Compare Equal, Decrement */
#define BF_MVFN         0x04                            /* Move Byte Field, Increment */
#define BF_CFNEN        0x06                            /* Compare Not Equal, Increment */
#define BF_CFEN         0x07                            /* Compare Equal, Increment */
#define BF_FFD          0x08                            /* Fill Byte Field, Decrement */
#define BF_SFNED        0x0A                            /* Scan Not Equal, Decrement */
#define BF_SFED         0x0B                            /* Scan Equal, Decrement */
#define BF_FFN          0x0C                            /* Fill Byte Field, Increment */
#define BF_SFNEN        0x0E                            /* Scan Not Equal, Increment */
#define BF_SFEN         0x0F                            /* Scan Equal, Increment */

/* Branch Long field extraction (opcode 0x0D)
   Format: opcode(5) R1(3) R2(3) I(1) func(4) + addr(16)
   R2 uses INST_R2, I uses INST_GRP, func uses INST_FUNC
   See GA34-0152 Appendix A pages A-10, A-11 */

#define BL_BC           0x00                            /* Branch on Condition */
#define BL_BNC          0x01                            /* Branch on Not Condition */
#define BL_B            0x02                            /* Branch Unconditional */
#define BL_BAL          0x03                            /* Branch and Link */
#define BL_BCC          0x04                            /* Branch on Condition Code (I/O) */
#define BL_BNCC         0x05                            /* Branch on Not Condition Code */
#define BL_BOV          0x06                            /* Branch on Overflow */
#define BL_BNOV         0x07                            /* Branch on Not Overflow */
#define BL_MVW_LD       0x08                            /* Move Word (load) */
#define BL_OW           0x09                            /* OR Word */
#define BL_RBTW         0x0A                            /* Reset Bits Word */
#define BL_XW           0x0B                            /* Exclusive OR Word */
#define BL_IO           0x0C                            /* I/O instruction */
#define BL_MVW_ST       0x0D                            /* Move Word (store) */
#define BL_AW           0x0E                            /* Add Word */
#define BL_SW           0x0F                            /* Subtract Word */

/* Addressing modes */

#define AM_DIRECT       0                               /* AM=00: register direct */
#define AM_POSTINCR     1                               /* AM=01: post-increment */
#define AM_EXTENDED     2                               /* AM=10: extended (appended word) */
#define AM_INDIRECT     3                               /* AM=11: indirect (appended word) */

/* IORETURN helper */

#define IORETURN(f,v)   ((f)? (v): SCPE_OK)

/* I/O device dispatch table size (256 device addresses) */

#define DEV_MAX         0xFF
#define DEVNO           256

/* I/O condition codes (set in E/C/O indicators after IO instruction)
   See GA34-0152 page 8-65, I/O condition codes */

#define IOCC_NOT_ATTACHED   0                           /* device not attached */
#define IOCC_BUSY           1                           /* device busy */
#define IOCC_BUSY_RESET     2                           /* busy after reset */
#define IOCC_CMD_REJECT     3                           /* command reject */
#define IOCC_INTERV_REQ     4                           /* intervention required */
#define IOCC_DATA_CHECK     5                           /* interface data check */
#define IOCC_CTRL_BUSY      6                           /* controller busy */
#define IOCC_SATISFACTORY   7                           /* satisfactory completion */

/* I/O command field decoding (IDCB word 0: cmd(8) | devaddr(8))
   See GA34-0152 pages 8-76 to 8-79 */

#define IO_CMD(idcb0)       (((idcb0) >> 8) & 0xFF)
#define IO_DEVADDR(idcb0)   ((idcb0) & 0xFF)

/* I/O command byte values
   NOTE: Full command definitions from GA34-0144 (MFA Programming Reference)
   are unavailable. These are reconstructed from GA34-0152 pages 8-76 to 8-79
   and GA34-0147 (MFA Initialization Guide). Values may need adjustment when
   the full programming reference is found. */

#define IO_CMD_READ         0x00                        /* Read data */
#define IO_CMD_READ_ID      0x20                        /* Read ID (cmd=0x20) */
#define IO_CMD_WRITE        0x40                        /* Write data */
#define IO_CMD_PREPARE      0x60                        /* Prepare (cmd=0x60) */
#define IO_CMD_DEV_RESET    0x6F                        /* Device Reset */
#define IO_CMD_HALT_IO      0xF0                        /* Halt I/O */

/* Prepare command data word: bits 11-14=level, bit 15=I-bit (interrupt enable)
   Confirmed: GA34-0152 page 97 (4-10) */

#define IO_PREP_LEVEL(dat)  (((dat) >> 1) & 0x0F)
#define IO_PREP_IENABLE(dat) ((dat) & 0x01)

/* Device Information Block for Series/1 I/O devices
   Handler signature: (dev, cmd, data_ptr) -> CC (0-7)
   The CPU writes back *data for read-type commands */

typedef struct {
    uint32              dno;            /* base device number (0x00-0xFF) */
    uint32              ndev;           /* number of consecutive device addresses */
    uint32              (*io)(uint32 dev, uint32 cmd, uint16 *data);
                                        /* I/O handler: returns CC (0-7) */
} S1_DIB;

/* Device dispatch table - populated at init from sim_devices[] DIBs */

extern uint32 (*dev_tab[DEVNO])(uint32 dev, uint32 cmd, uint16 *data);

/* I/O interrupt pending info — stored per device address
   See GA34-0152 Chapter 3 (pages 44-67) for interrupt architecture */

typedef struct {
    uint32 pending;                     /* interrupt request pending */
    uint32 level;                       /* assigned interrupt level (0-3) */
    uint32 cc;                          /* condition code to deliver (0-7) */
    uint32 devaddr;                     /* device address (for IIB) */
    uint32 iib;                         /* interrupt information byte (GA34-0152 p.3-6) */
} S1_INT;

extern S1_INT dev_int[DEVNO];
extern void io_set_int(uint32 level);
extern void io_clr_int(uint32 level);
extern void recompute_int_level(uint32 level);

/* Programmer console display source selection - GA34-0851 Chapter 3 */

#define CON_SEL_PSW         0
#define CON_SEL_OPREG       1
#define CON_SEL_CIAR        2
#define CON_SEL_SAR         3
#define CON_SEL_LSR         4
#define CON_SEL_AKR         5
#define CON_SEL_IAR         6
#define CON_SEL_MAINSTG     7
#define CON_SEL_R0          8                               /* through CON_SEL_R7 = 15 */
#define CON_SEL_DATABUF     16
#define CON_SEL_SOA         17                              /* stop-on-address register */
#define CON_SEL_SEGREG      18                              /* segmentation registers (via SAR) */

/* Console mode - GA34-0851 page 33 */

#define CON_MODE_AUTO       0                               /* Auto IPL */
#define CON_MODE_NORMAL     1                               /* Normal */
#define CON_MODE_DIAG       2                               /* Diagnostic */

/* Console state (defined in series1_cpu.c) */

extern uint16 con_data;
extern uint16 con_sar;
extern uint16 con_ciar;
extern uint32 con_display_sel;
extern uint32 con_display_level;
extern uint16 con_hex_buf;
extern uint32 con_intr_req;
extern uint32 con_ipl_source;
extern uint32 con_mode;
extern uint32 con_stop_on_addr;
extern uint16 con_soa_addr;
extern uint32 con_instruct_step;
extern uint32 con_stop_on_error;
extern uint32 con_stop_request;
extern uint32 con_check;
extern uint32 con_check_restart;
extern uint32 con_loading;
extern uint32 con_level_select;
extern uint32 con_start_request;
extern uint32 con_ipl_pending;

/* 4964 Diskette Controller (series1_dk.c) */

extern DEVICE dk_dev;

/* 4967 Fixed Disk Controller (series1_hd.c) */

extern DEVICE hd_dev;

/* Panel (series1_panel.c) */

#define PANEL_REFRESH_INTERVAL  10000                       /* instructions between panel redraws */

/* Disassembler — series1_sys.c */

extern t_stat disasm_one(FILE *of, t_addr addr, t_value *val);
extern void   disasm_to_str(char *buf, size_t len, uint16 addr, uint16 inst,
                             uint16 appended, uint16 appended2);

extern int panel_active;
extern int sdl_initialized;
void   s1_panel_draw(int force);
t_stat s1_panel_init(UNIT *u, int32 val, CONST char *cptr, void *desc);
t_stat s1_panel_close(UNIT *u, int32 val, CONST char *cptr, void *desc);
t_stat s1_panel_show(FILE *st, UNIT *up, int32 v, CONST void *dp);
void   s1_console_action(int action);
const char *s1_get_ipl_device(uint32 source);

/* Console button action codes — shared between graphical panel and
   future blinkenlights driver.  GA34-0851 Chapter 3. */

#define CON_ACT_NONE        0
#define CON_ACT_PSW         1
#define CON_ACT_OPREG       2
#define CON_ACT_CIAR        3
#define CON_ACT_SAR         4
#define CON_ACT_LSR         5
#define CON_ACT_AKR         6
#define CON_ACT_IAR         7
#define CON_ACT_MAINSTG     8
#define CON_ACT_R0          9                               /* through CON_ACT_R7 = 16 */
#define CON_ACT_DATABUF     17
#define CON_ACT_HEX0        18                              /* through CON_ACT_HEXF = 33 */
#define CON_ACT_STORE       34
#define CON_ACT_LEVEL       35
#define CON_ACT_STOP_ADDR   36
#define CON_ACT_INST_STEP   37
#define CON_ACT_CHK_RESTART 38
#define CON_ACT_STOP_ERROR  39
#define CON_ACT_LOAD        40
#define CON_ACT_START       41
#define CON_ACT_STOP_BTN    42
#define CON_ACT_IPL_SOURCE  43
#define CON_ACT_MODE        44
#define CON_ACT_RESET       45
#define CON_ACT_LOCK        46
#define CON_ACT_CON_INTR    47
#define CON_ACT_CHECK       48
#define CON_ACT_SEG_REG     49

#endif /* SERIES1_DEFS_H_ */
