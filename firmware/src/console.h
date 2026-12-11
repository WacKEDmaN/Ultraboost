// console.h - a debug console on the card's USB serial port (firmware only; see console.c)
#pragma once

void console_poll(void);                // core 0, often: reads a command, runs it, answers

#include <stdint.h>
// core 0's main loop, each part's time in us since power-on (main.c), for "load"
typedef struct { uint64_t v9990, copro, dvi; uint32_t loops; } main_load_t;
extern main_load_t main_load;
