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
   - The BMP background (1026x1540, zlib-compressed) is decompressed once at
     init and stored as an ARGB8888 pixel buffer.
   - The window opens at BMP native resolution with bilinear texture scaling,
     then is resized to half for a reasonable default.
   - Each frame: copy BMP background into the working pixel buffer, overlay
     active LED circles and toggle switch indicators, push via vid_draw_window.
   - LED positions are in SVG coordinates, converted to BMP pixel space.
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

#ifdef HAVE_ZLIB
#include <zlib.h>
#endif

/* Panel logical dimensions (matches BMP background) */

#define PANEL_WIDTH          1026
#define PANEL_HEIGHT         1540
#define PANEL_BMP_ORIG_SIZE  4743254                     /* uncompressed BMP size in bytes */

/* Default window size (1/2 of logical — fits most displays) */

#define PANEL_WIN_W     (PANEL_WIDTH / 2)
#define PANEL_WIN_H     (PANEL_HEIGHT / 2)

/* Panel aspect ratio for resize clamping */

#define PANEL_ASPECT    ((double)PANEL_WIDTH / PANEL_HEIGHT)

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

/* LED radius in pixels (SVG r=6 scaled) */

#define LED_RADIUS  ((int)(6.0 * SVG_SX + 0.5))

/* LED position structure */

typedef struct {
    double  svg_x, svg_y;                               /* SVG coordinates */
    int     px, py;                                     /* BMP pixel coordinates */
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

/* Pre-compute pixel positions from SVG coordinates */

static void init_led_positions(void)
{
int i;

for (i = 0; i < 16; i++) {
    data_leds[i].px = PX(data_leds[i].svg_x);
    data_leds[i].py = PY(data_leds[i].svg_y);
    }
for (i = 0; i < 4; i++) {
    level_leds[i].px = PX(level_leds[i].svg_x);
    level_leds[i].py = PY(level_leds[i].svg_y);
    }
led_load.px   = PX(led_load.svg_x);   led_load.py   = PY(led_load.svg_y);
led_wait.px   = PX(led_wait.svg_x);   led_wait.py   = PY(led_wait.svg_y);
led_run.px    = PX(led_run.svg_x);    led_run.py    = PY(led_run.svg_y);
led_power.px  = PX(led_power.svg_x);  led_power.py  = PY(led_power.svg_y);
led_check.px  = PX(led_check.svg_x);  led_check.py  = PY(led_check.svg_y);
led_stop.px   = PX(led_stop.svg_x);   led_stop.py   = PY(led_stop.svg_y);
led_soa.px    = PX(led_soa.svg_x);    led_soa.py    = PY(led_soa.svg_y);
led_istep.px  = PX(led_istep.svg_x);  led_istep.py  = PY(led_istep.svg_y);
led_chk_restart.px = PX(led_chk_restart.svg_x);
led_chk_restart.py = PY(led_chk_restart.svg_y);
led_soe.px    = PX(led_soe.svg_x);    led_soe.py    = PY(led_soe.svg_y);
}

/* Button hit region */

typedef struct {
    int     x, y, w, h;                                 /* BMP pixel rect */
    int     action;                                     /* CON_ACT_* (defined in series1_defs.h) */
} S1_BTN;

/* Helper macro: define button region from SVG coords */

#define BTN_W   37.157
#define BTN_H   37.525
#define BTN_H2  37.526                                  /* slight height variation */

#define SVGBTN(sx, sy, sw, sh, act) { PX(sx), PY(sy), \
    (int)((sw) * SVG_SX + 0.5), (int)((sh) * SVG_SY + 0.5), (act) }

static S1_BTN buttons[] = {
/* Register selection (gray buttons) */
SVGBTN(168.641, 500.828, BTN_W, BTN_H, CON_ACT_PSW),
SVGBTN(215.613, 500.828, BTN_W, BTN_H, CON_ACT_OPREG),
SVGBTN(262.586, 500.828, BTN_W, BTN_H, CON_ACT_CIAR),
SVGBTN(309.558, 500.828, BTN_W, BTN_H, CON_ACT_SAR),
SVGBTN(168.641, 547.633, BTN_W, BTN_H, CON_ACT_LSR),
SVGBTN(215.613, 547.633, BTN_W, BTN_H, CON_ACT_AKR),
SVGBTN(262.586, 547.633, BTN_W, BTN_H, CON_ACT_IAR),
SVGBTN(309.558, 547.633, BTN_W, BTN_H, CON_ACT_MAINSTG),
SVGBTN(168.641, 594.438, BTN_W, BTN_H2, CON_ACT_R0),
SVGBTN(215.613, 594.438, BTN_W, BTN_H2, CON_ACT_R0 + 1),
SVGBTN(262.586, 594.438, BTN_W, BTN_H2, CON_ACT_R0 + 2),
SVGBTN(309.558, 594.438, BTN_W, BTN_H2, CON_ACT_R0 + 3),
SVGBTN(168.641, 641.244, BTN_W, BTN_H, CON_ACT_R0 + 4),
SVGBTN(215.613, 641.244, BTN_W, BTN_H, CON_ACT_R0 + 5),
SVGBTN(262.586, 641.244, BTN_W, BTN_H, CON_ACT_R0 + 6),
SVGBTN(309.558, 641.244, BTN_W, BTN_H, CON_ACT_R0 + 7),
/* Hex keypad (white buttons) */
SVGBTN(356.530, 500.828, BTN_W, BTN_H, CON_ACT_HEX0 + 0x0),
SVGBTN(403.503, 500.828, BTN_W, BTN_H, CON_ACT_HEX0 + 0x1),
SVGBTN(451.090, 500.828, BTN_W, BTN_H, CON_ACT_HEX0 + 0x2),
SVGBTN(497.447, 500.828, BTN_W, BTN_H, CON_ACT_HEX0 + 0x3),
SVGBTN(356.530, 547.633, BTN_W, BTN_H, CON_ACT_HEX0 + 0x4),
SVGBTN(403.503, 547.633, BTN_W, BTN_H, CON_ACT_HEX0 + 0x5),
SVGBTN(451.090, 547.633, BTN_W, BTN_H, CON_ACT_HEX0 + 0x6),
SVGBTN(497.447, 547.633, BTN_W, BTN_H, CON_ACT_HEX0 + 0x7),
SVGBTN(356.530, 594.438, BTN_W, BTN_H2, CON_ACT_HEX0 + 0x8),
SVGBTN(403.503, 594.438, BTN_W, BTN_H2, CON_ACT_HEX0 + 0x9),
SVGBTN(451.090, 594.438, BTN_W, BTN_H2, CON_ACT_HEX0 + 0xA),
SVGBTN(497.447, 594.438, BTN_W, BTN_H2, CON_ACT_HEX0 + 0xB),
SVGBTN(356.530, 641.244, BTN_W, BTN_H, CON_ACT_HEX0 + 0xC),
SVGBTN(403.503, 641.244, BTN_W, BTN_H, CON_ACT_HEX0 + 0xD),
SVGBTN(451.090, 641.244, BTN_W, BTN_H, CON_ACT_HEX0 + 0xE),
SVGBTN(497.447, 641.244, BTN_W, BTN_H, CON_ACT_HEX0 + 0xF),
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
SVGBTN(168.641, 435.109, BTN_W, BTN_H2, CON_ACT_LEVEL),
SVGBTN(302.558, 433.944, BTN_W, BTN_H2, CON_ACT_SEG_REG),
SVGBTN(349.530, 433.944, BTN_W, BTN_H2, CON_ACT_STOP_ADDR),
SVGBTN(396.503, 433.944, BTN_W, BTN_H2, CON_ACT_INST_STEP),
SVGBTN(444.090, 433.944, BTN_W, BTN_H2, CON_ACT_CHK_RESTART),
SVGBTN(490.447, 433.944, BTN_W, BTN_H2, CON_ACT_STOP_ERROR),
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

/* Pixel buffers */

static uint32       *bmp_pixels = NULL;                 /* persistent BMP background (1026x1540) */
static uint32       *panel_pixels = NULL;               /* working buffer (at renderer output size) */

/* Renderer output dimensions (physical pixels — may differ from window points on HIGHDPI) */

static int32         render_w = 0;
static int32         render_h = 0;
static Uint32        panel_windowID = 0;
static int           resizing = 0;                      /* guard against re-entrant resize */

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

/* ---- BMP decompression and pixel extraction ---- */

static int decode_bmp_to_argb(void)
{
#ifdef HAVE_ZLIB
unsigned char *bmp_buf;
uLongf bmp_len = PANEL_BMP_ORIG_SIZE;
int zrc;
int32 width, height;
int16 bpp;
uint32 offset;
int top_down, row, col;
unsigned char *pixel_data;
int row_stride;

/* Decompress */
bmp_buf = (unsigned char *)malloc(bmp_len);
if (bmp_buf == NULL)
    return -1;
zrc = uncompress(bmp_buf, &bmp_len,
                 panel_bmp_zdata,
                 (uLong)(panel_bmp_zend - panel_bmp_zdata));
if (zrc != Z_OK) {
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
#else
return -1;
#endif
}

/* ---- LED drawing (into panel_pixels at BMP native resolution) ---- */

static void draw_led(int px, int py, int radius, int on,
                     uint8 r, uint8 g, uint8 b)
{
int dx, dy;
uint32 color;
int r2;
double sx, sy;
int rpx, rpy, rrad;

if (!on)
    return;                                             /* off = background shows through */

color = 0xFF000000u | ((uint32)r << 16) | ((uint32)g << 8) | b;

/* Scale from BMP space to renderer output space */
sx = (double)render_w / PANEL_WIDTH;
sy = (double)render_h / PANEL_HEIGHT;
rpx = (int)(px * sx + 0.5);
rpy = (int)(py * sy + 0.5);
rrad = (int)(radius * sx + 0.5);
if (rrad < 1) rrad = 1;
r2 = rrad * rrad;

for (dy = -rrad; dy <= rrad; dy++) {
    int fy = rpy + dy;
    if (fy < 0 || fy >= render_h)
        continue;
    for (dx = -rrad; dx <= rrad; dx++) {
        if (dx * dx + dy * dy <= r2) {
            int fx = rpx + dx;
            if (fx >= 0 && fx < render_w)
                panel_pixels[fy * render_w + fx] = color;
            }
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
    draw_led(data_leds[i].px, data_leds[i].py, LED_RADIUS,
             (dispval >> (15 - i)) & 1, 255, 0, 0);

/* Status LEDs — all red */
running = (sim_is_running != 0);
stopped = !running;
draw_led(led_load.px,  led_load.py,  LED_RADIUS, con_loading, 255, 0, 0);
draw_led(led_wait.px,  led_wait.py,  LED_RADIUS, wait_state, 255, 0, 0);
draw_led(led_run.px,   led_run.py,   LED_RADIUS, running, 255, 0, 0);
draw_led(led_power.px, led_power.py, LED_RADIUS, 1, 255, 0, 0);

/* Level LEDs — in stop state show display level, otherwise current level.
   GA34-0851 p.3-16: the level being examined may differ from the interrupted level. */
for (i = 0; i < 4; i++) {
    uint32 show_level = stopped ? con_display_level : current_level;
    draw_led(level_leds[i].px, level_leds[i].py, LED_RADIUS,
             ((uint32)i == show_level), 255, 0, 0);
    }

/* Control LEDs */
draw_led(led_check.px, led_check.py, LED_RADIUS, con_check, 255, 0, 0);
draw_led(led_stop.px,  led_stop.py,  LED_RADIUS, stopped, 255, 0, 0);
draw_led(led_soa.px,   led_soa.py,   LED_RADIUS, con_stop_on_addr, 255, 0, 0);
draw_led(led_istep.px, led_istep.py, LED_RADIUS, con_instruct_step, 255, 0, 0);
draw_led(led_chk_restart.px, led_chk_restart.py, LED_RADIUS, con_check_restart, 255, 0, 0);
draw_led(led_soe.px,   led_soe.py,   LED_RADIUS, con_stop_on_error, 255, 0, 0);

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
    draw_led(PX(tog_cx), PY(ipl_cy),  LED_RADIUS, 1, 51, 51, 51);
    draw_led(PX(tog_cx), PY(mode_cy), LED_RADIUS, 1, 51, 51, 51);
}
}

/* ---- BMP scaling (nearest-neighbor for pixel-perfect downscale) ---- */

static void scale_bmp_to_render(void)
{
int x, y;
double sx, sy;

if (render_w == PANEL_WIDTH && render_h == PANEL_HEIGHT) {
    memcpy(panel_pixels, bmp_pixels, (size_t)PANEL_WIDTH * PANEL_HEIGHT * sizeof(uint32));
    return;
    }

sx = (double)PANEL_WIDTH / render_w;
sy = (double)PANEL_HEIGHT / render_h;

for (y = 0; y < render_h; y++) {
    int src_y = (int)(y * sy);
    if (src_y >= PANEL_HEIGHT) src_y = PANEL_HEIGHT - 1;
    for (x = 0; x < render_w; x++) {
        int src_x = (int)(x * sx);
        if (src_x >= PANEL_WIDTH) src_x = PANEL_WIDTH - 1;
        panel_pixels[y * render_w + x] = bmp_pixels[src_y * PANEL_WIDTH + src_x];
        }
    }
}

/* ---- Full-frame rendering ---- */

static void panel_render(void)
{
if (!panel_pixels || !bmp_pixels || !panel_vptr)
    return;

/* Scale BMP background to renderer output size */
scale_bmp_to_render();

/* Overlay LEDs and toggle indicators */
draw_all_leds();

/* Push buffer at renderer output size */
vid_draw_window(panel_vptr, 0, 0, render_w, render_h, panel_pixels);
vid_refresh_window(panel_vptr);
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
        /* Convert window coordinates to BMP pixel coordinates.
           The mouse coords from SDL are in window pixels; we need to map
           them to BMP-native coordinates for button hit testing.
           vid_stretch maintains aspect ratio with letterboxing. */
        int win_w, win_h;
        double scale, ox, oy;
        int bmp_x, bmp_y;

        SDL_GetWindowSize(SDL_GetWindowFromID(event->button.windowID),
                          &win_w, &win_h);
        if (win_w <= 0 || win_h <= 0)
            break;

        /* Compute the same stretch that vid_stretch does */
        if ((double)win_h / PANEL_HEIGHT < (double)win_w / PANEL_WIDTH) {
            scale = (double)win_h / PANEL_HEIGHT;
            ox = (win_w - PANEL_WIDTH * scale) / 2.0;
            oy = 0;
            }
        else {
            scale = (double)win_w / PANEL_WIDTH;
            ox = 0;
            oy = (win_h - PANEL_HEIGHT * scale) / 2.0;
            }
        bmp_x = (int)((event->button.x - ox) / scale + 0.5);
        bmp_y = (int)((event->button.y - oy) / scale + 0.5);

        if (bmp_x >= 0 && bmp_x < PANEL_WIDTH &&
            bmp_y >= 0 && bmp_y < PANEL_HEIGHT)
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
        if (event->window.event == SDL_WINDOWEVENT_SIZE_CHANGED && !resizing) {
            int new_w = event->window.data1;
            int new_h = event->window.data2;
            int corrected_w, corrected_h;

            /* Clamp to panel aspect ratio — adjust the smaller axis */
            if ((double)new_w / new_h > PANEL_ASPECT) {
                corrected_w = (int)(new_h * PANEL_ASPECT + 0.5);
                corrected_h = new_h;
                }
            else {
                corrected_w = new_w;
                corrected_h = (int)(new_w / PANEL_ASPECT + 0.5);
                }

            if (corrected_w != new_w || corrected_h != new_h) {
                resizing = 1;
                SDL_SetWindowSize(
                    SDL_GetWindowFromID(event->window.windowID),
                    corrected_w, corrected_h);
                resizing = 0;
                }
            }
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

panel_render();
}

/* Cross-platform non-blocking stdin check.
   Returns non-zero if stdin has data ready to read within timeout_ms. */

static int stdin_poll(int fd, int timeout_ms)
{
#ifdef _WIN32
HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
return (WaitForSingleObject(h, timeout_ms) == WAIT_OBJECT_0);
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

    ready = stdin_poll(fd, 33);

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

t_stat s1_panel_init(UNIT *u, int32 val, CONST char *cptr, void *desc)
{
t_stat stat;
int32 win_h, win_w;

if (panel_active)
    return SCPE_ALATT;

/* Parse optional window height argument: SET CPU PANEL{=<height>}
   Height is in window points; width is computed from aspect ratio.
   Default is half the BMP height (770 points). */
if (cptr != NULL && *cptr != '\0') {
    t_stat r;
    t_value v = get_uint(cptr, 10, PANEL_HEIGHT * 2, &r);
    if (r != SCPE_OK)
        return sim_messagef(SCPE_ARG, "Invalid panel height: %s\n", cptr);
    if (v < 100)
        return sim_messagef(SCPE_ARG, "Panel height must be at least 100\n");
    win_h = (int32)v;
    }
else {
    win_h = PANEL_WIN_H;
    }
win_w = (int32)(win_h * PANEL_ASPECT + 0.5);

/* Decode BMP if not already done */
if (bmp_pixels == NULL) {
    if (decode_bmp_to_argb() < 0)
        return sim_messagef(SCPE_OPENERR, "Cannot decode panel BMP image\n");
    }

/* panel_pixels will be allocated after we know the renderer output size */

init_led_positions();

SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");

/* Open at requested display size with high-DPI support.
   On Retina (2x), the renderer output is 2x the window point size,
   so a 513x770 window yields 1026x1540 physical pixels — matching
   the BMP exactly for pixel-perfect rendering.
   On non-Retina, the BMP is scaled to fit the renderer output size. */
stat = vid_open_window(&panel_vptr, NULL,
                       NULL,
                       win_w, win_h,
                       SIM_VID_RESIZABLE | SIM_VID_HIGHDPI |
                       SIM_VID_NO_CLOSE | SIM_VID_NO_MAXIMIZE);
if (stat != SCPE_OK)
    return stat;

vid_set_window_title(panel_vptr, "Series/1 Programmer Console");

/* Query actual renderer output size (physical pixels) */
vid_get_renderer_size(panel_vptr, &render_w, &render_h);
panel_windowID = vid_get_window_id(panel_vptr);

/* Now allocate working pixel buffer at renderer output size */
if (panel_pixels != NULL)
    free(panel_pixels);
panel_pixels = (uint32 *)malloc((size_t)render_w * render_h * sizeof(uint32));
if (panel_pixels == NULL)
    return sim_messagef(SCPE_MEM, "Cannot allocate panel pixel buffer\n");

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
if (panel_pixels) {
    free(panel_pixels);
    panel_pixels = NULL;
    }
render_w = 0;
render_h = 0;
panel_windowID = 0;
return SCPE_OK;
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
