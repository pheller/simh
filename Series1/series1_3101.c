/* series1_3101.c: IBM 3101 Display Terminal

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



   IBM 3101 Display Terminal, Model 2X - GA18-2033-2 (page references below are to it)

   The terminal has a line to the host and an ANSI telnet session as its screen and
   keyboard.  The card that it plugs into carries the characters of both; see
   series1_acca.c.

   The setup switches are the ones that EDX asks for (SC34-0936 p.C-28): line
   turnaround CR, space parity, Send Line Option on, null suppression off, AUTO NL on,
   CR-LF: EDX counts on the cursor being on the next line after SEND.  In block mode
   SCROLL is off, in character mode it is on.  BLOCK/CHAR, MONO/DUAL and AUTO LF can be
   changed; EDX wants AUTO LF off and IBM's diagnostics want it on (MAP 0031).

   Not emulated: printing, the send mark, local, program and transparent modes, and
   line 25.  Commands for them are accepted and do nothing.
*/

#include "series1_3101.h"

#define LINES           24
#define COLS            80
#define SIZE            (LINES * COLS)

#define ESC             0x1B
#define TURN            0x0D                            /* turnaround character: CR */

/* Attribute character in the buffer - p.2-6 */
#define ATTR            0x80
#define ATTR_DISPLAY    0x0C
#define ATTR_HIGH       0x04
#define ATTR_BLINK      0x08
#define ATTR_HIDE       0x0C
#define ATTR_PROT       0x02
#define ATTR_MDT        0x01

/* Set Control - p.2-25 */
#define CTL_UNPROT      0x30                            /* unprotected or modified data only */
#define CTL_MODIFIED    0x30

/* Status byte 0 - p.2-20 */
#define ST_CMDERR       0x08
#define ST_LOCKED       0x02

const char *t31_key_name[] = {
    "SEND", "PAGE", "PF1", "PF2", "PF3", "PF4", "PF5", "PF6", "PF7", "PF8", "BREAK", "RESET",
    "TAB", "BACKTAB", "NEWLINE", "UP", "DOWN", "LEFT", "RIGHT", "HOME", "ERASEEOF",
    "ERASEEOS", "ERASEINPUT", "CLEAR", "INSERT", "DELETE", "INSLINE", "DELLINE", NULL };

uint32 t31_char_mode = 0;
uint32 t31_dual = 0;
uint32 t31_auto_lf = 0;

static uint8 buf[SIZE];                                 /* 0 = null */
static uint8 tab[SIZE];
static uint32 cursor, bufadr;
static uint32 by_buffer;                                /* host writes at bufadr, not cursor - p.2-6 */
static uint32 control;                                  /* Set Control */
static uint32 cmd_error, host_lock, key_lock, inserting, break_key, bell;
static uint8 esc[4];                                    /* command being received */
static uint32 esc_len;
static uint8 out[SIZE * 5];                             /* characters for the line */
static uint32 out_len, out_pos;
static uint32 out_keyed;                                /* they came from a key */

/* --- Buffer --- */

static uint32 is_attr(uint32 i)
{
return (buf[i] & 0xF0) == ATTR;
}

static uint32 formatted(void)
{
uint32 i;

for (i = 0; i < SIZE; i++)
    if (is_attr(i))
        return 1;
return 0;
}

/* Position of the attribute that governs i, or -1: the default one, unprotected - p.2-4 */

static int32 field_of(uint32 i)
{
int32 a;

for (a = (int32)i; (a >= 0) && !is_attr(a); a--) ;
return a;
}

static uint32 attr_of(uint32 i)
{
int32 a = field_of(i);

return (a < 0) ? 0 : buf[a] & 0x0F;
}

static uint32 field_end(uint32 i)                       /* position after the field that holds i */
{
for (i++; (i < SIZE) && !is_attr(i); i++) ;
return i;
}

static uint32 line_end(uint32 i)
{
return i - (i % COLS) + COLS;
}

static uint32 closed(uint32 i)                          /* the operator may not write at i */
{
return is_attr(i) || (attr_of(i) & ATTR_PROT);
}

/* Set the modified data tag.  Only keys do.  Figure 2-5 says that data from the host does
   too, but EDX prompts in an unprotected field, asks for modified data and does not expect
   its prompt back. */

static void modified(uint32 i)
{
int32 a = field_of(i);

if ((a >= 0) && !(buf[a] & ATTR_PROT))
    buf[a] |= ATTR_MDT;
}

static uint32 scroll_on(void)
{
return t31_char_mode && !formatted();
}

static void scroll(void)
{
memmove(buf, buf + COLS, SIZE - COLS);
memset(buf + SIZE - COLS, 0, COLS);
}

static uint32 line_feed(uint32 p)                       /* Appendix I */
{
if (p + COLS < SIZE)
    return p + COLS;
if (scroll_on()) {
    scroll();
    return p;
    }
return p % COLS;
}

static uint32 next_place(uint32 p)                      /* after storing a character - p.3-9 */
{
if (p + 1 < SIZE)
    return p + 1;
if (scroll_on()) {
    scroll();
    return SIZE - COLS;
    }
return p;
}

static uint32 opens(uint32 i)                           /* a tab stop - p.3-18 */
{
if (!formatted())
    return tab[i] || (i == 0) || (i == SIZE - 1);
return (i > 0) && is_attr(i - 1) && !closed(i);
}

static uint32 next_tab(uint32 p, int32 step)
{
uint32 i, q = p;

for (i = 0; i < SIZE; i++) {
    q = (q + SIZE + step) % SIZE;
    if (opens(q))
        return q;
    }
return (p == 0) ? SIZE - 1 : 0;
}

/* --- Functions that keys and commands share.  p is the cursor or the buffer address;
       0 = refused.  pp.2-22, 3-16, 3-25 to 3-27 --- */

static uint32 do_erase_eof(uint32 p)
{
uint32 e = line_end(p), f = field_end(p);

if (closed(p))
    return 0;
if (f < e)
    e = f;
memset(buf + p, 0, e - p);
return 1;
}

static void do_erase_eos(uint32 p)
{
uint32 f = formatted();

for (; p < SIZE; p++)
    if (!f || !closed(p))
        buf[p] = 0;
}

static uint32 do_erase_input(void)                      /* returns the new position */
{
uint32 i, f = formatted();

if (!f) {
    memset(buf, 0, SIZE);
    return 0;
    }
for (i = 0; i < SIZE; i++) {
    if (!closed(i))
        buf[i] = 0;
    else if (is_attr(i) && !(buf[i] & ATTR_PROT))
        buf[i] &= ~ATTR_MDT;
    }
if (!closed(0))
    return 0;
i = next_tab(0, 1);                                     /* first unprotected field, if any */
return opens(i) ? i : 0;
}

static void do_clear(void)
{
memset(buf, 0, SIZE);
memset(tab, 0, SIZE);
}

static uint32 do_insert(uint32 p, uint8 c)
{
uint32 n, e = field_end(p);

if (closed(p))
    return 0;
for (n = p; (n < e) && buf[n]; n++) ;
if (n == e)                                             /* no null to use up */
    return 0;
memmove(buf + p + 1, buf + p, n - p);
buf[p] = c;
return 1;
}

static uint32 do_delete(uint32 p)
{
uint32 e = line_end(p), f = field_end(p);

if (closed(p))
    return 0;
if (f < e)
    e = f;
memmove(buf + p, buf + p + 1, e - p - 1);
buf[e - 1] = 0;
return 1;
}

static uint32 line_open(uint32 l)                       /* no attribute or protected data in the line */
{
uint32 i;

for (i = l; i < l + COLS; i++)
    if (closed(i))
        return 0;
return 1;
}

static uint32 do_insert_line(uint32 p)
{
uint32 i, l = p - (p % COLS), n, last = SIZE, e;

if (!line_open(l))
    return 0;
e = field_end(l);
if (formatted()) {                                      /* use up the last null line */
    for (n = l; n + COLS <= e; n += COLS) {
        for (i = 0; (i < COLS) && !buf[n + i]; i++) ;
        if (i == COLS)
            last = n;
        }
    if (last == SIZE)
        return 0;
    }
else last = SIZE - COLS;
memmove(buf + l + COLS, buf + l, last - l);
memset(buf + l, 0, COLS);
return 1;
}

static uint32 do_delete_line(uint32 p)
{
uint32 l = p - (p % COLS), e;

if (!line_open(l))
    return 0;
e = field_end(l);
memmove(buf + l, buf + l + COLS, e - l - COLS);
memset(buf + e - COLS, 0, COLS);
return 1;
}

static void move(uint32 key)                            /* p.3-27 */
{
switch (key) {
    case T31_UP: cursor = (cursor + SIZE - COLS) % SIZE; break;
    case T31_DOWN: cursor = (cursor + COLS) % SIZE; break;
    case T31_LEFT: cursor = (cursor + SIZE - 1) % SIZE; break;
    case T31_RIGHT: cursor = (cursor + 1) % SIZE; break;
    default: cursor = 0; break;
    }
}

/* --- To the host --- */

static void put(uint8 c)
{
if (out_len < sizeof(out))
    out[out_len++] = c;
}

/* A line holds nothing back: what no one reads is lost.  EDX counts on it: it reads two
   of the three characters of a PF key and then writes. */

void t31_lost(void)
{
if (out_keyed)
    out_pos = out_len = 0;
}

static void out_begin(uint32 keyed)
{
if (out_pos == out_len)
    out_pos = out_len = 0;
if (!keyed)
    t31_lost();
out_keyed = keyed;
}

static void put_address(uint8 cmd, uint32 p)
{
put(ESC);
put(cmd);
put((uint8)(0x20 + p / COLS));
put((uint8)(0x20 + p % COLS));
}

static uint8 bit7(uint32 bits)                          /* bit 7 is the inverse of bit 6 - p.2-20 */
{
return (uint8)(bits | ((bits & 0x20) ? 0 : 0x40));
}

/* Send positions from to to-1 - pp.2-8, 2-9.  A null goes as a space - p.3-8 */

static void send_screen(uint32 from, uint32 to, uint32 keyed)
{
uint32 i, mode = control & CTL_UNPROT, any = 0, use = 1, f = formatted();

out_begin(keyed);
if (!f)
    mode = 0;
for (i = from; i < to; i++) {
    if (f && (is_attr(i) || (i == from))) {             /* a field, or the rest of one */
        uint32 a = attr_of(i);
        use = (mode == 0) || ((mode == CTL_MODIFIED) ? (a & ATTR_MDT) : !(a & ATTR_PROT));
        if (use && (mode == CTL_MODIFIED)) {
            put_address('X', is_attr(i) && (i + 1 < SIZE) ? i + 1 : i);
            any = 1;
            buf[field_of(i)] &= ~ATTR_MDT;
            }
        else if (use && is_attr(i)) {
            put(ESC);
            put('3');
            put((uint8)(0x40 | a));
            any = 1;
            }
        if (is_attr(i))
            continue;
        }
    if (use) {
        put((uint8)(buf[i] ? buf[i] : ' '));
        any = 1;
        }
    }
if (!any && (mode == CTL_MODIFIED))
    put_address('X', from);
else if (!any) {
    put(ESC);
    put('3');
    put((uint8)(0x40 | attr_of(from)));
    }
put(TURN);
}

int32 t31_next(void)
{
return (out_pos < out_len) ? out[out_pos++] : -1;
}

uint32 t31_waiting(void)
{
return out_len - out_pos;
}

uint32 t31_take_break(void)
{
uint32 b = break_key;

break_key = 0;
return b;
}

/* --- From the host --- */

static void command(void)
{
uint32 *at = by_buffer ? &bufadr : &cursor;
uint32 row, col, ok = 1;

switch (esc[1]) {
    case '0': tab[*at] = 1; break;
    case '1': tab[*at] = 0; break;
    case '2': *at = next_tab(*at, -1); break;
    case '3':
        if ((ok = (esc[2] >= 0x20) && !t31_char_mode)) {
            buf[*at] = (uint8)(ATTR | (esc[2] & 0x0F));
            *at = next_place(*at);
            }
        break;
    case '5':
        out_begin(0);
        put_address('Y', cursor);
        put(TURN);
        break;
    case '6':
        out_begin(0);
        put(ESC);
        put('6');
        put(bit7((cmd_error ? ST_CMDERR : 0) | (key_lock ? ST_LOCKED : 0)));
        put(bit7(t31_char_mode ? 0 : 0x20));
        put(TURN);
        cmd_error = 0;
        break;
    case '7':                                           /* p.2-21 */
        out_begin(0);
        put(ESC);
        put('7');
        put(bit7((t31_char_mode ? 0 : 0x20) | 0x08 | 0x01));
        put(bit7((t31_dual ? 0x20 : 0) | 0x08 | (t31_auto_lf ? 0x04 : 0) | 0x02 |
                         (t31_char_mode ? 1 : 0)));
        put(TURN);
        break;
    case '8':
        if ((ok = !t31_char_mode))
            send_screen(0, SIZE, 0);
        break;
    case '9': control = esc[2]; break;
    case 'A': case 'B': case 'C': case 'D': case 'H':
        by_buffer = 0;
        move((esc[1] == 'A') ? T31_UP : (esc[1] == 'B') ? T31_DOWN :
             (esc[1] == 'C') ? T31_RIGHT : (esc[1] == 'D') ? T31_LEFT : T31_HOME);
        break;
    case 'E': case 'S': case 'U': case 'V': case 'W': break;
    case 'I': ok = do_erase_eof(*at); break;
    case 'J': do_erase_eos(*at); break;
    case 'K': *at = do_erase_input(); break;
    case 'L': do_clear(); *at = 0; break;
    case 'N': case 'O':
        if ((ok = !t31_char_mode && ((esc[1] == 'N') ? do_insert_line(*at) : do_delete_line(*at))))
            *at -= *at % COLS;
        break;
    case 'P':
        if ((ok = !t31_char_mode && (esc[2] >= 0x20) && do_insert(*at, esc[2])))
            *at = next_place(*at);
        break;
    case 'Q': ok = !t31_char_mode && do_delete(*at); break;
    case 'X': case 'Y':
        row = esc[2] - 0x20u;
        col = esc[3] - 0x20u;
        if (!(ok = (row < LINES) && (col < COLS)))
            break;
        by_buffer = (esc[1] == 'X');
        *(by_buffer ? &bufadr : &cursor) = row * COLS + col;
        break;
    case 'Z':
        cursor = bufadr;
        by_buffer = 0;
        break;
    case ':': host_lock = 1; break;
    case ';': host_lock = 0; break;
    default: ok = 0; break;
    }
if (!ok)
    cmd_error = 1;
}

void t31_receive(uint8 c)
{
uint32 *at = by_buffer ? &bufadr : &cursor;

c &= 0x7F;                                              /* space parity: not checked - p.3-7 */
if (esc_len) {
    esc[esc_len++] = c;
    if (esc_len < ((esc[1] == 'X') || (esc[1] == 'Y') ? 4u :
                   (esc[1] == '3') || (esc[1] == '9') || (esc[1] == 'P') ? 3u : 2u))
        return;
    esc_len = 0;
    command();
    return;
    }
switch (c) {                                            /* Figure A-2 */
    case ESC:
        esc[0] = ESC;
        esc_len = 1;
        return;
    case 0x07: bell = 1; return;
    case 0x08: *at = (*at + SIZE - 1) % SIZE; return;
    case 0x09: *at = next_tab(*at, 1); return;
    case 0x0A: case 0x0B: *at = line_feed(*at); return;
    case 0x0C: *at = scroll_on() ? line_feed(*at) : do_erase_input(); return;
    case 0x0D:                                          /* p.3-9 */
        *at -= *at % COLS;
        if (t31_auto_lf)
            *at = line_feed(*at);
        return;
    case 0x7F: return;
    default: break;
    }
if (c < 0x20)
    return;
if (!t31_dual && (c >= 'a') && (c <= 'z'))              /* MONO - p.3-6 */
    c -= 0x20;
buf[*at] = c;                                           /* may replace an attribute - p.2-5 */
*at = next_place(*at);
}

/* --- Keyboard --- */

static void refuse(void)                                /* LOCK-FORMAT CHECK - p.2-30 */
{
key_lock = 1;
bell = 1;
}

/* In character mode a key only sends its code - Figure A-1 */

static const struct { uint32 key; const char *code; } char_codes[] = {
    { T31_SEND, "\r" }, { T31_NEWLINE, "\r" }, { T31_TAB, "\t" }, { T31_LEFT, "\b" },
    { T31_UP, "\033A" }, { T31_DOWN, "\033B" }, { T31_RIGHT, "\033C" }, { T31_HOME, "\033H" },
    { T31_EREOF, "\033I" }, { T31_EREOS, "\033J" }, { T31_ERINPUT, "\033K" },
    { T31_CLEAR, "\033L" }, { T31_DEL, "\177" }, { 0, NULL } };

void t31_key(uint32 key)
{
uint32 i, line = cursor - (cursor % COLS), ok = 1;
const char *s;

if (key == T31_RESET) {
    key_lock = 0;
    return;
    }
if (key == T31_BREAK) {
    break_key = 1;
    return;
    }
if (host_lock || key_lock) {                            /* LOCK-SYSTEM COMMAND, or still locked */
    key_lock = 1;
    bell = 1;
    return;
    }
if ((key >= T31_PF1) && (key <= T31_PF8)) {             /* p.3-27 */
    out_begin(1);
    put(ESC);
    put((uint8)('a' + key - T31_PF1));
    put(TURN);
    return;
    }
if (t31_char_mode) {
    for (i = 0; char_codes[i].code; i++)
        if (char_codes[i].key == key) {
            out_begin(1);
            for (s = char_codes[i].code; *s; s++)
                put((uint8)*s);
            return;
            }
    refuse();                                           /* a block mode key */
    return;
    }
switch (key) {
    case T31_SEND:                                      /* Send Line Option is on - p.3-7 */
        send_screen(line, line + COLS, 1);
        cursor = (line + COLS) % SIZE;                  /* CR/CR-LF is CR-LF - p.3-17 */
        break;
    case T31_PAGE:
        send_screen(0, SIZE, 1);
        cursor = 0;
        break;
    case T31_TAB: cursor = next_tab(cursor, 1); break;
    case T31_BACKTAB: cursor = next_tab(cursor, -1); break;
    case T31_NEWLINE: cursor = (line + (t31_auto_lf ? 2 : 1) * COLS) % SIZE; break;     /* p.3-20 */
    case T31_UP: case T31_DOWN: case T31_LEFT: case T31_RIGHT: case T31_HOME:
        move(key);
        break;
    case T31_EREOF: ok = do_erase_eof(cursor); break;
    case T31_EREOS: do_erase_eos(cursor); break;
    case T31_ERINPUT: cursor = do_erase_input(); break;
    case T31_CLEAR: do_clear(); cursor = 0; break;
    case T31_INS: inserting = !inserting; break;
    case T31_DEL: ok = do_delete(cursor); break;
    case T31_INSLINE:
    case T31_DELLINE:
        if ((ok = (key == T31_INSLINE) ? do_insert_line(cursor) : do_delete_line(cursor)))
            cursor = line;
        break;
    default: break;
    }
if (!ok)
    refuse();
else if ((key == T31_EREOF) || (key == T31_DEL) || (key == T31_INSLINE) || (key == T31_DELLINE))
    modified(cursor);
}

void t31_graphic(uint8 c)
{
if (host_lock || key_lock) {
    key_lock = 1;
    bell = 1;
    return;
    }
if (!t31_dual && (c >= 'a') && (c <= 'z'))
    c -= 0x20;
if (t31_char_mode) {
    out_begin(1);
    put(c);
    return;
    }
if (inserting ? !do_insert(cursor, c) : closed(cursor)) {
    refuse();
    return;
    }
if (!inserting)
    buf[cursor] = c;
modified(cursor);
cursor = next_place(cursor);
}

/* --- Telnet session --- */

static const struct { const char *seq; uint32 key; } seqs[] = {
    { "[A", T31_UP }, { "[B", T31_DOWN }, { "[C", T31_RIGHT }, { "[D", T31_LEFT },
    { "OA", T31_UP }, { "OB", T31_DOWN }, { "OC", T31_RIGHT }, { "OD", T31_LEFT },
    { "[H", T31_HOME }, { "OH", T31_HOME }, { "[1~", T31_HOME },
    { "OP", T31_PF1 }, { "OQ", T31_PF1 + 1 }, { "OR", T31_PF1 + 2 }, { "OS", T31_PF1 + 3 },
    { "[11~", T31_PF1 }, { "[12~", T31_PF1 + 1 }, { "[13~", T31_PF1 + 2 },
    { "[14~", T31_PF1 + 3 }, { "[15~", T31_PF1 + 4 }, { "[17~", T31_PF1 + 5 },
    { "[18~", T31_PF1 + 6 }, { "[19~", T31_PF8 },
    { "[20~", T31_INSLINE }, { "[21~", T31_DELLINE }, { "[24~", T31_PAGE },
    { "[Z", T31_BACKTAB }, { "[2~", T31_INS }, { "[3~", T31_DEL }, { NULL, 0 } };

static const struct { char c; uint32 key; } ctrls[] = {
    { '\r', T31_SEND }, { '\t', T31_TAB }, { '\b', T31_LEFT }, { 0x7F, T31_LEFT },
    { 'N' - '@', T31_NEWLINE }, { 'F' - '@', T31_EREOF }, { 'X' - '@', T31_EREOS },
    { 'K' - '@', T31_ERINPUT }, { 'W' - '@', T31_CLEAR }, { 'R' - '@', T31_RESET },
    { 'B' - '@', T31_BREAK }, { 0, 0 } };

static char seq[8];                                     /* escape sequence being typed */
static uint32 seq_len;

void t31_typed(int32 c)
{
uint32 i, partial = 0;

if (seq_len) {
    if ((seq_len == 1) && (c == ESC)) {                 /* ESC ESC */
        t31_key(T31_PF8);
        return;
        }
    if (seq_len < sizeof(seq) - 1)
        seq[seq_len++] = (char)c;
    seq[seq_len] = 0;
    for (i = 0; seqs[i].seq; i++) {
        if (strcmp(seqs[i].seq, seq + 1) == 0) {
            seq_len = 0;
            t31_key(seqs[i].key);
            return;
            }
        if (strncmp(seqs[i].seq, seq + 1, seq_len - 1) == 0)
            partial = 1;
        }
    if (partial || ((seq[1] == '[') && ((c < 0x40) || (seq_len == 2))))
        return;                                         /* wait for its end */
    seq_len = 0;
    if ((seq[1] == '[') || (seq[1] == 'O'))
        return;                                         /* a key that the 3101 does not have */
    t31_key(T31_PF8);                                   /* ESC, then an ordinary key */
    }
if (c == ESC) {
    seq_len = 1;
    return;
    }
if (c == 'L' - '@') {
    t31_repaint();
    return;
    }
for (i = 0; ctrls[i].c; i++)
    if (c == ctrls[i].c) {
        t31_key(ctrls[i].key);
        return;
        }
if (t31_char_mode && (c > 0) && (c < 0x20)) {           /* ALT and a letter - p.3-22 */
    out_begin(1);
    put((uint8)c);
    }
else if ((c >= 0x20) && (c < 0x7F))
    t31_graphic((uint8)c);
}

void t31_typed_idle(void)
{
if (seq_len == 1) {                                     /* ESC on its own */
    seq_len = 0;
    t31_key(T31_PF8);
    }
}

static uint16 shown[SIZE];
static uint32 shown_cursor, shown_state, painted;
static char text[SIZE * 24 + 64];

void t31_repaint(void)
{
memset(shown, 0xFF, sizeof(shown));                     /* matches nothing */
painted = 0;
}

/* Style and character to show at i */

static uint16 face(uint32 i, uint32 attr)
{
uint32 style = attr & ATTR_DISPLAY;

if (is_attr(i) || (style == ATTR_HIDE) || (buf[i] <= ' '))
    return ' ';
return (uint16)((style << 8) | buf[i]);
}

const char *t31_paint(void)
{
char *t = text;
uint32 i, attr = 0, at = SIZE, style = ~0u, moved = 0, state;
uint16 want;

if (!painted)
    t += sprintf(t, "\033[0m\033[2J\033[?7l");          /* clear, no wrap */
for (i = 0; i < SIZE; i++) {
    if (is_attr(i))
        attr = buf[i];
    want = face(i, attr);
    if (shown[i] == want)
        continue;
    shown[i] = want;
    if (!moved)
        t += sprintf(t, "\033[?25l");
    moved = 1;
    if ((at != i) || ((i % COLS) == 0))
        t += sprintf(t, "\033[%u;%uH", i / COLS + 1, i % COLS + 1);
    at = i + 1;
    if (style != (uint32)(want >> 8)) {
        style = want >> 8;
        t += sprintf(t, "%s", (style == ATTR_HIGH) ? "\033[0;1m" :
                              (style == ATTR_BLINK) ? "\033[0;5m" : "\033[0m");
        }
    *t++ = (char)want;
    }
state = ((host_lock || key_lock) ? 1 : 0) | (inserting ? 2 : 0);
if (moved || !painted || (state != shown_state) || (cursor != shown_cursor))
    t += sprintf(t, "\033[0m\033[%u;%uH%s%s", cursor / COLS + 1, cursor % COLS + 1,
                 inserting ? "\033[3 q" : "\033[4 q", (state & 1) ? "\033[?25l" : "\033[?25h");
if (bell)
    *t++ = 7;
*t = 0;
bell = 0;
painted = 1;
shown_state = state;
shown_cursor = cursor;
return text;
}

/* The screen as text; trailing blanks are dropped */

void t31_show(FILE *st)
{
uint32 l, i, n, attr = 0;
char row[COLS + 1];

fprintf(st, "cursor line %u column %u%s%s%s\n", cursor / COLS + 1, cursor % COLS + 1,
        host_lock ? ", keyboard locked by the host" : "",
        key_lock ? ", keyboard locked (press RESET)" : "", inserting ? ", insert mode" : "");
for (l = i = 0; l < LINES; l++) {
    for (n = 0; n < COLS; n++, i++) {
        if (is_attr(i))
            attr = buf[i];
        row[n] = (char)face(i, attr);
        }
    while ((n > 0) && (row[n - 1] == ' '))
        n--;
    row[n] = 0;
    fprintf(st, "|%s\n", row);
    }
}

void t31_power_on(void)
{
do_clear();
cursor = bufadr = by_buffer = control = 0;
cmd_error = host_lock = key_lock = inserting = break_key = 0;
esc_len = seq_len = out_len = out_pos = out_keyed = bell = 0;
}
