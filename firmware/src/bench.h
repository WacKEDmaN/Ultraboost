// bench.h - the coprocessor's commands timed on the card (bench.c)
#pragma once
#include <stdint.h>
void bench_run(void);
void bench_replay(uint32_t at, uint32_t n);   // a recorded command stream in card memory, timed a frame at a time ("replay")
void bench_run2(void);     // the commands added to the bench on 2026-12-07 only ("bench2")
void bench_lastcase(void); // the bench case last started (it outlives a reset: "lastcase")
void bench_wdraw_prof(int v); // the profiler round W_DRAW in one view ("wprof v")
void bench_prof(int which); // the sampling profiler round bench (0) or wbench (1)
void bench_fractal(void);  // the fractals timed ("fbench")
void bench_world(void);    // the 3D world (W_*) timed: the console's "wbench"
void bench_v9990_setup(void); // the V9990 as |GFX sets it (B1, 8 bits, display on)       // core 0, from the USB console
