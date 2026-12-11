// console.c - a debug console on the card's USB serial port (firmware only)
//
// Core 0 polls it between its other jobs (console_poll in main.c). One command a line; each
// answer ends with the prompt "\n> ", so a script on the PC (hardware/tools/ubcon.ps1) knows
// when it is done. "help" lists the commands. A command that takes time (watch, psram) holds
// core 0 up while it runs: the V9990 and the DVI picture pause, the CPC's bus does not (core 1,
// PIO and DMA go on).
#include "console.h"
#include "hardware/watchdog.h"
#include "hardware/structs/watchdog.h"
#include "bench.h"
#include "copro.h"
#include "v9990_port.h"
#include "dvi.h"

#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>
#include <malloc.h>
#include "pico/stdlib.h"
#include "pico/bootrom.h"
#include "hardware/clocks.h"
#include "hardware/resets.h"
#include "hardware/irq.h"
#include "hardware/dma.h"
#include "hardware/structs/hstx_ctrl.h"
#include "hardware/structs/hstx_fifo.h"
#include "hardware/watchdog.h"
#include "hardware/xip_cache.h"
#include "hardware/structs/powman.h"
#include "hardware/structs/pads_bank0.h"
#include "hardware/structs/hstx_fifo.h"
#include "hardware/adc.h"
#include "hardware/vreg.h"
#include "hardware/structs/qmi.h"
#include "hardware/structs/xip.h"

#include "tusb.h"
static const char *vcore_str(void);
#include "pins.h"
#include "bus.h"
#include "devices.h"
#include "cpcvid.h"
#include "rom.h"
#include "copro.h"
#include "psram.h"
#include "hal.h"
#include "roms_builtin.h"
#include "v9990_port.h"

// ---------------------------------------------------------------- the CPC's signals
typedef struct { const char *name; uint8_t gpio; } signal_t;
static const signal_t signals[] = {
    { "A0", PIN_A0 }, { "A1", PIN_A0 + 1 }, { "A2", PIN_A0 + 2 },
    { "A3", PIN_A3 }, { "A4", PIN_A3 + 1 }, { "A5", PIN_A3 + 2 }, { "A6", PIN_A3 + 3 },
    { "A7", PIN_A3 + 4 }, { "A8", PIN_A3 + 5 }, { "A9", PIN_A3 + 6 }, { "A10", PIN_A3 + 7 },
    { "A11", PIN_A3 + 8 }, { "A12", PIN_A3 + 9 }, { "A13", PIN_A3 + 10 }, { "A14", PIN_A14 },
    { "A15", PIN_A15 },
    { "D0", PIN_D0 }, { "D1", PIN_D0 + 1 }, { "D2", PIN_D0 + 2 }, { "D3", PIN_D0 + 3 },
    { "D4", PIN_D0 + 4 }, { "D5", PIN_D0 + 5 }, { "D6", PIN_D0 + 6 }, { "D7", PIN_D0 + 7 },
    { "/ROMEN", PIN_ROMEN }, { "ROMDIS", PIN_ROMDIS }, { "/IORQ", PIN_IORQ }, { "/RD", PIN_RD },
    { "/WR", PIN_WR }, { "/RESET", PIN_RESET }, { "/INT", PIN_INT },
    { "LED", PIN_LED },
    { "SPI MISO", PIN_SPI_MISO }, { "SPI CS", PIN_SPI_CS }, { "SPI SCK", PIN_SPI_SCK },
    { "SPI MOSI", PIN_SPI_MOSI }, { "I2C SDA", PIN_I2C_SDA }, { "I2C SCL", PIN_I2C_SCL },
    { "GP46", PIN_GP46 },
};
#define N_SIGNALS (sizeof signals / sizeof signals[0])
#define N_BUS     31                    // the first 31 are the CPC's

static unsigned field(uint64_t all, const uint8_t *g, int n) {   // bits g[0] (bit 0) .. g[n-1]
    unsigned v = 0;
    for (int i = 0; i < n; i++) v |= (unsigned)(all >> g[i] & 1u) << i;
    return v;
}

// The wiring test (hardware/tools/wiretest.ps1), the CPC's end of the wires loose: every CPC line pulled up,
// so one touched to GND reads 0. "wires": their levels, signals[] order. "wires 1": shorts, each line
// pulled low in turn: whatever goes low with it is joined to it. "wires 0", or 5 s without one: as before.
static uint32_t wires_pads[N_BUS], wires_at;
static bool wires_on;
static void wires_end(void) {
    if (!wires_on) return;
    for (unsigned i = 0; i < N_BUS; i++) pads_bank0_hw->io[signals[i].gpio] = wires_pads[i];
    wires_on = false;
}
static void wires_begin(void) {
    if (!wires_on) {
        for (unsigned i = 0; i < N_BUS; i++) { wires_pads[i] = pads_bank0_hw->io[signals[i].gpio]; gpio_pull_up(signals[i].gpio); }
        wires_on = true;
        busy_wait_us_32(200);
    }
    wires_at = time_us_32();
}
static void cmd_wires(int what) {
    if (what == 0) { wires_end(); printf("W off\n"); return; }
    wires_begin();
    uint64_t all = gpio_get_all64();
    if (what < 0) {
        printf("W ");
        for (unsigned i = 0; i < N_BUS; i++) putchar(all >> signals[i].gpio & 1u ? '1' : '0');
        printf("\n");
        return;
    }
    // only with the far ends loose: a CPC that runs moves its lines, one switched off holds them low
    uint64_t moved = 0, low = 0, mask = 0;
    for (unsigned i = 0; i < N_BUS; i++) mask |= 1ull << signals[i].gpio;
    for (const uint32_t t = time_us_32(); time_us_32() - t < 50000u;) { const uint64_t n = gpio_get_all64(); moved |= n ^ all; low |= ~n; }
    int n_low = 0;
    for (unsigned i = 0; i < N_BUS; i++) n_low += (int)(low >> signals[i].gpio & 1u);
    if ((moved & mask) || n_low > 4) { printf("W refused: %s\n", (moved & mask) ? "the lines are moving (is a CPC on?)" : "many lines are low (is it plugged into a CPC?)"); return; }
    for (unsigned i = 0; i < N_BUS; i++) if (low >> signals[i].gpio & 1u) printf("W gnd %s\n", signals[i].name);
    for (unsigned i = 0; i < N_BUS; i++) {
        const uint g = signals[i].gpio;
        if (low >> g & 1u) continue;
        gpio_set_outover(g, GPIO_OVERRIDE_LOW);     // (overrides: whatever the PIO, or core 1 for /INT, does with it meanwhile)
        gpio_set_oeover(g, GPIO_OVERRIDE_HIGH);
        busy_wait_us_32(100);
        all = gpio_get_all64();
        gpio_set_oeover(g, GPIO_OVERRIDE_NORMAL);
        gpio_set_outover(g, GPIO_OVERRIDE_NORMAL);
        busy_wait_us_32(100);
        if (all >> g & 1u) printf("W high %s\n", signals[i].name);   // (it would not go low: joined to 3.3 or 5 V)
        for (unsigned j = i + 1; j < N_BUS; j++)
            if (!(all >> signals[j].gpio & 1u) && !(low >> signals[j].gpio & 1u)) printf("W short %s %s\n", signals[i].name, signals[j].name);
    }
    printf("W checked\n");
}

static void cmd_pins(void) {
    const uint64_t all = gpio_get_all64();
    uint8_t ga[16], gd[8];
    for (int i = 0; i < 16; i++) ga[i] = signals[i].gpio;
    for (int i = 0; i < 8; i++) gd[i] = signals[16 + i].gpio;
    printf("Now: address &%04X  data &%02X\n", field(all, ga, 16), field(all, gd, 8));
    for (unsigned i = 0; i < N_SIGNALS; i++)
        printf("  %-9s GP%-2u %s%s", signals[i].name, signals[i].gpio,
               (all >> signals[i].gpio & 1u) ? "1" : "0", i % 4 == 3 || i + 1 == N_SIGNALS ? "\n" : "   ");
}

// Every signal sampled as fast as the core can for `ms`: how often each one changed. With the
// CPC on, A0-A15, D0-D7, /RD, /WR and /ROMEN change all the time, /IORQ at least 300 times a
// second (the keyboard scan), /RESET stays high. A line that never changes is not connected (or
// shorted); two that always change together are shorted to each other.
static void cmd_watch(int ms) {
    static uint32_t edges[48];
    uint64_t seen_hi = 0, seen_lo = 0;
    memset(edges, 0, sizeof edges);
    uint64_t prev = gpio_get_all64();
    uint32_t samples = 0;
    const uint64_t end = time_us_64() + (uint64_t)ms * 1000u;
    while (time_us_64() < end) {
        for (int k = 0; k < 64; k++) {  // the clock read is slow: 64 samples to each
            const uint64_t cur = gpio_get_all64();
            uint64_t d = cur ^ prev;
            seen_hi |= cur; seen_lo |= ~cur;
            while (d) { const int b = __builtin_ctzll(d); if (b < 48) edges[b]++; d &= d - 1; }
            prev = cur;
        }
        samples += 64;
        if ((samples & 0xFFFF) == 0) watchdog_update();
    }
    printf("%lu samples in %d ms (one every %lu ns): edges seen\n", (unsigned long)samples, ms,
           (unsigned long)((uint64_t)ms * 1000000u / (samples ? samples : 1)));
    for (unsigned i = 0; i < N_SIGNALS; i++) {
        const uint8_t g = signals[i].gpio;
        const bool hi = seen_hi >> g & 1u, lo = seen_lo >> g & 1u;
        printf("  %-9s GP%-2u %9lu  %s\n", signals[i].name, g, (unsigned long)edges[g],
               edges[g] ? "changing" : hi && !lo ? "always 1" : "always 0");
    }
    printf("(sampling can miss pulses shorter than a sample: a count is a lower bound)\n");
}

// ---------------------------------------------------------------- what core 1 saw
static const char *port_name(uint16_t port, bool is_read, uint8_t data, char *buf) {
    const uint8_t hi = port >> 8, lo = (uint8_t)port;
    if (!(hi & 0x20)) { sprintf(buf, "upper ROM select (ROM %u)", data); return buf; }   // A13 = 0
    if (hi == 0xFF && lo >= 0x40 && lo < 0x80) {
        if (lo < 0x50) sprintf(buf, "coprocessor &%X", lo & 15);
        else if (lo < 0x60) sprintf(buf, "ROM manager &%X", lo & 15);
        else if (lo < 0x70) sprintf(buf, "V9990 P#%X", lo & 15);
        else if (lo == 0x7E) sprintf(buf, "card test port");
        else if (lo == 0x7F) sprintf(buf, "card ID");
        else sprintf(buf, "card (unused)");
        return buf;
    }
    if ((hi & 0xFC) == 0xF4) { static const char *ppi[4] = { "PPI A (PSG data)", "PPI B", "PPI C (keyboard row, PSG)", "PPI control" }; return ppi[hi & 3]; }
    if (hi == 0xFB || hi == 0xFA) return "disc controller";
    if (hi == 0xEF) return "printer";
    (void)is_read;
    return "-";
}

static void cmd_log(int n) {
    if (n < 1) n = 1;
    if (n > DEVICES_LOG_SIZE) n = DEVICES_LOG_SIZE;
    const uint32_t total = devices_log_n;
    if ((uint32_t)n > total) n = (int)total;
    printf("The last %d of %lu bus records (I/O with A15 = A14 = 1), oldest first:\n", n, (unsigned long)total);
    for (uint32_t k = total - (uint32_t)n; k < total; k++) {
        const uint32_t e = devices_log[k % DEVICES_LOG_SIZE];
        const bool rd = e >> 24 & 1u;
        const uint16_t port = (uint16_t)(0xC000u | (e >> 8 & 0x3FFFu));
        char buf[40];
        printf("  %s &%04X  &%02X  %s\n", rd ? "IN " : "OUT", port, (unsigned)(e & 0xFF), port_name(port, rd, (uint8_t)e, buf));
    }
}

static void cmd_stats(void) {
    static devices_stats_t last;
    static uint64_t last_us;
    const devices_stats_t s = devices_stats;     // (a copy: core 1 goes on counting)
    const uint64_t now = time_us_64();
    const double secs = last_us ? (now - last_us) / 1e6 : 0;
    printf("Since power-on (and a second each, since the last 'stats'):\n");
#define ROW(label, f) printf("  %-28s %10lu", label, (unsigned long)s.f); \
    if (secs > 0) printf("   %10.0f/s", (s.f - last.f) / secs); printf("\n")
    ROW("bus records", events);
    ROW("upper ROM selects (&DFxx)", rom_selects);
    ROW("card port writes", card_writes);
    ROW("card port reads", card_reads);
    ROW("CPC /RESET pulses", resets);
    ROW("CPC boots (the ROM's init)", boots);
#undef ROW
    const int sel = rom_selected(), slot = rom_slot_of((uint8_t)sel);
    printf("Upper ROM selected now: %d, %s\n", sel, slot >= 0 ? "served by the card (ROMDIS)" : "not the card's");
    last = s;
    last_us = now;
}

static void cmd_roms(void) {
    int used = 0;
    printf("Card ROMs (%d slots):\n", ROM_SLOTS);
    for (int n = 0; n < 256; n++) {
        const int s = rom_slot_of((uint8_t)n);
        if (s < 0) continue;
        used++;
        const char *what = "loaded from the CPC";
        for (unsigned i = 0; i < rom_builtin_count; i++)
            if (rom_builtin[i].number == n) what = rom_builtin[i].name;
        if (rom_slot_is_canvas(s)) what = "a canvas";
        printf("  ROM %3d  slot %2d  %s%s\n", n, s, what, n == rom_selected() ? "   <- selected now" : "");
    }
    printf("%d slots used, %d free\n", used, ROM_SLOTS - used);
}

static void cmd_ports(void) {
    printf("What the CPC reads from &FF40-&FF7F now:\n");
    for (int p = 0x40; p < 0x80; p += 16) {
        printf("  &FF%02X:", p);
        for (int i = 0; i < 16; i++) printf(" %02X", io_read_table[p + i]);
        printf("\n");
    }
}

static void cmd_copro(void) {
    copro_debug_t d;
    copro_debug(&d);
    printf("Coprocessor v%d.%d: %lu command bytes queued, %lu result bytes waiting, %s\n",
           COPRO_VERSION_MAJOR, COPRO_VERSION_MINOR, (unsigned long)d.queued, (unsigned long)d.results,
           d.executing ? "running a command" : "idle");
    printf("  STATUS &%02X%s%s%s%s%s, results format %u\n", d.status,
           d.status & COPRO_ST_BUSY ? " BUSY" : "", d.status & COPRO_ST_OVF ? " OVF" : "",
           d.status & COPRO_ST_DIV0 ? " DIV0" : "", d.status & COPRO_ST_DATA ? " DATA" : "",
           d.status & COPRO_ST_QFULL ? " QFULL" : "", d.format);
    printf("  I2C port %s, SPI port %s\n", d.i2c_on ? "on" : "off", d.spi_on ? "on" : "off");
}

static void cmd_v9990(void) {
    printf("V9990 registers:");
    for (int r = 0; r < 64; r++) {
        if (r % 16 == 0) printf("\n  R#%-2d", r);
        printf(" %02X", v9990_get_reg(r) & 0xFF);
    }
    printf("\nDisplay frames %lu, chip fields %lu\n", (unsigned long)v9990_display_frame(), (unsigned long)v9990_field());
}

static void cmd_i2cscan(void) {
    uint8_t found[112];
    const int n = copro_i2c_scan(found, 112);
    printf("I2C (J4):");
    for (int i = 0; i < n; i++) printf(" &%02X", found[i]);
    printf(n ? "\n" : " nothing answered\n");
}

// The top 1 MB of the PSRAM (card memory &700000-&7FFFFF: not the V9990's VRAM), tested and put
// back as it was, 4 KB at a time through the uncached window, so the chip itself is tested
static void cmd_psram(void) {
    hal_dma_wait();                         // (a Z-buffer clear may still be going)
    copro_mem_changed();
    const size_t size = psram_size();
    if (size < 8u * 1024 * 1024) { printf("PSRAM: %u KB only\n", (unsigned)(size / 1024)); return; }
    const uint32_t off = 0x700000u, len = 0x100000u;
    const uintptr_t xoff = (uintptr_t)PSRAM_BASE_ADDR - XIP_BASE + off;   // offset in the XIP space
    volatile uint32_t *mem = (volatile uint32_t *)(XIP_NOCACHE_NOALLOC_BASE + xoff);
    uint32_t *const keep = (uint32_t *)copro_scratch();   // a 1K block at a time (the coprocessor's spare SRAM)
    uint32_t errors = 0, first_bad = 0, bad_bits = 0;
    xip_cache_clean_range(xoff, len);   // anything the cache holds for it goes out to the chip
    uint64_t t_write = 0, t_read = 0;
    for (uint32_t b = 0; b < len / 4; b += 256) {
        watchdog_update();
        volatile uint32_t *p = mem + b;
        for (int i = 0; i < 256; i++) keep[i] = p[i];
        for (int pass = 0; pass < 2; pass++) {
            uint64_t t = time_us_64();
            for (int i = 0; i < 256; i++) { const uint32_t a = (b + i) * 4u; p[i] = pass ? ~(a * 2654435761u) : a * 2654435761u; }
            t_write += time_us_64() - t;
            t = time_us_64();
            for (int i = 0; i < 256; i++) {
                const uint32_t a = (b + i) * 4u, want = pass ? ~(a * 2654435761u) : a * 2654435761u, got = p[i];
                if (got != want) { if (!errors) first_bad = off + a; errors++; bad_bits |= got ^ want; }
            }
            t_read += time_us_64() - t;
        }
        for (int i = 0; i < 256; i++) p[i] = keep[i];
    }
    xip_cache_invalidate_range(xoff, len);   // no stale lines left in the cache
    printf("PSRAM %u KB. Top 1 MB tested (and put back): %lu bad words", (unsigned)(size / 1024), (unsigned long)errors);
    if (errors) printf(", the first at card memory &%06lX, bad data bits &%08lX", (unsigned long)first_bad, (unsigned long)bad_bits);
    printf("\n  uncached: write %.1f MB/s, read %.1f MB/s\n", 2.0 * len / (t_write ? t_write : 1), 2.0 * len / (t_read ? t_read : 1));
}

// memory speeds: 64K read and written a byte at a time, in order and at random, from the cached
// PSRAM (card memory &600000), its uncached alias, SRAM and flash (read only)
static uint32_t __no_inline_not_in_flash_func(rd_seq)(const volatile uint8_t *p, uint32_t n) { uint32_t s = 0; for (uint32_t i = 0; i < n; i++) s += p[i]; return s; }
static void __no_inline_not_in_flash_func(wr_seq)(volatile uint8_t *p, uint32_t n) { for (uint32_t i = 0; i < n; i++) p[i] = (uint8_t)i; }
static uint32_t __no_inline_not_in_flash_func(rd_rnd)(const volatile uint8_t *p, uint32_t n) { uint32_t s = 0, x = 1; for (uint32_t i = 0; i < n; i++) { x = x * 1103515245u + 12345u; s += p[(x >> 8) & 0xFFFF]; } return s; }
static uint32_t __no_inline_not_in_flash_func(rd_seq32)(const volatile uint32_t *p, uint32_t n) { uint32_t s = 0; for (uint32_t i = 0; i < n; i++) s += p[i]; return s; }
static void __no_inline_not_in_flash_func(wr_seq32)(volatile uint32_t *p, uint32_t n) { for (uint32_t i = 0; i < n; i++) p[i] = i; }
static void time_words(const char *what, volatile uint32_t *p) {
    static volatile uint32_t sink __attribute__((unused));
    uint64_t t = time_us_64();
    sink = rd_seq32(p, 16384);
    const double rd = (double)(time_us_64() - t);
    t = time_us_64();
    wr_seq32(p, 16384);
    printf("  %-22s 32-bit words in order: read %6.1f ns a byte, write %6.1f ns a byte\n", what, rd * 1000 / 65536, (double)(time_us_64() - t) * 1000 / 65536);
}
static void time_it(const char *what, const volatile uint8_t *p, bool write) {
    static volatile uint32_t sink __attribute__((unused));
    uint64_t t = time_us_64();
    sink = rd_seq(p, 65536);
    const double seq = (double)(time_us_64() - t);
    t = time_us_64();
    sink = rd_rnd(p, 65536);
    const double rnd = (double)(time_us_64() - t);
    double wr = 0;
    if (write) { t = time_us_64(); wr_seq((volatile uint8_t *)p, 65536); wr = (double)(time_us_64() - t); }
    printf("  %-22s read in order %6.1f ns a byte, at random %6.1f ns", what, seq * 1000 / 65536, rnd * 1000 / 65536);
    if (write) printf(", write in order %6.1f ns", wr * 1000 / 65536);
    printf("\n");
}
static void cmd_memspeed(void) {
    hal_dma_wait();
    copro_mem_changed();
    uint8_t *const sram = copro_scratch();  // 1K of it, gone over 64 times (the coprocessor's spare SRAM)
    printf("64K a byte at a time:\n");
    uint8_t *ps = (uint8_t *)PSRAM_BASE_ADDR + 0x600000;   // (the cached window, to compare)
    time_it("PSRAM (cached)", ps, true);
    const uintptr_t xoff = (uintptr_t)(ps - (uint8_t *)XIP_BASE);
    xip_cache_clean_range(xoff, 65536);
    time_it("PSRAM (uncached)", (const volatile uint8_t *)(XIP_NOCACHE_NOALLOC_BASE + xoff), true);
    xip_cache_invalidate_range(xoff, 65536);
    time_words("PSRAM (cached)", (volatile uint32_t *)ps);
    xip_cache_clean_range(xoff, 65536);
    time_words("PSRAM (uncached)", (volatile uint32_t *)(XIP_NOCACHE_NOALLOC_BASE + xoff));
    xip_cache_invalidate_range(xoff, 65536);
    {   // SRAM: 4K sixteen times over (the same loops, so the same work)
        static volatile uint32_t sink __attribute__((unused));
        uint64_t t = time_us_64();
        for (int k = 0; k < 64; k++) sink = rd_seq(sram, 1024);
        const double seq = (double)(time_us_64() - t);
        t = time_us_64();
        for (int k = 0; k < 64; k++) wr_seq(sram, 1024);
        printf("  %-22s read in order %6.1f ns a byte, write in order %6.1f ns\n", "SRAM", seq * 1000 / 65536, (double)(time_us_64() - t) * 1000 / 65536);
    }
    time_it("flash (cached)", (const volatile uint8_t *)(XIP_BASE + 0x100000), false);
    {   // DMA (hal_dma_*): a 64K fill of PSRAM, and 16K copied from PSRAM to SRAM (memspeed's SRAM
        // buffer, 1K, gone over 16 times) -- against the CPU's word loops above
        volatile uint32_t *u = (volatile uint32_t *)(XIP_NOCACHE_NOALLOC_BASE + xoff);
        uint64_t t = time_us_64();
        hal_dma_fill32((void *)u, 0x5A5A5A5Au, 16384);
        hal_dma_wait();
        const double fill = (double)(time_us_64() - t);
        t = time_us_64();
        for (int k = 0; k < 16; k++) { hal_dma_copy32(sram, (const void *)(u + k * 256), 256); hal_dma_wait(); }
        printf("  DMA                    fill PSRAM %6.1f ns a byte, copy PSRAM to SRAM %6.1f ns a byte\n",
               fill * 1000 / 65536, (double)(time_us_64() - t) * 1000 / 16384);
        bool ok = true;
        for (int i = 0; i < 256; i++) if (((uint32_t *)sram)[i] != 0x5A5A5A5Au) ok = false;
        printf("  DMA read back: %s\n", ok ? "right" : "WRONG");
    }
    printf("  QMI: M1 timing %08lX, M0 timing %08lX\n", (unsigned long)qmi_hw->m[1].timing, (unsigned long)qmi_hw->m[0].timing);
}

// why the chip last started from cold (POWMAN keeps it through the firmware's own restarts)
static const char *start_reason(void) {
    const uint32_t r = powman_hw->chip_reset;
    if (r & POWMAN_CHIP_RESET_HAD_BOR_BITS) return "BROWN-OUT (the supply dipped)";
    if (r & POWMAN_CHIP_RESET_HAD_POR_BITS) return "power on";
    if (r & POWMAN_CHIP_RESET_HAD_RUN_LOW_BITS) return "the RUN pin pulled low";
    if (r & (POWMAN_CHIP_RESET_HAD_GLITCH_DETECT_BITS)) return "a power glitch detected";
    if (r & (POWMAN_CHIP_RESET_HAD_HZD_SYS_RESET_REQ_BITS | POWMAN_CHIP_RESET_HAD_DP_RESET_REQ_BITS)) return "the debugger";
    return "the watchdog (a restart of the firmware's own)";
}
static void cmd_info(void) {
    printf("Ultraboost firmware, built " __DATE__ " " __TIME__ "\n");
    printf("  clock %lu MHz, PSRAM %u KB, up %llu s\n", (unsigned long)(clock_get_hz(clk_sys) / 1000000),
           (unsigned)(psram_size() / 1024), (unsigned long long)(time_us_64() / 1000000));
    printf("  coprocessor v%d.%d, %u built-in ROMs\n", COPRO_VERSION_MAJOR, COPRO_VERSION_MINOR, rom_builtin_count);
    printf("  PSRAM detection, KGD byte each try: %02X %02X %02X %02X (5D = found)\n",
           psram_tries[0], psram_tries[1], psram_tries[2], psram_tries[3]);
    {   // the chip's temperature (its own sensor, ADC input 8 on the RP2350B): 27 C at 0.706 V,
        // 1.721 mV a degree less (the RP2350 datasheet's figures)
        adc_init();
        adc_set_temp_sensor_enabled(true);
        adc_select_input(NUM_ADC_CHANNELS - 1);
        uint32_t sum = 0;
        for (int i = 0; i < 64; i++) sum += adc_read();
        const float v = sum / 64.0f * 3.3f / 4096.0f;
        printf("  chip temperature about %.0f C, core %s V\n", 27.0f - (v - 0.706f) / 0.001721f,
               vcore_str());
    }
    {   // the heap: from the end of .bss to __HeapLimit; what malloc holds now
        extern char __end__, __HeapLimit;
        const struct mallinfo mi = mallinfo();
        const unsigned total = (unsigned)(&__HeapLimit - &__end__);
        printf("  heap %u KB: %u bytes in use, %u never touched\n", total / 1024, (unsigned)mi.uordblks,
               total - (unsigned)mi.arena);
        printf("  last power-on or pin reset: %s (%08lX)\n", start_reason(), (unsigned long)powman_hw->chip_reset);
}
}

// core 0's main loop over ms milliseconds: each part's share, and the loops a second
extern uint64_t ub_line_parts[4];
static void cmd_load(int ms) {
    devices_ignore_reset = true;            // (a bare module's /RESET floats)
    const main_load_t a = main_load;
    uint64_t lp[4];
    for (int i = 0; i < 4; i++) lp[i] = ub_line_parts[i];
    const uint64_t t0 = time_us_64();
    // the main loop goes on meanwhile: this waits in it (console_poll returns, then comes back)
    while (time_us_64() - t0 < (uint64_t)ms * 1000u) {
        watchdog_update();
        const uint64_t s0 = time_us_64();
        v9990_task();
        const uint64_t s1 = time_us_64();
        copro_task();
        const uint64_t s2 = time_us_64();
        dvi_render_step();
        const uint64_t s3 = time_us_64();
        main_load.v9990 += s1 - s0; main_load.copro += s2 - s1; main_load.dvi += s3 - s2; main_load.loops++;
    }
    const double us = (double)(time_us_64() - t0);
    const main_load_t b = main_load;
    printf("over %d ms: V9990 %.1f%%  coprocessor %.1f%%  DVI lines %.1f%%  other %.1f%%\n", ms,
           100.0 * (b.v9990 - a.v9990) / us, 100.0 * (b.copro - a.copro) / us, 100.0 * (b.dvi - a.dvi) / us,
           100.0 - 100.0 * ((b.v9990 - a.v9990) + (b.copro - a.copro) + (b.dvi - a.dvi)) / us);
    printf("loops %.0f a second; a DVI line %.2f us, a V9990 step %.2f us\n", (b.loops - a.loops) * 1e6 / us,
           (double)(b.dvi - a.dvi) / (b.loops - a.loops), (double)(b.v9990 - a.v9990) / (b.loops - a.loops));
    const uint64_t n = ub_line_parts[3] - lp[3];
    devices_ignore_reset = false;
    if (n && ub_line_parts[0] + ub_line_parts[1] + ub_line_parts[2] > lp[0] + lp[1] + lp[2]) printf("fast lines %llu: colour table %.2f us, VRAM row %.2f us, output %.2f us a line\n", (unsigned long long)n,
                  (double)(ub_line_parts[0] - lp[0]) / n, (double)(ub_line_parts[1] - lp[1]) / n, (double)(ub_line_parts[2] - lp[2]) / n);
}

static void cmd_help(void) {
    printf("Ultraboost USB console. Commands:\n"
           "  info          firmware, clock, PSRAM, uptime\n"
           "  pins          every CPC signal's level now\n"
           "  watch [ms]    which signals change (default 200 ms): finds open or shorted lines\n"
           "  stats         bus records, ROM selects, card port reads/writes, resets (and per second)\n"
           "  log [n]       the last n bus records (default 20, up to 64)\n"
           "  pio           the PIO state machines, DMA channels and record rings\n"
           "  roms          the card's ROMs and the one selected\n"
           "  ports         what the CPC reads from &FF40-&FF7F now\n"
           "  copro         the coprocessor's queues and status\n"
           "  v9990         the V9990's registers\n"
           "  i2cscan       what answers on the I2C port (J4)\n"
           "  psram         test the top 1 MB of PSRAM (put back afterwards)\n"
           "  screen n [o]  the HDMI output shows n: 0 the V9990, 1 the CPC's screen; output o:\n"
           "                0 720x576 50 Hz, 1 640x480 60 Hz, 2 800x600 60 Hz, 3 1280x720 50 Hz,\n"
           "                4 1280x720 50 Hz with a short blanking (a slower signal), 5 1280x720 60 Hz,\n"
           "                6 720x576 60 Hz, 7 is 4 at 60 Hz\n"
           "  cpctest [2]   a test picture through the CPC screen copy, as a CPC's writes would make; 2: an overscan screen, 3: a moving bar\n"
           "                it (inks, mode 1, bars and a grid; /RESET ignored from then: a bare module)\n"
           "  cpctime       how long the CPC picture's lines take to draw (the newest frame)\n"
           "  wbench        the 3D world's commands timed (W_SKY, W_DRAW, W_MODEL)\n"
           "  fbench        the fractals timed (each type, 64 and 256 iterations)\n"
           "  rt [rays] [step]  the raytracer's scene traced on the V9990 and timed\n"
           "  bench2        only the bench cases added 2026-12-07; lastcase: the case a hang stopped in\n"
           "  wr a hex      bytes into card memory at a (hex); replay a n: a recorded stream there,\n"
           "                timed a frame at a time (hardware/tools/ubsend.ps1 does both)\n"
           "  bprof, wprof  bench or wbench with the sampling profiler: PCs and counts (P lines;\n"
           "                hardware/tools/prof.py names them). wprof 1-4: W_DRAW in one view\n"
           "  cpcvid        the CPC screen model: locked to the CPC's beam?, frames, core 1's share\n"
           "  crtc n        the CPC's CRTC type (0, 1 or 2; 3 and 4 as 0): its sync widths\n"
           "  vcore mV      the core voltage now (900-1300, steps of 50; a reset puts it back)\n"
           "  vstress s     core 0 checks its own work for s seconds (first run: the reference)\n"
           "  dvistat       the scan-out interrupt's share of core 0 over a second, as it runs\n"
           "  dvitest [n]   a still test picture nothing redraws: 1 bars and fine stripes, 2 grey, 0 off\n"
           "  gfxtest n     the V9990 with a colour picture: 1 512 wide 16 bits, 2 256 wide, 3 16 greys 512\n"
           "                wide, 4 YJK 512 wide, 5 16 greys 1024 wide, 6 256 colours\n"
           "  aspect s [save]  the picture's shape: 0 4:3, 1 16:9, 2 exact dots; save: it and the output, for every start\n"
           "  wires [1|0]   the wiring test, the CPC's end loose: levels with pull-ups; 1 shorts; 0 off (hardware/tools/wiretest.ps1)\n"
           "  cfg [n v|save]  the card's settings: 0 output, 1 shape, 2 starts as the V9990 / CPC, 3 the start-up logo; save: keep them\n"
           "  dvishow       numbered test pictures round and round: 576, 720p at 50 and 60 Hz, the pads' drive\n"
           "  dvidrive m [f] the HDMI pads' drive, 2 4 8 or 12 mA, f 1 = fast edges (4 0 at start-up)\n"
           "  boot          restart into BOOTSEL (the UF2 drive), to flash new firmware\n"
           "  reboot        restart the firmware\n");
}

// The CPC's screen copy fed as a CPC would: Gate Array inks, mode 1, bytes at &C000 (the
// firmware's screen): four bars of pens 0-3, a grid of pen 3 every 8 lines and 4 bytes.
static void cmd_cpctest(int which) {
    devices_ignore_reset = true;            // (a bare module's /RESET floats: it would reset it)
    if (which == 3) {
        cpcvid_test_req = 3;
        printf("a bar moving a byte each CPC frame (after \"cpctest\"; \"cpctest\" again stops it)\n");
        return;
    }
    cpcvid_test_req = which == 2 ? 2 : 1;                    // (core 1 writes it: the model is core 1's)
    const uint64_t t0 = time_us_64();
    while (cpcvid_test_req && time_us_64() - t0 < 500000) tight_loop_contents();
    printf("test picture written (\"screen 1\" to see it)\n");
}

// The CPC picture's line drawing timed (what the DVI interrupt does for each pair of output lines
// while the CPC's screen is shown): all 288 lines in each mode, from the copy as it is now
// ---- the core voltage, live (a reset puts the start-up voltage back)
static const char *vcore_str(void) {
    static char t[8];
    const unsigned c = (unsigned)vreg_get_voltage();
    if (c < VREG_VOLTAGE_0_90 || c > VREG_VOLTAGE_1_30) return "?";
    const unsigned mv = 900 + 50 * (c - VREG_VOLTAGE_0_90);
    snprintf(t, sizeof t, "%u.%02u", mv / 1000, mv % 1000 / 10);
    return t;
}
static void cmd_vcore(int mv) {
    if (mv < 900 || mv > 1300 || mv % 50) { printf("vcore 900-1300 (mV, steps of 50); now %s V\n", vcore_str()); return; }
    vreg_set_voltage((enum vreg_voltage)(VREG_VOLTAGE_0_90 + (mv - 900) / 50));
    sleep_ms(5);
    printf("core %s V (until the next reset)\n", vcore_str());
}

// gfxtest: the V9990 set up as a program would (its registers through the ports), with a picture
// that shows its colours: 1 B3 512 x 212 at 16 bits (32768 colours), 2 B1 256 x 212 at 16 bits,
// 3 B3 with 16 greys of the palette, 4 B3 in YJK, 5 B7 1024 x 212 with the 16 greys,
// 6 B1 at 8 bits (BD8's 256)
static void cmd_gfxtest(int k, int label) {
    static const uint8_t r6[7] = { 0, 0x97, 0x83, 0x95, 0x96, 0xA9, 0x82 }, r13[7] = { 0, 0, 0, 0, 0x80, 0, 0x40 };
    static const uint16_t wide[7] = { 0, 512, 256, 512, 512, 1024, 256 };
    if (k < 1 || k > 6) { printf("gfxtest 1-6\n"); return; }
    #define REG(r, v) do { v9990_write(4, (uint8_t)(r)); v9990_write(3, (uint8_t)(v)); } while (0)
    v9990_write(7, 0);
    REG(6, r6[k]); REG(7, 0); REG(8, 0x42); REG(9, 0); REG(13, r13[k]); REG(15, 0); REG(16, 0);
    for (int r = 17; r <= 24; r++) REG(r, 0);
    for (int i = 0; i < 64; i++) v9990_set_palette(i, (i & 15) * 2, (i & 15) * 2, (i & 15) * 2);
    const int w = wide[k];
    for (const uint32_t t = time_us_32(); time_us_32() - t < 45000u;) { v9990_task(); dvi_render_step(); watchdog_update(); }   // (the display goes off first, as for a program)
    for (int y = 0; y < 212; y++) {
        v9990_task(); dvi_render_step();
        for (int x = 0; x < w; x++) {
            const int r = x * 32 / w, g = y * 32 / 212, b = 31 - (x * 16 / w + y * 16 / 212);
            const uint32_t dot = (uint32_t)(y * w + x);
            #define PUT(l, v) v9990_vram_write(((l) & 1) << 18 | (l) >> 1, (uint8_t)(v))
            if (k <= 2) { const unsigned c = (unsigned)(g << 10 | r << 5 | b); PUT(dot * 2, c); PUT(dot * 2 + 1, c >> 8); }
            else if (k == 4) PUT(dot, (x * 32 / w) << 3 | ((x & 3) < 2 ? (y * 64 / 212 - 32) >> ((x & 1) * 3) & 7 : (31 - y * 32 / 212) >> ((x & 1) * 3) & 7));
            else if (k == 6) PUT(dot, (g >> 2) << 5 | (r >> 2) << 2 | b >> 3);
            else if (x & 1) PUT(dot >> 1, ((x - 1) * 16 / w) << 4 | x * 16 / w);
        }
        watchdog_update();
    }
    if (label && (k <= 2 || k == 6))        // a digit in the corner, in a black box
        for (int y = 0; y < 50; y++) for (int x = 0; x < w / 8; x++) {
            const int c = (x * 40 / w) - 1, r = y / 7 - 1;
            const bool on = c >= 0 && c < 3 && r >= 0 && r < 5 && (dvi_digit[label] >> (14 - 3 * r - c) & 1);
            const uint32_t dot = (uint32_t)((y + 6) * w + x + w / 40);
            if (k == 6) PUT(dot, on ? 0xFF : 0); else { PUT(dot * 2, on ? 0xFF : 0); PUT(dot * 2 + 1, on ? 0x7F : 0); }
        }
    REG(8, 0xC2);
    if (!label) printf("V9990 test picture %d\n", k);
}

// dvishow: pictures one after another, 8 s each, round and round, a number in the corner of each,
// until the next console command: the outputs and the pads' drive compared by eye
static uint8_t show_n;
static uint32_t show_at;
static void show_step(void) {
    static const struct { uint8_t out, pic, ma, fast; const char *what; } S[] = {
        { 0, 1, 0, 0, "576, full colour" }, { 3, 0, 0, 0, "720p 50 Hz, bars" }, { 3, 6, 0, 0, "720p 50 Hz, 256 colours" },
        { 3, 1, 0, 0, "720p 50 Hz, full colour" }, { 3, 1, 12, 1, "as 4, pads 12 mA" }, { 3, 1, 4, 1, "as 4, pads 4 mA" },
        { 5, 0, 0, 0, "720p 60 Hz, bars" }, { 5, 1, 0, 0, "720p 60 Hz, full colour" } };
    if (!show_n || time_us_32() - show_at < 8000000u) return;
    show_at = time_us_32();
    const int i = (show_n - 1) % 8;
    cpcvid_screen = 0; cpcvid_output = S[i].out;
    if (S[i].pic) { dvi_test = 0; cmd_gfxtest(S[i].pic, i + 1); }
    else { dvi_test_label = (uint8_t)(i + 1); dvi_test = 1; }
    if (S[i].ma) dvi_drive(S[i].ma, S[i].fast);
    else if (S[i].out >= 3) dvi_drive(8, true);
    show_n = (uint8_t)(i + 2);
}

// vstress: core 0 checks its own work against the first run's (run it first at 1.30 V):
// integer mixing, a PSRAM pattern written and read back, double maths. Core 1 serves the bus
// and the DVI interrupt runs meanwhile.
static uint32_t vs_gold[3];
static bool vs_have;
static uint32_t vs_crc(const uint8_t *p, unsigned n) {
    uint32_t c = 0xFFFFFFFFu;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xEDB88320u & -(c & 1u)); }
    return ~c;
}
static void vs_pass(uint32_t r[3]) {
    uint32_t x = 0x12345678u, h = 0;                       // integer: xorshift, multiply, rotate
    for (int i = 0; i < 200000; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; h = (h * 0x9E3779B1u + x) ^ (h >> 15); }
    r[0] = h;
    volatile uint32_t *m = (volatile uint32_t *)(hal_card_memory() + 0x5F0000);   // PSRAM: 32 KB
    x = 0xCAFEF00Du;
    for (int i = 0; i < 8192; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; m[i] = x; }
    r[1] = vs_crc((const uint8_t *)m, 32768);
    double d = 0.5, e = 1.0;                               // double: the library's routines
    for (int i = 1; i < 20000; i++) { d = sin(d + i * 1e-3) * 0.9 + sqrt(e) * 1e-3; e = e * 1.0000001 + d * d; }
    uint64_t b; memcpy(&b, &d, 8); r[2] = (uint32_t)b ^ (uint32_t)(b >> 32);
    memcpy(&b, &e, 8); r[2] ^= (uint32_t)b * 3u ^ (uint32_t)(b >> 32);
}
static void cmd_vstress(int secs) {
    if (secs <= 0) secs = 10;
    uint32_t r[3];
    if (!vs_have) { vs_pass(vs_gold); vs_have = true; printf("reference taken at %s V\n", vcore_str()); }
    const uint32_t t0 = time_us_32();
    unsigned passes = 0, bad[3] = {0, 0, 0};
    while ((uint32_t)(time_us_32() - t0) < (uint32_t)secs * 1000000u) {
        vs_pass(r);
        for (int k = 0; k < 3; k++) bad[k] += r[k] != vs_gold[k];
        passes++;
        watchdog_update();
        tud_task();
    }
    printf("vstress at %s V, %lu passes in %d s: integer %u bad, PSRAM %u bad, double %u bad: %s\n",
           vcore_str(), (unsigned long)passes, secs, bad[0], bad[1], bad[2],
           bad[0] | bad[1] | bad[2] ? "FAILED" : "ok");
}

static void cmd_cpctime(void) {
    uint32_t *buf = (uint32_t *)copro_scratch();   // (a line's 768 dots)
    uint32_t worst = 0;
    const uint64_t t0 = time_us_64();
    for (int y = 0; y < CPCVID_H; y++) {
        const uint32_t a = timer_hw->timerawl;
        cpcvid_render_line(y, buf, 0, CPCVID_W);
        const uint32_t d = timer_hw->timerawl - a;
        if (d > worst) worst = d;
    }
    const uint32_t us = (uint32_t)(time_us_64() - t0);
    printf("288 lines %lu us, %.2f us a line (worst %lu us), %.1f%% of core 0 at 50 pictures a second\n",
           (unsigned long)us, us / 288.0, (unsigned long)worst, us * 50 / 10000.0);
}

// ---------------------------------------------------------------- the line
static char line[160];                  // ("wr" lines: 70 bytes of hex each)
static int  line_len;
static bool prompted;


// ---- psbench: could a bigger frame buffer live in PSRAM? A 640 x 240 picture at 16 bits (307,200
// bytes at card memory &700000), its rows (1,280 bytes) read into SRAM by DMA as the scan-out would,
// timed alone, then with the CPU reading or writing PSRAM at the same time (as the coprocessor
// would); the scan-out's own DMA goes on throughout. Rows at 720x576 50 Hz: one every 64 us.
static void psbench(void) {
    uint8_t *const ps = hal_card_memory() + 0x700000u;
    uint8_t *const other = hal_card_memory() + 0x780000u;
    uint8_t *const sram = copro_scratch();
    const uint32_t rowb = 1280, rows = 240, total = rowb * rows;
    printf("PSRAM: QMI M1 timing %08lx (clkdiv %lu), sys %lu MHz\n", (unsigned long)qmi_hw->m[1].timing,
           (unsigned long)(qmi_hw->m[1].timing & 0xFF), (unsigned long)(clock_get_hz(clk_sys) / 1000000));
    // the CPU alone, a word at a time
    volatile uint32_t *w = (volatile uint32_t *)ps;
    uint32_t t = timer_hw->timerawl, acc = 0;
    for (uint32_t i = 0; i < total / 4; i++) acc += w[i];
    uint32_t us = timer_hw->timerawl - t;
    printf("CPU reads  %lu bytes: %lu us, %.1f MB/s%s\n", (unsigned long)total, (unsigned long)us, total / (double)us, acc == 1 ? " " : "");
    t = timer_hw->timerawl;
    for (uint32_t i = 0; i < total / 4; i++) w[i] = i;
    us = timer_hw->timerawl - t;
    printf("CPU writes %lu bytes: %lu us, %.1f MB/s\n", (unsigned long)total, (unsigned long)us, total / (double)us);
    // DMA rows: alone, then with the CPU reading, then writing, other PSRAM
    const int ch = dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config(ch);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, true);
    static const char *const kind[3] = { "alone", "CPU reading PSRAM too", "CPU writing PSRAM too" };
    volatile uint32_t *o = (volatile uint32_t *)other;
    for (int k = 0; k < 3; k++) {
        uint32_t maxu = 0, cpu_bytes = 0;
        const uint32_t t0 = timer_hw->timerawl;
        for (uint32_t r = 0; r < rows; r++) {
            const uint32_t a = timer_hw->timerawl;
            dma_channel_configure(ch, &c, sram, ps + r * rowb, rowb / 4, true);
            uint32_t j = 0;
            while (dma_channel_is_busy(ch)) {
                if (k == 1) { acc += o[j & 0x3FFF]; j++; }
                else if (k == 2) { o[j & 0x3FFF] = j; j++; }
            }
            const uint32_t d = timer_hw->timerawl - a;
            if (d > maxu) maxu = d;
            cpu_bytes += j * 4;
        }
        const uint32_t all = timer_hw->timerawl - t0;
        printf("DMA rows %-22s %lu rows in %lu us: %.1f MB/s, a row %.1f us on average, %lu at most",
               kind[k], (unsigned long)rows, (unsigned long)all, total / (double)all, all / (double)rows, (unsigned long)maxu);
        if (k) printf("; the CPU meanwhile %.1f MB/s", cpu_bytes / (double)all);
        printf("\n");
    }
    dma_channel_unclaim(ch);
    copro_mem_changed();
}

static void run(char *cmd) {
    char *arg = strchr(cmd, ' ');
    if (arg) { *arg++ = 0; while (*arg == ' ') arg++; }
    const int n = arg && *arg ? atoi(arg) : 0;
    if (show_n) { show_n = 0; dvi_test = dvi_test_label = 0; }
    if (!*cmd) return;
    else if (!strcmp(cmd, "help") || !strcmp(cmd, "?")) cmd_help();
    else if (!strcmp(cmd, "info")) cmd_info();
    else if (!strcmp(cmd, "pins")) cmd_pins();
    else if (!strcmp(cmd, "wires")) cmd_wires(arg && *arg ? n != 0 : -1);
    else if (!strcmp(cmd, "watch")) cmd_watch(n > 0 && n <= 5000 ? n : 200);
    else if (!strcmp(cmd, "stats")) cmd_stats();
    else if (!strcmp(cmd, "log")) cmd_log(n ? n : 20);
    else if (!strcmp(cmd, "pio")) bus_dump();
    else if (!strcmp(cmd, "roms")) cmd_roms();
    else if (!strcmp(cmd, "ports")) cmd_ports();
    else if (!strcmp(cmd, "copro")) cmd_copro();
    else if (!strcmp(cmd, "v9990")) cmd_v9990();
    else if (!strcmp(cmd, "i2cscan")) cmd_i2cscan();
    else if (!strcmp(cmd, "psram")) cmd_psram();
    else if (!strcmp(cmd, "screen")) {
        const char *o = arg ? strchr(arg, ' ') : NULL;
        cpcvid_screen = n ? 1 : 0;
        const int oo = o ? atoi(o) : cpcvid_output;
        cpcvid_output = (uint8_t)(oo > 0 && oo < DVI_OUTPUTS ? oo : 0);
        static const char *const out_name[DVI_OUTPUTS] = { "720x576 50 Hz", "640x480 60 Hz", "800x600 60 Hz", "1280x720 50 Hz", "1280x720 50 Hz, short blanking", "1280x720 60 Hz", "720x576 60 Hz", "1280x720 60 Hz, short blanking" };
        printf("HDMI: %s, %s\n", cpcvid_screen ? "the CPC's screen" : "the V9990", out_name[cpcvid_output]);
    }
    else if (!strcmp(cmd, "aspect")) {          // aspect [0|1|2] [save]
        static const char *const shape_name[3] = { "4:3", "16:9", "exact dots" };
        if (arg && n >= 0 && n < 3) cpcvid_shape = (uint8_t)n;
        int w, h;
        dvi_picture(cpcvid_output, cpcvid_shape, &w, &h);
        printf("shape %s: the V9990's picture %d x %d on output %d\n", shape_name[cpcvid_shape], w, h, cpcvid_output);
        if (arg && strstr(arg, "save")) {
            const uint32_t t = time_us_32(), f = dvi_frames;
            const bool ok = copro_settings_save();
            printf("%s (%lu ms; %lu pictures sent meanwhile)\n", ok ? "kept in flash: output and shape from now on" : "NOT SAVED: the flash would not take it",
                   (unsigned long)((time_us_32() - t) / 1000), (unsigned long)(dvi_frames - f));
        }
    }
    else if (!strcmp(cmd, "cfg")) {             // cfg [n v] | save
        const char *v = arg ? strchr(arg, ' ') : NULL;
        if (arg && !strcmp(arg, "save")) printf("%s\n", copro_settings_save() ? "kept in flash" : "NOT SAVED");
        else if (v && !copro_setting_set(n, (uint8_t)atoi(v))) printf("no such setting or value\n");
        printf("0 output %d, 1 shape %d, 2 starts as %s, 3 logo %s; %s\n", copro_setting_get(0), copro_setting_get(1), copro_setting_get(2) == 2 ? "2 (the CPC, the V9990 when on)" : copro_setting_get(2) ? "1 (the CPC)" : "0 (the V9990)",
               copro_setting_get(3) ? "1 (on)" : "0 (off)", copro_setting_get(4) ? "all kept" : "not kept yet");
    }
    else if (!strcmp(cmd, "cpctest")) cmd_cpctest(arg ? n : 1);
    else if (!strcmp(cmd, "cpctime")) cmd_cpctime();
    else if (!strcmp(cmd, "cpcvid")) {
        const cpcvid_stats_t s = cpcvid_stats;
        printf("CPC screen model: %s%s, CRTC type %u; core 1 %.1f%%\n", (s.locked & 1) ? "line timing found" : "line timing not found",
               (s.locked & 2) ? ", frame timing found" : ", frame timing not found", cpcvid_crtc, s.load / 10.0);
        printf("  frames %lu, /INTs %lu (moved it %lu), PPI VSYNC moved it %lu, late %lu, jumps %lu, changes not kept %lu, clock %+ld ppm\n",
               (unsigned long)s.frames, (unsigned long)s.ints, (unsigned long)s.int_moves, (unsigned long)s.vsync_moves,
               (unsigned long)s.late, (unsigned long)s.lost, (unsigned long)s.ev_full, (long)s.ppm);
    }
    else if (!strcmp(cmd, "crtc")) {
        if (arg && n >= 0 && n <= 4) cpcvid_crtc = (uint8_t)(n >= 3 ? 0 : n);
        printf("CRTC type %u\n", cpcvid_crtc);
    }
    else if (!strcmp(cmd, "dvitest")) {     // a still picture nothing redraws
        dvi_test = (uint8_t)(n == 2 ? 2 : arg && n == 0 ? 0 : 1);
        printf("test picture %s\n", dvi_test == 2 ? "2: plain grey" : dvi_test ? "1: bars, steps, fine stripes" : "off");
    }
    else if (!strcmp(cmd, "gfxtest")) cmd_gfxtest(n, 0);
    else if (!strcmp(cmd, "dvishow")) { show_n = 1; show_at = time_us_32() - 8000000u; printf("numbered test pictures, 8 s each, until the next command\n"); }
    else if (!strcmp(cmd, "gfxcheck")) {    // gfxtest 1's picture against what was written: in VRAM, and as sent
        uint32_t badc[4] = {0}, badu[4] = {0}, sent[4] = {0}, got[4] = {0}, shown = 0;
        uint8_t *fast, *slow;
        v9990_vram_regions(&fast, &slow);
        const uint8_t *un = slow;               // (the PSRAM, uncached: psram_base)

        for (int y = 0; y < 212; y++) {
            for (int x = 0; x < 512; x++) {
                const unsigned c = (unsigned)((y * 32 / 212) << 10 | (x * 32 / 512) << 5 | (31 - (x * 16 / 512 + y * 16 / 212)));
                const uint32_t a = (uint32_t)(y * 512 + x);
                const unsigned v = v9990_vram_read(a) | (unsigned)v9990_vram_read(0x40000 + a) << 8;
                if (v != c) badc[y / 53]++;
                if ((a & 0x3FFFF) >= 0x10000 && (un[a] | (unsigned)un[0x40000 + a] << 8) != c) badu[y / 53]++;
            }
            watchdog_update();
        }
        for (int t = 0; t < 400; t++) {
            uint16_t b[640];
            const int y = t * 67 % 212, row = y + 14;
            watchdog_update();
            if (!dvi_sent_row(row, b)) continue;
            got[y / 53]++;
            for (int x = 0; x < 640; x++) {
                const int vx = x * 568 / 640 - 28;
                const uint16_t want = vx < 0 || vx >= 512 ? 0 : (uint16_t)((y * 32 / 212) << 10 | (vx * 32 / 512) << 5 | (31 - (vx * 16 / 512 + y * 16 / 212)));
                if (b[x] != want) { sent[y / 53]++; if (shown < 12) { printf("  row %d dot %d: %04X for %04X\n", y, x, b[x], want); shown++; } }
            }
            watchdog_update();
        }
        for (int q = 0; q < 4; q++) printf("rows %d-%d: wrong in VRAM %lu (its PSRAM %lu); as sent %lu in %lu rows\n", q * 53, q * 53 + 52,
            (unsigned long)badc[q], (unsigned long)badu[q], (unsigned long)sent[q], (unsigned long)got[q]);
    }
    else if (!strcmp(cmd, "dviwatch")) {    // what core 1 saw since the last time
        printf("since the last dviwatch: the HSTX's queue held %lu at least, under 3 words %lu times; pictures %lu-%lu us; the kind changed %lu times; %lu live rows late; now %s\n",
               (unsigned long)dvi_q_min, (unsigned long)dvi_q_low, (unsigned long)dvi_w_min, (unsigned long)dvi_w_max, (unsigned long)dvi_changes_n, (unsigned long)dvi_live_late, dvi_kind());
        dvi_q_min = 8; dvi_q_low = dvi_changes_n = dvi_w_max = dvi_live_late = 0; dvi_w_min = 0xFFFFFFFFu;
    }
    else if (!strcmp(cmd, "livecheck")) {
        uint32_t c = 0;
        const uint32_t b = dvi_live_check(&c);
        printf("%lu dots of the live rows checked, %lu wrong\n", (unsigned long)c, (unsigned long)b);
    }
    else if (!strcmp(cmd, "rowtime")) {     // the V9990's rows as it is now, drawn at 16 bits, 640 and 320 across
        uint16_t b[640];
        for (int w = 640; w >= 320; w -= 320) {
            printf("%d dots:", w);
            for (int r = 8; r < 240; r += 24) {
                const uint32_t t = time_us_32();
                for (int k = 0; k < 8; k++) v9990_live_row(b, w, r + k, 240);
                printf(" %.1f", (time_us_32() - t) / 8.0);
            }
            printf(" us (rows 8, 32, ...)\n");
        }
    }
    else if (!strcmp(cmd, "dvidrive")) {    // dvidrive <2|4|8|12> [1 = fast slew]
        const char *f = arg ? strchr(arg, ' ') : NULL;
        if (n != 2 && n != 4 && n != 8 && n != 12) printf("dvidrive 2|4|8|12 (mA) [1 = fast edges]; 4 0 at start-up\n");
        else { dvi_drive(n, f && atoi(f)); printf("HDMI pads: %d mA, %s edges (until the next reset)\n", n, f && atoi(f) ? "fast" : "slow"); }
    }
    else if (!strcmp(cmd, "dvistat")) {     // the scan-out over a second, as it runs
        dvi_irq_us = dvi_irq_n = dvi_line_us = dvi_line_n = dvi_frames = 0;
        dvi_live_us = dvi_live_n = 0;
        const uint32_t late0 = dvi_live_late;
        const uint64_t t0 = time_us_64();
        uint32_t lev[9] = { 0 };                // (the HSTX's queue, 8 words, looked at all the while: 0 = it ran dry)
        while (time_us_64() - t0 < 1000000)
            for (int k = 0; k < 256; k++) { const uint32_t v = hstx_fifo_hw->stat & 0xFF; lev[v > 8 ? 8 : v]++; }
        printf("the HSTX's queue, words in it (times seen): ");
        for (int k = 0; k <= 8; k++) printf("%d: %lu%s", k, (unsigned long)lev[k], k < 8 ? ", " : "\n");
        const uint32_t us = dvi_irq_us, n = dvi_irq_n, lus = dvi_line_us, ln = dvi_line_n, fr = dvi_frames;
        printf("%lu pictures a second (the last %lu us), clk_hstx %lu kHz; restarted after losing step %lu times since start-up\n",
               (unsigned long)fr, (unsigned long)dvi_frame_us, (unsigned long)frequency_count_khz(CLOCKS_FC0_SRC_VALUE_CLK_HSTX),
               (unsigned long)dvi_restarts);
        printf("the interrupt: %lu a second, %.2f us each, %.1f%% of core 0; CPC lines drawn %lu, %.2f us each (%.1f%%)\n",
               (unsigned long)n, n ? (double)us / n : 0.0, us / 10000.0, (unsigned long)ln, ln ? (double)lus / ln : 0.0, lus / 10000.0);
        printf("kept as: %s", dvi_kind());
        if (dvi_live_n) printf("; %lu rows made, %.2f us each (%.1f%% with the interrupts in them), %lu late", (unsigned long)dvi_live_n,
                               (double)dvi_live_us / dvi_live_n, dvi_live_us / 10000.0, (unsigned long)(dvi_live_late - late0));
        if (dvi_live_slow) printf("; the last mode too slow to make live: %lu us a row", (unsigned long)dvi_live_slow);
        printf("\n");
    }
    else if (!strcmp(cmd, "bench")) bench_run();
    else if (!strcmp(cmd, "wbench")) bench_world();
    else if (!strcmp(cmd, "wprof")) { if (n >= 1 && n <= 4) bench_wdraw_prof(n - 1); else bench_prof(1); }
    else if (!strcmp(cmd, "bprof")) bench_prof(0);
    else if (!strcmp(cmd, "fbench")) bench_fractal();
    else if (!strcmp(cmd, "psbench")) psbench();
    else if (!strcmp(cmd, "rt")) {             // rt [rays] [step]: the raytracer's default scene, timed
        int rays = 1, step = 1;
        if (arg) { char *p = arg; rays = (int)strtol(p, &p, 10); if (*p) step = (int)strtol(p, 0, 10); }
        devices_ignore_reset = true;            // (a bare module's /RESET floats)
        bench_v9990_setup();
        uint32_t tests = 0;
        const uint32_t us = copro_rt_bench(rays < 1 ? 1 : rays, step < 1 ? 1 : step, &tests);
        devices_ignore_reset = false;
        printf("raytraced 256x212, %d ray(s) a dot, step %d: %.3f s, %lu sphere tests (%.3f us a test with the dots)\n",
               rays, step, us / 1e6, (unsigned long)tests, tests ? (double)us / tests : 0.0);
    }
    else if (!strcmp(cmd, "bench2")) bench_run2();
    else if (!strcmp(cmd, "wr") && arg) {     // wr <hex address in card memory> <hex bytes>
        char *p = arg;
        const uint32_t at = (uint32_t)strtoul(p, &p, 16);
        while (*p == ' ') p++;
        uint8_t *m = hal_card_memory();
        uint32_t k = 0;
        while (p[0] && p[1] && at + k < hal_card_memory_size()) {
            char h[3] = { p[0], p[1], 0 };
            m[at + k++] = (uint8_t)strtoul(h, 0, 16);
            p += 2;
        }
        printf("ok %lu\n", (unsigned long)k);
    }
    else if (!strcmp(cmd, "replay") && arg) { // replay <hex address> <length>
        char *p = arg;
        const uint32_t at = (uint32_t)strtoul(p, &p, 16);
        bench_replay(at, (uint32_t)strtoul(p, 0, 10));
    }
    else if (!strcmp(cmd, "lastcase")) bench_lastcase();
    else if (!strcmp(cmd, "vcore")) cmd_vcore(n);
    else if (!strcmp(cmd, "vstress")) cmd_vstress(n);
    else if (!strcmp(cmd, "memspeed")) cmd_memspeed();
    else if (!strcmp(cmd, "dvitime")) { devices_ignore_reset = true; bench_v9990_setup(); const uint32_t us = dvi_time_picture(); devices_ignore_reset = false; printf("a whole picture (240 lines): %lu us, %.2f us a line\n", (unsigned long)us, us / 240.0); }
    else if (!strcmp(cmd, "load")) cmd_load(n > 0 && n <= 10000 ? n : 1000);
    else if (!strcmp(cmd, "boot")) { watchdog_hw->scratch[0] = 0; printf("BOOTSEL: the RP2350 drive comes up\n"); stdio_flush(); sleep_ms(100); reset_usb_boot(0, 0); }
    else if (!strcmp(cmd, "reboot")) { watchdog_hw->scratch[0] = 0; printf("Restarting\n"); stdio_flush(); sleep_ms(100); watchdog_reboot(0, 0, 0); for (;;) tight_loop_contents(); }
    else printf("Unknown command '%s' (help lists them)\n", cmd);
}

void console_poll(void) {
    show_step();
    if (wires_on && time_us_32() - wires_at > 5000000u) wires_end();
    if (!stdio_usb_connected()) { prompted = false; return; }
    if (!prompted) { printf("\nUltraboost console ('help' lists the commands)\n> "); prompted = true; }
    for (;;) {
        const int c = getchar_timeout_us(0);
        if (c == PICO_ERROR_TIMEOUT) return;
        if (c == '\r' || c == '\n') {
            printf("\n");
            line[line_len] = 0;
            run(line);
            line_len = 0;
            printf("\n> ");
        } else if ((c == 8 || c == 127) && line_len) {
            line_len--;
            printf("\b \b");
        } else if (c >= ' ' && c < 127 && line_len < (int)sizeof line - 1) {
            line[line_len++] = (char)c;
            putchar(c);                 // echo, for a terminal program
        }
    }
}
