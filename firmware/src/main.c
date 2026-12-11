// main.c - Ultraboost firmware entry
//
// Core 1: CPC bus events only (ROM switches, port-level device work; must stay fast).
// Core 0: the slow work, in turn: the V9990's clock (raster, interrupts, command engine),
//         coprocessor commands, and the DVI picture a line at a time.
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "tusb.h"                       // tud_task: USB is serviced by the main loop
#include "pico/multicore.h"
#include "hardware/vreg.h"
#include "hardware/clocks.h"
#include "hardware/structs/qmi.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "hardware/structs/watchdog.h"
#include "pico/bootrom.h"

#include "pins.h"
#include "bus.h"
#include "devices.h"
#include "psram.h"
#include "dvi.h"
#include "v9990_port.h"
#include "copro.h"
#include "console.h"
#include "cpcvid.h"

main_load_t main_load;              // core 0's time, part by part (console "load")

// clk_sys: a whole multiple of 48 MHz, so USB (and the ADC) divide from the system PLL exactly:
// the USB PLL is the DVI's own (dvi.c: 135 MHz for 720x576, 126 for 640x480), so the system
// clock no longer has to suit the picture. 384 MHz (x8) at 1.30 V: the most the RP2350's
// regulator gives without its limit unlocked; the flash and PSRAM run at 128 MHz (/3). The
// RP2350 is rated 150 MHz: this is an overclock (measured on the card: "info" gives the
// temperature). -DSYS_CLOCK_KHZ=240000 for a gentler one.
#ifndef SYS_CLOCK_KHZ
#define SYS_CLOCK_KHZ 384000
#endif
#if SYS_CLOCK_KHZ % 48000 != 0
#error "SYS_CLOCK_KHZ must be a whole multiple of 48 MHz (USB divides from it)"
#endif

// The CPC's screen model's three streams, merged in time order: the writes, the Gate Array's /INT
// edges and the reads of the PPI's port B (from the event ring: VSYNC in bit 0). Only what is
// older than CV_LAG is taken (by then the other streams have whatever came before it), and the
// model is run up to that. A pass takes at most 128.
#define CV_LAG (BUS_TICK_HZ / 10000u)    // 100 us
#define PPI_Q 32u
static uint32_t ppi_t[PPI_Q];
static uint8_t ppi_v[PPI_Q];
static uint32_t ppi_in, ppi_out;
static bus_write_t cv_w;
static bool cv_have_w;
static uint32_t cv_busy, cv_since;
static uint32_t cv_last_w;              // the last write's time: /INT edges count only within CV_LIVE of one
static bool cv_seen_w;
#define CV_LIVE (BUS_TICK_HZ / 10u)     // 100 ms (a running CPC writes all the time: its stack, at each
                                        // interrupt; with no CPC the /INT pin floats and catches edges)
static void __not_in_flash_func(cv_feed)(void) {
    const uint32_t t0 = bus_now(), horizon = t0 - CV_LAG;
    for (int n = 0; ; n++) {
        if (n == 128) goto out;
        if (!cv_have_w) cv_have_w = bus_next_write(&cv_w);
        uint32_t ti = 0;
        const bool have_i = bus_peek_int(&ti), have_p = ppi_out != ppi_in;
        int which = -1;
        uint32_t best = 0;
        if (cv_have_w) { which = 0; best = cv_w.t; }
        if (have_i && (which < 0 || (int32_t)(ti - best) < 0)) { which = 1; best = ti; }
        if (have_p && (which < 0 || (int32_t)(ppi_t[ppi_out % PPI_Q] - best) < 0)) { which = 2; best = ppi_t[ppi_out % PPI_Q]; }
        if (which < 0 || (int32_t)(best - horizon) > 0) break;
        if (which == 0) { cpcvid_write(cv_w.addr, cv_w.data, cv_w.io, cv_w.t); cv_have_w = false; cv_last_w = cv_w.t; cv_seen_w = true; }
        else if (which == 1) { if (cv_seen_w && ti - cv_last_w < CV_LIVE) cpcvid_int(ti); bus_pop_int(); }
        else { cpcvid_ppi(ppi_v[ppi_out % PPI_Q], best); ppi_out++; }
    }
    cpcvid_run(horizon);
out: ;
    const uint32_t t1 = bus_now();
    cv_busy += t1 - t0;
    if ((uint32_t)(t1 - cv_since) >= BUS_TICK_HZ) {       // each second: core 1's share
        cpcvid_stats.load = (uint16_t)((uint64_t)cv_busy * 1000u / (uint32_t)(t1 - cv_since));
        cv_busy = 0; cv_since = t1;
    }
}

static void __not_in_flash_func(core1_bus_main)(void) {
    watchdog_hw->scratch[2] = 1;
    multicore_lockout_victim_init();    // core 0 may write the flash store: wait in SRAM then
    watchdog_hw->scratch[2] = 2;
    bus_init();
    watchdog_hw->scratch[2] = 3;
    devices_init();                     // after bus_init: it fills the read table
    watchdog_hw->scratch[2] = 100;
    for (;;) {
        bus_event_t ev;
        while (bus_next_event(&ev)) {
            devices_event(&ev);
            if (ev.is_read && (ev.addr & 0x0B00) == 0x0100 && ppi_in - ppi_out < PPI_Q) {   // the PPI's port B (A11 = 0, A9 A8 = 01)
                ppi_t[ppi_in % PPI_Q] = ev.t; ppi_v[ppi_in % PPI_Q] = ev.data; ppi_in++;
            }
        }
        cv_feed();                      // the CPC's screen model
        if (cpcvid_test_req) { cpcvid_test_picture(cpcvid_test_req, bus_now() - CV_LAG); if (cpcvid_test_req != 3) cpcvid_test_req = 0; }
        bus_poll();
        devices_poll();
        dvi_watch();                    // (the scan-out's health, whatever core 0 is doing: "dviwatch")
    }
}

// ---------------------------------------------------------------- safe mode
// Each start-up stage is noted in watchdog scratch 0 (kept through a reset): STAGE_MAGIC | n,
// core 1's in scratch 2. A hard fault (either core) notes itself in scratch 1 and resets; a hang
// lets the watchdog reset. The next start finds the note and goes into safe mode instead: the
// USB console only, saying where the last start stopped, ready for "boot" (BOOTSEL, to flash
// again) or "run" (try again). So a firmware that dies early never needs the BOOTSEL button.
#define STAGE_MAGIC 0x5AFE0000u
#define FAULT_MAGIC 0xFA170000u
static const char *const stage_name[] = { "?", "clock", "USB serial", "LED", "PSRAM", "V9990 VRAM",
    "core 1 started", "DVI", "first V9990 step", "first coprocessor step", "first DVI line", "first console poll" };
static void stage(unsigned n) { watchdog_hw->scratch[0] = STAGE_MAGIC | n; }
// The fault's frame, in RAM the start-up leaves alone (a watchdog reset keeps SRAM): safe mode
// prints it (arm-none-eabi-addr2line -e ultraboost.elf <pc> <lr> names the place)
typedef struct { uint32_t magic, core, r0, r1, r2, r3, r12, lr, pc, xpsr, cfsr, hfsr, mmfar, bfar, sp; } fault_t;
static fault_t __uninitialized_ram(fault_rec);
void __attribute__((used)) hardfault_c(uint32_t *frame) {
    fault_rec.core = get_core_num();
    fault_rec.r0 = frame[0]; fault_rec.r1 = frame[1]; fault_rec.r2 = frame[2]; fault_rec.r3 = frame[3];
    fault_rec.r12 = frame[4]; fault_rec.lr = frame[5]; fault_rec.pc = frame[6]; fault_rec.xpsr = frame[7];
    fault_rec.cfsr = *(volatile uint32_t *)0xE000ED28u; fault_rec.hfsr = *(volatile uint32_t *)0xE000ED2Cu;
    fault_rec.mmfar = *(volatile uint32_t *)0xE000ED34u; fault_rec.bfar = *(volatile uint32_t *)0xE000ED38u;
    fault_rec.sp = (uint32_t)frame;
    fault_rec.magic = FAULT_MAGIC;
    watchdog_hw->scratch[1] = FAULT_MAGIC | (get_core_num() & 1);
    watchdog_reboot(0, 0, 0);
    for (;;) {}
}
void __attribute__((naked)) isr_hardfault(void) {   // (the SDK's HardFault vector)
    __asm volatile("tst lr, #4\n ite eq\n mrseq r0, msp\n mrsne r0, psp\n b hardfault_c\n");
}
static void safe_mode(uint32_t at, uint32_t fault, uint32_t core1) {
    stdio_init_all();
    gpio_init(PIN_LED);
    gpio_set_dir(PIN_LED, GPIO_OUT);
    const unsigned n = at & 0xFFFF;
    char line[16];
    int len = 0;
    for (uint32_t t = 0;; t++) {
        gpio_put(PIN_LED, (t / 100) & 1);               // a quick blink: safe mode
        if (t % 2000 == 0 || t == 300) {
            printf("\nUltraboost SAFE MODE: the last start stopped at stage %u (%s)%s%s, core 1 at %u\n",
                   n, n < sizeof stage_name / sizeof stage_name[0] ? stage_name[n] : n == 100 ? "running" : "?",
                   (fault >> 16) == (FAULT_MAGIC >> 16) ? ", a HARD FAULT on core " : ", the watchdog (a hang)",
                   (fault >> 16) == (FAULT_MAGIC >> 16) ? ((fault & 1) ? "1" : "0") : "", (unsigned)core1);
            if (fault_rec.magic == FAULT_MAGIC)
                printf("  core %lu pc %08lX lr %08lX sp %08lX xpsr %08lX\n  r0 %08lX r1 %08lX r2 %08lX r3 %08lX r12 %08lX\n"
                       "  cfsr %08lX hfsr %08lX mmfar %08lX bfar %08lX\n",
                       (unsigned long)fault_rec.core, (unsigned long)fault_rec.pc, (unsigned long)fault_rec.lr, (unsigned long)fault_rec.sp,
                       (unsigned long)fault_rec.xpsr, (unsigned long)fault_rec.r0, (unsigned long)fault_rec.r1, (unsigned long)fault_rec.r2,
                       (unsigned long)fault_rec.r3, (unsigned long)fault_rec.r12, (unsigned long)fault_rec.cfsr, (unsigned long)fault_rec.hfsr,
                       (unsigned long)fault_rec.mmfar, (unsigned long)fault_rec.bfar);
            if (n == 4) printf("  PSRAM: the KGD byte of tries 4 3 2 1: %08lX (5D = found)\n", (unsigned long)watchdog_hw->scratch[3]);
            printf("'boot' = BOOTSEL (flash again), 'run' = try again\n> ");
        }
        tud_task();                     // (USB is serviced by hand: see the main loop)
        const int c = getchar_timeout_us(1000);
        if (c == '\r' || c == '\n') {
            line[len] = 0; len = 0;
            if (!strcmp(line, "boot") || !strcmp(line, "run")) fault_rec.magic = 0;
            if (!strcmp(line, "probe")) {
                uint32_t r[5];
                psram_regs(r);
                printf("\nQMI: M1 timing %08lX rfmt %08lX rcmd %08lX, direct %08lX, M0 timing %08lX\n", (unsigned long)r[0],
                       (unsigned long)r[1], (unsigned long)r[2], (unsigned long)r[3], (unsigned long)r[4]);
                static const char *const vn[8] = { "nothing", "F5 quad", "66 99 quad", "66 99 SPI", "select pulse", "all", "FF x8 SPI", "F5 quad slow" };
                for (int v = 0; v < 8; v++) {
                    for (int rep = 0; rep < 2; rep++) {
                        uint8_t id[7];
                        psram_probe(v, id);
                        printf("  %-13s ID %02X %02X %02X %02X %02X %02X %02X\n", vn[v], id[0], id[1], id[2], id[3], id[4], id[5], id[6]);
                    }
                }
            }
            if (!strcmp(line, "boot")) { printf("BOOTSEL\n"); stdio_flush(); sleep_ms(100); watchdog_hw->scratch[0] = watchdog_hw->scratch[1] = 0; reset_usb_boot(0, 0); }
            if (!strcmp(line, "run")) { printf("Restarting\n"); stdio_flush(); sleep_ms(100); watchdog_hw->scratch[0] = watchdog_hw->scratch[1] = 0; watchdog_reboot(0, 0, 0); for (;;) {} }
            printf("\n> ");
        } else if (c >= ' ' && c < 127 && len < 15) line[len++] = (char)c;
    }
}

// The flash (QMI window 0) for a clk_sys of sys_hz: as fast as its 133 MHz allows (126 MHz at
// 252 or 378), with the read delay the PSRAM uses at that speed. Every code fetch the XIP cache
// misses is a flash read, so this speeds up all code in flash. Set BEFORE clk_sys goes up (until
// then the flash just runs slower: 50 MHz at the boot's 150). Run from SRAM, the flash idle. A
// reset goes back to the boot's own timing (safe mode included).
static void __no_inline_not_in_flash_func(flash_set)(uint32_t div, uint32_t rxdelay) {
    const uint32_t irq = save_and_disable_interrupts();
    uint32_t t = qmi_hw->m[0].timing;
    t = (t & ~(QMI_M0_TIMING_CLKDIV_BITS | QMI_M0_TIMING_RXDELAY_BITS)) | div << QMI_M0_TIMING_CLKDIV_LSB | rxdelay << QMI_M0_TIMING_RXDELAY_LSB;
    qmi_hw->m[0].timing = t;
    restore_interrupts(irq);
}
static void flash_timing(uint32_t sys_hz) {
    uint32_t div = (sys_hz + 133000000u - 1) / 133000000u;
    if (div < 2) div = 2;
    flash_set(div, div + (sys_hz / div > 100000000u ? 1u : 0u));
}

static void blink_forever(int n, const char *why) {   // n blinks, pause: a start-up fault
    for (;;) {                          // (and why, over USB, for the PC's console script)
        printf("Ultraboost start-up fault: %s\n", why);
        for (int i = 0; i < 2 * n + 6; i++) {   // n blinks, a pause (USB serviced by hand meanwhile)
            if (i < 2 * n) gpio_put(PIN_LED, !(i & 1));
            for (int k = 0; k < 150; k++) { tud_task(); sleep_us(1000); }
        }
    }
}

int main(void) {
    // the PSRAM's select first of all: undriven, it floats while the start-up runs from the flash
    // on the same data lines, and the PSRAM can take that traffic as commands of its own
    gpio_pull_up(PIN_PSRAM_CS);
    gpio_set_function(PIN_PSRAM_CS, GPIO_FUNC_XIP_CS1);
    {   // the last start died (a hard fault, or the watchdog during start-up or running): safe mode
        const uint32_t at = watchdog_hw->scratch[0], fault = watchdog_hw->scratch[1], core1 = watchdog_hw->scratch[2];
        const bool faulted = (fault >> 16) == (FAULT_MAGIC >> 16);
        const bool hung = watchdog_enable_caused_reboot() && (at >> 16) == (STAGE_MAGIC >> 16);
        if (faulted || hung) { watchdog_hw->scratch[1] = 0; safe_mode(at, fault, core1); }
        watchdog_hw->scratch[1] = 0; watchdog_hw->scratch[2] = 0;
    }
    watchdog_enable(4000, true);        // from the very start: a hang anywhere resets into safe mode
    // PSRAM at the start-up clock: at 252 MHz the chip is not brought back from QPI after a reset
    // that kept its power (measured on the card: every way back works at 150 MHz, none at 252)
    stage(4);
    const size_t psram = psram_init(PIN_PSRAM_CS);
    stage(1);
#if defined(UB_VCORE_MV)
    vreg_set_voltage((enum vreg_voltage)(VREG_VOLTAGE_0_90 + (UB_VCORE_MV - 900) / 50));
    sleep_ms(2);
#elif SYS_CLOCK_KHZ > 300000
    vreg_set_voltage(VREG_VOLTAGE_1_30);  // the most without unlocking the regulator's limit
    sleep_ms(2);
#elif SYS_CLOCK_KHZ > 150000
    vreg_set_voltage(VREG_VOLTAGE_1_15);
    sleep_ms(2);
#endif
    // the clock up with the flash slowed first (/4, the boot's read delay: under 100 MHz all the
    // way up), then the flash's own timing for the new clock
    flash_set(4, (qmi_hw->m[0].timing & QMI_M0_TIMING_RXDELAY_BITS) >> QMI_M0_TIMING_RXDELAY_LSB);
    set_sys_clock_khz(SYS_CLOCK_KHZ, true);
    flash_timing(SYS_CLOCK_KHZ * 1000u);
    psram_retime();                     // its timing for the new clock
    // USB and the ADC (48 MHz) from the system PLL: the USB PLL is left to the DVI (dvi_init)
    clock_configure(clk_usb, 0, CLOCKS_CLK_USB_CTRL_AUXSRC_VALUE_CLKSRC_PLL_SYS, SYS_CLOCK_KHZ * 1000u, 48000000u);
    clock_configure(clk_adc, 0, CLOCKS_CLK_ADC_CTRL_AUXSRC_VALUE_CLKSRC_PLL_SYS, SYS_CLOCK_KHZ * 1000u, 48000000u);
    stage(2);
    stdio_init_all();
    watchdog_update();                  // (enabled above; the main loop feeds it)
    stage(3);

    gpio_init(PIN_LED);
    gpio_set_dir(PIN_LED, GPIO_OUT);

    // PSRAM before anything uses it: the V9990's VRAM is its first 512K
    if (psram < 1024 * 1024) {          // noted for safe mode (the watchdog then resets into it)
        watchdog_hw->scratch[3] = psram_tries[0] | psram_tries[1] << 8 | psram_tries[2] << 16 | (uint32_t)psram_tries[3] << 24;
        blink_forever(3, "no PSRAM found");
    }
    stage(5);
    v9990_set_vram_storage(psram_base());
    stage(6);

    copro_settings_load();              // the output and shape to start with
    multicore_launch_core1(core1_bus_main);
    stage(7);
    dvi_init();
    gpio_put(PIN_LED, 1);               // on = running
    printf("Ultraboost: %u KB PSRAM\n", (unsigned)(psram / 1024));

    for (unsigned first = 8;; ) {       // (each part timed for the console's "load")
        if (first <= 11) stage(first);
        const uint64_t t0 = time_us_64();
        v9990_task();
        if (first <= 11) stage(++first);
        const uint64_t t1 = time_us_64();
        copro_task();
        if (first <= 11) stage(++first);
        const uint64_t t2 = time_us_64();
        dvi_render_step();
        if (first <= 11) stage(++first);
        const uint64_t t3 = time_us_64();
        main_load.v9990 += t1 - t0; main_load.copro += t2 - t1; main_load.dvi += t3 - t2; main_load.loops++;
        console_poll();                 // the USB debug console
        // USB (the console): TinyUSB's work, done here rather than by the SDK's 1 ms interrupt, which
        // landed in the middle of commands and pushed their code out of the flash cache (its cost
        // moved with every build's layout). Between commands: every 1 ms when the coprocessor is
        // idle, and every 10 ms whatever (a CPC that keeps it busy can't starve the console).
        {
            static uint32_t usb_last;
            const uint32_t now = time_us_32();
            if (now - usb_last >= 10000u || (now - usb_last >= 1000u && copro_idle())) { usb_last = now; tud_task(); }
        }
        if (first == 12) { stage(100); first = 13; }   // running
        watchdog_update();
    }
}
