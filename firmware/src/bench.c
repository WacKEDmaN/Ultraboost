// bench.c - the coprocessor's commands timed on the card (the USB console's "bench")
//
// Each case is one command with typical operands, run from the command queue as the CPC's
// would be (copro_bench), as many times as fill about 15 ms. The line printed for each:
//   name  us-a-call  then the work a call did (copro_work_t): dots reads mem texels canvas reals
// From those the timing model is fitted (emulator-tests/fit_timing.py): a cost a command
// plus a cost a dot, a read, a byte ... The emulator then holds the coprocessor BUSY for that
// long, so programs run there at the card's pace.
//
// Run with the CPC not sending: the bench takes the coprocessor and the V9990 over (it sets
// the V9990 up as |GFX does, B1 256 x 212, 8 bits a dot) and leaves them so.
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>

#include "pico/stdlib.h"
#include "hardware/watchdog.h"
#include "hardware/structs/xip_ctrl.h"

#include "bench.h"
#include "copro.h"
#include "devices.h"
#include "hal.h"
#include "v9990_port.h"

static uint8_t *buf;                        // a command and its operands: in PSRAM (SRAM is short;
                                            // copro_bench copies it into the queue before the timing)
static uint32_t len;
static void b8(int v) { buf[len++] = (uint8_t)v; }
static void b16(int v) { b8(v & 0xFF); b8((v >> 8) & 0xFF); }
static void b32(int32_t v) { b16(v & 0xFFFF); b16((v >> 16) & 0xFFFF); }
static void breal(double v) {               // a 5-byte CPC real
    if (v == 0.0) { for (int i = 0; i < 5; i++) b8(0); return; }
    int e;
    const double m = frexp(fabs(v), &e);
    uint32_t mant = (uint32_t)ldexp(m, 32);
    mant = (mant & 0x7FFFFFFFu) | (v < 0 ? 0x80000000u : 0);
    b32((int32_t)mant); b8(e + 128);
}
static void op(int o) { len = 0; b8(o); }

// one command: run once, then enough times for about 15 ms; print it
// (in chunks that double while they take under 1 ms, the watchdog fed between: a command whose
// first run differs from the rest -- a model with nothing to take away yet -- cannot overrun)
// the case being run, also kept in card memory (it outlives a watchdog reset: "lastcase" prints it)
#define LASTCASE_AT 0x7F0000u
static void announce(const char *name) {
    char *k = (char *)(hal_card_memory() + LASTCASE_AT);
    unsigned i = 0;
    for (; name[i] && i < 30; i++) k[i] = name[i];
    k[i] = 0;
    printf("~%s\n", name); stdio_flush();
}
void bench_lastcase(void) { const char *k = (const char *)(hal_card_memory() + LASTCASE_AT); printf("last bench case: %.30s\n", k); }   // (a hang: the last ~ line names it)
static void run(const char *name) {
    announce(name);
    watchdog_update();
    (void)copro_bench(buf, len, 1);         // the first run: a model's first drawing, not counted
    long long t = 0;
    uint32_t n = 0, chunk = 1;
    copro_work_t w = { 0 };
    xip_ctrl_hw->ctr_hit = 0; xip_ctrl_hw->ctr_acc = 0;   // the flash cache's counts (a write clears)
    while (t < 60000 && n < 2000) {         // 15 ms in 1/4 us
        const long long c = copro_bench(buf, len, chunk);
        t += c; n += chunk;
        w.dots += copro_work.dots; w.reads += copro_work.reads; w.mem += copro_work.mem;
        w.texels += copro_work.texels; w.canvas += copro_work.canvas; w.reals += copro_work.reals; w.pdots += copro_work.pdots; w.spans += copro_work.spans;
        watchdog_update();
        if (c < 4000 && chunk < 512) chunk *= 2;
    }
    const uint32_t hits = xip_ctrl_hw->ctr_hit, acc = xip_ctrl_hw->ctr_acc;
    const double k = 1.0 / n;
    printf("B %-14s %10.3f %9.1f %8.1f %8.1f %8.1f %8.1f %6.1f %5lu %9.1f %7.1f %8.1f\n", name, t / 4.0 * k,
           w.dots * k, w.reads * k, w.mem * k, w.texels * k, w.canvas * k, w.reals * k, (unsigned long)n, w.pdots * k, w.spans * k,
           (acc - hits) * k);              // flash cache misses a call
}

static void cmd(const char *name, int o, const int *w, int nw) {   // opcode + 16-bit operands
    op(o);
    for (int i = 0; i < nw; i++) b16(w[i]);
    run(name);
}
#define W(...) (const int[]){ __VA_ARGS__ }, (int)(sizeof (const int[]){ __VA_ARGS__ } / sizeof(int))

void bench_v9990_setup(void) {             // as the ROM's |GFX: B1, BD8, display on
    static const uint8_t regs[] = { 6, 0x82, 7, 0x00, 8, 0xC2, 9, 0x00, 13, 0x40, 14, 0, 15, 0, 16, 0 };
    v9990_write(V9990_P_SYSCTRL, 2);
    v9990_write(V9990_P_SYSCTRL, 0);
    for (unsigned i = 0; i < sizeof regs; i += 2) { v9990_write(V9990_P_REGSEL, regs[i]); v9990_write(V9990_P_REGDATA, regs[i + 1]); }
}

static void vm(const char *name, int fn, int d, int n, int nin) {   // VMATH, inputs 1.25, 2.5 ...
    op(CMD_VMATH); b8(fn); b8(d); b16(n);
    for (int i = 0; i < nin; i++) breal(1.25 + 0.75 * (i % 7) - (i % 3 == 2 ? 3.0 : 0.0));
    run(name);
}

// ---------------------------------------------------------------- the rest: every other command
// (bench_run's second part, so fit_timing.py has a measured cost for every command)
static void run1(const char *name) {       // one call only: a command that waits or starts a job
    announce(name);
    watchdog_update();
    const long long t = copro_bench(buf, len, 1);
    const copro_work_t w = copro_work;
    printf("B %-14s %10.3f %9.1f %8.1f %8.1f %8.1f %8.1f %6.1f %5lu %9.1f %7.1f %8.1f\n", name, t / 4.0,
           (double)w.dots, (double)w.reads, (double)w.mem, (double)w.texels, (double)w.canvas, (double)w.reals, 1ul,
           (double)w.pdots, (double)w.spans, 0.0);
    watchdog_update();
}
static void v_regs(const uint8_t *r, unsigned n) {   // the V9990 reset and set as the ROM does
    v9990_write(V9990_P_SYSCTRL, 2);
    v9990_write(V9990_P_SYSCTRL, 0);
    for (unsigned i = 0; i < n; i += 2) { v9990_write(V9990_P_REGSEL, r[i]); v9990_write(V9990_P_REGDATA, r[i + 1]); }
}
// one call at a time after an untimed Z-buffer clear (as a frame draws), as a B line
static void runz(const char *name, int n) {
    announce(name);
    static const uint8_t zc1[1] = { CMD_ZBUF_CLEAR };
    long long t = 0;
    copro_work_t w = { 0 };
    for (int i = 0; i < n; i++) {
        (void)copro_bench(zc1, 1, 1);
        t += copro_bench(buf, len, 1);
        w.dots += copro_work.dots; w.reads += copro_work.reads; w.mem += copro_work.mem; w.texels += copro_work.texels;
        w.pdots += copro_work.pdots; w.spans += copro_work.spans;
        watchdog_update();
    }
    const double k = 1.0 / n;
    printf("B %-14s %10.3f %9.1f %8.1f %8.1f %8.1f %8.1f %6.1f %5d %9.1f %7.1f %8.1f\n", name, t / 4.0 * k,
           w.dots * k, w.reads * k, w.mem * k, w.texels * k, 0.0, 0.0, n, w.pdots * k, w.spans * k, 0.0);
}
static void world_setup(void);
static void wcam(int x, int y, int z, int yaw, int pitch);
static void wsend(void);
static void bench_world_rest(void) {       // the 3D world's other commands, in wbench's world
    world_setup();
    wcam(600, 0, 400, 0, -4000);
    op(CMD_W_VERTS); b16(0); b8(33); for (int c = 0; c < 33; c++) { b16(0); b16(c * 128 - 2048); b16(((c * 3) % 5) * 4); } run("W_VERTS 33");
    op(CMD_W_FACES); b16(0); b8(32);
    for (int c = 0; c < 32; c++) { b16(c); b16(c + 33); b16(c + 34); b16(c + 1); b8(0x84); b8(15); b8(3); b8(0); b8(0); b8(64); b8(64); }
    run("W_FACES 32");
    op(CMD_W_CAMERA); b16(600); b16(0); b16(400); b16(0); b16(-4000); b16(0); b16(190); b16(4); b16(2400); b16(12800); b8(0xB3); run("W_CAMERA");
    op(CMD_W_PATH); b8(0); b16(0); b8(64);                 // a circle of 64 points, radius 1500
    for (int i = 0; i < 64; i++) {
        const double a = i * 6.2831853 / 64;
        b16((int)(2048 + 1500 * cos(a))); b16((int)(1500 * sin(a))); b16(0); b16((int)((a + 1.5707963) / 6.2831853 * 65536) & 0xFFFF); b8(0); b8(0);
    }
    run("W_PATH 64");
    op(CMD_W_PCAMERA); b8(0); b16(1000); b16(0); b16(40); b16(90); b16(0); b16(-1100); b8(255); b16(180); b16(4); b16(1600); b16(4200); b8(0xAF);
    run("W_PCAMERA");
    op(CMD_W_PMODEL); b8(15); b8(0); b16(3000); b16(0); b16(0); b8(0); b8(0); b8(0); b16(512); b8(0); runz("W_PMODEL", 8);
    op(CMD_W_PSPRITE); b8(15); b8(0); b16(3000); b16(0); b16(40); b16(40); b8(0x6D); b8(0); runz("W_PSPRITE", 8);
    wcam(600, 0, 400, 0, -4000);            // (the camera off the path again, for the rest)
    op(CMD_W_SPRITE); b8(15); b16(2300); b16(0); b16(60); b16(40); b8(0x6D); b8(0); runz("W_SPRITE", 8);
    op(CMD_W_RAY); b16(600); b16(0); b16(400); b16(1000); b16(0); b16(-300); b16(8000); b16(0); b16(1024); b8(1);
    b16(2000); b16(0); b16(100); b16(60);
    run("W_RAY 1024");
    op(CMD_W_PROJECT); b8(8); for (int i = 0; i < 8; i++) { b16(1000 + i * 100); b16(i * 50 - 200); b16(30); } run("W_PROJECT 8");
    op(CMD_W_RECOLOUR); b8(1); b8(4); for (int i = 0; i < 4; i++) { b8(0xFC); b8(0x1C + i); } run("W_RECOLOUR 4");
    op(CMD_W_MODELS); b8(8);
    for (int i = 0; i < 8; i++) { b8(15); b16(1500 + i * 150); b16(i * 80 - 300); b16(0); b8(i * 20); b8(0); b8(0); b16(256); b8(2); b8(i & 1); }
    runz("W_MODELS 8", 8);
    op(CMD_W_PARTS); b8(32); for (int i = 0; i < 32; i++) { b16(1400 + i * 20); b16(i * 15 - 240); b16(40 + i); b8(0xFF); b8(6); } runz("W_PARTS 32", 8);
    op(CMD_W_LINES); b8(8); for (int i = 0; i < 8; i++) { b16(1000); b16(i * 40 - 160); b16(20); b16(2500); b16(i * 40 - 160); b16(80); b8(0xE0); } runz("W_LINES 8", 8);
    op(CMD_GFX_DBUF); b8(0); wsend();
}
static void bench_rest(void) {
    // ---- settings and small maths
    op(CMD_SET_VGA_MODE); b8(0); run("SET_VGA_MODE");
    op(CMD_SET_FORMAT); b8(COPRO_FMT_RAW); run("SET_FORMAT");
    // (SCREEN not benched: it switches the HDMI output under the running display; it only sets two values)
    cmd("MUL16", CMD_MUL16, W(1234, 567));
    op(CMD_COS); b8(40); run("COS");
    op(CMD_FP_ABS); b32(-(3 << 16)); run("FP_ABS");
    op(CMD_LERP); b32(1 << 16); b32(9 << 16); b32(1 << 15); run("LERP");
    cmd("CLAMP16", CMD_CLAMP16, W(500, -100, 300));
    op(CMD_VEC_LEN); for (int i = 0; i < 3; i++) b32((i + 1) << 16); run("VEC_LEN");
    op(CMD_VEC_ADD); for (int i = 0; i < 6; i++) b32((i + 1) << 16); run("VEC_ADD");
    op(CMD_VEC_SCALE); for (int i = 0; i < 4; i++) b32((i + 1) << 16); run("VEC_SCALE");
    op(CMD_VEC_REFLECT); for (int i = 0; i < 6; i++) b32((i + 1) << 16); run("VEC_REFLECT");
    op(CMD_MAT_IDENTITY); run("MAT_IDENTITY");
    op(CMD_MAT_ROTX); b8(30); run("MAT_ROTX");
    op(CMD_MAT_ROTY); b8(30); run("MAT_ROTY");
    op(CMD_MAT_ROTZ); b8(30); run("MAT_ROTZ");
    op(CMD_MAT_SCALE); for (int i = 0; i < 3; i++) b32(2 << 16); run("MAT_SCALE");
    op(CMD_MAT_TRANSLATE); for (int i = 0; i < 3; i++) b32(5 << 16); run("MAT_TRANSLATE");
    op(CMD_FP_ROUND); b32(0x28000); run("FP_ROUND");
    op(CMD_FP_FLOOR); b32(-0x28000); run("FP_FLOOR");
    op(CMD_FP_CEIL); b32(0x28000); run("FP_CEIL");
    op(CMD_FP_FRAC); b32(0x28000); run("FP_FRAC");
    op(CMD_FP_FROM_INT); b16(1234); run("FP_FROM_INT");
    op(CMD_FP_MIN); b32(3 << 16); b32(5 << 16); run("FP_MIN");
    op(CMD_FP_MAX); b32(3 << 16); b32(5 << 16); run("FP_MAX");

    // ---- the CPC canvas
    op(CMD_CPC_CANVAS); b8(13); b8(40); run("CPC_CANVAS");
    op(CMD_CPC_POKE); b16(0x123); b8(0x55); run("CPC_POKE");
    op(CMD_CPC_PIXEL_M0); b8(80); b8(100); b8(5); run("CPC_PIXEL_M0");
    op(CMD_CPC_PIXEL_M2); b16(400); b8(100); b8(1); run("CPC_PIXEL_M2");
    op(CMD_CPC_SCROLL_HW); b16(0x3000); run("CPC_SCROLL_HW");
    op(CMD_CANVAS_TOUCH); run("CANVAS_TOUCH");
    op(CMD_CPC_FILL); b16(0); b16(2000); b8(0x0F); copro_bench(buf, len, 1);   // (2000 bytes changed)
    op(CMD_CANVAS_DIRTY); b8(0); run1("CANVAS_DIRTY 2000");
    op(CMD_CANVAS_DIRTY); b8(0); run("CANVAS_DIRTY none");

    // ---- the V9990: the rest of the 2D and 3D commands
    cmd("GFX_SCROLL 64x64", CMD_GFX_SCROLL, W(10, 10, 64, 64, 2, 3));
    cmd("TRI_OUTLINE big", CMD_TRI_OUTLINE, W(10, 10, 240, 30, 120, 200, 0xFC));
    op(CMD_TEX_SIZE); b8(32); b8(32); copro_bench(buf, len, 1);
    cmd("GFX_SPRITE 32x32", CMD_GFX_SPRITE, W(0, 0, 50, 50, 32, 32, 0));
    op(CMD_ZBUF_CLEAR); copro_bench(buf, len, 1);
    op(CMD_SPAN_DRAW); b16(100); b16(10); b16(200); b16(1000); b16(2000); b8(0); b8(31); b8(0); b8(31); run("SPAN_DRAW 190");
    op(CMD_LINE_3D); b16(10); b16(10); b16(1000); b16(240); b16(200); b16(3000); b16(0xFC); run("LINE_3D 230");
    op(CMD_BILLBOARD); b16(50); b16(50); b16(1500); b16(100); b16(80); run("BILLBOARD 100x80");
    op(CMD_GFX_SCROLL_XY); b8(0); b16(0); b16(0); run("GFX_SCROLL_XY");
    op(CMD_GFX_DBUF); b8(1); run1("GFX_DBUF on");     // (the page copied into the other)
    op(CMD_GFX_DBUF); b8(1); run("GFX_DBUF same");
    // (GFX_FLIP not benched: its wait is for the next picture, which the main loop steps, not the bench)
    op(CMD_GFX_DBUF); b8(0); copro_bench(buf, len, 1);

    // ---- fonts, sprites, objects
    op(CMD_FONT_WRITE); b8(1); b8(65); b8(26); for (int i = 0; i < 26 * 8; i++) b8(i * 37); run("FONT_WRITE 26");
    op(CMD_FONT_SAVE); b8(1); run1("FONT_SAVE");     // (once: a flash erase and write)
    op(CMD_SPR_ROW); b8(1); b8(0); b8(16); for (int c = 0; c < 16; c++) b8(c & 1 ? 'F' : '3'); run("SPR_ROW 16");
    op(CMD_SPR_MAP); b8(3); b8(0x1C); run("SPR_MAP");
    op(CMD_SPR_GRAB); b8(2); b16(40); b16(40); b8(16); b8(16); b8(0); run("SPR_GRAB 16x16");
    op(CMD_OBJ_SET); b8(0); b8(1); b16(60); b16(60); run("OBJ_SET");
    op(CMD_OBJ_SET); b8(1); b8(2); b16(70); b16(65); copro_bench(buf, len, 1);
    op(CMD_OBJ_VEL); b8(0); b16(2); b16(1); b16(0); b16(0); b16(240); b16(196); run("OBJ_VEL");
    op(CMD_OBJ_DRAW); b8(0); run("OBJ_DRAW 2 16x16");
    op(CMD_OBJ_HIT); b8(0); b8(1); run("OBJ_HIT");
    op(CMD_OBJ_POS); b8(0); run("OBJ_POS");
    op(CMD_OBJ_SET); b8(0); b8(255); b16(0); b16(0); copro_bench(buf, len, 1);
    op(CMD_OBJ_SET); b8(1); b8(255); b16(0); b16(0); copro_bench(buf, len, 1);
    op(CMD_OBJ_DRAW); b8(0); copro_bench(buf, len, 1);

    // ---- the fractals (FRACTAL_DRAW: the command; its rows are fbench's)
    op(CMD_FRACTAL_SET); b8(0); b32(0); b32(0); run("FRACTAL_SET");
    op(CMD_FRACTAL_RESET); run("FRACTAL_RESET");
    op(CMD_FRACTAL_VIEW); b32(-(1 << 15)); b32(0); b32(3 << 16); run("FRACTAL_VIEW");
    op(CMD_FRACTAL_ZOOM); b16(128); b16(106); b8(32); run("FRACTAL_ZOOM");
    op(CMD_FRACTAL_GET); run("FRACTAL_GET");
    op(CMD_FRACTAL_PALETTE); b8(0); b8(16); b8(0); for (int i = 0; i < 16; i++) b8(i * 16); run("FRACTAL_PALETTE 16");
    op(CMD_FRACTAL_DRAW); b8(0); b16(64); run1("FRACTAL_DRAW");
    op(CMD_FRACTAL_RESET); copro_bench(buf, len, 1);   // (drains the picture first)

    // ---- models: sending them
    static const int8_t mv[24] = { -40, -40, -40, 40, -40, -40, 40, 40, -40, -40, 40, -40, -40, -40, 40, 40, -40, 40, 40, 40, 40, -40, 40, 40 };
    static const uint8_t me[24] = { 0, 1, 1, 2, 2, 3, 3, 0, 4, 5, 5, 6, 6, 7, 7, 4, 0, 4, 1, 5, 2, 6, 3, 7 };
    static const uint8_t mf[36] = { 0, 1, 2, 3, 0xFC, 1, 7, 6, 5, 4, 0xE0, 1, 4, 5, 1, 0, 0x1C, 2, 3, 2, 6, 7, 0x1F, 2, 0, 3, 7, 4, 0xE3, 3, 5, 6, 2, 1, 0x03, 3 };
    op(CMD_MODEL_DEF); b8(3); b8(8); b8(12); for (int i = 0; i < 24; i++) b8(mv[i]); for (int i = 0; i < 24; i++) b8(me[i]); run("MODEL_DEF 8 12");
    op(CMD_MODEL_FACES); b8(3); b8(6); b8(1); for (int i = 0; i < 36; i++) b8(mf[i]); run("MODEL_FACES 6");
    op(CMD_MODEL_UV); b8(3); b8(0); b8(6); for (int f = 0; f < 6; f++) { b8(0); b8(0); b8(64); b8(0); b8(64); b8(64); b8(0); b8(64); } run("MODEL_UV 6");

    // ---- the I2C and SPI ports (nothing fitted on the bare module: I2C finds no one; SPI just clocks)
    op(CMD_I2C_SETUP); b16(400); run("I2C_SETUP");
    op(CMD_I2C_XFER); b8(0x50); b16(2); b16(0); b8(0); b8(0); run("I2C_XFER w2 400k");
    op(CMD_I2C_XFER); b8(0x50); b16(1); b16(16); b8(0); run("I2C_XFER w1r16 400k");
    op(CMD_I2C_SETUP); b16(100); copro_bench(buf, len, 1);
    op(CMD_I2C_XFER); b8(0x50); b16(2); b16(0); b8(0); b8(0); run("I2C_XFER w2 100k");
    op(CMD_I2C_SETUP); b16(0); copro_bench(buf, len, 1);
    op(CMD_SPI_SETUP); b16(1000); b8(0); run("SPI_SETUP");
    op(CMD_SPI_CS); b8(0); b8(0); run("SPI_CS");
    op(CMD_SPI_WRITE); b16(64); for (int i = 0; i < 64; i++) b8(i); run("SPI_WRITE 64 1M");
    op(CMD_SPI_READ); b16(64); b8(0xFF); run("SPI_READ 64 1M");
    op(CMD_SPI_XFER); b16(64); for (int i = 0; i < 64; i++) b8(i); run("SPI_XFER 64 1M");
    op(CMD_SPI_SETUP); b16(8000); b8(0); copro_bench(buf, len, 1);
    op(CMD_SPI_WRITE); b16(64); for (int i = 0; i < 64; i++) b8(i); run("SPI_WRITE 64 8M");
    op(CMD_SPI_WRITE); b16(4); for (int i = 0; i < 4; i++) b8(i); run("SPI_WRITE 4 8M");
    op(CMD_SPI_CS); b8(0); b8(1); copro_bench(buf, len, 1);
    op(CMD_SPI_SETUP); b16(0); b8(0); copro_bench(buf, len, 1);

    // ---- P1: tiles and hardware sprites (the V9990 as the ROM's |PMODE sets it)
    static const uint8_t p1r[] = { 6, 0x05, 7, 0x00, 8, 0x82, 9, 0x00, 13, 0x04, 14, 0, 15, 0, 16, 0, 25, 0x08 };
    v_regs(p1r, sizeof p1r);
    op(CMD_P_SETUP); run1("P_SETUP");
    op(CMD_P_SHAPE); b8(0); b16(1); b8(1); run("P_SHAPE 16x16");
    op(CMD_P_NAMES); b8(0); b8(2); b8(3); b8(16); for (int i = 0; i < 16; i++) b16(i); run("P_NAMES 16");
    op(CMD_P_FILL); b8(0); b8(0); b8(0); b8(32); b8(16); b16(1); run("P_FILL 32x16");
    op(CMD_P_TEXT); b8(1); b8(1); b8(1); b8(11); for (const char *c = "HELLO WORLD"; *c; c++) b8(*c); run("P_TEXT 11");
    op(CMD_H_SHAPE); b8(0); b8(1); run("H_SHAPE");
    op(CMD_H_SPR); b8(0); b8(0); b16(50); b16(60); b8(0); run("H_SPR");
    op(CMD_H_SPR); b8(1); b8(0); b16(55); b16(62); b8(0); copro_bench(buf, len, 1);
    op(CMD_H_HIT); b8(0); b8(1); run("H_HIT");
    op(CMD_H_VEL); b8(0); b16(1); b16(1); b16(0); b16(0); b16(240); b16(200); run("H_VEL");
    op(CMD_H_VEL); b8(1); b16(-1); b16(2); b16(0); b16(0); b16(240); b16(200); copro_bench(buf, len, 1);
    op(CMD_H_MOVE); run("H_MOVE 2");
    op(CMD_GFX_SCROLL_XY); b8(1); b16(5); b16(7); run("GFX_SCROLL_XY P1");

    // ---- the text console (B3, as |GCON sets it)
    static const uint8_t conr[] = { 6, 0x95, 7, 0x00, 8, 0xC2, 9, 0x00, 13, 0x00, 14, 0, 15, 0, 16, 0 };
    v_regs(conr, sizeof conr);
    op(CMD_CON_SET); b8(1); b8(1); run1("CON_SET on");
    op(CMD_CON_CHAR); b8(5); b8(5); b8('A'); b8(1); b8(0); run("CON_CHAR");
    op(CMD_CON_CURSOR); b8(5); b8(5); b8(1); run("CON_CURSOR");
    op(CMD_CON_CLEAR); b8(0); b8(39); b8(10); b8(14); b8(2); run("CON_CLEAR 40x5");
    op(CMD_CON_SCROLL); b8(0); b8(39); b8(0); b8(24); b8(1); b8(0); run("CON_SCROLL 40x25");
    op(CMD_CON_SET); b8(0); b8(1); run1("CON_SET off");
    bench_v9990_setup();
}

void bench_run2(void) {                  // "bench2": just the cases bench_rest and the world's rest add
    buf = hal_card_memory() + 0x5F0000;
    devices_ignore_reset = true;
    bench_v9990_setup();
    op(CMD_DRAW_RESET); wsend();
    op(CMD_SET_VIEWPORT); b16(0); b16(0); b16(256); b16(212); wsend();
    copro_bench_canvas(13);
    bench_rest();
    bench_world_rest();
    devices_ignore_reset = false;
    printf("B end\n");
}
void bench_run(void) {
    buf = hal_card_memory() + 0x5F0000;    // (free card memory: the biggest case is MEM_WRITE 2048)
    printf("B name           us/call      dots    reads      mem   texels   canvas  reals  runs  of dots, one at a time   spans  flash misses\n");
    devices_ignore_reset = true;            // (a bare module's /RESET floats)
    bench_v9990_setup();
    op(CMD_DRAW_RESET); run("DRAW_RESET");
    cmd("SET_VIEWPORT", CMD_SET_VIEWPORT, W(0, 0, 256, 212));
    copro_bench_canvas(13);

    // ---- maths (v7's integer and 16.16 commands)
    op(CMD_NOP); run("NOP");
    op(CMD_VERSION); run("VERSION");
    cmd("MUL16S", CMD_MUL16S, W(1234, -567));
    op(CMD_MUL32); b32(123456); b32(7890); run("MUL32");
    cmd("DIV16", CMD_DIV16, W(30000, 7));
    op(CMD_SQRT32); b32(123456789); run("SQRT32");
    op(CMD_SIN); b8(40); run("SIN");
    cmd("ATAN2", CMD_ATAN2, W(100, -50));
    op(CMD_FP_MUL); b32(3 << 16); b32(5 << 15); run("FP_MUL");
    op(CMD_FP_DIV); b32(3 << 16); b32(5 << 15); run("FP_DIV");
    op(CMD_FP_SQRT); b32(10 << 16); run("FP_SQRT");
    op(CMD_VEC_DOT); for (int i = 0; i < 6; i++) b32((i + 1) << 16); run("VEC_DOT");
    op(CMD_VEC_CROSS); for (int i = 0; i < 6; i++) b32((i + 1) << 16); run("VEC_CROSS");
    op(CMD_VEC_NORMALIZE); for (int i = 0; i < 3; i++) b32((i + 1) << 16); run("VEC_NORMALIZE");
    op(CMD_MAT_TRANSFORM); for (int i = 0; i < 20; i++) b32((i % 5 == 0) << 16); run("MAT_TRANSFORM");
    op(CMD_MAT_MUL); for (int i = 0; i < 32; i++) b32((i % 5 == 0) << 16); run("MAT_MUL");
    op(CMD_PERSPECTIVE); for (int i = 0; i < 4; i++) b32((i + 2) << 16); run("PERSPECTIVE");

    // ---- the maths engine (CPC reals): each function once, then the batches
    static const struct { const char *name; int fn, nin; } vf[] = {
        { "VM_VADD", VM_VADD, 6 }, { "VM_VSCALE", VM_VSCALE, 4 }, { "VM_VDOT", VM_VDOT, 6 },
        { "VM_VCROSS", VM_VCROSS, 6 }, { "VM_VLEN", VM_VLEN, 3 }, { "VM_VNORM", VM_VNORM, 3 },
        { "VM_VLERP", VM_VLERP, 7 }, { "VM_VANGLE", VM_VANGLE, 6 }, { "VM_MIDENT", VM_MIDENT, 0 },
        { "VM_MROT", VM_MROT, 2 }, { "VM_MMUL", VM_MMUL, 32 }, { "VM_MTRANS", VM_MTRANS, 3 },
        { "VM_MPERSP", VM_MPERSP, 4 }, { "VM_MLOOK", VM_MLOOK, 9 }, { "VM_MINV", VM_MINV, 16 },
        { "VM_MDET", VM_MDET, 16 }, { "VM_MXFORM", VM_MXFORM, 19 }, { "VM_MEULER", VM_MEULER, 3 },
        { "VM_MROTV", VM_MROTV, 4 }, { "VM_QAXIS", VM_QAXIS, 4 }, { "VM_QMUL", VM_QMUL, 8 },
        { "VM_QSLERP", VM_QSLERP, 9 }, { "VM_QMAT", VM_QMAT, 4 }, { "VM_QROT", VM_QROT, 7 },
        { "VM_RAYTRI", VM_RAYTRI, 15 }, { "VM_RAYSPH", VM_RAYSPH, 10 }, { "VM_RAYPLANE", VM_RAYPLANE, 12 },
        { "VM_PLANE", VM_PLANE, 9 }, { "VM_BARY", VM_BARY, 12 }, { "VM_ATAN2", VM_ATAN2, 2 },
        { "VM_HYPOT", VM_HYPOT, 2 }, { "VM_SMOOTH", VM_SMOOTH, 3 }, { "VM_WRAP", VM_WRAP, 3 },
    };
    for (unsigned i = 0; i < sizeof vf / sizeof vf[0]; i++) {
        int fn = vf[i].fn;
        if (fn == VM_MROT) { op(CMD_VMATH); b8(fn); b8(3); b16(0); breal(1); breal(30); run("VM_MROT"); continue; }
        vm(vf[i].name, fn, 3, 0, vf[i].nin);
    }
    vm("VM_MXFORMN 10", VM_MXFORMN, 3, 10, 16 + 30);
    vm("VM_MXFORMN 66", VM_MXFORMN, 3, 66, 16 + 198);
    op(CMD_VMATH); b8(VM_MPROJ); b8(3); b16(50);
    for (int i = 0; i < 16; i++) breal(i % 5 == 0 ? 1.0 : 0.0);
    breal(256); breal(212);
    for (int i = 0; i < 150; i++) breal(i % 3 == 2 ? -5.0 : (i % 7) * 0.3);
    run("VM_MPROJ 50");

    // ---- the V9990: dots, lines, fills, shapes
    cmd("GFX_CLS", CMD_GFX_CLS, W(0));
    cmd("GFX_PIXEL", CMD_GFX_PIXEL, W(100, 100, 0xFC));
    cmd("GFX_LINE 10", CMD_GFX_LINE, W(10, 10, 20, 15, 0xFC));
    cmd("GFX_LINE 100", CMD_GFX_LINE, W(10, 10, 110, 60, 0xFC));
    cmd("GFX_LINE 250", CMD_GFX_LINE, W(2, 5, 252, 200, 0xFC));
    cmd("GFX_HLINE 200", CMD_GFX_HLINE, W(20, 50, 200, 0xE0));
    cmd("GFX_VLINE 200", CMD_GFX_VLINE, W(50, 5, 200, 0xE0));
    cmd("GFX_FILL 8x8", CMD_GFX_FILL, W(10, 10, 8, 8, 0x1C));
    cmd("GFX_FILL 32x32", CMD_GFX_FILL, W(10, 10, 32, 32, 0x1C));
    cmd("GFX_FILL 100x100", CMD_GFX_FILL, W(10, 10, 100, 100, 0x1C));
    cmd("GFX_FILL 256x212", CMD_GFX_FILL, W(0, 0, 256, 212, 0x1C));
    cmd("GFX_RECT 100x100", CMD_GFX_RECT, W(10, 10, 100, 100, 0xFF));
    cmd("GFX_CIRCLE 50", CMD_GFX_CIRCLE, W(128, 106, 50, 0xFF));
    cmd("GFX_CIRCLE_F 10", CMD_GFX_CIRCLE_FILL, W(128, 106, 10, 0xE3));
    cmd("GFX_CIRCLE_F 50", CMD_GFX_CIRCLE_FILL, W(128, 106, 50, 0xE3));
    cmd("GFX_TRI small", CMD_GFX_TRIANGLE, W(100, 100, 120, 100, 110, 120, 0x03));
    cmd("GFX_TRI big", CMD_GFX_TRIANGLE, W(10, 10, 240, 30, 120, 200, 0x03));
    cmd("TRI_FLAT big", CMD_TRI_FLAT, W(10, 10, 240, 30, 120, 200, 0x03));
    cmd("GFX_BLIT 64x64", CMD_GFX_BLIT, W(0, 0, 100, 100, 64, 64));
    copro_zbuf_full = true; op(CMD_ZBUF_CLEAR); run("ZBUF_CLEAR"); copro_zbuf_full = false;   // all of it each time
    op(CMD_TRI_FLAT_Z); b16(10); b16(10); b16(1000); b16(240); b16(30); b16(2000); b16(120); b16(200); b16(3000); b16(0x1F); run("TRI_FLAT_Z big");
    {   // a Z-tested triangle straight after a clear (by DMA): it must wait for the clear, and draw
        // all of it (20823 dots)
        static const uint8_t clear[1] = { CMD_ZBUF_CLEAR };
        (void)copro_bench(clear, 1, 1);
        const long long t = copro_bench(buf, len, 1);
        printf("B %-14s %10.3f %9.1f   (the clear by DMA, the triangle at once: all its dots drawn = %s)\n", "TRI_Z fresh", t / 4.0,
               (double)copro_work.dots, copro_work.dots == 20823 ? "yes" : "NO");
    }
    {   // a frame: the clear (now just the part the last frame drew), then a Z-tested triangle
        // (the clear by DMA: the triangle waits for it where it reaches the part being cleared)
        static const uint8_t clear[1] = { CMD_ZBUF_CLEAR };
        static const uint8_t big[] = { CMD_TRI_FLAT_Z, 10, 0, 10, 0, 0xE8, 3, 240, 0, 30, 0, 0xD0, 7, 120, 0, 200, 0, 0xB8, 11, 0x1F, 0 };
        static const uint8_t small[] = { CMD_TRI_FLAT_Z, 100, 0, 80, 0, 0xE8, 3, 160, 0, 90, 0, 0xD0, 7, 130, 0, 140, 0, 0xB8, 11, 0x1F, 0 };
        static const struct { const char *name, *what; const uint8_t *tri; uint32_t len; } fr[2] = {
            { "Z frame big", "ZBUF_CLEAR + TRI_FLAT_Z big", big, sizeof big },
            { "Z frame small", "ZBUF_CLEAR + a 60x60 TRI_FLAT_Z", small, sizeof small } };
        for (int g = 0; g < 4; g++) {
            const int f = g >> 1;
            copro_zbuf_full = g & 1;                // (odd: every clear a full one, as before)
            long long t = 0, tc = 0;
            for (int k = 0; k < 100; k++) {
                const long long c = copro_bench(clear, 1, 1);
                tc += c; t += c + copro_bench(fr[f].tri, fr[f].len, 1);
            }
            printf("B %-14s %10.3f   (%s, a frame; the clear %.1f us: %s)\n", fr[f].name, t / 4.0 / 100,
                   fr[f].what, tc / 4.0 / 100, g & 1 ? "ALL of it, as before" : "the part the last frame drew");
        }
        copro_zbuf_full = false;
    }
    op(CMD_TEX_SIZE); b8(32); b8(32); run("TEX_SIZE");
    op(CMD_TRI_TEXTURED); b16(10); b16(10); b8(0); b8(0); b16(240); b16(30); b8(31); b8(0); b16(120); b16(200); b8(0); b8(31); run("TRI_TEXTURED big");
    op(CMD_TRI_TEXTURED_Z); b16(10); b16(10); b16(500); b8(0); b8(0); b16(240); b16(30); b16(600); b8(31); b8(0); b16(120); b16(200); b16(700); b8(0); b8(31); run("TRI_TEXTURED_Z big");
    op(CMD_TEX_DEF); b8(0); b8(64); b8(64); run("TEX_DEF");
    op(CMD_TEX_GRAB); b8(0); b16(0); b16(0); run("TEX_GRAB 64x64");
    op(CMD_TRI_PERSP); b8(0); b8(0);
    b16(10); b16(10); b16(10); b16(0); b16(0);
    b16(240); b16(30); b16(40); b16(64 << 8); b16(0);
    b16(120); b16(200); b16(10); b16(0); b16(64 << 8);
    run("TRI_PERSP big");
    op(CMD_TRI_PERSP); b8(0); b8(0);
    b16(100); b16(100); b16(10); b16(0); b16(0);
    b16(120); b16(100); b16(10); b16(16 << 8); b16(0);
    b16(110); b16(120); b16(10); b16(0); b16(16 << 8);
    run("TRI_PERSP small");

    // ---- text and sprites
    op(CMD_GTEXT); b16(10); b16(10); b16(0xFF); b16(0xFFFF); b8(0); b8(1); b8(11); for (const char *c = "HELLO WORLD"; *c; c++) b8(*c); run("GTEXT 11 x1");
    op(CMD_GTEXT); b16(10); b16(10); b16(0xFF); b16(0xFFFF); b8(0); b8(2); b8(11); for (const char *c = "HELLO WORLD"; *c; c++) b8(*c); run("GTEXT 11 x2");
    op(CMD_SPR_DEF); b8(1); b8(16); b8(16); b8(0); run("SPR_DEF 16x16");
    for (int r = 0; r < 16; r++) { op(CMD_SPR_ROW); b8(1); b8(r); b8(16); for (int c = 0; c < 16; c++) b8((r + c) & 1 ? 'F' : '3'); copro_bench(buf, len, 1); }
    op(CMD_SPR_PUT); b8(1); b16(50); b16(50); b8(0); run("SPR_PUT 16x16");
    op(CMD_SPR_PUT); b8(1); b16(50); b16(50); b8(2); run("SPR_PUT canvas m1");

    // ---- 3D models: a cube, wireframe, solid, solid lit, textured
    static const int8_t cube_v[24] = { -40, -40, -40, 40, -40, -40, 40, 40, -40, -40, 40, -40, -40, -40, 40, 40, -40, 40, 40, 40, 40, -40, 40, 40 };
    static const uint8_t cube_e[24] = { 0, 1, 1, 2, 2, 3, 3, 0, 4, 5, 5, 6, 6, 7, 7, 4, 0, 4, 1, 5, 2, 6, 3, 7 };
    static const uint8_t cube_f[36] = { 0, 1, 2, 3, 0xFC, 1, 7, 6, 5, 4, 0xE0, 1, 4, 5, 1, 0, 0x1C, 2, 3, 2, 6, 7, 0x1F, 2, 0, 3, 7, 4, 0xE3, 3, 5, 6, 2, 1, 0x03, 3 };
    op(CMD_MODEL_DEF); b8(0); b8(8); b8(12); for (int i = 0; i < 24; i++) b8(cube_v[i]); for (int i = 0; i < 24; i++) b8(cube_e[i]); copro_bench(buf, len, 1);
    // id target ax ay az, cx cy size colour (2 each), flags, bg(2)
#define MDRAW(name, t, size) do { op(CMD_MODEL_DRAW); b8(0); b8(t); b8(30); b8(40); b8(0); b16(128); b16(106); b16(size); b16(0xFC); b8(1); b16(0); run(name); } while (0)
    MDRAW("MODEL wire 100", 0, 100);
    MDRAW("MODEL wire cm1", 2, 100);
    op(CMD_MODEL_FACES); b8(0); b8(6); b8(0); for (int i = 0; i < 36; i++) b8(cube_f[i]); copro_bench(buf, len, 1);
    MDRAW("MODEL solid 100", 0, 100);
    MDRAW("MODEL solid cm1", 2, 100);
    op(CMD_MODEL_FACES); b8(0); b8(6); b8(1); for (int i = 0; i < 36; i++) b8(cube_f[i]); copro_bench(buf, len, 1);
    MDRAW("MODEL lit 100", 0, 100);
    op(CMD_MODEL_UV); b8(0); b8(0); b8(6); for (int f = 0; f < 6; f++) { b8(0); b8(0); b8(64); b8(0); b8(64); b8(64); b8(0); b8(64); } copro_bench(buf, len, 1);
    MDRAW("MODEL tex 100", 0, 100);
    MDRAW("MODEL tex 40", 0, 40);

    // ---- the CPC canvas
    op(CMD_CPC_PIXEL_M1); b8(100); b8(100); b8(1); run("CPC_PIXEL_M1");
    op(CMD_CPC_LINE); b8(1); b16(10); b16(10); b16(310); b16(150); b8(2); run("CPC_LINE m1 300");
    op(CMD_CPC_RECT_FILL); b8(1); b16(10); b16(10); b16(40); b16(40); b8(3); run("CPC_RECT m1 40");
    op(CMD_CPC_FILL); b16(0); b16(16000); b8(0); run("CPC_FILL 16000");
    op(CMD_CTEXT); b8(1); b16(10); b16(10); b8(1); b8(255); b8(0); b8(1); b8(11); for (const char *c = "HELLO WORLD"; *c; c++) b8(*c); run("CTEXT 11 m1");

    // ---- card memory
    op(CMD_MEM_WRITE); b8(0); b8(0); b8(0x60); b16(2048); for (int i = 0; i < 2048; i++) b8(i); run("MEM_WRITE 2048");
    op(CMD_MEM_READ); b8(0); b8(0); b8(0x60); b16(1000); run("MEM_READ 1000");
    bench_rest();
    bench_world_rest();
    devices_ignore_reset = false;
    printf("B end\n");
}

// ---------------------------------------------------------------- the 3D world ("wbench")
// A world of 32 x 32 textured ground quads (16 m each) and a solid cube, seen three ways
// (low and along it, from high above, from far off), each frame's parts timed: the Z-buffer
// clear, the sky, the world, the model. Each line: us a call, then the work: dots, Z-buffer
// bytes, texels, faces looked at, triangles drawn, sky samples. The emulator's estimate for the
// W_ commands (copro.c tm_cost) is fitted from these.
static void wsend(void) { (void)copro_bench(buf, len, 1); watchdog_update(); }
static void wrun(const char *name, int n) {
    (void)copro_bench(buf, len, 1);
    uint32_t c0[3], c1[3];
    copro_w_counts(c0);
    const long long t = copro_bench(buf, len, (uint32_t)n);
    copro_w_counts(c1);
    const copro_work_t w = copro_work;     // (the last chunk's: all n calls)
    const double k = 1.0 / n;
    printf("W %-12s %10.1f us  dots %8.0f  zmem %8.0f  texels %8.0f  faces %6.0f  tris %5.0f  sky %6.0f\n", name, t / 4.0 * k,
           w.dots * k, w.mem * k, w.texels * k, (c1[0] - c0[0]) * k, (c1[1] - c0[1]) * k, (c1[2] - c0[2]) * k);
    watchdog_update();
}
// the same, each call after a Z-buffer clear (not timed): drawn as a frame draws it, not over
// its own last drawing (where every dot would fail the Z test)
static void wrun_z(const char *name, int n) {
    static uint8_t zc[1] = { CMD_ZBUF_CLEAR };
    const uint8_t *keep = buf; const uint32_t keep_len = len;
    long long t = 0;
    copro_work_t w = { 0 };
    uint32_t c0[3], c1[3];
    copro_w_counts(c0);
    for (int i = 0; i < n; i++) {
        (void)copro_bench(zc, 1, 1);
        t += copro_bench(keep, keep_len, 1);
        w.dots += copro_work.dots; w.mem += copro_work.mem; w.texels += copro_work.texels; w.spans += copro_work.spans;
        watchdog_update();
    }
    copro_w_counts(c1);
    const double k = 1.0 / n;
    printf("W %-12s %10.1f us  dots %8.0f  zmem %8.0f  texels %8.0f  faces %6.0f  tris %5.0f  sky %6.0f  runs %6.0f\n", name, t / 4.0 * k,
           w.dots * k, w.mem * k, w.texels * k, (c1[0] - c0[0]) * k, (c1[1] - c0[1]) * k, (c1[2] - c0[2]) * k, w.spans * k);
}
static void wcam(int x, int y, int z, int yaw, int pitch) {
    op(CMD_W_CAMERA); b16(x); b16(y); b16(z); b16(yaw); b16(pitch); b16(0); b16(190); b16(4); b16(2400); b16(12800); b8(0xB3);
    wsend();
}
static const struct { const char *name; int x, y, z, yaw, pitch; } views[4] = {
    { "low", 100, 0, 24, 0, -700 }, { "above", 2048, 0, 1800, 0, -16384 }, { "far", -3000, 0, 300, 0, -1200 },
    { "middle", 600, 0, 400, 0, -4000 } };
static void world_setup(void) {
    buf = hal_card_memory() + 0x5F0000;
    devices_ignore_reset = true;
    bench_v9990_setup();
    op(CMD_DRAW_RESET); wsend();
    op(CMD_SET_VIEWPORT); b16(0); b16(0); b16(256); b16(212); wsend();
    op(CMD_GFX_DBUF); b8(1); wsend();
    // texture 15: 64 x 64 greys
    for (int half = 0; half < 2; half++) {
        op(CMD_MEM_WRITE); b8(0); b8(0xC0 + half * 8); b8(0x55); b16(2048);
        for (int i = 0; i < 2048; i++) b8((i * 37 + (i >> 6) * 11) % 3 ? 0x6D : 0x49);
        wsend();
    }
    op(CMD_TEX_DEF); b8(15); b8(64); b8(64); wsend();
    printf("texture 15: log2 width %d\n", copro_tex_log2w(15));
    // 33 x 33 vertices, 128 units apart
    for (int r = 0; r < 33; r++) {
        op(CMD_W_VERTS); b16(r * 33); b8(33);
        for (int c = 0; c < 33; c++) { b16(r * 128); b16(c * 128 - 2048); b16(((r * 7 + c * 3) % 5) * 4); }
        wsend();
    }
    for (int r = 0; r < 32; r++) {         // 32 faces a row, anticlockwise from above
        op(CMD_W_FACES); b16(r * 32); b8(32);
        for (int c = 0; c < 32; c++) {
            const int a = r * 33 + c;
            b16(a); b16(a + 33); b16(a + 34); b16(a + 1);
            b8(0x84); b8(15); b8(3); b8(0); b8(0); b8(64); b8(64);
        }
        wsend();
    }
    // a cube: model 15
    static const int8_t cv[8][3] = { { -60, -60, 0 }, { 60, -60, 0 }, { 60, 60, 0 }, { -60, 60, 0 }, { -60, -60, 120 }, { 60, -60, 120 }, { 60, 60, 120 }, { -60, 60, 120 } };
    static const uint8_t cf[5][4] = { { 4, 5, 6, 7 }, { 0, 1, 5, 4 }, { 1, 2, 6, 5 }, { 2, 3, 7, 6 }, { 3, 0, 4, 7 } };
    op(CMD_MODEL_DEF); b8(15); b8(8); b8(0);
    for (int i = 0; i < 8; i++) { b8(cv[i][0]); b8(cv[i][1]); b8(cv[i][2]); }
    wsend();
    op(CMD_MODEL_FACES); b8(15); b8(5); b8(1);
    for (int i = 0; i < 5; i++) { b8(cf[i][0]); b8(cf[i][1]); b8(cf[i][2]); b8(cf[i][3]); b8(0xFC); b8(0); }
    wsend();
}
void bench_world(void) {
    world_setup();
    for (int v = 0; v < 4; v++) {
        printf("view: %s\n", views[v].name);
        wcam(views[v].x, views[v].y, views[v].z, views[v].yaw, views[v].pitch);
        op(CMD_ZBUF_CLEAR); wrun("ZBUF_CLEAR", 8);
        op(CMD_W_SKY); b8(12); b8(8); b8(40); b8(26);
        for (int i = 0; i < 20; i++) b8(0x03 + i * 9);
        wrun("W_SKY", 8);
        op(CMD_W_DRAW); b16(0); b16(1024); wrun_z("W_DRAW", 4);
        op(CMD_W_MODEL); b8(15); b16(views[v].x + 400); b16(0); b16(0); b8(20); b8(0); b8(0); b16(256 * 4); b8(2);
        wrun_z("W_MODEL", 8);
    }
    op(CMD_GFX_DBUF); b8(0); wsend();
    devices_ignore_reset = false;
}
static void prof_start(void);
static void prof_stop(void);
// "wprof v" (1-4): W_DRAW alone in one view, 40 times, the profiler round it
void bench_wdraw_prof(int v) {
    world_setup();
    wcam(views[v].x, views[v].y, views[v].z, views[v].yaw, views[v].pitch);
    static uint8_t zcl[1] = { CMD_ZBUF_CLEAR };
    op(CMD_W_DRAW); b16(0); b16(1024);
    long long t = 0;
    prof_start();
    for (int i = 0; i < 40; i++) { (void)copro_bench(zcl, 1, 1); t += copro_bench(buf, len, 1); watchdog_update(); }
    prof_stop();
    printf("W_DRAW %s: %.1f us a call\n", views[v].name, t / 4.0 / 40);
    op(CMD_GFX_DBUF); b8(0); wsend();
    devices_ignore_reset = false;
}

// ---------------------------------------------------------------- the sampling profiler ("wprof", "bprof")
// SysTick on core 0 every 19200 cycles (20 kHz at 384 MHz): the interrupted PC into a buffer in
// card memory; afterwards the PCs counted and printed (pc count), for the host to name
// (arm-none-eabi-addr2line / nm). A development tool: it takes card memory from &700000.
#include "hardware/exception.h"
#include "hardware/structs/systick.h"
static uint32_t *prof_buf;
static volatile uint32_t prof_n;
static const uint32_t prof_max = 250000;
void __not_in_flash_func(prof_rec)(uint32_t pc) { if (prof_n < prof_max) prof_buf[prof_n++] = pc; }
static void __attribute__((naked)) __not_in_flash_func(prof_isr)(void) {
    __asm volatile("tst lr, #4\n ite eq\n mrseq r0, msp\n mrsne r0, psp\n ldr r0, [r0, #24]\n b prof_rec\n");
}
static exception_handler_t prof_old;
static void prof_start(void) {
    prof_buf = (uint32_t *)(hal_card_memory() + 0x700000);
    prof_n = 0;
    prof_old = exception_set_exclusive_handler(SYSTICK_EXCEPTION, prof_isr);
    systick_hw->rvr = 19200 - 1; systick_hw->cvr = 0; systick_hw->csr = 7;
}
static int prof_cmp(const void *a, const void *b) { const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return x < y ? -1 : x > y; }
static void prof_stop(void) {
    systick_hw->csr = 0;
    exception_restore_handler(SYSTICK_EXCEPTION, prof_old);
    const uint32_t n = prof_n;
    qsort(prof_buf, n, 4, prof_cmp);
    printf("P samples %lu\n", (unsigned long)n);
    for (uint32_t i = 0; i < n; ) {
        uint32_t j = i;
        while (j < n && prof_buf[j] == prof_buf[i]) j++;
        if (j - i >= 3) printf("P %08lX %lu\n", (unsigned long)prof_buf[i], (unsigned long)(j - i));
        i = j;
        if ((i & 1023) == 0) watchdog_update();
    }
    printf("P end\n");
}
void bench_prof(int which) { prof_start(); if (which) bench_world(); else bench_run(); prof_stop(); }

// ---------------------------------------------------------------- the fractals ("fbench")
// Each type's whole picture on the V9990 at 64 and 256 iterations: the time, the rows and the
// iterations done, for the emulator's cost of a fractal row (a dot and an iteration)
void bench_fractal(void) {
    buf = hal_card_memory() + 0x5F0000;
    devices_ignore_reset = true;
    bench_v9990_setup();
    op(CMD_DRAW_RESET); wsend();
    static const int its[2] = { 64, 256 };
    for (int type = 0; type < 5; type++)
        for (int k = 0; k < 2; k++) {
            op(CMD_FRACTAL_SET); b8(type); b32(type == 1 ? -52429 : 0); b32(type == 1 ? 10224 : 0); wsend();
            op(CMD_FRACTAL_DRAW); b8(0); b16(its[k]);
            const uint32_t i0 = copro_fractal_iters();
            const uint64_t t0 = time_us_64();
            (void)copro_bench(buf, len, 1);
            int rows = 0;
            while (copro_fractal_row() >= 0) { copro_task(); rows++; watchdog_update(); }
            const uint64_t t = time_us_64() - t0;
            printf("F type %d iterations %3d: %8llu us, %d rows, %lu iterations\n", type, its[k], (unsigned long long)t, rows,
                   (unsigned long)(copro_fractal_iters() - i0));
        }
    op(CMD_FRACTAL_SET); b8(0); b32(0); b32(0); wsend();
    devices_ignore_reset = false;
}

// ---------------------------------------------------------------- replaying a recorded stream ("replay")
// A stream of commands (op, length (2), its bytes: emulator-tests/ub_stream.py --out makes it from
// the emulator's CPCSE_UB_RECORD) put in card memory (the console's "wr"), run here one command at
// a time and timed, a frame being everything up to a GFX_FLIP (not run: its wait is for the
// picture, which the main loop steps). Each frame's time, then the frames over 1.5 x the median.
void bench_replay(uint32_t at, uint32_t n) {
    const uint8_t *s = hal_card_memory() + at, *e = s + n;
    buf = hal_card_memory() + 0x5F0000;
    devices_ignore_reset = true;
    bench_v9990_setup();                    // (the game's |GFX: the V9990 as the ROM sets it)
    uint32_t *const fr_us = (uint32_t *)(hal_card_memory() + 0x7F8000);   // (2000 frames' times: SRAM is short)
    uint32_t frames = 0, cmds = 0;
    long long t = 0;
    long long *const op_t = (long long *)(hal_card_memory() + 0x7FA000);   // each opcode's time and count
    uint32_t *const op_n = (uint32_t *)(hal_card_memory() + 0x7FA800);
    for (int i = 0; i < 256; i++) { op_t[i] = 0; op_n[i] = 0; }
    while (s + 3 <= e && frames < 2000) {
        const uint8_t opc = s[0];
        const uint32_t k = (uint32_t)(s[1] | s[2] << 8);
        if (s + 3 + k > e) break;
        if (opc == CMD_GFX_FLIP) { fr_us[frames++] = (uint32_t)(t / 4); t = 0; }
        else {
            len = 0; b8(opc);
            for (uint32_t i = 0; i < k; i++) b8(s[3 + i]);
            const long long c = copro_bench(buf, len, 1);
            t += c; cmds++;
            if (frames > 0) { op_t[opc] += c; op_n[opc]++; }   // (not the set-up's)
        }
        s += 3 + k;
        if ((cmds & 63) == 0) watchdog_update();
    }
    for (uint32_t i = 0; i < frames; i++) printf("R %lu %lu\n", (unsigned long)i, (unsigned long)fr_us[i]);
    for (int i = 0; i < 256; i++)
        if (op_n[i]) printf("O %02X %lu %.1f\n", i, (unsigned long)op_n[i], op_t[i] / 4.0);
    devices_ignore_reset = false;
    printf("R end: %lu frames, %lu commands\n", (unsigned long)frames, (unsigned long)cmds);
}
