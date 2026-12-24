/* series1_acca.h: an asynchronous line with a terminal, as on the ACCA and the MFA */

#ifndef SERIES1_ACCA_H_
#define SERIES1_ACCA_H_

#include "series1_3101.h"
#include "sim_tmxr.h"

/* Interrupt status byte - GA34-0028-3 pp.2-34, 2-35 */
#define ISB_STATUS      0x80
#define ISB_REJECT      0x40
#define ISB_LENGTH      0x20
#define ISB_SPEC        0x10
#define ISB_ADDR        0x04

/* DCB word 0 */
#define W0_CHAIN        0x8000
#define W0_PCI          0x4000                          /* MFA only */
#define W0_INPUT        0x2000
#define W0_KEY(w)       (((w) >> 8) & 7)

#define DBG_CMD         0x01
#define DBG_INT         0x02
#define DBG_DAT         0x04

typedef struct acca_line {
    DEVICE *dev;
    UNIT *line_unit, *op_unit, *timer_unit;
    T31 *crt;                                           /* the 3101 */
    uint32 devaddr;
    uint32 devid;
    uint32 mfa;                                         /* 1 = a port of the MFA */
    uint32 off;                                         /* it takes no Start command (MFA) */
    uint32 (*control)(void);                            /* Start Control; returns the status byte */
    uint32 term;                                        /* what is on the line */
    uint32 parity;                                      /* what the terminal sends */
    uint32 level;
    uint32 armed;
    uint32 busy;
    uint32 held;                                        /* interrupt not yet enabled */
    uint32 held_cc, held_iib;
    double reset_end;
    uint32 cmd;
    uint32 dcb_addr;
    uint16 dcb[8];
    uint32 active;                                      /* dcb is being executed */
    uint32 done;                                        /* it ends when the unit is due */
    uint32 isb;
    uint32 residual;                                    /* status word 0 */
    uint32 last;                                        /* what it was before this DCB */
    uint32 error;                                       /* status word 1 */
    uint32 sending;                                     /* transmit mode */
    uint32 left, addr;                                  /* receive: bytes left, next address */
    uint32 lrc;                                         /* block check characters to come */
    uint32 mode;                                        /* set mode, bits 8-15 */
    uint32 xmode, xdelim;                               /* set expanded mode: Y and X fields */
    uint32 delim;                                       /* the last character was a delimiter */
    uint32 echo;                                        /* the last receive had echoplex */
    uint32 attn_off;                                    /* attention stopped by an error */
    uint8 cod[7];                                       /* line control characters */
    uint32 rate;                                        /* bit-rate constant */
    uint32 brk;                                         /* BREAK on the telnet session */
    TMLN ldsc;
    TMXR mux;
    const char *text;                                   /* waiting to go to the session */
    } ACCA_LINE;

enum { TERM_3101, TERM_TTY };

/* SET and SHOW, for the device (MTAB_VDV) or a unit (MTAB_VUN) */
#define ACCA_MODS(lvl) \
    { MTAB_XTD|(lvl), TERM_3101, "TERMINAL", "3101",                         \
      &acca_set_term, &acca_show_term, NULL, "3101 display terminal on the line" }, \
    { MTAB_XTD|(lvl), TERM_TTY, NULL, "TTY",                                 \
      &acca_set_term, NULL, NULL, "The telnet session is the terminal" },    \
    { MTAB_XTD|(lvl), 0, NULL, "BLOCK",                                      \
      &acca_set_switch, NULL, NULL, "3101 in block mode" },                  \
    { MTAB_XTD|(lvl), 1, NULL, "CHARACTER",                                  \
      &acca_set_switch, NULL, NULL, "3101 in character mode" },              \
    { MTAB_XTD|(lvl), 2, NULL, "MONO",                                       \
      &acca_set_switch, NULL, NULL, "3101 with capitals only" },             \
    { MTAB_XTD|(lvl), 3, NULL, "DUAL",                                       \
      &acca_set_switch, NULL, NULL, "3101 with capitals and small letters" }, \
    { MTAB_XTD|(lvl), 4, NULL, "NOAUTOLF",                                   \
      &acca_set_switch, NULL, NULL, "AUTO LF off, as EDX wants" },           \
    { MTAB_XTD|(lvl), 5, NULL, "AUTOLF",                                     \
      &acca_set_switch, NULL, NULL, "AUTO LF on, as IBM's diagnostics want" }, \
    { MTAB_XTD|(lvl)|MTAB_VALR, 0, "PARITY", "PARITY",                       \
      &acca_set_parity, &acca_show_parity, NULL, "Parity from the terminal: SPACE, MARK, ODD, EVEN" }, \
    { MTAB_XTD|(lvl)|MTAB_NMO, 0, "SCREEN", NULL,                            \
      NULL, &acca_show_screen, NULL, "Display the 3101's screen" },          \
    { MTAB_XTD|(lvl)|MTAB_VALR|MTAB_QUOTE, 0, NULL, "TYPE",                  \
      &acca_set_type, NULL, NULL, "Type characters on the 3101" },           \
    { MTAB_XTD|(lvl)|MTAB_VALR, 0, NULL, "KEY",                              \
      &acca_set_key, NULL, NULL, "Press a key on the 3101 (SEND, PF1-PF8, TAB, ...)" },

extern ACCA_LINE *L;                                    /* the line that the functions work on */
extern DEBTAB acca_debug[];

void acca_select(ACCA_LINE *line);
uint32 acca_command(uint32 cmd, uint16 *data);          /* an Operate I/O command */
uint32 acca_steal(uint32 addr, uint32 key, int write, uint8 *byte);
void acca_line_reset(uint32 power);
void acca_key_help(FILE *st);

t_stat acca_set_term(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat acca_show_term(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
t_stat acca_set_switch(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat acca_set_parity(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat acca_show_parity(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
t_stat acca_show_screen(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
t_stat acca_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat acca_set_key(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat acca_line_svc(UNIT *uptr);
t_stat acca_op_svc(UNIT *uptr);
t_stat acca_timer_svc(UNIT *uptr);
t_stat acca_attach(UNIT *uptr, CONST char *cptr);
t_stat acca_detach(UNIT *uptr);

#endif
