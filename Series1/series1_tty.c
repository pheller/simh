/* series1_tty.c: IBM Series/1 Teletypewriter Adapter Feature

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

   Teletypewriter Adapter Feature — GA34-0034 p.3-82
   Device address: 0x00
   Device ID: 0x0010

   Commands:
     0x10  Read
     0x11  Read
     0x20  Read ID
     0x50  Write
     0x51  Write
     0x60  Prepare
     0x6E  Reset to Diagnostic Wrap
     0x6F  Device Reset

   Interrupt CCs: 2, 3, 4, 6, 7
   IIB: always zeros

   The TTY adapter generates unsolicited interrupts when armed and a
   character arrives from the keyboard.  The OS then issues a Read to
   retrieve the character.
*/

#include "series1_defs.h"
#include "sim_tmxr.h"

#define TTY_DEVADDR     0x00
#define TTY_DEVID       0x0010

#define TTY_BAUD_DFLT   9600                            /* default baud rate */
#define TTY_POLL_TIME   500                             /* keyboard poll interval */

/* Interrupt condition codes — GA34-0034 p.2-3 */
#define INTCC_DEVICE_END    3                           /* write completed */
#define INTCC_ATTENTION     4                           /* unsolicited keyboard input */

/* Debug flags */
#define DBG_CMD         0x01
#define DBG_IO          0x02
#define DBG_INT         0x04

/* Forward declarations */
uint32 tty_io(uint32 dev, uint32 cmd, uint16 *data);
t_stat tty_tto_svc(UNIT *uptr);
t_stat tty_tti_svc(UNIT *uptr);
t_stat tty_reset(DEVICE *dptr);
t_stat tty_set_baud(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat tty_show_baud(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
t_stat tty_set_del(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat tty_show_del(FILE *st, UNIT *uptr, int32 val, CONST void *desc);

/* State */
static uint32 tty_int_level = 0;
static uint32 tty_armed = 0;
static uint32 tty_baud = TTY_BAUD_DFLT;                 /* current baud rate */
static uint8 tty_out_char = 0;                          /* pending output character */
static uint8 tty_in_char = 0;                           /* buffered input character */
static uint32 tty_in_valid = 0;                         /* 1 = tty_in_char has data */
static uint32 tty_del_to_bs = 1;                        /* 1 = translate DEL (0x7F) to BS (0x08) */

/* DIB — registers tty_io in dev_tab[] via devtab_init() */
S1_DIB tty_dib = { TTY_DEVADDR, 1, &tty_io };

/* Units: [0] = keyboard input (polling), [1] = output (completion) */
UNIT tty_unit[] = {
    { UDATA(&tty_tti_svc, 0, 0), KBD_POLL_WAIT },      /* input */
    { UDATA(&tty_tto_svc, 0, 0), 0 }                    /* output (timed by sim_activate_after) */
    };

DEBTAB tty_debug[] = {
    { "CMD", DBG_CMD },
    { "IO",  DBG_IO },
    { "INT", DBG_INT },
    { NULL, 0 }
    };

REG tty_reg[] = {
    { HRDATAD(INTLVL, tty_int_level, 2, "interrupt level") },
    { HRDATAD(ARMED,  tty_armed,     1, "interrupt armed") },
    { DRDATAD(BAUD,   tty_baud,     32, "baud rate") },
    { NULL }
    };

MTAB tty_mod[] = {
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, "BAUD", "BAUD",
      &tty_set_baud, &tty_show_baud, NULL, "Set baud rate" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, "DEL", "DEL",
      &tty_set_del, &tty_show_del, NULL, "Set DEL key handling (BS or DEL)" },
    { 0 }
    };

DEVICE tty_dev = {
    "TTY",                                              /* name */
    tty_unit,                                           /* units */
    tty_reg,                                            /* registers */
    tty_mod,                                            /* modifiers */
    2,                                                  /* #units */
    16, 16, 1, 16, 8,                                   /* address params */
    NULL, NULL,                                         /* examine, deposit */
    &tty_reset,                                         /* reset */
    NULL, NULL, NULL,                                   /* boot, attach, detach */
    &tty_dib,                                            /* context */
    DEV_DEBUG,                                          /* flags */
    0,                                                  /* debug control */
    tty_debug,                                          /* debug flags */
    NULL, NULL, NULL, NULL, NULL                         /* rest */
    };

/* Reset */

t_stat tty_reset(DEVICE *dptr)
{
sim_debug(DBG_CMD, &tty_dev, "TTY: reset, clearing armed\n");
tty_int_level = 0;
tty_armed = 0;
tty_in_valid = 0;
sim_cancel(&tty_unit[0]);
sim_cancel(&tty_unit[1]);
return SCPE_OK;
}

/* Raise interrupt */

static void tty_raise_interrupt(uint32 cc)
{
if (tty_armed) {
    dev_int[TTY_DEVADDR].pending = 1;
    dev_int[TTY_DEVADDR].level = tty_int_level;
    dev_int[TTY_DEVADDR].cc = cc;
    dev_int[TTY_DEVADDR].devaddr = TTY_DEVADDR;
    dev_int[TTY_DEVADDR].iib = 0;                      /* IIB always zeros */
    io_set_int(tty_int_level);
    sim_debug(DBG_INT, &tty_dev, "TTY: interrupt level=%d cc=%d\n",
              tty_int_level, cc);
    }
}

/* IO command handler — GA34-0034 p.3-82 */

uint32 tty_io(uint32 dev, uint32 cmd, uint16 *data)
{
switch (cmd) {

case 0x20:                                              /* Read ID */
    *data = TTY_DEVID;
    sim_debug(DBG_CMD, &tty_dev, "TTY: Read ID -> 0x%04X\n", TTY_DEVID);
    return IOCC_SATISFACTORY;

case 0x50:                                              /* Write */
case 0x51:
    tty_out_char = *data & 0xFF;
    sim_debug(DBG_CMD, &tty_dev, "TTY: Write char=0x%02X '%c'\n",
              tty_out_char, (tty_out_char >= 0x20 && tty_out_char < 0x7F) ?
              tty_out_char : '.');
    sim_activate_after(&tty_unit[1], 10 * 1000000 / tty_baud);  /* baud char time */
    return IOCC_SATISFACTORY;

case 0x10:                                              /* Read */
case 0x11:
    if (tty_in_valid) {                                 /* character already buffered */
        *data = tty_in_char;
        sim_debug(DBG_CMD, &tty_dev, "TTY: Read -> 0x%02X '%c'\n",
                  tty_in_char, (tty_in_char >= 0x20 && tty_in_char < 0x7F) ?
                  tty_in_char : '.');
        tty_in_valid = 0;
        if (tty_armed)                                  /* resume polling for next key */
            sim_activate(&tty_unit[0], TTY_POLL_TIME);
        return IOCC_SATISFACTORY;
        }
    sim_debug(DBG_CMD, &tty_dev, "TTY: Read (no data)\n");
    *data = 0;
    sim_activate(&tty_unit[0], TTY_POLL_TIME);          /* start polling */
    return IOCC_BUSY;

case 0x60:                                              /* Prepare */
    tty_int_level = IO_PREP_LEVEL(*data) & (NUM_LEVELS - 1);
    tty_armed = *data & 0x01;
    sim_debug(DBG_CMD, &tty_dev, "TTY: Prepare level=%d armed=%d\n",
              tty_int_level, tty_armed);
    if (tty_armed)                                      /* start polling for input */
        sim_activate(&tty_unit[0], TTY_POLL_TIME);
    return IOCC_SATISFACTORY;

case 0x6E:                                              /* Reset to Diagnostic Wrap */
    sim_debug(DBG_CMD, &tty_dev, "TTY: Reset to Diagnostic Wrap\n");
    return IOCC_SATISFACTORY;

case 0x6F:                                              /* Device Reset */
    sim_debug(DBG_CMD, &tty_dev, "TTY: Device Reset\n");
    tty_armed = 0;
    tty_in_valid = 0;
    sim_cancel(&tty_unit[0]);
    sim_cancel(&tty_unit[1]);
    sim_debug(DBG_CMD, &tty_dev, "TTY: Device Reset\n");
    return IOCC_SATISFACTORY;

case 0xF0:                                              /* Halt I/O */
    sim_debug(DBG_CMD, &tty_dev, "TTY: Halt I/O\n");
    sim_cancel(&tty_unit[1]);
    return IOCC_SATISFACTORY;

default:
    sim_debug(DBG_CMD, &tty_dev, "TTY: Unknown cmd 0x%02X -> reject\n", cmd);
    return IOCC_CMD_REJECT;
    }
}

/* Output completion service */

t_stat tty_tto_svc(UNIT *uptr)
{
sim_putchar(tty_out_char);
tty_raise_interrupt(INTCC_DEVICE_END);                  /* write done — GA34-0034 p.2-3 */
return SCPE_OK;
}

/* Input polling service — runs continuously while armed */

t_stat tty_tti_svc(UNIT *uptr)
{
/* Defer keyboard input while a write is in progress to avoid clobbering
   the Device End interrupt in the shared dev_int slot */
if (sim_is_active(&tty_unit[1])) {                      /* write pending */
    if (tty_armed)
        sim_activate(uptr, TTY_POLL_TIME);
    return SCPE_OK;
    }
int32 c = sim_poll_kbd();
if (c & SCPE_KFLAG) {
    tty_in_char = c & 0xFF;
    if (tty_del_to_bs && tty_in_char == 0x7F)           /* translate DEL to BS */
        tty_in_char = 0x08;
    tty_in_valid = 1;
    sim_debug(DBG_IO, &tty_dev, "TTY: Input char=0x%02X '%c'\n",
              tty_in_char, (tty_in_char >= 0x20 && tty_in_char < 0x7F) ?
              tty_in_char : '.');
    tty_raise_interrupt(INTCC_ATTENTION);                 /* keyboard input — GA34-0034 p.2-3 */
    return SCPE_OK;                                     /* stop polling until next Read/Prepare */
    }
/* No input yet — keep polling while armed */
if (tty_armed)
    sim_activate(uptr, TTY_POLL_TIME);
return SCPE_OK;
}

/* Set baud rate — SET TTY BAUD=<rate> */

t_stat tty_set_baud(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
uint32 baud;

if (cptr == NULL || *cptr == 0)
    return SCPE_ARG;
baud = (uint32) get_uint(cptr, 10, 115200, &val);
if (val != SCPE_OK || baud == 0)
    return SCPE_ARG;
tty_baud = baud;
return SCPE_OK;
}

/* Show baud rate — SHOW TTY BAUD */

t_stat tty_show_baud(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
fprintf(st, "baud=%d", tty_baud);
return SCPE_OK;
}

/* Set DEL key handling — SET TTY DEL=BS or SET TTY DEL=DEL */

t_stat tty_set_del(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
if (cptr == NULL || *cptr == 0)
    return SCPE_ARG;
if (strcmp(cptr, "BS") == 0 || strcmp(cptr, "bs") == 0)
    tty_del_to_bs = 1;
else if (strcmp(cptr, "DEL") == 0 || strcmp(cptr, "del") == 0)
    tty_del_to_bs = 0;
else
    return SCPE_ARG;
return SCPE_OK;
}

/* Show DEL key handling — SHOW TTY DEL */

t_stat tty_show_del(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
fprintf(st, "DEL=%s", tty_del_to_bs ? "BS" : "DEL");
return SCPE_OK;
}
