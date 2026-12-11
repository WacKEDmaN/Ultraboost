// psram.h - the module's PSRAM (QMI chip select 1)
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "ub_port.h"

UB_EXTERN_C_BEGIN

#define PSRAM_BASE_ADDR 0x11000000u     // XIP window 1, cached (psram_base() gives its uncached alias)

// Detect and set up the PSRAM. Returns its size in bytes, 0 when none answers.
// Call once, from RAM-resident code paths only, before core 1 starts.
size_t psram_init(unsigned cs_pin);
uint8_t *psram_base(void);
size_t psram_size(void);

UB_EXTERN_C_END
extern uint8_t psram_id[8];          // the last ID read (bytes 5, 6: KGD &5D, EID)
extern uint8_t psram_tries[4];       // each detection attempt's KGD byte (&5D = found)
void psram_probe(int v, uint8_t *out);  // safe mode: a way back to SPI (0-7), then the raw ID
void psram_regs(uint32_t *r);           // QMI M1 timing rfmt rcmd, direct_csr, M0 timing
void psram_retime(void);                // the PSRAM's timing for clk_sys now (after a clock change)
