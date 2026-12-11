// dvi.c - DVI out through HSTX (see dvi.h)
//
// The HSTX set-up follows Raspberry Pi's pico-examples hstx/dvi_out_hstx_encoder (BSD-3-Clause,
// (c) 2024 Raspberry Pi (Trading) Ltd.): command expander + TMDS encoder, two DMA channels in
// ping-pong, an interrupt that queues the next transfer. Changes: three outputs (720x576 at 50 Hz,
// 640x480 at 60 Hz, 800x600 at 60 Hz) with clk_hstx from the USB PLL; and each transfer a whole
// line (or the whole vertical blank), from a line buffer that carries the line's own blanking and
// syncs.
//
// Why whole lines: with ping-pong, when channel A finishes the interrupt must set A up again
// before channel B finishes, or B's chain starts A on its old, spent settings and the command
// expander is fed whatever memory follows (it then reads dots as commands and hardly ever falls
// back in step). A transfer finishes when its last word is in the HSTX's 8-word FIFO, so a short
// one (a 3-word border, a 9-word line head) after a line of dots finished within a microsecond:
// measured on the card, the expander was out of step and the picture ran 3.4 times too fast.
// Now every transfer takes a line or more to go in: the interrupt has about 30 us.
//
// DVI pins: pins.h PIN_DVI_* (the board's order: GP12/13 clock, 14/15 D0, 16/17 D1, 18/19 D2,
// minus first). HSTX can put any lane on any of GP12-19, so the board's order is set here.
// The Adafruit DVI breakout has the series resistors.
#include "dvi.h"
#include "pins.h"
#include "cpcvid.h"
#include "v9990_port.h"

#include <string.h>
#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/pll.h"
#include "hardware/resets.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "hardware/structs/xip_ctrl.h"
#include "hardware/structs/bus_ctrl.h"
#include "hardware/structs/hstx_ctrl.h"
#include "hardware/structs/hstx_fifo.h"

#include "v9990_port.h"

#define TMDS_CTRL_00 0x354u
#define TMDS_CTRL_01 0x0abu
#define TMDS_CTRL_10 0x154u
#define TMDS_CTRL_11 0x2abu

// Lane 0's control symbol for VSYNC v and HSYNC h (the levels on the wire), the others' 00
static const uint32_t sync_word[4] = {
    TMDS_CTRL_00 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20),   // v 0 h 0
    TMDS_CTRL_01 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20),   // v 0 h 1
    TMDS_CTRL_10 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20),   // v 1 h 0
    TMDS_CTRL_11 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20),   // v 1 h 1
};

#define HSTX_CMD_RAW_REPEAT  (0x1u << 12)
#define HSTX_CMD_TMDS        (0x2u << 12)
#define HSTX_CMD_TMDS_REPEAT (0x3u << 12)
#define HSTX_CMD_NOP         (0xfu << 12)

// The outputs (|SCREEN's o). clk_hstx = 5 x the dot clock (10 TMDS bits a dot, two a clock) = the
// USB PLL's VCO / (pd1 x pd2), the VCO 12 MHz x (vco / 12). Syncs: positive (pos) or negative.
// 800x600's 200 MHz is past clk_hstx's rated 150 MHz (as clk_sys is past its own).
typedef struct { uint16_t ha, hf, hs, hb, va, vf, vs, vb, vco_mhz; uint8_t pd1, pd2, hpos, vpos; uint16_t frame_us; } timing_t;
static const timing_t timing[DVI_OUTPUTS] = {
    { 720, 12, 64, 68, 576, 5, 5, 39, 1080, 4, 2, 0, 0, 20000 },   // 720x576 50 Hz (CEA-861 VIC 17), 27 MHz: 135 MHz
    { 640, 16, 96, 48, 480, 10, 2, 33, 1008, 4, 2, 0, 0, 16667 },  // 640x480 60 Hz, 25.2 MHz: 126 MHz
    { 800, 40, 128, 88, 600, 1, 4, 23, 1200, 6, 1, 1, 1, 16579 },  // 800x600 60 Hz (VESA), 40 MHz: 200 MHz
    { 1280, 440, 40, 220, 720, 5, 5, 20, 1488, 4, 1, 1, 1, 19960 },  // 1280x720 50 Hz (CEA-861 VIC 19), 74.4 MHz (74.25): 372 MHz
    { 1280, 48, 32, 80, 720, 3, 5, 13, 1068, 4, 1, 1, 0, 19982 },  // 1280x720 50 Hz, reduced blanking, 53.4 MHz: 267 MHz
    { 1280, 110, 40, 220, 720, 5, 5, 20, 1488, 4, 1, 1, 1, 16633 },  // 1280x720 60 Hz (CEA-861 VIC 4), 74.4 MHz (74.25): 372 MHz
    { 720, 24, 72, 96, 576, 1, 3, 17, 1308, 4, 2, 0, 1, 16650 },   // 720x576 60 Hz (GTF), 32.7 MHz: 163.5 MHz
    { 1280, 48, 32, 80, 720, 3, 5, 13, 960, 3, 1, 1, 0, 16673 },   // 1280x720 60 Hz, reduced blanking, 64 MHz: 320 MHz
};
#define SYNC_WORDS 8                            // an active line's blanking and syncs (syncs())
static uint8_t fb_hx = 1;                       // the V9990's 640 dots across: 1 as they are, 2 twice each (1280), 3 three for two (960),
                                                // 4 and 8 one more every 4 (800) or 8 (720)
static uint16_t fb_h = 480;                     // its 240 rows' output lines (any number: row_of)
static uint8_t shape;                           // cpcvid_shape in use
static uint16_t cpc_tall;                       // 0, or the output's lines the whole CPC picture fills, cpc_w dots wide
static uint16_t cpc_rows = 288;                 // the CPC lines in a picture
static bool cpc_fit;                            // all of it made to fit a smaller output (dvi_cpc_fit)

static uint8_t framebuf[DVI_FB_WIDTH * DVI_FB_HEIGHT] __attribute__((aligned(4)));

// The lines sent, each a whole transfer:
//   the vertical blank: every blank line, one list;
//   the V9990's: two line buffers (each output pair of lines from one frame-buffer row), the row
//     copied in between the syncs and the right border;
//   a black line (the border above and below the V9990's picture at 720);
//   the CPC's: two line buffers in 0x00RRGGBB, drawn in place, borrowed from the start of the
//     frame buffer while the CPC's screen is shown (the V9990's picture is drawn again after).
#define VBLANK_WORDS (49 * 6 + 1)
static uint32_t l_vblank[VBLANK_WORDS], n_vblank;
#define FB_LINE_WORDS (SYNC_WORDS + 3 + DVI_FB_WIDTH + 2)   // (at 1280 across, 16 bits: a word a dot)
static uint32_t l_fb[2][FB_LINE_WORDS], n_fb, fb_data;   // fb_data: where the row goes in it
static int fb_by;                               // the V9990's picture: lines of border above (and below)
// A narrow V9990 picture (320 dots or fewer: B1, BD16) at 16 bits a dot: the frame buffer then
// holds 320 x 240 RGB565 (the same bytes), each dot sent twice across (a word p | p << 16, the
// encoder shifting 16 twice); the V9990's 15-bit colours kept, BD16's 32768 among them
// That is kind 1 of v9990_depth's four. 0: RGB332 (BD8 has no more). 2: the palette modes, a byte a
// dot still, the dot's palette entry: fb_lut has its 16-bit colour, looked up as the row goes to
// the line buffer. 3: a wide picture at 16 bits, 300K: the frame buffer is then a ring of
// LIVE_ROWS rows made just ahead of the screen (live_irq, below).
static uint8_t fb_kind;
static volatile uint8_t want_kind;              // (core 0's main loop: v9990_depth(), read by the interrupt)
static uint16_t fb_lut[128];                    // (64 on: black; SRAM is short: a byte over 127 is cut to it)
#define LIVE_ROWS 116
#define LIVE_FETCH ((uint32_t *)&framebuf16[LIVE_ROWS * DVI_FB_WIDTH])   // after them: LIVE_F image rows' bytes (1K each), even then odd
#define LIVE_F 4u
static volatile uint32_t live_made, live_show, live_top, live_latched, live_epoch;   // rows, counted on from picture to picture
static uint live_irq_n;
static uint8_t live_warm;                       // (the first pictures after a change: late rows are no fault)
volatile uint32_t dvi_live_us, dvi_live_n, dvi_live_late;
static uint16_t *const framebuf16 = (uint16_t *)framebuf;
#define BLACK_WORDS (SYNC_WORDS + 2)            // (the black: one word, repeated, in either format)
static uint32_t l_black[BLACK_WORDS], n_black;
// the CPC's: the syncs, a border either side if the output is wider, the dots (0x00RRGGBB)
#define CPC_LINE_WORDS (SYNC_WORDS + 2 + 1 + 1280 + 2)
static uint32_t *const __not_in_flash("l_cpc") l_cpc[2] =   // (the interrupt runs while the flash is written)
    { (uint32_t *)framebuf, (uint32_t *)framebuf + CPC_LINE_WORDS };
#define CPC_LINE3_WORDS (2 * CPC_LINE_WORDS / 3)
_Static_assert(CPC_LINE3_WORDS >= SYNC_WORDS + 2 + 1 + CPCVID_W, "three line buffers in the two's place");
// Two of them; but three at 640x480 when all of it is shown, where a CPC line may have only one of
// the output's (too short a time to draw the next): the next two are drawn ahead
static inline uint32_t *cpc_buf(int r) {
    return cpc_fit && cpc_tall ? l_cpc[0] + (unsigned)r % 3u * CPC_LINE3_WORDS : l_cpc[r & 1];
}
static uint32_t n_cpc, cpc_data;                // cpc_data: where the dots go in it
static uint16_t cpc_w, cpc_x0;                  // the CPC dots shown and the first
static int cpc_y0;                              // the CPC line on the output's first pair (< 0: border above)
#define CPC_STORE_AT (2 * CPC_LINE_WORDS * 4)  // the CPC screen model's frame store: the rest of it
_Static_assert(sizeof framebuf - CPC_STORE_AT >= CPCVID_STORE_MIN, "the CPC's frame store");

// The CPC's screen recorded into the frame buffer (on) or not (off: the V9990's picture is drawn
// there again). Off first, then the store set up afresh, then on: core 1 records only while on.
static void cpc_record(bool on) {
    if (!on) { cpcvid_recording = 0; return; }
    cpcvid_set_store(framebuf + CPC_STORE_AT, (uint32_t)(sizeof framebuf - CPC_STORE_AT));
    cpcvid_recording = 1;
}

// the sync word with VSYNC (vs) and HSYNC (hs) active or not, for the output's polarities
static inline uint32_t sync_of(const timing_t *t, bool vs, bool hs) {
    return sync_word[(vs == (bool)t->vpos) << 1 | (hs == (bool)t->hpos)];
}
static uint32_t *syncs(uint32_t *p, const timing_t *t) {   // an active line's blanking and syncs
    *p++ = HSTX_CMD_RAW_REPEAT | t->hf; *p++ = sync_of(t, false, false); *p++ = HSTX_CMD_NOP;
    *p++ = HSTX_CMD_RAW_REPEAT | t->hs; *p++ = sync_of(t, false, true); *p++ = HSTX_CMD_NOP;
    *p++ = HSTX_CMD_RAW_REPEAT | t->hb; *p++ = sync_of(t, false, false);
    return p;
}
static uint8_t scr, out;                        // in use (changed at the start of a picture)
static void build_lists(const timing_t *t) {
    int pw, ph;
    dvi_picture(out, shape, &pw, &ph);
    uint32_t *p = l_vblank;
    for (int l = 0; l < t->vf + t->vs + t->vb; l++) {
        const bool vs = l >= t->vf && l < t->vf + t->vs;
        *p++ = HSTX_CMD_RAW_REPEAT | t->hf;              *p++ = sync_of(t, vs, false);
        *p++ = HSTX_CMD_RAW_REPEAT | t->hs;              *p++ = sync_of(t, vs, true);
        *p++ = HSTX_CMD_RAW_REPEAT | (t->hb + t->ha);    *p++ = sync_of(t, vs, false);
    }
    *p++ = HSTX_CMD_NOP;
    n_vblank = (uint32_t)(p - l_vblank);
    fb_hx = pw == 1280 ? 2 : pw == 960 ? 3 : pw == 800 ? 4 : pw == 720 ? 8 : 1;
    fb_h = (uint16_t)ph;
    const unsigned bx = (unsigned)(t->ha - pw) / 2;
    for (int b = 0; b < 2; b++) {
        p = syncs(l_fb[b], t);
        if (bx) { *p++ = HSTX_CMD_TMDS_REPEAT | bx; *p++ = 0; }
        *p++ = HSTX_CMD_TMDS | (unsigned)pw;
        fb_data = (uint32_t)(p - l_fb[b]);
        // (words: four dots, 8 bits each; two, 16 bits; at 1280 a 16-bit dot a word, sent twice; a narrow picture's dot a word,
        // sent two, three or four times)
        p += fb_kind == 1 && fb_hx < 4 ? DVI_FB_WIDTH / 2 : fb_kind ? pw / 2 : pw / 4;
        if (bx) { *p++ = HSTX_CMD_TMDS_REPEAT | bx; *p++ = 0; }
        n_fb = (uint32_t)(p - l_fb[b]);
    }
    fb_by = (t->va - ph) / 2;
    p = syncs(l_black, t);
    *p++ = HSTX_CMD_TMDS_REPEAT | t->ha;       // black all across
    *p++ = 0;
    n_black = SYNC_WORDS + 2;
    // the CPC's 768 x 288 (each line twice): all of it, in a border if the output is bigger; or
    // the middle of it (720 x 288, 640 x 240), or all of it made to fit that
    const int cw = cpc_fit && out == 1 ? t->ha : dvi_cpc_width(out, shape);   // (or at 1280x720 all of it, as high as the output)
    cpc_tall = cw ? t->va : 0; cpc_rows = cw ? CPCVID_H : t->va / 2;
    cpc_w = t->ha < CPCVID_W ? t->ha : CPCVID_W;
    cpc_x0 = (uint16_t)((CPCVID_W - cpc_w) / 2);
    cpc_y0 = (CPCVID_H - cpc_rows) / 2;
    if (cw) cpc_w = (uint16_t)cw;
    n_cpc = SYNC_WORDS + 1 + cpc_w + (t->ha > cpc_w ? 4 : 0);
}
static void cpc_heads(const timing_t *t) {      // the CPC's line buffers' heads (once lent them)
    const unsigned bx = (t->ha - cpc_w) / 2;
    for (int b = 0; b < (cpc_fit && cpc_tall ? 3 : 2); b++) {
        uint32_t *const l = cpc_buf(b), *p = syncs(l, t);
        if (bx) { *p++ = HSTX_CMD_TMDS_REPEAT | bx; *p++ = 0; }
        *p++ = HSTX_CMD_TMDS | cpc_w;
        cpc_data = (uint32_t)(p - l);
        p += cpc_w;
        if (bx) { *p++ = HSTX_CMD_TMDS_REPEAT | bx; *p++ = 0; }
    }
}

// The TMDS encoder's dot format: RGB332, four dots a word (the V9990's frame buffer), or
// 0x00RRGGBB, a dot a word (the CPC's lines)
static void set_format(bool rgb888) {
    if (!rgb888 && fb_kind) {                   // the V9990's own 16 bits: green 14-10, red 9-5, blue 4-0
        hstx_ctrl_hw->expand_tmds =
            4 << HSTX_CTRL_EXPAND_TMDS_L2_NBITS_LSB | 2  << HSTX_CTRL_EXPAND_TMDS_L2_ROT_LSB |
            4 << HSTX_CTRL_EXPAND_TMDS_L1_NBITS_LSB | 7  << HSTX_CTRL_EXPAND_TMDS_L1_ROT_LSB |
            4 << HSTX_CTRL_EXPAND_TMDS_L0_NBITS_LSB | 29 << HSTX_CTRL_EXPAND_TMDS_L0_ROT_LSB;
        hstx_ctrl_hw->expand_shift =
            (fb_kind == 1 && (fb_hx == 2 || fb_hx == 3) ? (fb_hx == 2 ? 4u : 3u) << HSTX_CTRL_EXPAND_SHIFT_ENC_N_SHIFTS_LSB | 0u << HSTX_CTRL_EXPAND_SHIFT_ENC_SHIFT_LSB   // (the same dot again)
             : fb_hx == 2 ? 2u << HSTX_CTRL_EXPAND_SHIFT_ENC_N_SHIFTS_LSB | 0u << HSTX_CTRL_EXPAND_SHIFT_ENC_SHIFT_LSB
                        : 2u << HSTX_CTRL_EXPAND_SHIFT_ENC_N_SHIFTS_LSB | 16u << HSTX_CTRL_EXPAND_SHIFT_ENC_SHIFT_LSB) |
            1 << HSTX_CTRL_EXPAND_SHIFT_RAW_N_SHIFTS_LSB | 0 << HSTX_CTRL_EXPAND_SHIFT_RAW_SHIFT_LSB;
        return;
    }
    if (rgb888) {
        hstx_ctrl_hw->expand_tmds =
            7 << HSTX_CTRL_EXPAND_TMDS_L2_NBITS_LSB | 16 << HSTX_CTRL_EXPAND_TMDS_L2_ROT_LSB |
            7 << HSTX_CTRL_EXPAND_TMDS_L1_NBITS_LSB | 8  << HSTX_CTRL_EXPAND_TMDS_L1_ROT_LSB |
            7 << HSTX_CTRL_EXPAND_TMDS_L0_NBITS_LSB | 0  << HSTX_CTRL_EXPAND_TMDS_L0_ROT_LSB;
        hstx_ctrl_hw->expand_shift =
            1 << HSTX_CTRL_EXPAND_SHIFT_ENC_N_SHIFTS_LSB | 0 << HSTX_CTRL_EXPAND_SHIFT_ENC_SHIFT_LSB |
            1 << HSTX_CTRL_EXPAND_SHIFT_RAW_N_SHIFTS_LSB | 0 << HSTX_CTRL_EXPAND_SHIFT_RAW_SHIFT_LSB;
    } else {                                    // (as the pico-examples)
        hstx_ctrl_hw->expand_tmds =
            2  << HSTX_CTRL_EXPAND_TMDS_L2_NBITS_LSB | 0  << HSTX_CTRL_EXPAND_TMDS_L2_ROT_LSB |
            2  << HSTX_CTRL_EXPAND_TMDS_L1_NBITS_LSB | 29 << HSTX_CTRL_EXPAND_TMDS_L1_ROT_LSB |
            1  << HSTX_CTRL_EXPAND_TMDS_L0_NBITS_LSB | 26 << HSTX_CTRL_EXPAND_TMDS_L0_ROT_LSB;
        hstx_ctrl_hw->expand_shift =
            4 << HSTX_CTRL_EXPAND_SHIFT_ENC_N_SHIFTS_LSB | 8 << HSTX_CTRL_EXPAND_SHIFT_ENC_SHIFT_LSB |
            1 << HSTX_CTRL_EXPAND_SHIFT_RAW_N_SHIFTS_LSB | 0 << HSTX_CTRL_EXPAND_SHIFT_RAW_SHIFT_LSB;
    }
}

static void set_clock(const timing_t *t) {      // clk_hstx = the USB PLL's VCO / (pd1 x pd2)
    pll_init(pll_usb, 1, t->vco_mhz * 1000000u, t->pd1, t->pd2);
    const uint32_t hz = t->vco_mhz * 1000000u / (t->pd1 * t->pd2);
    clock_configure(clk_hstx, 0, CLOCKS_CLK_HSTX_CTRL_AUXSRC_VALUE_CLKSRC_PLL_USB, hz, hz);
}

static timing_t tm_now;                          // (a copy in SRAM: the interrupt goes on while the flash is written)
static const timing_t *const tm = &tm_now;
// (irq_set_pending, but inline: that one is in flash)
static inline void live_pend(void) { ((volatile uint32_t *)(PPB_BASE + M33_NVIC_ISPR0_OFFSET))[live_irq_n / 32] = 1u << (live_irq_n % 32); }
static uint dma_ping, dma_pong;
static bool pong;
static uint next;                               // the transfer to queue: 0 the vertical blank, 1 + y line y
static volatile bool fb_stale;                  // the frame buffer was lent out: draw it again
volatile uint32_t dvi_irq_us, dvi_irq_n, dvi_line_us, dvi_line_n, dvi_frames, dvi_frame_us, dvi_restarts;
static uint32_t frame_at;

// After a change of kind (or the CPC's screen) the frame buffer holds something else's bytes: black lines
// until a whole picture has been drawn in it (main loop: fb_drawn), or the live rows are well ahead
static bool fb_blank = true;                    // (the interrupt's, changed as a picture starts)
static volatile bool fb_drawn;
static volatile bool drawing;                   // the main loop is in the V9990's row drawers: their work space and tables are theirs alone
static void __not_in_flash_func(blank_now)(void) { fb_blank = true; fb_drawn = false; fb_stale = true; }
// What output line y shows: the CPC's line (two or three of the output's), or the V9990's frame-buffer row; < 0 a
// black line. Each goes to line buffer (that & 1), which its lines are sent from
static inline int row_of(int y) {
    if (scr) return cpc_tall ? y * CPCVID_H / cpc_tall : y / 2;
    if (fb_blank) return -1;
    y -= fb_by;
    return y < 0 || y >= fb_h ? -1 : y * DVI_FB_HEIGHT / fb_h;
}
static int row_ready;                           // the last one drawn into its buffer (they only go up in a picture; -1 none yet)
#define MEAN24(a, b) (((a) & (b)) + ((((a) ^ (b)) & 0xFEFEFEu) >> 1))   // of two at 24
#define MEAN16(a, b) (((a) & (b)) + ((((a) ^ (b)) & 0x7BDEu) >> 1))   // of two dots at 15 bits
// 640 dots to 720 or 800: after every fb_hx of them one more, the mean of the two it stands between
// (whole words, the places they go to not aligned: the M33 takes that)
typedef struct __attribute__((packed)) { uint32_t w; } word_any;
#define PUT32(p, v) (((word_any *)(p))->w = (v))
static void __not_in_flash_func(group16)(const uint16_t *s, uint16_t *d) {
    const int g = fb_hx;
    if (g == 8) {
        const uint32_t *q = (const uint32_t *)s, *const e = q + DVI_FB_WIDTH / 2;
        for (; q < e; q += 4, d += 9) {
            const uint32_t a = q[0], b = q[1], c = q[2], f = q[3], x = f >> 16, y = q + 4 < e ? q[4] & 0xFFFFu : x;
            PUT32(d, a); PUT32(d + 2, b); PUT32(d + 4, c); PUT32(d + 6, f);
            d[8] = (uint16_t)MEAN16(x, y);
        }
        return;
    }
    for (int i = 0; i < DVI_FB_WIDTH; i += g, s += g) {
        for (int k = 0; k < g; k += 2) { *d++ = s[k]; *d++ = s[k + 1]; }
        const uint32_t a = s[g - 1], b = i + g < DVI_FB_WIDTH ? s[g] : a;
        *d++ = (uint16_t)MEAN16(a, b);
    }
}
static void __not_in_flash_func(more_dots)(int row, uint32_t *d) {
    const int g = fb_hx;
    if (fb_kind == 0) {
        const uint8_t *s = &framebuf[row * DVI_FB_WIDTH];
        uint8_t *o = (uint8_t *)d;
        if (g == 8) {
            const uint32_t *q = (const uint32_t *)s, *const e = q + DVI_FB_WIDTH / 4;
            for (; q < e; q += 2, o += 9) {
                const uint32_t a = q[0], b = q[1], x = b >> 24, y = q + 2 < e ? q[2] & 0xFFu : x;
                PUT32(o, a); PUT32(o + 4, b);
                o[8] = (uint8_t)((x & y) + (((x ^ y) & 0xDAu) >> 1));
            }
            return;
        }
        for (int i = 0; i < DVI_FB_WIDTH; i += g, s += g) {
            for (int k = 0; k < g; k += 2) { *o++ = s[k]; *o++ = s[k + 1]; }
            const uint32_t a = s[g - 1], b = i + g < DVI_FB_WIDTH ? s[g] : a;
            *o++ = (uint8_t)((a & b) + (((a ^ b) & 0xDAu) >> 1));
        }
        return;
    }
    uint16_t *o = (uint16_t *)d;
    const uint8_t *s = &framebuf[row * DVI_FB_WIDTH];
    const uint16_t *n = &framebuf16[row * (DVI_FB_WIDTH / 2)];
    for (int i = 0; i < DVI_FB_WIDTH; i += g) {
        uint32_t a = 0, b;
        if (fb_kind == 1) {                     // (320 dots, each twice)
            for (int k = 0; k < g; k += 2) { a = *n++; *o++ = (uint16_t)a; *o++ = (uint16_t)a; }
            b = i + g < DVI_FB_WIDTH ? *n : a;
        } else {
            for (int k = 0; k < g; k += 4, s += 4, o += 4) {
                const uint32_t w = *(const uint32_t *)s & 0x7F7F7F7Fu;
                a = fb_lut[w >> 24];
                PUT32(o, fb_lut[w & 127] | (uint32_t)fb_lut[w >> 8 & 127] << 16); PUT32(o + 2, fb_lut[w >> 16 & 127] | a << 16);
            }
            b = i + g < DVI_FB_WIDTH ? fb_lut[*s & 127] : a;
        }
        *o++ = (uint16_t)MEAN16(a, b);
    }
}
static void __not_in_flash_func(prepare_pair)(uint p) {
    if (scr) {
        uint32_t *d = cpc_buf((int)p) + cpc_data;
        const int y = (int)p + cpc_y0;
        if (y < 0 || y >= CPCVID_H) { for (uint i = 0; i < cpc_w; i++) { d[i] = 0; __asm volatile("" ::: "memory"); } return; }   // (the border above and below; no memset: that is in flash, which may be being written)
        const uint32_t t = timer_hw->timerawl;
        if (cpc_fit) {                          // its 768 dots, then in each 16 (or six) two made one: a pair that is one mode 1 dot
            cpcvid_render_line(y, d, 0, CPCVID_W);
            const uint32_t *q = d, *const e = d + CPCVID_W;
            if (cpc_w == 720) {
                d += 6; q += 6;
                for (;;) {
                    *d++ = MEAN24(q[0], q[1]); q += 2;
                    if (e - q < 16) { while (q < e) *d++ = *q++; break; }
                    for (int i = 0; i < 14; i += 2) { const uint32_t a = q[i], b = q[i + 1]; d[i] = a; d[i + 1] = b; }
                    d += 14; q += 14;
                }
            } else for (; q < e; q += 6, d += 5) {
                const uint32_t a = q[0], b = q[1], c = q[2], f = q[3], g = q[4], h = q[5];
                d[0] = a; d[1] = b; d[2] = MEAN24(c, f); d[3] = g; d[4] = h;
            }
        } else if (cpc_tall) {                  // its 768 dots drawn at the end of the buffer, then widened from its start
            const uint32_t *q = d + cpc_w - CPCVID_W, *const e = d + cpc_w;
            cpcvid_render_line(y, d + cpc_w - CPCVID_W, 0, CPCVID_W);
            if (cpc_w == 960) for (; d < e; d += 5, q += 4) {   // a b c f -> a b bc c f
                const uint32_t a = q[0], b = q[1], c = q[2], f = q[3];
                d[0] = a; d[1] = b; d[2] = MEAN24(b, c); d[3] = c; d[4] = f;
            } else for (; d < e; d += 5, q += 3) {              // a b c -> a aab b bcc c (aab: three parts a, one b)
                const uint32_t a = q[0], b = q[1], c = q[2], ab = MEAN24(a, b), bc = MEAN24(b, c);
                d[0] = a; d[1] = MEAN24(a, ab); d[2] = b; d[3] = MEAN24(bc, c); d[4] = c;
            }
        } else cpcvid_render_line(y, d, cpc_x0, cpc_w);
        dvi_line_us += timer_hw->timerawl - t; dvi_line_n++;
    } else {
        const int row = (int)p;
        uint32_t *d = l_fb[p & 1] + fb_data;
        if (fb_hx >= 4 && fb_kind != 3) { more_dots(row, d); return; }
        if (fb_kind == 2) {                     // palette entries: their colours
            const uint8_t *s = &framebuf[row * DVI_FB_WIDTH], *const e = s + DVI_FB_WIDTH;
            const uint16_t *const lut = fb_lut;
            if (fb_hx == 3) {                   // a b c d -> a ab b c cd d (ab: their mean)
                for (; s < e; s += 4, d += 3) {
                    const uint32_t w = *(const uint32_t *)s & 0x7F7F7F7Fu;
                    const uint32_t a = lut[w & 127], b = lut[w >> 8 & 127], c = lut[w >> 16 & 127], f = lut[w >> 24];
                    d[0] = a | MEAN16(a, b) << 16; d[1] = b | c << 16; d[2] = MEAN16(c, f) | f << 16;
                }
                return;
            }
            if (fb_hx == 2) for (; s < e; s += 4, d += 4) { const uint32_t w = *(const uint32_t *)s & 0x7F7F7F7Fu; d[0] = lut[w & 127]; d[1] = lut[w >> 8 & 127]; d[2] = lut[w >> 16 & 127]; d[3] = lut[w >> 24]; }
            else for (; s < e; s += 4, d += 2) { const uint32_t w = *(const uint32_t *)s & 0x7F7F7F7Fu; d[0] = lut[w & 127] | (uint32_t)lut[w >> 8 & 127] << 16; d[1] = lut[w >> 16 & 127] | (uint32_t)lut[w >> 24] << 16; }
            return;
        }
        if (fb_kind == 3) {                     // from the ring of rows made ahead
            const uint32_t want = live_top + (uint32_t)row;
            live_show = want;
            if ((int32_t)(live_made - want) <= 0 && !live_warm) dvi_live_late++;
            const uint32_t *s = (const uint32_t *)&framebuf16[(want % LIVE_ROWS) * DVI_FB_WIDTH];
            if (fb_hx >= 4) { group16((const uint16_t *)s, (uint16_t *)d); live_pend(); return; }
            if (fb_hx == 3) for (const uint32_t *const e = s + DVI_FB_WIDTH / 2; s < e; s += 2, d += 3) {
                const uint32_t w = s[0], v = s[1], a = w & 0xFFFFu, b = w >> 16, c = v & 0xFFFFu, f = v >> 16;
                d[0] = a | MEAN16(a, b) << 16; d[1] = b | c << 16; d[2] = MEAN16(c, f) | f << 16;
            }
            else if (fb_hx == 2) for (int i = 0; i < DVI_FB_WIDTH / 2; i++) { const uint32_t w = s[i]; d[2 * i] = w; d[2 * i + 1] = w >> 16; }
            else for (int i = 0; i < DVI_FB_WIDTH / 2; i += 2) { d[i] = s[i]; d[i + 1] = s[i + 1]; }
            live_pend();
            return;
        }
        if (fb_kind) {                          // each dot twice across
            const uint32_t *s = (const uint32_t *)&framebuf16[row * (DVI_FB_WIDTH / 2)];
            for (int i = 0; i < DVI_FB_WIDTH / 4; i++) {   // (two dots a read)
                const uint32_t w = s[i];
                d[2 * i] = (w & 0xFFFFu) * 0x10001u;
                d[2 * i + 1] = (w >> 16) * 0x10001u;
            }
            return;
        }
        const uint32_t *s = (const uint32_t *)&framebuf[row * DVI_FB_WIDTH];
        if (fb_hx == 3) {                       // 960 wide: three dots for two, as above, in RGB332
            for (const uint32_t *const e = s + DVI_FB_WIDTH / 4; s < e; s += 2, d += 3) {
                const uint32_t w = s[0], v = s[1];
                const uint32_t ac = w & 0x00FF00FFu, bd = w >> 8 & 0x00FF00FFu, m = (ac & bd) + (((ac ^ bd) & 0x00DA00DAu) >> 1);
                const uint32_t eg = v & 0x00FF00FFu, fh = v >> 8 & 0x00FF00FFu, n = (eg & fh) + (((eg ^ fh) & 0x00DA00DAu) >> 1);
                d[0] = (ac & 0xFFu) | (m & 0xFFu) << 8 | (bd & 0xFFu) << 16 | (ac >> 16) << 24;          // a ab b c
                d[1] = m >> 16 | (bd >> 16) << 8 | (eg & 0xFFu) << 16 | (n & 0xFFu) << 24;                // cd d e ef
                d[2] = (fh & 0xFFu) | (eg >> 16) << 8 | (n >> 16) << 16 | (fh >> 16) << 24;               // f g gh h
            }
            return;
        }
        if (fb_hx == 2) {                       // 1280 wide: each dot twice (a b c d -> a a b b, c c d d)
            for (const uint32_t *e = s + DVI_FB_WIDTH / 4; s < e; s += 2, d += 4) {
                const uint32_t w = s[0], v = s[1];
                const uint32_t ac = (w & 0x00FF00FFu) * 0x101u, bd = (w >> 8 & 0x00FF00FFu) * 0x101u;
                const uint32_t eg = (v & 0x00FF00FFu) * 0x101u, fh = (v >> 8 & 0x00FF00FFu) * 0x101u;
                d[0] = (ac & 0xFFFFu) | bd << 16; d[1] = ac >> 16 | (bd & 0xFFFF0000u);
                d[2] = (eg & 0xFFFFu) | fh << 16; d[3] = eg >> 16 | (fh & 0xFFFF0000u);
            }
            return;
        }
        for (const uint32_t *const e = s + DVI_FB_WIDTH / 4; s < e; s += 8, d += 8) {
            const uint32_t a = s[0], b = s[1], c = s[2], f = s[3];
            d[0] = a; d[1] = b; d[2] = c; d[3] = f;
            const uint32_t g = s[4], h = s[5], k = s[6], l = s[7];
            d[4] = g; d[5] = h; d[6] = k; d[7] = l;
        }
    }
}

static void output_change(int o);
volatile bool dvi_hold;

static void __not_in_flash_func(dma_irq)(void) {
    const uint32_t t_in = timer_hw->timerawl;   // (1 us ticks: summed over many, the true time)
    const uint ch_num = pong ? dma_pong : dma_ping;
    dma_channel_hw_t *ch = &dma_hw->ch[ch_num];
    dma_hw->intr = 1u << ch_num;
    pong = !pong;

    // the transfer after the one now going in: the vertical blank, or line y
    const uint32_t *a;
    uint32_t n;
    if (next == 0) { a = l_vblank; n = n_vblank; }
    else {
        const int r = row_of((int)next - 1);
        if (scr) { a = cpc_buf(r); n = n_cpc; }
        else if (r < 0) { a = l_black; n = n_black; }
        else { a = l_fb[r & 1]; n = n_fb; }
    }
    ch->read_addr = (uintptr_t)a;
    ch->transfer_count = n;

    // then, with a line's time to spare: changes at the start of a picture (the vertical blank is
    // going in, the last line's last dots leave the FIFO within a few us), and the buffers
    if (next == 1) {
        const uint32_t t = timer_hw->timerawl;
        dvi_frame_us = t - frame_at; frame_at = t; dvi_frames++;
        const bool hold = dvi_hold;
        const bool new_scr = hold ? scr : cpcvid_screen != 0;
        const uint8_t new_out = hold ? out : cpcvid_output < DVI_OUTPUTS ? cpcvid_output : 0;
        // a picture far too quick: the command expander lost step (the interrupt late, a channel
        // started on spent settings): from the top again
        const uint32_t nominal = tm->frame_us;
        const bool lost = !hold && dvi_frames > 2 && dvi_frame_us < nominal * 3 / 4;
        if (lost) dvi_restarts++;
        if (new_out != out || lost) {                   // another output: from the top
            if (new_scr != scr) { scr = new_scr; cpc_record(scr); if (!scr) blank_now(); }
            output_change(new_out);
            dvi_irq_us += timer_hw->timerawl - t_in; dvi_irq_n++;
            return;
        }
        if (!scr && fb_kind == 3) {             // the next picture's rows follow on
            if (fb_blank) fb_blank = (int32_t)(live_made - live_top) < 80;   // (the rows wait at the picture's top till then)
            else {
                if (live_warm) live_warm--;
                live_top += DVI_FB_HEIGHT;
            }
            live_show = live_top;
            live_pend();
        }
        if (!scr && fb_kind != 3 && fb_blank && fb_drawn && !fb_stale) fb_blank = false;
        const uint8_t new_kind = hold ? fb_kind : want_kind, new_shape = hold ? shape : cpcvid_shape < 3 ? cpcvid_shape : 0;
        if ((!scr && !new_scr && new_kind != fb_kind) || new_shape != shape) {   // another kind or shape: the format, the lines' size, drawn again
            busy_wait_us_32(4);
            shape = new_shape;
            if (!scr && !new_scr) {
                fb_kind = new_kind;
                live_epoch++; live_made = live_show = live_top = live_latched = 0; live_warm = 3;
                if (new_kind == 3) live_pend();
                blank_now();
            }
            dvi_changes_n++;
            build_lists(tm); set_format(scr);
            if (scr) cpc_heads(tm);
            a = scr ? l_cpc[0] : row_of(0) < 0 ? l_black : l_fb[0];
            n = scr ? n_cpc : row_of(0) < 0 ? n_black : n_fb;
            ch->read_addr = (uintptr_t)a;
            ch->transfer_count = n;
        }
        const bool new_fit = hold || !new_scr ? cpc_fit : dvi_cpc_fit(out, shape, cpcvid_edges);
        if (new_fit != cpc_fit) {               // the CPC's screen grew past the output, or is back inside it
            busy_wait_us_32(4);
            cpc_fit = new_fit;
            build_lists(tm);
            if (scr) { cpc_heads(tm); ch->read_addr = (uintptr_t)l_cpc[0]; ch->transfer_count = n_cpc; }
        }
        if (new_scr != scr) {
            busy_wait_us_32(4);                 // (the last line's dots out of the FIFO: only blanking in it)
            scr = new_scr; set_format(scr); cpc_record(scr); if (!scr) blank_now();
            if (scr) cpc_heads(tm);
            // (line 0 was queued above with the old settings' buffer: the same buffer index)
            a = scr ? l_cpc[0] : (row_of(0) < 0 ? l_black : l_fb[0]);
            n = scr ? n_cpc : (row_of(0) < 0 ? n_black : n_fb);
            ch->read_addr = (uintptr_t)a;
            ch->transfer_count = n;
        }
        if (!scr) {                             // (line 0 again: the picture may have come back)
            const bool dark = row_of(0) < 0;
            ch->read_addr = (uintptr_t)(dark ? l_black : l_fb[0]);
            ch->transfer_count = dark ? n_black : n_fb;
        }
        row_ready = -1;
    }
    // The buffers: line y's row drawn if it isn't yet (a line's time left: a row of one line, or line 0);
    // else the next row as soon as its buffer is free: y and the line going in now both from this row's
    // (two lines' time or more, which the CPC's lines need), or both black
    if (next) {
        const int y = (int)next - 1, r = row_of(y);
        if (r > row_ready) { prepare_pair((uint)r); row_ready = r; }
        else if (scr && cpc_fit && cpc_tall) {  // (three buffers: up to two ahead of the line going in now)
            if (y && row_ready < row_of(y - 1) + 2 && row_ready + 1 < cpc_rows) prepare_pair((uint)++row_ready);
        }
        else if (y && row_of(y - 1) == r) {
            const int k = r >= 0 ? r + 1 : y + 2 < tm->va && row_of(y + 2) == 0 ? 0 : -1;
            if (k > row_ready && k < (scr ? cpc_rows : DVI_FB_HEIGHT)) { prepare_pair((uint)k); row_ready = k; }
        }
    }
    next = next == tm->va ? 0 : next + 1;
    dvi_irq_us += timer_hw->timerawl - t_in; dvi_irq_n++;
}

// The HSTX reset (with its clock running: a restart that kept the power leaves it as the last run
// had it) and set up for the output and the dot format now
static void hstx_setup(void) {
    reset_block(RESETS_RESET_HSTX_BITS);
    unreset_block_wait(RESETS_RESET_HSTX_BITS);
    set_format(scr);
    hstx_ctrl_hw->csr = 0;
    hstx_ctrl_hw->csr = HSTX_CTRL_CSR_EXPAND_EN_BITS | 5u << HSTX_CTRL_CSR_CLKDIV_LSB |
                        5u << HSTX_CTRL_CSR_N_SHIFTS_LSB | 2u << HSTX_CTRL_CSR_SHIFT_LSB |
                        HSTX_CTRL_CSR_EN_BITS;
    // HSTX output bit n drives GPIO 12 + n
    hstx_ctrl_hw->bit[PIN_DVI_CKP - 12] = HSTX_CTRL_BIT0_CLK_BITS;
    hstx_ctrl_hw->bit[PIN_DVI_CKN - 12] = HSTX_CTRL_BIT0_CLK_BITS | HSTX_CTRL_BIT0_INV_BITS;
    static const uint8_t lane_p[3] = { PIN_DVI_D0P, PIN_DVI_D1P, PIN_DVI_D2P };
    static const uint8_t lane_n[3] = { PIN_DVI_D0N, PIN_DVI_D1N, PIN_DVI_D2N };
    for (uint lane = 0; lane < 3; ++lane) {
        const uint32_t sel = (lane * 10) << HSTX_CTRL_BIT0_SEL_P_LSB | (lane * 10 + 1) << HSTX_CTRL_BIT0_SEL_N_LSB;
        hstx_ctrl_hw->bit[lane_p[lane] - 12] = sel;
        hstx_ctrl_hw->bit[lane_n[lane] - 12] = sel | HSTX_CTRL_BIT0_INV_BITS;
    }
}

// The stream from the top: the vertical blank, then line 0 (both channels set, ping started)
static void stream_start(void) {
    if (scr) cpc_heads(tm);
    row_ready = row_of(0);
    if (row_ready == 0) prepare_pair(0);
    const uint32_t *a0 = scr ? l_cpc[0] : (row_of(0) < 0 ? l_black : l_fb[0]);
    const uint32_t n0 = scr ? n_cpc : (row_of(0) < 0 ? n_black : n_fb);
    dma_channel_set_read_addr(dma_ping, l_vblank, false);
    dma_channel_set_trans_count(dma_ping, n_vblank, false);
    dma_channel_set_read_addr(dma_pong, a0, false);
    dma_channel_set_trans_count(dma_pong, n0, false);
    hw_set_bits(&dma_hw->ch[dma_ping].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
    hw_set_bits(&dma_hw->ch[dma_pong].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
    next = 2;                                   // (queued: the blank, then line 0)
    pong = false;
    dma_hw->ints0 = (1u << dma_ping) | (1u << dma_pong);
    dma_channel_start(dma_ping);
}

// Another output (from the interrupt): the stream stopped, the clock and lists for it, the HSTX
// set up again, the stream started from the top (the monitor finds the picture anew anyway)
static void pads_for(const timing_t *t);
static void output_change(int o) {
    for (int k = 0; k < 2; k++) {               // (no chain while they stop)
        const uint chn = k ? dma_pong : dma_ping;
        hw_clear_bits(&dma_hw->ch[chn].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
        dma_channel_abort(chn);
    }
    out = (uint8_t)o;
    tm_now = timing[out];
    shape = cpcvid_shape < 3 ? cpcvid_shape : 0;
    cpc_fit = dvi_cpc_fit(out, shape, cpcvid_edges);
    set_clock(tm);
    build_lists(tm);
    pads_for(tm);
    hstx_setup();
    stream_start();
}

static void live_rows(void);
static void fetch_init(void);
void dvi_init(void) {
    out = cpcvid_output < DVI_OUTPUTS ? cpcvid_output : 0;   // (the ones kept in flash: copro_init)
    shape = cpcvid_shape < 3 ? cpcvid_shape : 0;
    tm_now = timing[out];
    set_clock(tm);
    build_lists(tm);
    hstx_setup();
    for (int i = 12; i <= 19; ++i) gpio_set_function(i, 0);   // HSTX
    pads_for(tm);

    dma_ping = dma_claim_unused_channel(true);
    dma_pong = dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config(dma_ping);
    channel_config_set_chain_to(&c, dma_pong);
    channel_config_set_dreq(&c, DREQ_HSTX);
    dma_channel_configure(dma_ping, &c, &hstx_fifo_hw->fifo, l_vblank, n_vblank, false);
    c = dma_channel_get_default_config(dma_pong);
    channel_config_set_chain_to(&c, dma_ping);
    channel_config_set_dreq(&c, DREQ_HSTX);
    dma_channel_configure(dma_pong, &c, &hstx_fifo_hw->fifo, l_black, n_black, false);

    live_irq_n = (uint)user_irq_claim_unused(true);     // the live rows: below everything but the main loop
    irq_set_exclusive_handler(live_irq_n, live_rows);
    irq_set_priority(live_irq_n, 0xC0);
    irq_set_enabled(live_irq_n, true);
    fetch_init();

    dma_hw->inte0 = (1u << dma_ping) | (1u << dma_pong);
    irq_set_exclusive_handler(DMA_IRQ_0, dma_irq);
    irq_set_priority(DMA_IRQ_0, 0);             // first: before USB and the timer
    irq_set_enabled(DMA_IRQ_0, true);

    // DMA first on the bus: the CPC bus engine and the scan-out both need it
    bus_ctrl_hw->priority = BUSCTRL_BUS_PRIORITY_DMA_W_BITS | BUSCTRL_BUS_PRIORITY_DMA_R_BITS;
    stream_start();
}

// A line at a time, but only while the picture changes: at the start of each picture, if nothing
// that could change it has happened since the last one started (v9990_picture_still), the frame
// buffer is already right and core 0 is left for the coprocessor (and starts its commands at
// once, not after a line). One whole picture is drawn after the last change. Not while the CPC's
// screen is shown (or asked for): its lines are in the frame buffer then.
// the console's "dvitime": one whole picture drawn now, whatever changed -> us
uint32_t dvi_time_picture(void) {
    const uint64_t t = time_us_64();
    drawing = true;
    for (int r = 0; r < DVI_FB_HEIGHT; r++) {
        if (fb_kind == 3) break;                // (made as it is shown: "dvistat")
        if (fb_kind == 1) v9990_render_row16(&framebuf16[r * (DVI_FB_WIDTH / 2)], DVI_FB_WIDTH / 2, r, DVI_FB_HEIGHT);
        else if (fb_kind == 2) v9990_render_index(&framebuf[r * DVI_FB_WIDTH], DVI_FB_WIDTH, r, DVI_FB_HEIGHT);
        else v9990_render_row(&framebuf[r * DVI_FB_WIDTH], DVI_FB_WIDTH, r, DVI_FB_HEIGHT);
    }
    drawing = false;
    return (uint32_t)(time_us_64() - t);
}

// The wide 16-bit pictures' rows, made ahead of the screen in an interrupt below the scan-out's: up to
// LIVE_ROWS - 2 of them (their bytes fetched from PSRAM in the background: fetch_next), so a slow row (VRAM in PSRAM, code from flash) or one held up is no matter,
// only their average. A new picture's first row waits for the main loop to take its scroll, until
// the screen is 30 rows behind it.
// It gives up (live_slow: the rows' average, us) when 60 rows take over five sixths of their
// share of a picture: the main loop would get nothing done, or never run at all.
volatile uint32_t dvi_live_slow;
static volatile bool live_gave_up;
// The image rows' bytes, from PSRAM, up to LIVE_F rows ahead of the one being drawn, by the XIP's
// streamer (its own small queue, which a DMA channel empties as it fills): a DMA channel reading the
// PSRAM itself held up every other channel while it waited, the scan-out's too (a picture 1 ms long).
// Two streams a row, the even bytes and the odd, each started as the last one ends (DMA_IRQ_1).
static uint fetch_ch;
static volatile uint32_t fetch_row;             // rows fetched (or that needn't be), counted as live_made
static volatile bool fetch_on;                  // a stream is running
static uint8_t fetch_half;
static uint32_t fetch_epoch;                    // live_epoch as the fetching knows it
static struct { int base; int16_t bytes; bool have; } fetched[LIVE_F];
static bool live_gate(uint32_t m) {             // row m may start: not a new picture's first before its scroll is taken
    return m % DVI_FB_HEIGHT != 0 || live_latched == m || (int32_t)(m - live_show) <= 30;
}
static void fetch_next(void) {                  // (in DMA_IRQ_1 and live_rows: the same priority)
    static const uint8_t *e, *o;
    while (!fetch_on && fb_kind == 3 && !live_gave_up) {
        const uint32_t m = fetch_row;
        if ((int32_t)(m - live_made) >= (int32_t)LIVE_F - 1 || !live_gate(m)) return;
        const uint k = m % LIVE_F;
        if (!fetch_half) {
            int n = 0, at = 0;
            fetched[k].have = v9990_live_source((int)(m % DVI_FB_HEIGHT), DVI_FB_HEIGHT, &e, &o, &n, &at);
            fetched[k].bytes = (int16_t)n; fetched[k].base = at;
            if (!fetched[k].have) { fetch_row = m + 1; continue; }
        }
        const uint32_t words = (uint32_t)fetched[k].bytes / 4, from = (uint32_t)(uintptr_t)(fetch_half ? o : e);
        // (the streamer goes past the cache, and so does every use of the PSRAM: psram_base is its
        // uncached address. No xip_cache_clean_range here: given that address it wrote zeros into it)
        while (!(xip_ctrl_hw->stat & XIP_STAT_FIFO_EMPTY_BITS)) (void)xip_ctrl_hw->stream_fifo;
        fetch_on = true;
        dma_channel_set_write_addr(fetch_ch, LIVE_FETCH + k * 256 + (fetch_half ? words : 0), false);
        dma_channel_set_trans_count(fetch_ch, words, true);
        xip_ctrl_hw->stream_addr = from;
        xip_ctrl_hw->stream_ctr = words;
        return;
    }
}
static void fetch_irq(void) {
    dma_hw->ints1 = 1u << fetch_ch;
    fetch_on = false;
    if (fb_kind != 3 || fetch_epoch != live_epoch) { fetch_half = 0; irq_set_pending(live_irq_n); return; }   // (of a picture gone by)
    if (fetch_half) { fetch_half = 0; fetch_row = fetch_row + 1; irq_set_pending(live_irq_n); }
    else fetch_half = 1;
    fetch_next();
}
static void fetch_init(void) {
    fetch_ch = (uint)dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config(fetch_ch);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, true);
    channel_config_set_dreq(&c, DREQ_XIP_STREAM);
    dma_channel_configure(fetch_ch, &c, LIVE_FETCH, (const void *)XIP_AUX_BASE, 0, false);
    dma_hw->inte1 = 1u << fetch_ch;
    irq_set_exclusive_handler(DMA_IRQ_1, fetch_irq);
    irq_set_priority(DMA_IRQ_1, 0xC0);
    irq_set_enabled(DMA_IRQ_1, true);
}
static void live_rows(void) {
    static uint32_t sum, rows_n, late0;
    if (fetch_epoch != live_epoch) {
        if (fetch_on) return;                   // (the last stream of before: its end comes back here)
        fetch_epoch = live_epoch; fetch_row = live_made; fetch_half = 0;
        sum = rows_n = 0; late0 = dvi_live_late;
    }
    while (fb_kind == 3 && !scr && !live_gave_up) {
        if (drawing) return;                    // (the main loop comes back here when its row is done)
        const uint32_t m = live_made, ep = live_epoch, ahead = m - live_show;
        if ((int32_t)ahead >= LIVE_ROWS - 2) return;
        if ((int32_t)ahead < -8 && !fetch_on) {   // fallen behind (held up): on from just ahead of the screen
            live_made = fetch_row = live_show + 2; fetch_half = 0;
            continue;
        }
        if (!live_gate(m)) return;
        fetch_next();
        if ((int32_t)(fetch_row - m) <= 0) return;   // (its bytes on their way: fetch_irq comes back)
        const uint32_t t = timer_hw->timerawl;
        const uint k = m % LIVE_F;
        const uint8_t *const s0 = fetched[k].have ? (const uint8_t *)(LIVE_FETCH + k * 256) : NULL;
        v9990_live_row_from(&framebuf16[(m % LIVE_ROWS) * DVI_FB_WIDTH], DVI_FB_WIDTH, (int)(m % DVI_FB_HEIGHT), DVI_FB_HEIGHT,
                            s0, s0 ? s0 + fetched[k].bytes : NULL, fetched[k].base);
        if (live_epoch != ep) return;
        const uint32_t us = timer_hw->timerawl - t;
        dvi_live_us += us; dvi_live_n++;
        live_made = m + 1;
        sum += us;
        if (++rows_n == 60) {                   // (a row's share of a picture's time)
            const uint32_t row_us = (uint32_t)tm->frame_us / DVI_FB_HEIGHT;
            const bool late = !live_warm && dvi_live_late - late0 > 30;   // (the memory too slow: half of them late)
            late0 = dvi_live_late;
            if (sum > 60u * row_us * 5 / 6 || late) { dvi_live_slow = sum / 60; live_gave_up = true; }
            sum = rows_n = 0;
        }
    }
}
// v9990_depth's kind, but RGB332 for a wide 16-bit picture core 0 could not keep up with, until its
// mode (or the output) changes
static uint8_t kind_now(void) {
    static uint32_t bad_key;
    static bool bad;
    const uint32_t key = v9990_depth_key() ^ out;
    if (live_gave_up) { live_gave_up = false; bad = true; bad_key = key; }
    if (bad && key != bad_key) bad = false;
    const int k = v9990_depth();
    return (uint8_t)(k == 3 && bad ? 0 : k);
}
// the console's "livecheck": rows of the live ring against the same rows drawn straight from VRAM (a
// still picture) -> dots that differ, of *checked
uint32_t dvi_live_check(uint32_t *checked) {
    uint16_t b[DVI_FB_WIDTH];
    uint32_t bad = 0, n = 0;
    for (int t = 0; t < 2000 && fb_kind == 3; t++) {
        const uint32_t m = live_show + 5;
        if ((int32_t)(live_made - m) <= 0) continue;
        const uint16_t *const r = &framebuf16[(m % LIVE_ROWS) * DVI_FB_WIDTH];
        uint32_t w = 0;
        irq_set_enabled(live_irq_n, false);     // (the row drawer's work space is that interrupt's)
        v9990_live_row(b, DVI_FB_WIDTH, (int)(m % DVI_FB_HEIGHT), DVI_FB_HEIGHT);
        for (int x = 0; x < DVI_FB_WIDTH; x++) w += b[x] != r[x];
        irq_set_enabled(live_irq_n, true);
        if ((int32_t)(live_show - m) < 0) { bad += w; n += DVI_FB_WIDTH; }   // (still there: not shown yet)
        busy_wait_us_32(130);
    }
    *checked = n;
    return bad;
}
volatile uint32_t dvi_q_min = 8, dvi_q_low, dvi_off, dvi_changes_n, dvi_w_max, dvi_w_min = 0xFFFFFFFFu;
void __not_in_flash_func(dvi_watch)(void) {
    static uint32_t seen;
    const uint32_t v = hstx_fifo_hw->stat & 0xFF;
    if (v < dvi_q_min) dvi_q_min = v;
    if (v < 3) dvi_q_low++;
    if (dvi_frames != seen) {
        seen = dvi_frames;
        const uint32_t us = dvi_frame_us;
        if (us > dvi_w_max) dvi_w_max = us;
        if (us < dvi_w_min) dvi_w_min = us;
    }
}
// the line buffer row `row` went out from, as 640 dots, as it is being sent (kind 3) -> false: not now
bool dvi_sent_row(int row, uint16_t *out) {
    for (uint32_t t0 = timer_hw->timerawl; timer_hw->timerawl - t0 < 50000;) {
        const uint32_t s = live_show;
        if (s - live_top != (uint32_t)row) continue;
        busy_wait_us_32(12);                    // (copied by now; sent over the next lines)
        const uint32_t irq = save_and_disable_interrupts();
        const bool ok = live_show == s;
        if (ok) {
            const uint32_t *d = l_fb[(uint)row & 1] + fb_data;
            for (int x = 0; x < DVI_FB_WIDTH; x++) out[x] = fb_hx == 2 ? (uint16_t)d[x] : ((const uint16_t *)d)[fb_hx == 3 ? x / 2 * 3 + (x & 1) * 2 : fb_hx >= 4 ? x + x / fb_hx : x];
        }
        restore_interrupts(irq);
        return ok;
    }
    return false;
}
const char *dvi_kind(void) {
    static const char *const n[4] = { "256 colours (RGB332)", "320 dots across at 16 bits", "palette entries, looked up at 16 bits", "640 dots across at 16 bits, made live" };
    return scr ? "the CPC's screen" : n[fb_kind & 3];
}

volatile uint8_t dvi_test, dvi_test_label;
const uint16_t dvi_digit[10] = { 0x7B6F, 0x2C97, 0x73E7, 0x73CF, 0x5BC9, 0x79CF, 0x79EF, 0x7249, 0x7BEF, 0x7BCF };
static void test_picture(int kind) {
    static const uint8_t bar[8] = { 0xFF, 0xFC, 0x1F, 0x1C, 0xE3, 0xE0, 0x03, 0x00 };   // RGB332
    for (int y = 0; y < DVI_FB_HEIGHT; y++)
        for (int x = 0; x < DVI_FB_WIDTH; x++)
            framebuf[y * DVI_FB_WIDTH + x] = kind == 2 ? 0x92 : y < 120 ? bar[x / 80]
                : y < 180 ? (uint8_t)((x / 80) * 0x24 | (x / 160)) : (uint8_t)((x & 1) ? 0xFF : 0x00);
    if (dvi_test_label)                     // 60 x 60 in black, the digit's dots 16 across, 8 rows
        for (int y = 0; y < 56; y++) for (int x = 0; x < 80; x++) {
            const int c = (x - 16) / 16, r = (y - 8) / 8;
            framebuf[(y + 8) * DVI_FB_WIDTH + x + 16] = x >= 16 && x < 64 && y >= 8 && y < 48 && (dvi_digit[dvi_test_label] >> (14 - 3 * r - c) & 1) ? 0xFF : 0;
        }
}
void dvi_drive(int ma, bool fast) {
    const enum gpio_drive_strength d = ma >= 12 ? GPIO_DRIVE_STRENGTH_12MA : ma >= 8 ? GPIO_DRIVE_STRENGTH_8MA
        : ma >= 4 ? GPIO_DRIVE_STRENGTH_4MA : GPIO_DRIVE_STRENGTH_2MA;
    for (uint i = 12; i <= 19; i++) { gpio_set_drive_strength(i, d); gpio_set_slew_rate(i, fast ? GPIO_SLEW_RATE_FAST : GPIO_SLEW_RATE_SLOW); }
}

// Over 400 Mbit/s a lane the edges must be quicker: 8 mA, fast (below that the start-up's 4 mA, slow)
static void pads_for(const timing_t *t) {
    const bool quick = t->vco_mhz / (t->pd1 * t->pd2) > 200;
    dvi_drive(quick ? 8 : 4, quick);
}

void dvi_render_step(void) {
    static int row;
    static uint32_t drawn = 0xFFFFFFFFu;    // v9990_changes when the last picture started
    static uint8_t test, label;
    if (dvi_test || test) {                 // the test picture: drawn once, then nothing
        if (!dvi_test) { test = 0; fb_stale = true; }
        else {
            cpcvid_screen = 0; want_kind = 0;
            if (scr || fb_kind) return;        // (the interrupt changes over at the next picture)
            if (test != dvi_test || fb_stale || label != dvi_test_label) { label = dvi_test_label; fb_stale = false; test = dvi_test; test_picture(test); fb_drawn = true; }
            return;
        }
    }
    if (scr || cpcvid_screen) return;
    if (fb_kind == 3) {                     // its rows are the interrupt's (live_rows): here, between two pictures'
        const uint32_t m = live_made;       // rows, the kind again and the new picture's scroll (the lock: not in an interrupt)
        if (live_gave_up) want_kind = kind_now();
        else if (m % DVI_FB_HEIGHT == 0 && live_latched != m && want_kind == 3) {
            want_kind = kind_now();
            v9990_new_picture();
            live_latched = m;
            irq_set_pending(live_irq_n);
        }
        fb_stale = false; row = 0;
        return;
    }
    if (row == 0) want_kind = kind_now();   // (the interrupt switches at a picture's start)
    if (fb_stale) { fb_stale = false; row = 0; drawn = 0xFFFFFFFFu; }
    if (row == 0) {
        if (drawn != 0xFFFFFFFFu && v9990_picture_still(drawn)) return;
        drawn = v9990_changes();
    }
    const uint8_t kind = fb_kind;               // (the interrupt may change it meanwhile: the row is then drawn again)
    if (kind == 2 && row == 0) v9990_palette15(fb_lut);
    drawing = true;
    if (kind == 1) v9990_render_row16(&framebuf16[row * (DVI_FB_WIDTH / 2)], DVI_FB_WIDTH / 2, row, DVI_FB_HEIGHT);
    else if (kind == 2) v9990_render_index(&framebuf[row * DVI_FB_WIDTH], DVI_FB_WIDTH, row, DVI_FB_HEIGHT);
    else v9990_render_row(&framebuf[row * DVI_FB_WIDTH], DVI_FB_WIDTH, row, DVI_FB_HEIGHT);
    drawing = false;
    if (fb_kind == 3) irq_set_pending(live_irq_n);
    row = (row + 1) % DVI_FB_HEIGHT;
    if (row == 0 && !fb_stale) fb_drawn = true;
}
