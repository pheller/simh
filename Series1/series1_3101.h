/* series1_3101.h: IBM 3101 Display Terminal, as seen by the card it plugs into */

#ifndef SERIES1_3101_H_
#define SERIES1_3101_H_

#include "series1_defs.h"

enum { T31_SEND, T31_PAGE, T31_PF1, T31_PF8 = T31_PF1 + 7, T31_BREAK, T31_RESET, T31_TAB,
       T31_BACKTAB, T31_NEWLINE, T31_UP, T31_DOWN, T31_LEFT, T31_RIGHT, T31_HOME, T31_EREOF,
       T31_EREOS, T31_ERINPUT, T31_CLEAR, T31_INS, T31_DEL, T31_INSLINE, T31_DELLINE,
       T31_KEYS };

#define T31_LINES       24
#define T31_COLS        80
#define T31_SIZE        (T31_LINES * T31_COLS)

typedef struct {
    uint32 char_mode;                                   /* switches: 1 = CHAR, 0 = BLOCK */
    uint32 dual;                                        /* 1 = DUAL case, 0 = MONO */
    uint32 auto_lf;                                     /* 1 = AUTO LF on */
    uint8 buf[T31_SIZE];                                /* 0 = null */
    uint8 tab[T31_SIZE];
    uint32 cursor, bufadr;
    uint32 by_buffer;                                   /* host writes at bufadr, not cursor - p.2-6 */
    uint32 control;                                     /* Set Control */
    uint32 cmd_error, host_lock, key_lock, inserting, break_key, bell;
    uint8 esc[4];                                       /* command being received */
    uint32 esc_len;
    uint8 out[T31_SIZE * 5];                            /* characters for the line */
    uint32 out_len, out_pos;
    uint32 out_keyed;                                   /* they came from a key */
    char seq[8];                                        /* escape sequence being typed */
    uint32 seq_len;
    uint16 shown[T31_SIZE];                             /* what the telnet session shows */
    uint32 shown_cursor, shown_state, painted;
    char text[T31_SIZE * 24 + 64];
    } T31;

#define T31_TERMS       5                               /* one on the ACCA, four on the MFA */

extern T31 t31_term[T31_TERMS];
extern const char *t31_key_name[];                      /* for SET ... KEY */

void t31_select(T31 *term);                             /* the terminal that the others act on */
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
