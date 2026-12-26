/* series1_panel.c: IBM Series/1 Programmer Console (Front Panel)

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

   IBM 4956 Model K00 Description: GA34-0851-0, Chapter 3 (pages 31-56)
   IBM Series/1 Principles of Operation: GA34-0152-0

   This module implements the graphical programmer console display using the
   sim_video pixel buffer API with the pre-rendered BMP background.

   Rendering approach:
   - The BMP background (1026x1540, zlib-compressed) is decompressed once at init and
     stored as an ARGB8888 pixel buffer.
   - The window opens at a size that suits the display (sim_video: SIM_VID_AUTOSIZE), and
     can be resized.  The panel keeps its shape; its background colour fills the rest.
   - The background is scaled to the window's pixels, by averaging, when their number
     changes.  Each frame: copy that, overlay the lit lamps and the switch positions with
     smooth edges, push via vid_draw_window.
   - Lamp positions are in SVG coordinates.
   - Input is received via an SDL event watcher callback.
   - sim_vm_read hook keeps the display alive at the sim> prompt.
*/

#include "series1_defs.h"
#include "sim_video.h"

#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)

#include <SDL.h>
#include <math.h>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#else
#include <unistd.h>
#include <sys/select.h>
#endif
#include <errno.h>

/* Panel logical dimensions (matches BMP background) */

#define PANEL_WIDTH          1026
#define PANEL_HEIGHT         1540
#define PANEL_BMP_ORIG_SIZE  4743254                     /* uncompressed BMP size in bytes */

#define BASIC_HEIGHT         528                         /* the basic console, at the top of it */
#define PANEL_ASPECT         ((double)PANEL_WIDTH / view_height)

#define PANEL_FRAME_MS       33                          /* least time between two frames */

/* SVG coordinate transform to BMP pixel coordinates
   SVG viewBox: (128, 68, 440, 660) -> pixel (0, 0, 1026, 1540)
   scale_x = 1026.0 / 440.0 = 2.3318
   scale_y = 1540.0 / 660.0 = 2.3333 */

#define SVG_OX  128.0
#define SVG_OY  68.0
#define SVG_SX  (1026.0 / 440.0)
#define SVG_SY  (1540.0 / 660.0)

#define PX(sx)  ((int)(((sx) - SVG_OX) * SVG_SX + 0.5))
#define PY(sy)  ((int)(((sy) - SVG_OY) * SVG_SY + 0.5))

/* Lamp radius, in SVG units */

#define LED_RADIUS  6.0

/* Lamp position, in SVG coordinates */

typedef struct {
    double  svg_x, svg_y;
} LED_POS;

/* 16-bit data display LEDs (y=357.43)
   Left to right = IBM bit 0 (MSB) through bit 15 (LSB) */

static LED_POS data_leds[16] = {
    { 173.60, 357.43 }, { 193.05, 357.43 },             /* bits 0-1 */
    { 220.18, 357.43 }, { 240.12, 357.43 },             /* bits 2-3 */
    { 268.44, 357.43 }, { 287.89, 357.43 },             /* bits 4-5 */
    { 315.03, 357.43 }, { 334.96, 357.43 },             /* bits 6-7 */
    { 363.29, 357.43 }, { 382.74, 357.43 },             /* bits 8-9 */
    { 409.87, 357.43 }, { 429.81, 357.43 },             /* bits 10-11 */
    { 456.32, 357.43 }, { 475.77, 357.43 },             /* bits 12-13 */
    { 502.90, 357.43 }, { 522.84, 357.43 }              /* bits 14-15 */
};

/* Status LEDs (y=163.15) */

static LED_POS led_load   = { 176.25, 163.15 };
static LED_POS led_wait   = { 222.32, 163.15 };
static LED_POS led_run    = { 268.40, 163.15 };
static LED_POS led_power  = { 444.38, 163.15 };

/* Level LEDs (y=468.33) */

static LED_POS level_leds[4] = {
    { 221.13, 468.33 },                                  /* L0 */
    { 244.19, 468.33 },                                  /* L1 */
    { 266.49, 468.33 },                                  /* L2 */
    { 288.59, 468.33 }                                   /* L3 */
};

/* Control LEDs */

static LED_POS led_check       = { 171.89, 420.51 };
static LED_POS led_stop        = { 502.50, 421.29 };
static LED_POS led_soa         = { 362.50, 468.33 };
static LED_POS led_istep       = { 408.29, 468.33 };
static LED_POS led_chk_restart = { 454.73, 468.33 };
static LED_POS led_soe         = { 501.17, 468.33 };

/* Button hit region */

typedef struct {
    int     x, y, w, h;                                 /* BMP pixel rect */
    int     action;                                     /* CON_ACT_* (defined in series1_defs.h) */
} S1_BTN;

/* Helper macro: define button region from SVG coords */

#define BTN_W   43.945                                  /* the whole key as drawn */
#define BTN_H   44.0

#define SVGBTN(sx, sy, sw, sh, act) { PX(sx), PY(sy), \
    (int)((sw) * SVG_SX + 0.5), (int)((sh) * SVG_SY + 0.5), (act) }

static S1_BTN buttons[] = {
/* Register selection (gray buttons) */
SVGBTN(161.641, 500.828, BTN_W, BTN_H, CON_ACT_PSW),
SVGBTN(208.613, 500.828, BTN_W, BTN_H, CON_ACT_OPREG),
SVGBTN(255.586, 500.828, BTN_W, BTN_H, CON_ACT_CIAR),
SVGBTN(302.558, 500.828, BTN_W, BTN_H, CON_ACT_SAR),
SVGBTN(161.641, 547.633, BTN_W, BTN_H, CON_ACT_LSR),
SVGBTN(208.613, 547.633, BTN_W, BTN_H, CON_ACT_AKR),
SVGBTN(255.586, 547.633, BTN_W, BTN_H, CON_ACT_IAR),
SVGBTN(302.558, 547.633, BTN_W, BTN_H, CON_ACT_MAINSTG),
SVGBTN(161.641, 594.438, BTN_W, BTN_H, CON_ACT_R0),
SVGBTN(208.613, 594.438, BTN_W, BTN_H, CON_ACT_R0 + 1),
SVGBTN(255.586, 594.438, BTN_W, BTN_H, CON_ACT_R0 + 2),
SVGBTN(302.558, 594.438, BTN_W, BTN_H, CON_ACT_R0 + 3),
SVGBTN(161.641, 641.244, BTN_W, BTN_H, CON_ACT_R0 + 4),
SVGBTN(208.613, 641.244, BTN_W, BTN_H, CON_ACT_R0 + 5),
SVGBTN(255.586, 641.244, BTN_W, BTN_H, CON_ACT_R0 + 6),
SVGBTN(302.558, 641.244, BTN_W, BTN_H, CON_ACT_R0 + 7),
/* Hex keypad (white buttons) */
SVGBTN(349.530, 500.828, BTN_W, BTN_H, CON_ACT_HEX0 + 0x0),
SVGBTN(396.503, 500.828, BTN_W, BTN_H, CON_ACT_HEX0 + 0x1),
SVGBTN(444.090, 500.828, BTN_W, BTN_H, CON_ACT_HEX0 + 0x2),
SVGBTN(490.447, 500.828, BTN_W, BTN_H, CON_ACT_HEX0 + 0x3),
SVGBTN(349.530, 547.633, BTN_W, BTN_H, CON_ACT_HEX0 + 0x4),
SVGBTN(396.503, 547.633, BTN_W, BTN_H, CON_ACT_HEX0 + 0x5),
SVGBTN(444.090, 547.633, BTN_W, BTN_H, CON_ACT_HEX0 + 0x6),
SVGBTN(490.447, 547.633, BTN_W, BTN_H, CON_ACT_HEX0 + 0x7),
SVGBTN(349.530, 594.438, BTN_W, BTN_H, CON_ACT_HEX0 + 0x8),
SVGBTN(396.503, 594.438, BTN_W, BTN_H, CON_ACT_HEX0 + 0x9),
SVGBTN(444.090, 594.438, BTN_W, BTN_H, CON_ACT_HEX0 + 0xA),
SVGBTN(490.447, 594.438, BTN_W, BTN_H, CON_ACT_HEX0 + 0xB),
SVGBTN(349.530, 641.244, BTN_W, BTN_H, CON_ACT_HEX0 + 0xC),
SVGBTN(396.503, 641.244, BTN_W, BTN_H, CON_ACT_HEX0 + 0xD),
SVGBTN(444.090, 641.244, BTN_W, BTN_H, CON_ACT_HEX0 + 0xE),
SVGBTN(490.447, 641.244, BTN_W, BTN_H, CON_ACT_HEX0 + 0xF),
/* Control buttons row (y=387): Check, Reset, Lock, Store, DataBuf, ConIntr, Start, Stop */
SVGBTN(161.641, 387.139, BTN_W, BTN_H, CON_ACT_CHECK),
SVGBTN(208.613, 387.139, BTN_W, BTN_H, CON_ACT_RESET),
SVGBTN(255.586, 387.139, BTN_W, BTN_H, CON_ACT_LOCK),
SVGBTN(302.558, 387.139, BTN_W, BTN_H, CON_ACT_STORE),
SVGBTN(349.530, 387.139, BTN_W, BTN_H, CON_ACT_DATABUF),
SVGBTN(396.503, 387.139, BTN_W, BTN_H, CON_ACT_CON_INTR),
SVGBTN(444.090, 387.139, BTN_W, BTN_H, CON_ACT_START),
SVGBTN(490.447, 387.139, BTN_W, BTN_H, CON_ACT_STOP_BTN),
/* Toggle buttons row: LevelSel, Lev0-3, SegReg, StopAddr, InstrStep, ChkRestart, StopErr */
SVGBTN(161.641, 435.109, BTN_W, BTN_H, CON_ACT_LEVEL),
SVGBTN(302.558, 433.944, BTN_W, BTN_H, CON_ACT_SEG_REG),
SVGBTN(349.530, 433.944, BTN_W, BTN_H, CON_ACT_STOP_ADDR),
SVGBTN(396.503, 433.944, BTN_W, BTN_H, CON_ACT_INST_STEP),
SVGBTN(444.090, 433.944, BTN_W, BTN_H, CON_ACT_CHK_RESTART),
SVGBTN(490.447, 433.944, BTN_W, BTN_H, CON_ACT_STOP_ERROR),
/* Load button (green, top panel) */
SVGBTN(166.055, 181.114, 43.945, 43.086, CON_ACT_LOAD),
/* Toggle switches (narrow vertical tracks) */
SVGBTN(377.886, 125.479, 15.004, 43.086, CON_ACT_IPL_SOURCE),
SVGBTN(377.886, 181.114, 15.004, 43.086, CON_ACT_MODE),
{ 0, 0, 0, 0, CON_ACT_NONE }                          /* sentinel */
};

#define NUM_BUTTONS (sizeof(buttons) / sizeof(buttons[0]) - 1)

/* sim_video display state */

static VID_DISPLAY  *panel_vptr = NULL;
static int           view_height = PANEL_HEIGHT;         /* rows of the picture in the window */

/* Pixel buffers */

static uint32       *bmp_pixels = NULL;                 /* persistent BMP background (1026x1540) */
static uint32       *back_pixels = NULL;                /* background at the window's size */
static uint32       *panel_pixels = NULL;               /* working buffer, same size */

/* The window's pixels, which can be more than its points on a high-DPI display, and
   the part of them that the panel takes */

static int32         render_w = 0;
static int32         render_h = 0;
static int32         panel_x, panel_y, panel_w, panel_h;
static Uint32        panel_windowID = 0;
static Uint32        last_frame = 0;

/* Panel state */

int                  panel_active = 0;
int                  sdl_initialized = 0;
static int           auto_ipl_done = 0;                  /* one-shot: auto-IPL on first prompt */

/* External CPU state (most declared in series1_defs.h) */

extern uint32  current_level;
extern uint32  wait_state;
extern uint16  con_get_display_value(void);

/* Embedded zlib-compressed BMP data (linked from series1_panel_data.c via .incbin) */

extern const unsigned char panel_bmp_zdata[];
extern const unsigned char panel_bmp_zend[];

/* ---- Inflate (RFC 1950 and 1951), so that the panel needs no zlib ---- */

typedef struct {
    const unsigned char *in, *in_end;
    uint32          bits;                               /* bits read but not used */
    int             nbits;
    unsigned char   *out;
    size_t          pos, size;
    int             error;
} INFLATE;

typedef struct {
    uint16          count[16];                          /* codes of each length */
    uint16          symbol[288];                        /* symbols in code order */
} HUFFMAN;

static uint32 inf_bits(INFLATE *z, int n)
{
uint32 v;

while (z->nbits < n) {
    if (z->in >= z->in_end) {
        z->error = 1;
        return 0;
        }
    z->bits |= (uint32)*z->in++ << z->nbits;
    z->nbits += 8;
    }
v = z->bits & ((1u << n) - 1);
z->bits >>= n;
z->nbits -= n;
return v;
}

static void inf_table(HUFFMAN *h, const uint8 *length, int n)
{
uint16 next[16];
int i;

memset(h, 0, sizeof(*h));
for (i = 0; i < n; i++)
    h->count[length[i]]++;
h->count[0] = 0;
next[1] = 0;
for (i = 1; i < 15; i++)
    next[i + 1] = next[i] + h->count[i];
for (i = 0; i < n; i++)
    if (length[i] != 0)
        h->symbol[next[length[i]]++] = (uint16)i;
}

static int inf_symbol(INFLATE *z, const HUFFMAN *h)
{
int len, code = 0, first = 0, index = 0;

for (len = 1; len < 16 && !z->error; len++) {
    code |= (int)inf_bits(z, 1);
    if (code - first < h->count[len])
        return h->symbol[index + code - first];
    index += h->count[len];
    first = (first + h->count[len]) << 1;
    code <<= 1;
    }
z->error = 1;
return 256;                                             /* ends the block */
}

static void inf_block(INFLATE *z, const HUFFMAN *lit, const HUFFMAN *dist)
{
static const uint16 len_base[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const uint8 len_extra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const uint16 dist_base[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
int sym, d;
size_t len, back;

while ((sym = inf_symbol(z, lit)) != 256 && !z->error) {
    if (sym < 256) {
        if (z->pos >= z->size) {
            z->error = 1;
            return;
            }
        z->out[z->pos++] = (unsigned char)sym;
        continue;
        }
    sym -= 257;
    if (sym >= 29) {
        z->error = 1;
        return;
        }
    len = len_base[sym] + inf_bits(z, len_extra[sym]);
    d = inf_symbol(z, dist);
    if (d >= 30) {
        z->error = 1;
        return;
        }
    back = dist_base[d] + inf_bits(z, (d < 4) ? 0 : (d / 2 - 1));
    if (z->error || back > z->pos || len > z->size - z->pos) {
        z->error = 1;
        return;
        }
    while (len-- > 0) {
        z->out[z->pos] = z->out[z->pos - back];
        z->pos++;
        }
    }
}

/* Returns the number of bytes in out, 0 after an error */

static size_t inflate_zlib(const unsigned char *in, size_t in_len, unsigned char *out, size_t size)
{
static const uint8 order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
INFLATE z;
HUFFMAN lit, dist;
uint8 length[288 + 32];
uint32 last, type, n, nlit, ndist, nlen;

memset(&z, 0, sizeof(z));
z.in = in + 2;                                          /* zlib header */
z.in_end = in + in_len;
z.out = out;
z.size = size;
do {
    last = inf_bits(&z, 1);
    type = inf_bits(&z, 2);
    if (type == 0) {                                    /* stored */
        z.bits = 0;
        z.nbits = 0;
        n = inf_bits(&z, 16);
        inf_bits(&z, 16);
        if (z.error || n > (size_t)(z.in_end - z.in) || n > z.size - z.pos)
            return 0;
        memcpy(z.out + z.pos, z.in, n);
        z.in += n;
        z.pos += n;
        }
    else if (type == 1) {                               /* fixed codes */
        for (n = 0; n < 288; n++)
            length[n] = (n < 144) ? 8 : (n < 256) ? 9 : (n < 280) ? 7 : 8;
        inf_table(&lit, length, 288);
        memset(length, 5, 30);
        inf_table(&dist, length, 30);
        inf_block(&z, &lit, &dist);
        }
    else if (type == 2) {                               /* codes in the data */
        nlit = inf_bits(&z, 5) + 257;
        ndist = inf_bits(&z, 5) + 1;
        nlen = inf_bits(&z, 4) + 4;
        memset(length, 0, sizeof(length));
        for (n = 0; n < nlen; n++)
            length[order[n]] = (uint8)inf_bits(&z, 3);
        inf_table(&lit, length, 19);
        for (n = 0; n < nlit + ndist && !z.error; ) {
            int sym = inf_symbol(&z, &lit);
            uint8 value = 0;
            uint32 repeat = 1;

            if (sym < 16)
                value = (uint8)sym;
            else if (sym == 16) {
                if (n == 0)
                    return 0;
                value = length[n - 1];
                repeat = 3 + inf_bits(&z, 2);
                }
            else if (sym == 17)
                repeat = 3 + inf_bits(&z, 3);
            else
                repeat = 11 + inf_bits(&z, 7);
            if (n + repeat > nlit + ndist)
                return 0;
            while (repeat-- > 0)
                length[n++] = value;
            }
        if (z.error || nlit > 288)
            return 0;
        inf_table(&lit, length, (int)nlit);
        inf_table(&dist, length + nlit, (int)ndist);
        inf_block(&z, &lit, &dist);
        }
    else
        return 0;
    } while (!last && !z.error);
return z.error ? 0 : z.pos;
}

/* ---- BMP decompression and pixel extraction ---- */

static int decode_bmp_to_argb(void)
{
unsigned char *bmp_buf;
int32 width, height;
int16 bpp;
uint32 offset;
int top_down, row, col;
unsigned char *pixel_data;
int row_stride;

/* Decompress */
bmp_buf = (unsigned char *)malloc(PANEL_BMP_ORIG_SIZE);
if (bmp_buf == NULL)
    return -1;
if (inflate_zlib(panel_bmp_zdata, (size_t)(panel_bmp_zend - panel_bmp_zdata),
                 bmp_buf, PANEL_BMP_ORIG_SIZE) != PANEL_BMP_ORIG_SIZE) {
    free(bmp_buf);
    return -1;
    }

/* Parse BMP header */
if (bmp_buf[0] != 'B' || bmp_buf[1] != 'M') {
    free(bmp_buf);
    return -1;
    }
offset = bmp_buf[10] | (bmp_buf[11] << 8) | (bmp_buf[12] << 16) | (bmp_buf[13] << 24);
width  = (int32)(bmp_buf[18] | (bmp_buf[19] << 8) | (bmp_buf[20] << 16) | (bmp_buf[21] << 24));
height = (int32)(bmp_buf[22] | (bmp_buf[23] << 8) | (bmp_buf[24] << 16) | (bmp_buf[25] << 24));
bpp    = (int16)(bmp_buf[28] | (bmp_buf[29] << 8));

top_down = 0;
if (height < 0) {
    height = -height;
    top_down = 1;
    }

if (width != PANEL_WIDTH || height != PANEL_HEIGHT || (bpp != 24 && bpp != 32)) {
    free(bmp_buf);
    return -1;
    }

/* Allocate ARGB pixel buffer */
bmp_pixels = (uint32 *)malloc((size_t)PANEL_WIDTH * PANEL_HEIGHT * sizeof(uint32));
if (bmp_pixels == NULL) {
    free(bmp_buf);
    return -1;
    }

/* Convert BMP pixels to ARGB8888 */
pixel_data = bmp_buf + offset;
row_stride = ((width * (bpp / 8) + 3) & ~3);           /* BMP rows are 4-byte aligned */

for (row = 0; row < PANEL_HEIGHT; row++) {
    int src_row = top_down ? row : (PANEL_HEIGHT - 1 - row);
    unsigned char *src = pixel_data + (size_t)src_row * row_stride;
    uint32 *dst = bmp_pixels + (size_t)row * PANEL_WIDTH;

    if (bpp == 24) {
        for (col = 0; col < PANEL_WIDTH; col++) {
            unsigned char b = src[col * 3 + 0];
            unsigned char g = src[col * 3 + 1];
            unsigned char r = src[col * 3 + 2];
            dst[col] = 0xFF000000u | ((uint32)r << 16) | ((uint32)g << 8) | b;
            }
        }
    else {  /* 32 bpp */
        for (col = 0; col < PANEL_WIDTH; col++) {
            unsigned char b = src[col * 4 + 0];
            unsigned char g = src[col * 4 + 1];
            unsigned char r = src[col * 4 + 2];
            unsigned char a = src[col * 4 + 3];
            dst[col] = ((uint32)a << 24) | ((uint32)r << 16) | ((uint32)g << 8) | b;
            }
        }
    }

free(bmp_buf);
return 0;
}

/* ---- LED drawing (into panel_pixels) ---- */

static uint32 blend(uint32 under, uint32 over, double part)
{
uint32 result = 0xFF000000u;
int shift;

for (shift = 0; shift < 24; shift += 8) {
    double u = (under >> shift) & 0xFF;
    double o = (over >> shift) & 0xFF;
    result |= (uint32)(u + (o - u) * part + 0.5) << shift;
    }
return result;
}

/* A disc at an SVG position.  The pixels on its edge are blended with what is below. */

static void draw_led(double svg_x, double svg_y, int on, uint8 r, uint8 g, uint8 b)
{
uint32 color = 0xFF000000u | ((uint32)r << 16) | ((uint32)g << 8) | b;
double cx, cy, radius;
int x, y;

if (!on)
    return;                                             /* off = background shows through */
if (PY(svg_y) >= view_height)
    return;                                             /* not on the basic console */

cx = panel_x + (svg_x - SVG_OX) * SVG_SX * panel_w / PANEL_WIDTH;
cy = panel_y + (svg_y - SVG_OY) * SVG_SY * panel_h / view_height;
radius = LED_RADIUS * SVG_SX * panel_w / PANEL_WIDTH;

for (y = (int)(cy - radius) - 1; y <= (int)(cy + radius) + 1; y++) {
    if (y < 0 || y >= render_h)
        continue;
    for (x = (int)(cx - radius) - 1; x <= (int)(cx + radius) + 1; x++) {
        double dx = x + 0.5 - cx;
        double dy = y + 0.5 - cy;
        double part = radius + 0.5 - sqrt(dx * dx + dy * dy);
        uint32 *pixel;

        if (x < 0 || x >= render_w || part <= 0)
            continue;
        pixel = &panel_pixels[(size_t)y * render_w + x];
        *pixel = blend(*pixel, color, (part > 1) ? 1 : part);
        }
    }
}

/* Draw all LEDs on the panel */

static void draw_all_leds(void)
{
uint16 dispval;
int i, running, stopped;

/* 16-bit data display — IBM bit 0 (MSB) is leftmost */
dispval = con_get_display_value();
for (i = 0; i < 16; i++)
    draw_led(data_leds[i].svg_x, data_leds[i].svg_y,
             (dispval >> (15 - i)) & 1, 255, 0, 0);

/* Status LEDs — all red */
running = (sim_is_running != 0);
stopped = !running;
draw_led(led_load.svg_x, led_load.svg_y, con_loading, 255, 0, 0);
draw_led(led_wait.svg_x, led_wait.svg_y, wait_state, 255, 0, 0);
draw_led(led_run.svg_x, led_run.svg_y, running, 255, 0, 0);
draw_led(led_power.svg_x, led_power.svg_y, 1, 255, 0, 0);

/* Level LEDs — in stop state show display level, otherwise current level.
   GA34-0851 p.3-16: the level being examined may differ from the interrupted level. */
for (i = 0; i < 4; i++) {
    uint32 show_level = stopped ? con_display_level : current_level;
    draw_led(level_leds[i].svg_x, level_leds[i].svg_y,
             ((uint32)i == show_level), 255, 0, 0);
    }

/* Control LEDs */
draw_led(led_check.svg_x, led_check.svg_y, con_check, 255, 0, 0);
draw_led(led_stop.svg_x, led_stop.svg_y, stopped, 255, 0, 0);
draw_led(led_soa.svg_x, led_soa.svg_y, con_stop_on_addr, 255, 0, 0);
draw_led(led_istep.svg_x, led_istep.svg_y, con_instruct_step, 255, 0, 0);
draw_led(led_chk_restart.svg_x, led_chk_restart.svg_y, con_check_restart, 255, 0, 0);
draw_led(led_soe.svg_x, led_soe.svg_y, con_stop_on_error, 255, 0, 0);

/* Toggle switch indicators */
{
    static const double tog_cx = 385.39;
    static const double ipl_top = 133.48;
    static const double ipl_bot = 160.56;
    static const double mode_top = 189.11;
    static const double mode_mid = 202.66;
    static const double mode_bot = 216.44;

    double ipl_cy = (con_ipl_source == 0) ? ipl_top : ipl_bot;
    double mode_cy;
    switch (con_mode) {
        case CON_MODE_AUTO:    mode_cy = mode_top; break;
        case CON_MODE_NORMAL:  mode_cy = mode_mid; break;
        default:               mode_cy = mode_bot; break;
        }
    draw_led(tog_cx, ipl_cy, 1, 51, 51, 51);
    draw_led(tog_cx, mode_cy, 1, 51, 51, 51);
}
}

/* ---- Layout and scaling ---- */

/* The largest rectangle of the panel's shape in the middle of w by h */

static void panel_layout(int w, int h, int *px, int *py, int *pw, int *ph)
{
if ((double)w * view_height > (double)h * PANEL_WIDTH) {
    *ph = h;
    *pw = (int)(h * PANEL_ASPECT + 0.5);
    if (*pw > w)
        *pw = w;
    }
else {
    *pw = w;
    *ph = (int)(w / PANEL_ASPECT + 0.5);
    if (*ph > h)
        *ph = h;
    }
if (*pw < 1)
    *pw = 1;
if (*ph < 1)
    *ph = 1;
*px = (w - *pw) / 2;
*py = (h - *ph) / 2;
}

/* One line of n pixels, step apart, to m pixels, each the average of what it covers */

static void scale_line(const float *in, int n, float *out, int m)
{
double ratio = (double)n / m;
int i, j, k;

for (i = 0; i < m; i++) {
    double from = i * ratio;
    double to = from + ratio;
    double sum[3] = { 0, 0, 0 };

    for (j = (int)from; j < n && j < to; j++) {
        double part = ((j + 1 < to) ? j + 1 : to) - ((j > from) ? j : from);
        for (k = 0; k < 3; k++)
            sum[k] += in[j * 3 + k] * part;
        }
    for (k = 0; k < 3; k++)
        out[i * 3 + k] = (float)(sum[k] / ratio);
    }
}

/* Scale the BMP background into back_pixels, first the rows and then the columns */

static int scale_background(void)
{
float *wide, *line, *result;
int x, y, k;
int longest = (panel_h > view_height) ? panel_h : view_height;

for (x = 0; x < render_w * render_h; x++)
    back_pixels[x] = bmp_pixels[0];
if (panel_w == PANEL_WIDTH && panel_h == view_height) {
    for (y = 0; y < panel_h; y++)
        memcpy(&back_pixels[(size_t)(panel_y + y) * render_w + panel_x],
               &bmp_pixels[(size_t)y * PANEL_WIDTH], PANEL_WIDTH * sizeof(uint32));
    return 0;
    }
if (PANEL_WIDTH > longest)
    longest = PANEL_WIDTH;
if (panel_w > longest)
    longest = panel_w;
wide = (float *)malloc((size_t)panel_w * view_height * 3 * sizeof(float));
line = (float *)malloc((size_t)longest * 3 * sizeof(float));
result = (float *)malloc((size_t)longest * 3 * sizeof(float));
if (wide == NULL || line == NULL || result == NULL) {
    free(wide);
    free(line);
    free(result);
    return -1;
    }
for (y = 0; y < view_height; y++) {
    for (x = 0; x < PANEL_WIDTH; x++)
        for (k = 0; k < 3; k++)
            line[x * 3 + k] = (float)((bmp_pixels[(size_t)y * PANEL_WIDTH + x] >> (16 - 8 * k)) & 0xFF);
    scale_line(line, PANEL_WIDTH, &wide[(size_t)y * panel_w * 3], panel_w);
    }
for (x = 0; x < panel_w; x++) {
    for (y = 0; y < view_height; y++)
        for (k = 0; k < 3; k++)
            line[y * 3 + k] = wide[((size_t)y * panel_w + x) * 3 + k];
    scale_line(line, view_height, result, panel_h);
    for (y = 0; y < panel_h; y++)
        back_pixels[(size_t)(panel_y + y) * render_w + panel_x + x] = 0xFF000000u |
            ((uint32)(result[y * 3] + 0.5f) << 16) |
            ((uint32)(result[y * 3 + 1] + 0.5f) << 8) |
             (uint32)(result[y * 3 + 2] + 0.5f);
    }
free(wide);
free(line);
free(result);
return 0;
}

/* Follow the size of the window.  Returns -1 if there is nothing to draw into. */

static int panel_fit(void)
{
int32 w = 0, h = 0;
int x, y, pw, ph;

vid_get_renderer_size(panel_vptr, &w, &h);
if (w <= 0 || h <= 0)
    return -1;
if (w == render_w && h == render_h)
    return 0;
free(back_pixels);
free(panel_pixels);
back_pixels = (uint32 *)malloc((size_t)w * h * sizeof(uint32));
panel_pixels = (uint32 *)malloc((size_t)w * h * sizeof(uint32));
render_w = render_h = 0;
if (back_pixels == NULL || panel_pixels == NULL)
    return -1;
panel_layout(w, h, &x, &y, &pw, &ph);
panel_x = x;
panel_y = y;
panel_w = pw;
panel_h = ph;
render_w = w;
render_h = h;
if (scale_background() < 0) {
    render_w = render_h = 0;
    return -1;
    }
return 0;
}

/* ---- Full-frame rendering ---- */

static void panel_render(void)
{
if (!bmp_pixels || !panel_vptr || panel_fit() < 0)
    return;

memcpy(panel_pixels, back_pixels, (size_t)render_w * render_h * sizeof(uint32));

/* Overlay LEDs and toggle indicators */
draw_all_leds();

/* Push buffer at renderer output size */
vid_draw_window(panel_vptr, 0, 0, render_w, render_h, panel_pixels);
vid_refresh_window(panel_vptr);
last_frame = SDL_GetTicks();
}

/* ---- Button hit testing ---- */

/* Handle mouse click — coordinates are in BMP pixel space.
   Maps click position to a button action and dispatches via the
   shared s1_console_action() in series1_cpu.c. */

static void s1_panel_click(int x, int y)
{
int i;
S1_BTN *b;

for (i = 0; i < (int)NUM_BUTTONS; i++) {
    b = &buttons[i];
    if (x >= b->x && x < b->x + b->w &&
        y >= b->y && y < b->y + b->h) {
        s1_console_action(b->action);
        return;
        }
    }
}

/* ---- SDL event watcher ---- */

static int panel_event_watcher(void *data, SDL_Event *event)
{
if (!panel_active)
    return 1;

switch (event->type) {
    case SDL_MOUSEBUTTONDOWN: {
        /* Convert window coordinates, which are points, to BMP pixels */
        int win_w, win_h, x, y, w, h;
        int bmp_x, bmp_y;

        if (event->button.windowID != panel_windowID)
            break;
        SDL_GetWindowSize(SDL_GetWindowFromID(event->button.windowID),
                          &win_w, &win_h);
        if (win_w <= 0 || win_h <= 0)
            break;
        panel_layout(win_w, win_h, &x, &y, &w, &h);
        if (event->button.x < x || event->button.y < y)
            break;
        bmp_x = (int)((event->button.x - x + 0.5) * PANEL_WIDTH / w);
        bmp_y = (int)((event->button.y - y + 0.5) * view_height / h);

        if (bmp_x >= 0 && bmp_x < PANEL_WIDTH &&
            bmp_y >= 0 && bmp_y < view_height)
            s1_panel_click(bmp_x, bmp_y);
        break;
        }

    case SDL_KEYDOWN: {
        SDL_Keycode k = event->key.keysym.sym;
        if (k >= SDLK_0 && k <= SDLK_9)
            s1_console_action(CON_ACT_HEX0 + (k - SDLK_0));
        else if (k >= SDLK_a && k <= SDLK_f)
            s1_console_action(CON_ACT_HEX0 + 10 + (k - SDLK_a));
        break;
        }

    case SDL_WINDOWEVENT:
        if (event->window.windowID != panel_windowID)
            break;
        if (event->window.event == SDL_WINDOWEVENT_CLOSE)
            return 0;                                   /* swallow close; use "set cpu nopanel" */
        break;

    default:
        break;
    }
return 1;
}

/* ---- Public API ---- */

void s1_panel_draw(int force)
{
if (!panel_active)
    return;
if (!force && (SDL_GetTicks() - last_frame) < PANEL_FRAME_MS)
    return;                                             /* a fast host gets here very often */

panel_render();
}

/* Cross-platform non-blocking stdin check.
   Returns non-zero if stdin has data ready to read within timeout_ms. */

static int stdin_poll(int fd, int timeout_ms)
{
#ifdef _WIN32
HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
DWORD n;
INPUT_RECORD rec;

switch (GetFileType(h)) {
    case FILE_TYPE_CHAR:                                /* console */
        /* The console also signals mouse, focus and key-release events.  A read would then
           wait for a whole line, and the panel with it: drop them, and go on to read only
           once there is a key. */
        if (WaitForSingleObject(h, timeout_ms) != WAIT_OBJECT_0)
            return 0;
        while (PeekConsoleInput(h, &rec, 1, &n) && n > 0) {
            if (rec.EventType == KEY_EVENT && rec.Event.KeyEvent.bKeyDown &&
                rec.Event.KeyEvent.wVirtualKeyCode != VK_SHIFT &&
                rec.Event.KeyEvent.wVirtualKeyCode != VK_CONTROL &&
                rec.Event.KeyEvent.wVirtualKeyCode != VK_MENU)
                return 1;
            ReadConsoleInput(h, &rec, 1, &n);
            }
        return 0;
    case FILE_TYPE_PIPE:
        if (!PeekNamedPipe(h, NULL, 0, NULL, &n, NULL) || n > 0)
            return 1;                                   /* data, or the end of it */
        Sleep(timeout_ms);
        return 0;
    default:
        return 1;
    }
#else
fd_set fds;
struct timeval tv;
int ret;

FD_ZERO(&fds);
FD_SET(fd, &fds);
tv.tv_sec = timeout_ms / 1000;
tv.tv_usec = (timeout_ms % 1000) * 1000;
ret = select(fd + 1, &fds, NULL, NULL, &tv);
return (ret > 0);
#endif
}

/* sim_vm_read hook: keeps display alive at the sim> prompt */

static char *s1_vm_read(char *ptr, int32 size, FILE *stream)
{
int pos = 0;
int fd = fileno(stream);

fflush(stdout);

/* Immediate panel update on entering stop state.  sim_is_running is
   now FALSE (cleared by scp.c before calling us), so LEDs will show
   the correct stopped state (STOP on, RUN off, IAR in data display). */
if (panel_active)
    panel_render();

/* Auto IPL: GA34-0851 p.3-3: "IPL is initiated after a successful
   power-on sequence" when mode is Auto IPL.  The first sim_vm_read
   call after config loading is the "power-on complete" moment. */
if (!auto_ipl_done && con_mode == CON_MODE_AUTO) {
    auto_ipl_done = 1;
    if (s1_get_ipl_device(con_ipl_source) != NULL) {
        snprintf(ptr, size, "ipl %s\n",
                 con_ipl_source ? "alternate" : "primary");
        return ptr;
        }
    }

while (pos < size - 1) {
    int ready;

#ifdef _WIN32
    ready = (pos > 0) || stdin_poll(fd, PANEL_FRAME_MS); /* the rest of the line is there */
#else
    ready = stdin_poll(fd, PANEL_FRAME_MS);
#endif

    if (!ready) {
        if (panel_active)
            panel_render();
        /* Deferred IPL: Load button was pressed (possibly while running).
           Inject the "ipl" command which does reset + boot + start. */
        if (con_ipl_pending) {
            uint32 source = con_ipl_pending - 1;
            con_ipl_pending = 0;
            snprintf(ptr, size, "ipl %s\n",
                     source ? "alternate" : "primary");
            return ptr;
            }
        if (con_start_request) {
            con_start_request = 0;
            snprintf(ptr, size, "%s\n",
                     con_instruct_step ? "step" : "go");
            return ptr;
            }
        continue;
        }

    {
#ifdef _WIN32
    char ch;
    int n = _read(fd, &ch, 1);
#else
    char ch;
    ssize_t n = read(fd, &ch, 1);
#endif
    if (n <= 0)
        return (pos > 0) ? ptr : NULL;
    ptr[pos++] = ch;
    if (ch == '\n')
        break;
    }
    }

ptr[pos] = '\0';
return ptr;
}

/* Initialize panel display */

static t_stat panel_open(int32 win_w, int32 win_h, int size_flag);
static void panel_title(void);

t_stat s1_panel_init(UNIT *u, int32 val, CONST char *cptr, void *desc)
{
int32 win_h, win_w;
int size_flag;

if (panel_active)
    return SCPE_ALATT;

view_height = con_basic ? BASIC_HEIGHT : PANEL_HEIGHT;

/* Optional window height: SET CPU PANEL{=<height>}, in points.  The width follows. */
if (cptr != NULL && *cptr != '\0') {
    t_stat r;
    t_value v = get_uint(cptr, 10, PANEL_HEIGHT * 2, &r);
    if (r != SCPE_OK)
        return sim_messagef(SCPE_ARG, "Invalid panel height: %s\n", cptr);
    if (v < 100)
        return sim_messagef(SCPE_ARG, "Panel height must be at least 100\n");
    win_h = (int32)v;
    win_w = (int32)(win_h * PANEL_ASPECT + 0.5);
    size_flag = SIM_VID_FIT_SCREEN;
    }
else {
    win_w = PANEL_WIDTH;
    win_h = view_height;
    size_flag = SIM_VID_AUTOSIZE;
    }
return panel_open(win_w, win_h, size_flag);
}

static t_stat panel_open(int32 win_w, int32 win_h, int size_flag)
{
t_stat stat;

/* Decode BMP if not already done */
if (bmp_pixels == NULL) {
    if (decode_bmp_to_argb() < 0)
        return sim_messagef(SCPE_OPENERR, "Cannot decode panel BMP image\n");
    }

/* Without this, Windows enlarges the picture itself on a scaled display (SDL 2.24) */
SDL_SetHint("SDL_WINDOWS_DPI_SCALING", "1");
SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");   /* while a resize is in progress */

/* The panel draws every pixel of the window, so sim_video must not add bars */
stat = vid_open_window(&panel_vptr, NULL,
                       NULL,
                       win_w, win_h,
                       SIM_VID_RESIZABLE | SIM_VID_HIGHDPI | SIM_VID_IGNORE_VBAR |
                       SIM_VID_NO_CLOSE | SIM_VID_NO_MAXIMIZE | SIM_VID_KEEP_SHAPE |
                       size_flag);
if (stat != SCPE_OK)
    return stat;

panel_title();
panel_windowID = vid_get_window_id(panel_vptr);

SDL_AddEventWatch(panel_event_watcher, NULL);

if (!sdl_initialized) {
    sim_vm_read = s1_vm_read;
    sdl_initialized = 1;
    }

panel_active = 1;
panel_render();
return SCPE_OK;
}

/* Close panel display */

t_stat s1_panel_close(UNIT *u, int32 val, CONST char *cptr, void *desc)
{
panel_active = 0;
SDL_DelEventWatch(panel_event_watcher, NULL);
if (panel_vptr) {
    vid_close_window(panel_vptr);
    panel_vptr = NULL;
    }
free(back_pixels);
back_pixels = NULL;
free(panel_pixels);
panel_pixels = NULL;
render_w = 0;
render_h = 0;
panel_windowID = 0;
return SCPE_OK;
}

static void panel_title(void)
{
vid_set_window_title(panel_vptr, con_basic ? "Series/1 Basic Console" :
                                             "Series/1 Programmer Console");
}

/* The other console was installed: change the window to it, with the keys at the same size */

void s1_panel_console_changed(void)
{
int32 old_w, old_h, w, h;
int win_w, win_h, x, y, pw, ph, i;
int new_height = con_basic ? BASIC_HEIGHT : PANEL_HEIGHT;

if (!panel_active || new_height == view_height)
    return;
SDL_GetWindowSize(SDL_GetWindowFromID(panel_windowID), &win_w, &win_h);
panel_layout(win_w, win_h, &x, &y, &pw, &ph);
if (win_w - pw <= 3)                                    /* only rounding, do not lose it */
    pw = win_w;
vid_get_renderer_size(panel_vptr, &old_w, &old_h);
view_height = new_height;
vid_set_window_shape(panel_vptr, pw, (int32)(pw / PANEL_ASPECT + 0.5));
panel_title();
for (i = 0; i < 50; i++) {                              /* the window's thread does it */
    vid_get_renderer_size(panel_vptr, &w, &h);
    if (w != old_w || h != old_h)
        break;
    SDL_Delay(10);
    }
render_w = render_h = 0;                                /* a new picture, whatever the size */
panel_render();
}

/* Show panel status */

t_stat s1_panel_show(FILE *st, UNIT *up, int32 v, CONST void *dp)
{
if (panel_active) {
    int32 rw, rh;
    vid_get_renderer_size(panel_vptr, &rw, &rh);
    fprintf(st, "PANEL=ENABLED, renderer %dx%d", rw, rh);
    }
else
    fprintf(st, "PANEL=DISABLED");
return SCPE_OK;
}

#else /* !USE_SIM_VIDEO || !HAVE_LIBSDL */

/* Stubs when SDL is not available */

void s1_panel_console_changed(void)
{
}

int panel_active = 0;
int sdl_initialized = 0;

void s1_panel_draw(int force)
{
}

t_stat s1_panel_init(UNIT *u, int32 val, CONST char *cptr, void *desc)
{
return sim_messagef(SCPE_OPENERR,
    "Panel display requires SDL2 library. Rebuild with SDL support.\n");
}

t_stat s1_panel_close(UNIT *u, int32 val, CONST char *cptr, void *desc)
{
return SCPE_OK;
}

t_stat s1_panel_show(FILE *st, UNIT *up, int32 v, CONST void *dp)
{
fprintf(st, "PANEL=DISABLED (no SDL)");
return SCPE_OK;
}

#endif /* USE_SIM_VIDEO && HAVE_LIBSDL */
