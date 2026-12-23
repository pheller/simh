/* series1_3101.h: IBM 3101 Display Terminal, as seen by the card it plugs into */

#ifndef SERIES1_3101_H_
#define SERIES1_3101_H_

#include "series1_defs.h"

enum { T31_SEND, T31_PAGE, T31_PF1, T31_PF8 = T31_PF1 + 7, T31_BREAK, T31_RESET, T31_TAB,
       T31_BACKTAB, T31_NEWLINE, T31_UP, T31_DOWN, T31_LEFT, T31_RIGHT, T31_HOME, T31_EREOF,
       T31_EREOS, T31_ERINPUT, T31_CLEAR, T31_INS, T31_DEL, T31_INSLINE, T31_DELLINE,
       T31_KEYS };

extern const char *t31_key_name[];                      /* for SET ... KEY */
extern uint32 t31_char_mode;                            /* 1 = CHAR, 0 = BLOCK */
extern uint32 t31_auto_lf;                              /* 1 = AUTO LF on */
extern uint32 t31_dual;                                 /* 1 = DUAL case, 0 = MONO */

void t31_power_on(void);
void t31_receive(uint8 c);                              /* a character from the line */
int32 t31_next(void);                                   /* next character for the line, or -1 */
uint32 t31_waiting(void);                               /* characters waiting for the line */
uint32 t31_take_break(void);                            /* 1 if BREAK was pressed */
void t31_lost(void);                                    /* those of a key were not read in time */
void t31_key(uint32 key);
void t31_graphic(uint8 c);
void t31_typed(int32 c);                                /* a character from the telnet session */
void t31_typed_idle(void);                              /* nothing more has been typed */
void t31_repaint(void);
const char *t31_paint(void);                            /* what brings the session up to date */
void t31_show(FILE *st);

#endif
