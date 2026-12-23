/* series1_sdlc.c: IBM Series/1 Synchronous Data Link Control attachment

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


   Feature 2090 - GA34-0245-0 (page references below are to it)
   Device address: 0x0A (IBM's usual one)
   Device ID:      0x1016

   Commands:
     0x20  Read ID
     0x60  Prepare
     0x6F  Device Reset
     0x70  Start
     0x7D  Start Diagnostic 1
     0x7E  Start Diagnostic 2
     0x7F  Start Cycle Steal Status
     0xF0  Halt I/O

   The card moves frames between storage and the line, as a primary or a
   secondary station.  The program supplies the control bytes and does all of the
   protocol; the card adds and checks the flags and the frame check sequence.

   The line is a TCP connection to another simulator (ATTACH SDLC <port> waits for
   one, ATTACH SDLC <host>:<port> makes one).  Each frame is sent as two bytes of
   length, high byte first, then the address, control and information fields.  TCP
   delivers them intact, so there is no frame check sequence, and the errors that
   come from bits on a line (overrun, abort, block check) do not occur.

   Data Set Ready is on while Data Terminal Ready is on and the line is connected.
   There is no dial-up, so Ring Indicator is always off.
*/

#include "series1_defs.h"
#include "sim_tmxr.h"

extern uint8 M[];

#define SL_DEVADDR      0x0A
#define SL_DEVID        0x1016

#define SL_MAXFRAME     65535                           /* the length has two bytes */
#define SL_QUEUE        16                              /* frames not yet received */

#define SL_OP_TIME      200                             /* operation, instructions */
#define SL_FRAME_TIME   1000                            /* least time from Start to a frame's end, instructions */
#define SL_RESET_TIME   100                             /* busy after reset, instructions */
#define SL_POLL_USEC    2000
#define SL_TICK_USEC    106000                          /* timer unit - p.2-14 */
#define SL_ENABLE_TIME  50000                           /* 50 ms after DSR comes on, at 1 us an instruction - p.2-25 */
#define SL_DISABLE_TIME 200000                          /* 200 ms after DSR goes off - p.2-26 */

/* DCB word 0 - pp.2-24 to 2-27 */
#define W0_CHAIN        0x8000
#define W0_ZERO         0x5000
#define W0_INPUT        0x2000
#define W0_SE           0x0800                          /* suppress exception */
#define W0_HALF         0x0080                          /* half rate */
#define W0_ENABLE       0x0020
#define W0_DISABLE      0x0010
#define W0_NOFINAL      0x0008                          /* receive: ignore the final bit */
#define W0_PRIMARY      0x0004
#define W0_TRANSMIT     0x0002

/* Interrupt status byte - p.2-36 */
#define ISB_STATUS      0x80
#define ISB_REJECT      0x40
#define ISB_LENGTH      0x20
#define ISB_SPEC        0x10
#define ISB_ADDR        0x04

/* Status word 2 - pp.2-31, 2-32 */
#define S2_LONG         0x2000
#define S2_TIMEOUT      0x0800
#define S2_IDLE         0x0400
#define S2_NONPROD      0x0200
#define S2_MODEM        0x0100

/* Status word 3 - p.2-33 */
#define S3_DTR          0x8000
#define S3_DSR          0x4000
#define S3_RTS          0x2000
#define S3_CTS          0x1000
#define S3_HALF         0x0400
#define S3_XMIT         0x0200

/* Residual status flags - p.2-28 */
#define RS_EOC          0x8000
#define RS_LONG         0x0020
#define RS_NOEXC        0x0001

#define CTL_PF          0x10                            /* poll/final bit of the control field */
#define ADDR_ALL        0xFF

/* Interrupt condition codes - p.2-35 */
#define INTCC_EXCEPTION 2
#define INTCC_DEVEND    3
#define IIB_SUPPRESSED  0x80

#define DBG_CMD         0x01
#define DBG_INT         0x02
#define DBG_FRM         0x04

/* What the operation in progress is doing */
enum { OP_NONE, OP_FETCH, OP_DSR_ON, OP_DSR_OFF, OP_END, OP_RECEIVE, OP_SEND, OP_DELAY };

#define U_LINE          0                               /* units */
#define U_OP            1
#define U_TIMER1        2
#define U_TIMER2        3

uint32 sl_io(uint32 dev, uint32 cmd, uint16 *data);
t_stat sl_line_svc(UNIT *uptr);
t_stat sl_op_svc(UNIT *uptr);
t_stat sl_timer1_svc(UNIT *uptr);
t_stat sl_timer2_svc(UNIT *uptr);
t_stat sl_reset(DEVICE *dptr);
t_stat sl_attach(UNIT *uptr, CONST char *cptr);
t_stat sl_detach(UNIT *uptr);
t_stat sl_set_station(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat sl_show_station(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
t_stat sl_set_wrap(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat sl_show_wrap(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
t_stat sl_set_frame(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat sl_show_frame(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
t_stat sl_help(FILE *st, DEVICE *dptr, UNIT *uptr, int32 flag, const char *cptr);
const char *sl_description(DEVICE *dptr);

/* Jumpers and cable */
static uint32 sl_station = 0xC1;                        /* secondary station address */
static uint32 sl_wrap = 0;                              /* wrap connector fitted */

/* Attachment state */
static uint32 sl_level = 0;
static uint32 sl_armed = 0;
static uint32 sl_busy = 0;
static uint32 sl_held = 0;                              /* interrupt not yet enabled */
static uint32 sl_held_cc = 0, sl_held_iib = 0;
static double sl_reset_end = 0;                         /* busy after reset until then */
static uint32 sl_cmd = 0;
static uint32 sl_op = OP_NONE;
static uint16 sl_dcb[8];
static uint32 sl_dcb_addr = 0;
static double sl_frame_end = 0;                         /* no frame can be complete before then */
static uint32 sl_isb = 0;
static uint32 sl_iib = 0;                               /* for a normal end */
static uint32 sl_dtr = 0, sl_rts = 0, sl_half = 0;
static uint32 sl_residual = 0;                          /* status word 0 */
static uint32 sl_rescount = 0;                          /* status word 1 */
static uint32 sl_error = 0;                             /* status word 2 */

/* Line */
static TMLN sl_ldsc = { 0 };
static TMXR sl_mux = { 1, 0, 0, &sl_ldsc };
static uint32 sl_was_conn = 0;
static struct { uint8 *data; uint32 len; } sl_q[SL_QUEUE];  /* received, not yet read */
static uint32 sl_q_head = 0, sl_q_count = 0;
static uint8 sl_in[SL_MAXFRAME + 2];                    /* frame arriving */
static uint32 sl_in_len = 0;
static uint8 sl_out[SL_MAXFRAME + 2];                   /* frame leaving, and the last one sent */
static uint32 sl_out_len = 0, sl_out_pos = 0;
static uint32 sl_sent_first = 0;                        /* its first bytes, for scripts */

static S1_DIB sl_dib = { SL_DEVADDR, 1, &sl_io };

static UNIT sl_unit[] = {
    { UDATA (&sl_line_svc, UNIT_ATTABLE, 0) },          /* line */
    { UDATA (&sl_op_svc, UNIT_DIS, 0) },                /* operation in progress */
    { UDATA (&sl_timer1_svc, UNIT_DIS, 0) },
    { UDATA (&sl_timer2_svc, UNIT_DIS, 0) }
    };

/* The names are unique in the simulator, so that IF can test them */
static REG sl_reg[] = {
    { HRDATAD (SLLVL, sl_level, 4, "interrupt level") },
    { FLDATAD (SLARM, sl_armed, 0, "interrupts enabled") },
    { FLDATAD (SLBUSY, sl_busy, 0, "operation in progress") },
    { FLDATAD (SLHELD, sl_held, 0, "interrupt held until enabled") },
    { HRDATAD (SLHCC, sl_held_cc, 3, "its condition code") },
    { HRDATAD (SLHIIB, sl_held_iib, 8, "its status") },
    { HRDATAD (SLCMD, sl_cmd, 8, "current command") },
    { HRDATAD (SLOP, sl_op, 4, "operation phase"), REG_RO },
    { HRDATAD (SLDCB, sl_dcb_addr, 16, "DCB address") },
    { HRDATAD (SLISB, sl_isb, 8, "interrupt status byte") },
    { HRDATAD (SLIIB, sl_iib, 8, "suppressed exception"), REG_HRO },
    { FLDATAD (SLDTR, sl_dtr, 0, "data terminal ready") },
    { FLDATAD (SLRTS, sl_rts, 0, "request to send") },
    { FLDATAD (SLHALF, sl_half, 0, "half rate selected") },
    { HRDATAD (SLRESA, sl_residual, 16, "residual address") },
    { HRDATAD (SLRESC, sl_rescount, 16, "residual byte count") },
    { HRDATAD (SLERR, sl_error, 16, "cycle steal status word 2") },
    { HRDATAD (SLQUE, sl_q_count, 8, "frames waiting"), REG_RO },
    { HRDATAD (SLTXL, sl_out_len, 32, "last frame sent: length + 2"), REG_RO },
    { HRDATAD (SLTX, sl_sent_first, 32, "last frame sent: first four bytes"), REG_RO },
    { HRDATAD (SLSTA, sl_station, 8, "station address"), REG_HRO },
    { FLDATAD (SLWRAP, sl_wrap, 0, "wrap connector"), REG_HRO },
    { NULL }
    };

static MTAB sl_mod[] = {
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, "STATION", "STATION",
      &sl_set_station, &sl_show_station, NULL, "Secondary station address (hex)" },
    { MTAB_XTD|MTAB_VDV, 1, "WRAP", "WRAP",
      &sl_set_wrap, &sl_show_wrap, NULL, "Fit the wrap connector" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "NOWRAP",
      &sl_set_wrap, NULL, NULL, "Remove the wrap connector" },
    { MTAB_XTD|MTAB_VDV|MTAB_NMO|MTAB_VALR, 0, "FRAME", "FRAME",
      &sl_set_frame, &sl_show_frame, NULL, "Receive a frame (hex) / show the last one sent" },
    { 0 }
    };

static DEBTAB sl_debug[] = {
    { "CMD", DBG_CMD, "commands and DCBs" },
    { "INT", DBG_INT, "interrupts" },
    { "FRAME", DBG_FRM, "frames" },
    { NULL, 0 }
    };

DEVICE sl_dev = {
    "SDLC", sl_unit, sl_reg, sl_mod,
    4, 16, 16, 1, 16, 8,
    NULL, NULL, &sl_reset,
    NULL, &sl_attach, &sl_detach,
    &sl_dib, DEV_DISABLE | DEV_DIS | DEV_DEBUG | DEV_MUX, 0,
    sl_debug, NULL, NULL, &sl_help, NULL, (void *)&sl_mux,
    &sl_description
    };

/* --- Interrupts and cycle steal, as in the other attachments --- */

static void sl_present(void)
{
if (!sl_held || !sl_armed)
    return;
sl_held = 0;
dev_int[SL_DEVADDR].pending = 1;
dev_int[SL_DEVADDR].level = sl_level;
dev_int[SL_DEVADDR].cc = sl_held_cc;
dev_int[SL_DEVADDR].devaddr = SL_DEVADDR;
dev_int[SL_DEVADDR].iib = sl_held_iib;
io_set_int(sl_level);
sim_debug(DBG_INT, &sl_dev, "interrupt level=%d cc=%d iib=%02X error=%04X\n",
          sl_level, sl_held_cc, sl_held_iib, sl_error);
}

static uint32 sl_withdraw(void)
{
if (!dev_int[SL_DEVADDR].pending)
    return 0;
dev_int[SL_DEVADDR].pending = 0;
recompute_int_level(dev_int[SL_DEVADDR].level);
return 1;
}

static uint32 sl_is_busy(void)
{
return sl_busy || sl_held || dev_int[SL_DEVADDR].pending;
}

/* Cycle steal one byte and remember its address.  Returns 0 or the ISB. */

static uint32 sl_steal(uint32 addr, uint32 key, int write, uint8 *byte)
{
uint32 pa;

sl_residual = addr & AMASK;
pa = xlat_io((uint16)addr, key);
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

static uint32 sl_store_word(uint32 addr, uint32 key, uint32 word)
{
uint8 hi = (uint8)(word >> 8), lo = (uint8)word;
uint32 isb = sl_steal(addr, key, 1, &hi);

return isb ? isb : sl_steal(addr + 1, key, 1, &lo);
}

static uint32 sl_fetch_dcb(void)
{
uint32 i, isb;
uint8 hi, lo;

for (i = 0; i < 8; i++) {
    if ((isb = sl_steal(sl_dcb_addr + 2 * i, 0, 0, &hi)) ||
        (isb = sl_steal(sl_dcb_addr + 2 * i + 1, 0, 0, &lo)))
        return isb;
    sl_dcb[i] = (hi << 8) | lo;
    }
sim_debug(DBG_CMD, &sl_dev, "DCB@%04X %04X %04X %04X %04X %04X %04X %04X %04X\n", sl_dcb_addr,
          sl_dcb[0], sl_dcb[1], sl_dcb[2], sl_dcb[3], sl_dcb[4], sl_dcb[5], sl_dcb[6], sl_dcb[7]);
return 0;
}

/* --- Line --- */

static uint32 sl_dsr(void)
{
return sl_dtr && (sl_wrap || sl_ldsc.conn);
}

static void sl_q_drop(void)
{
free(sl_q[sl_q_head].data);
sl_q[sl_q_head].data = NULL;
sl_q_head = (sl_q_head + 1) % SL_QUEUE;
sl_q_count--;
}

static void sl_q_clear(void)
{
while (sl_q_count)
    sl_q_drop();
}

static void sl_log_frame(const char *what, const uint8 *f, uint32 len)
{
char s[3 * 32 + 1];
uint32 i;

for (i = 0; (i < len) && (i < 32); i++)
    sprintf(&s[3 * i], " %02X", f[i]);
s[3 * i] = 0;
sim_debug(DBG_FRM, &sl_dev, "%s %d:%s%s\n", what, len, s, (len > 32) ? " ..." : "");
}

/* A frame has come in.  Without DTR the modem passes nothing on.  A frame that
   comes before the program's receive operation is kept: the program's turnaround
   is not in step with the other simulator's as it would be with a real line. */

static void sl_arrived(const uint8 *f, uint32 len)
{
uint32 i;

sl_log_frame(sl_dtr ? "received" : "received while not ready", f, len);
if (!sl_dtr || (len < 2))                               /* shortest frame - p.2-6 */
    return;
if (sl_q_count == SL_QUEUE)
    sl_q_drop();
i = (sl_q_head + sl_q_count) % SL_QUEUE;
if ((sl_q[i].data = (uint8 *)malloc(len)) == NULL)
    return;
memcpy(sl_q[i].data, f, len);
sl_q[i].len = len;
sl_q_count++;
}

static void sl_flush_out(void)
{
while ((sl_out_pos < sl_out_len) &&
       (tmxr_putc_ln(&sl_ldsc, sl_out[sl_out_pos]) == SCPE_OK))
    sl_out_pos++;
tmxr_poll_tx(&sl_mux);
}

/* --- Operations --- */

/* The chain has ended.  Returns the operation to idle and interrupts. */

static void sl_finish(uint32 isb)
{
sim_cancel(&sl_unit[U_OP]);
sim_cancel(&sl_unit[U_TIMER1]);
sim_cancel(&sl_unit[U_TIMER2]);
sl_op = OP_NONE;
sl_rts = 0;
sl_isb = isb;
sl_busy = 0;
sl_held = 1;
sl_held_cc = isb ? INTCC_EXCEPTION : INTCC_DEVEND;
sl_held_iib = isb ? isb : sl_iib;
sl_present();
}

static void sl_fail(uint32 error)
{
sl_error |= error;
sl_finish(ISB_STATUS);
}

/* The operation of this DCB has ended normally */

static void sl_dcb_done(void)
{
sim_cancel(&sl_unit[U_TIMER1]);
sim_cancel(&sl_unit[U_TIMER2]);
if (sl_dcb[0] & W0_CHAIN) {
    sl_dcb_addr = sl_dcb[5];
    sl_op = OP_FETCH;
    sim_activate(&sl_unit[U_OP], SL_OP_TIME);
    }
else sl_finish(0);
}

/* DCB checks - p.2-36 */

static uint32 sl_check_dcb(void)
{
uint32 w0 = sl_dcb[0], ops;

ops = ((w0 & W0_INPUT) != 0) + ((w0 & W0_ENABLE) != 0) +
      ((w0 & W0_DISABLE) != 0) + ((w0 & W0_TRANSMIT) != 0);
if ((w0 & W0_ZERO) || (ops > 1))
    return ISB_SPEC;
if ((w0 & W0_CHAIN) && (sl_dcb[5] & 1))
    return ISB_SPEC;
if ((w0 & (W0_INPUT | W0_TRANSMIT)) && (sl_dcb[6] == 0))
    return ISB_SPEC;
if ((w0 & W0_INPUT) && (w0 & W0_SE) && (sl_dcb[4] & 1))
    return ISB_SPEC;
return 0;
}

/* Take the next frame for this station.  The table on p.2-27 gives the result for
   each combination of chaining, suppress exception, final bit and error. */

static void sl_receive(void)
{
uint32 w0 = sl_dcb[0], key = DCB_ADDR_KEY(w0), addr = sl_dcb[7], count = sl_dcb[6];
uint32 i, len, isb, final, eoc, flags;
uint8 *f;

if (sl_op != OP_RECEIVE)
    return;
if (!sl_dsr()) {
    sl_fail(S2_MODEM);
    return;
    }
while (sl_q_count && !(w0 & W0_PRIMARY) &&              /* a secondary checks the address */
       (sl_q[sl_q_head].data[0] != sl_station) && (sl_q[sl_q_head].data[0] != ADDR_ALL))
    sl_q_drop();
if (!sl_q_count)
    return;
if (sim_gtime() < sl_frame_end) {                       /* it was waiting: still arriving */
    sim_activate(&sl_unit[U_OP], (int32)(sl_frame_end - sim_gtime()) + 1);
    return;
    }
sim_cancel(&sl_unit[U_OP]);
f = sl_q[sl_q_head].data;
len = sl_q[sl_q_head].len;
final = (f[1] & CTL_PF) && !(w0 & W0_NOFINAL);
if (!(w0 & W0_PRIMARY)) {                               /* and stores from the control field */
    f++;
    len--;
    }
for (i = isb = 0; (i < len) && (i < count) && !isb; i++)
    isb = sl_steal(addr + i, key, 1, &f[i]);
sl_q_drop();
if (isb) {
    sl_rescount = count - i + 1;
    sl_finish(isb);
    return;
    }
sl_rescount = count - i;
if (len > count)
    sl_error |= S2_LONG;
eoc = final || !(w0 & W0_CHAIN);
if (w0 & W0_SE) {                                       /* post the residual status block */
    /* It goes to the DCB's address space, not the data's - GA34-0851 p.2-6, GA34-0152 p.4-24 */
    flags = (eoc ? RS_EOC : 0) | ((len > count) ? RS_LONG : RS_NOEXC);
    if ((isb = sl_store_word(sl_dcb[4], 0, sl_rescount)) ||
        (isb = sl_store_word(sl_dcb[4] + 2, 0, flags))) {
        sl_finish(isb);
        return;
        }
    sl_iib = (len > count) ? IIB_SUPPRESSED : 0;
    }
else if ((len != count) || (final && (w0 & W0_CHAIN))) {
    sl_finish(ISB_LENGTH);
    return;
    }
if (eoc)
    sl_finish(0);
else sl_dcb_done();
}

/* Fetch a frame from storage and send it.  A secondary station's address comes from
   the card - p.2-2. */

static void sl_transmit(void)
{
uint32 w0 = sl_dcb[0], count = sl_dcb[6], i, n = 2, isb;

if (!sl_dsr()) {
    sl_fail(S2_MODEM);
    return;
    }
if (sl_out_pos < sl_out_len) {                          /* the last one is still going out */
    sl_op = OP_FETCH;
    sim_activate(&sl_unit[U_OP], SL_OP_TIME);
    return;
    }
sl_q_clear();                                           /* half duplex: deaf while sending */
sl_rts = 1;
if (!(w0 & W0_PRIMARY))
    sl_out[n++] = (uint8)sl_station;
for (i = 0; i < count; i++) {
    if (n >= sizeof(sl_out))
        break;
    if ((isb = sl_steal(sl_dcb[7] + i, DCB_ADDR_KEY(w0), 0, &sl_out[n++]))) {
        sl_out_len = sl_out_pos = 0;
        sl_rescount = count - i;
        sl_finish(isb);
        return;
        }
    }
sl_rescount = 0;
n -= 2;
sl_out[0] = (uint8)(n >> 8);
sl_out[1] = (uint8)n;
sl_out_len = n + 2;
sl_out_pos = 0;
for (i = sl_sent_first = 0; i < 4; i++)
    sl_sent_first = (sl_sent_first << 8) | ((i < n) ? sl_out[i + 2] : 0);
sl_log_frame("sent", &sl_out[2], n);
if (sl_wrap)                                            /* no line */
    sl_out_pos = sl_out_len;
else sl_flush_out();
sl_op = OP_SEND;
sim_activate(&sl_unit[U_OP], SL_OP_TIME + n);
}

/* Start Diagnostic 1 and 2 - pp.2-19 to 2-22.  The checksums are not the real card's.
   Byte 11 is left alone: that is the byte transfer test, and leaves a residual count. */

static uint32 sl_diagnose(void)
{
static const uint8 sum[8] = { 0x55, 0xAA, 0xAA, 0x55, 0x33, 0xCC, 0xCC, 0x33 };
uint32 i, isb, key = DCB_ADDR_KEY(sl_dcb[0]), test;
uint8 c;

if (!(sl_dcb[0] & W0_INPUT) || (sl_dcb[6] != 12) || (sl_dcb[7] & 1))
    return ISB_SPEC;
if (sl_cmd == 0x7E)
    test = sl_wrap ? 0xFFFC : sl_ldsc.conn ? 0xFAFF : 0xAAFC;
else test = (sl_wrap || sl_ldsc.conn) ? 0xCAFC : 0x8AFC;
if (!sl_wrap && sl_ldsc.conn)
    test |= 0x0003;                                     /* the modem supplies the clocks */
for (i = 0; i < 11; i++) {
    c = (i < 8) ? sum[i] : (i == 8) ? (uint8)(test >> 8) : (i == 9) ? (uint8)test : 0;
    if ((isb = sl_steal(sl_dcb[7] + i, key, 1, &c)))
        return isb;
    }
sl_rescount = 12 - i;                                  /* IBM's diagnostic F801 checks it */
return 0;
}

/* Start Cycle Steal Status - pp.2-30 to 2-33 */

static uint32 sl_status(uint32 residual)
{
uint32 i, isb, s[4], key = DCB_ADDR_KEY(sl_dcb[0]), cts = sl_rts && sl_dsr();

if (!(sl_dcb[0] & W0_INPUT) || (sl_dcb[6] != 8) || (sl_dcb[7] & 1))
    return ISB_SPEC;
s[0] = residual;
s[1] = sl_rescount;
s[2] = sl_error;
s[3] = (sl_dtr ? S3_DTR : 0) | (sl_dsr() ? S3_DSR : 0) | (sl_rts ? S3_RTS | S3_XMIT : 0) |
       (cts ? S3_CTS : 0) | (sl_half ? S3_HALF : 0) | sl_station;
for (i = 0; i < 4; i++)
    if ((isb = sl_store_word(sl_dcb[7] + 2 * i, key, s[i])))
        return isb;
return 0;
}

/* With a line attached the partner is real, and so is the time.  Without one the
   timers count instructions, 1 us each, so that programs run alike on any host. */

static void sl_start_timer(uint32 unit, uint32 ticks)
{
if (ticks == 0)                                         /* no time-out */
    return;
if (sl_unit[U_LINE].flags & UNIT_ATT)
    sim_activate_after(&sl_unit[unit], ticks * SL_TICK_USEC);
else sim_activate(&sl_unit[unit], ticks * SL_TICK_USEC);
}

/* Fetch a DCB and begin its operation */

static void sl_begin(void)
{
uint32 w0, isb, was = sl_residual;

if ((isb = sl_fetch_dcb())) {
    sl_finish(isb);
    return;
    }
if (sl_cmd == 0x7F) {
    isb = sl_status(was);
    if (!isb)
        sl_residual = was;
    sl_finish(isb);
    return;
    }
if (sl_cmd != 0x70) {
    sl_finish(sl_diagnose());
    return;
    }
if ((isb = sl_check_dcb())) {
    sl_finish(isb);
    return;
    }
w0 = sl_dcb[0];
if (w0 & W0_TRANSMIT) {
    sl_transmit();
    return;
    }
sl_start_timer(U_TIMER1, sl_dcb[1] >> 8);
if (w0 & W0_INPUT) {
    sl_op = OP_RECEIVE;
    sl_start_timer(U_TIMER2, sl_dcb[1] & 0xFF);
    sl_receive();
    }
else if (w0 & W0_ENABLE) {
    if (!sl_dtr)
        sl_q_clear();
    sl_dtr = 1;
    sl_half = (w0 & W0_HALF) != 0;
    sl_op = OP_DSR_ON;
    sim_activate(&sl_unit[U_OP], SL_OP_TIME);
    }
else if (w0 & W0_DISABLE) {
    sl_dtr = 0;                                         /* DSR goes with it */
    sl_q_clear();
    sl_op = OP_DSR_OFF;
    sim_activate(&sl_unit[U_OP], SL_OP_TIME);
    }
else {                                                  /* program delay - p.2-14 */
    sl_op = OP_DELAY;
    if (!(sl_dcb[1] >> 8))
        sl_dcb_done();
    }
}

t_stat sl_op_svc(UNIT *uptr)
{
switch (sl_op) {

    case OP_FETCH:
        sl_begin();
        break;

    case OP_DSR_ON:                                     /* the line service calls when it connects */
        if (sl_dsr()) {
            sim_cancel(&sl_unit[U_TIMER1]);
            sl_op = OP_END;
            sim_activate(uptr, SL_ENABLE_TIME);
            }
        break;

    case OP_DSR_OFF:
        sim_cancel(&sl_unit[U_TIMER1]);
        sl_op = OP_END;
        sim_activate(uptr, SL_DISABLE_TIME);
        break;

    case OP_RECEIVE:
        sl_receive();
        break;

    case OP_SEND:
        sl_rts = 0;
        sl_dcb_done();
        break;

    case OP_END:
        sl_dcb_done();
        break;

    default:
        break;
    }
return SCPE_OK;
}

/* Timer 1: DSR time-out, idle detect or program delay - p.2-14.  A line that carries
   no frame counts as idle. */

t_stat sl_timer1_svc(UNIT *uptr)
{
if (sl_op == OP_DELAY)
    sl_dcb_done();
else if (sl_op == OP_RECEIVE)
    sl_fail(S2_IDLE);
else if (sl_op == OP_DSR_ON)
    sl_fail(S2_TIMEOUT);
return SCPE_OK;
}

/* Timer 2: nonproductive receive - p.2-15 */

t_stat sl_timer2_svc(UNIT *uptr)
{
if (sl_op == OP_RECEIVE)
    sl_fail(S2_NONPROD);
return SCPE_OK;
}

/* Device Reset and Halt I/O leave DTR, half rate, the prepared level and the
   residual address and count - p.2-37 */

static void sl_halt(void)
{
sim_cancel(&sl_unit[U_OP]);
sim_cancel(&sl_unit[U_TIMER1]);
sim_cancel(&sl_unit[U_TIMER2]);
sl_op = OP_NONE;
sl_busy = sl_held = sl_rts = 0;
sl_isb = sl_iib = sl_error = 0;
sl_q_clear();
sl_withdraw();
}

/* I/O commands - pp.2-16 to 2-23, 2-34 */

uint32 sl_io(uint32 dev, uint32 cmd, uint16 *data)
{
uint32 busy = sl_is_busy();

switch (cmd) {

    case 0x20:                                          /* Read ID */
        if (busy)
            return IOCC_BUSY;
        if (sim_gtime() < sl_reset_end)
            return IOCC_BUSY_RESET;
        *data = SL_DEVID;
        return IOCC_SATISFACTORY;

    case 0x60:                                          /* Prepare */
        sl_held |= sl_withdraw();
        sl_level = IO_PREP_LEVEL(*data) & (NUM_LEVELS - 1);
        sl_armed = IO_PREP_IENABLE(*data);
        sim_debug(DBG_CMD, &sl_dev, "Prepare level=%d enable=%d\n", sl_level, sl_armed);
        sl_present();
        return IOCC_SATISFACTORY;

    case 0x6F:                                          /* Device Reset */
    case 0xF0:                                          /* Halt I/O */
        sim_debug(DBG_CMD, &sl_dev, "Reset\n");
        sl_halt();
        sl_reset_end = sim_gtime() + SL_RESET_TIME;     /* p.2-18 */
        return IOCC_SATISFACTORY;

    default:
        if (busy)
            return IOCC_BUSY;
        if (((cmd & 0xF0) != 0x70) && ((cmd & 0xE0) != 0x40))
            return IOCC_CMD_REJECT;
        if (sim_gtime() < sl_reset_end)
            return IOCC_BUSY_RESET;
        sim_debug(DBG_CMD, &sl_dev, "Start %02X DCB=%04X\n", cmd, *data);
        sl_cmd = cmd;
        sl_dcb_addr = *data;
        sl_busy = 1;
        sl_iib = 0;
        if (cmd != 0x7F)                                /* status is about the operation before */
            sl_error = 0;
        if (((cmd != 0x70) && (cmd < 0x7D)) || (*data & 1)) {
            sl_finish(ISB_REJECT);                      /* a Write, bad modifier or odd address */
            return IOCC_SATISFACTORY;
            }
        sl_frame_end = sim_gtime() + SL_FRAME_TIME;
        sl_op = OP_FETCH;
        sim_activate(&sl_unit[U_OP], SL_OP_TIME);
        return IOCC_SATISFACTORY;
    }
}

/* --- Line service: connections and frames --- */

t_stat sl_line_svc(UNIT *uptr)
{
int32 c;

if (!(uptr->flags & UNIT_ATT))
    return SCPE_OK;
if (tmxr_poll_conn(&sl_mux) >= 0)
    sl_ldsc.rcve = 1;
if (sl_ldsc.conn) {
    tmxr_poll_rx(&sl_mux);
    while ((c = tmxr_getc_ln(&sl_ldsc)) & TMXR_VALID) {
        sl_in[sl_in_len++] = c & 0xFF;
        if ((sl_in_len >= 2) && (sl_in_len == 2u + ((sl_in[0] << 8) | sl_in[1]))) {
            sl_arrived(&sl_in[2], sl_in_len - 2);
            sl_in_len = 0;
            }
        }
    sl_flush_out();
    }
if ((sl_ldsc.conn != 0) != sl_was_conn) {               /* line came up or went down */
    sl_was_conn = !sl_was_conn;
    sim_debug(DBG_FRM, &sl_dev, "line %s\n", sl_was_conn ? "up" : "down");
    if (!sl_was_conn) {
        sl_in_len = 0;
        sl_out_pos = sl_out_len;
        }
    }
if ((sl_op == OP_DSR_ON) && sl_dsr())
    sl_op_svc(&sl_unit[U_OP]);
sl_receive();                                           /* notices a lost line too */
sim_activate_after(uptr, SL_POLL_USEC);
return SCPE_OK;
}

/* --- SIMH interface --- */

t_stat sl_reset(DEVICE *dptr)
{
sl_halt();
sl_level = sl_armed = 0;
sl_reset_end = 0;
if (sim_switches & SWMASK('P'))
    sl_dtr = sl_half = sl_residual = sl_rescount = 0;
if (sl_unit[U_LINE].flags & UNIT_ATT)
    sim_activate_after(&sl_unit[U_LINE], SL_POLL_USEC);
else sim_cancel(&sl_unit[U_LINE]);
return SCPE_OK;
}

/* <port> waits for the other end; <host>:<port> connects to it */

t_stat sl_attach(UNIT *uptr, CONST char *cptr)
{
char spec[CBUFSIZE + 32];
t_stat r;

if (strlen(cptr) >= CBUFSIZE)
    return SCPE_ARG;
sprintf(spec, "%s%s;notelnet", strchr(cptr, ':') && !strchr(cptr, '=') ? "Connect=" : "", cptr);
sl_mux.uptr = uptr;
sl_in_len = sl_out_len = sl_out_pos = sl_was_conn = 0;
r = tmxr_attach(&sl_mux, uptr, spec);
if (r == SCPE_OK)
    sim_activate_after(uptr, SL_POLL_USEC);
return r;
}

t_stat sl_detach(UNIT *uptr)
{
t_stat r = tmxr_detach(&sl_mux, uptr);

sim_cancel(uptr);
sl_in_len = sl_was_conn = 0;
sl_out_pos = sl_out_len;
sl_receive();                                           /* an operation in progress loses DSR */
return r;
}

t_stat sl_set_station(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
t_stat r;
uint32 a;

if (cptr == NULL)
    return SCPE_MISVAL;
a = (uint32)get_uint(cptr, 16, 0xFE, &r);
if (r != SCPE_OK)
    return r;
sl_station = a;
return SCPE_OK;
}

t_stat sl_show_station(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
fprintf(st, "station=%02X", sl_station);
return SCPE_OK;
}

t_stat sl_set_wrap(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
if (val && (sl_unit[U_LINE].flags & UNIT_ATT))
    return sim_messagef(SCPE_ALATT, "Detach the line to fit the wrap connector\n");
sl_wrap = val;
if ((sl_op == OP_DSR_ON) && sl_dsr())
    sl_op_svc(&sl_unit[U_OP]);
sl_receive();
return SCPE_OK;
}

t_stat sl_show_wrap(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
fprintf(st, sl_wrap ? "wrap connector" : "no wrap connector");
return SCPE_OK;
}

/* SET SDLC FRAME=<hex> acts as if the frame had come from the line */

t_stat sl_set_frame(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
uint8 f[CBUFSIZE / 2];
uint32 n = 0;
unsigned int b;

if (cptr == NULL)
    return SCPE_MISVAL;
while (*cptr && (n < sizeof(f))) {
    if (!isxdigit((unsigned char)cptr[0]) || !isxdigit((unsigned char)cptr[1]) ||
        (sscanf(cptr, "%2x", &b) != 1))
        return SCPE_ARG;
    f[n++] = (uint8)b;
    cptr += 2;
    }
if (!sl_dsr())
    return sim_messagef(SCPE_ARG, "Data Set Ready is off\n");
sl_arrived(f, n);
sl_receive();
return SCPE_OK;
}

t_stat sl_show_frame(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
uint32 i;

for (i = 2; i < sl_out_len; i++)
    fprintf(st, "%02X", sl_out[i]);
fprintf(st, "\n");
return SCPE_OK;
}

const char *sl_description(DEVICE *dptr)
{
return "SDLC Communications Attachment";
}

t_stat sl_help(FILE *st, DEVICE *dptr, UNIT *uptr, int32 flag, const char *cptr)
{
fprintf(st, "SDLC Communications Attachment, feature 2090 (SDLC), device address %02X\n\n", SL_DEVADDR);
fprintf(st, "The line is a TCP connection to another simulator:\n\n");
fprintf(st, "    ATTACH SDLC 2400              wait for the other end to connect\n");
fprintf(st, "    ATTACH SDLC otherhost:2400    connect to it\n\n");
fprintf(st, "Each frame is two bytes of length, high byte first, then address, control and\n");
fprintf(st, "information.  There is no frame check sequence.\n\n");
fprintf(st, "SET SDLC STATION sets the secondary station address (jumpers on the card).\n");
fprintf(st, "SET SDLC WRAP fits the wrap connector that IBM's diagnostics ask for.  With it,\n");
fprintf(st, "SET SDLC FRAME=<hex> receives a frame and SHOW SDLC FRAME shows the last sent.\n");
fprint_set_help(st, dptr);
fprint_show_help(st, dptr);
return SCPE_OK;
}
