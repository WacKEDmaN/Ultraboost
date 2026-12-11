// hal_pico.c - control pins, clock and lock on the RP2350 (see hal.h)
#include "hal.h"

#include "pico/stdlib.h"
#include "hardware/sync.h"
#include "pins.h"
#include "psram.h"

static spin_lock_t *v9990_lock;

void hal_control_init(void) {
    gpio_init(PIN_INT);
    gpio_put(PIN_INT, 0);
    gpio_pull_up(PIN_INT);              // (weak, beside the CPC's own: it does not float with no CPC)
    gpio_set_dir(PIN_INT, GPIO_IN);     // released

    gpio_init(PIN_RESET);
    gpio_pull_up(PIN_RESET);            // (weak: with no CPC it floated and caught mains hum, 50 "resets" a second)

    if (!v9990_lock) v9990_lock = spin_lock_init(spin_lock_claim_unused(true));
}

volatile bool hal_int_driven;          // (bus.c's /INT edges: not the card's own)
void __not_in_flash_func(hal_set_int)(bool asserted) {
    // Open drain: drive low, or let the CPC pull-up take the line high
    if (asserted) hal_int_driven = true;
    gpio_set_dir(PIN_INT, asserted ? GPIO_OUT : GPIO_IN);
    if (!asserted) hal_int_driven = false;
}

bool __not_in_flash_func(hal_reset_low)(void) {
    // low for 20 us on end: a CPC's reset is milliseconds, a spike on the wire is not one
    static uint32_t high_at;
    const uint32_t now = timer_hw->timerawl;
    if (gpio_get(PIN_RESET)) { high_at = now; return false; }
    return now - high_at >= 20u;
}

long long __not_in_flash_func(hal_now_cycles)(void) {
    return (long long)time_us_64() * 4;
}

uint8_t *__not_in_flash_func(hal_card_memory)(void) { return psram_base(); }

// ---------------------------------------------------------------- card memory DMA (hal.h)
#include "hardware/dma.h"
static int pdma = -1;
static uint32_t pdma_word;                      // a fill's word (the channel reads it over and over)
static void pdma_start(void *dst, const void *src, uint32_t words, bool read_inc) {
    if (pdma < 0) pdma = dma_claim_unused_channel(true);
    else dma_channel_wait_for_finish_blocking((uint)pdma);
    dma_channel_config c = dma_channel_get_default_config((uint)pdma);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, read_inc);
    channel_config_set_write_increment(&c, true);
    channel_config_set_high_priority(&c, false);
    dma_channel_configure((uint)pdma, &c, dst, src, words, true);
}
// Never the PSRAM by DMA: the DMA controller has one way out, and while a transfer of it waits for the
// PSRAM no other channel moves, the HDMI's neither: its queue (8 words, a quarter to one microsecond)
// ran dry and the picture broke up (measured: thousands of times in one "bench", on every output).
// So the CPU does those: its waits hold up nobody else.
static inline bool in_psram(const void *p) { return (uintptr_t)p >= XIP_BASE && (uintptr_t)p < SRAM_BASE; }
static void __not_in_flash_func(cpu_fill)(uint32_t *d, uint32_t v, uint32_t n) {
    for (; n >= 8; n -= 8, d += 8) { d[0] = v; d[1] = v; d[2] = v; d[3] = v; d[4] = v; d[5] = v; d[6] = v; d[7] = v; __asm volatile("" ::: "memory"); }
    while (n--) { *d++ = v; __asm volatile("" ::: "memory"); }
}
static void __not_in_flash_func(cpu_copy)(uint32_t *d, const uint32_t *s, uint32_t n) {
    for (; n >= 4; n -= 4, d += 4, s += 4) { const uint32_t a = s[0], b = s[1], c = s[2], e = s[3]; d[0] = a; d[1] = b; d[2] = c; d[3] = e; __asm volatile("" ::: "memory"); }
    while (n--) { *d++ = *s++; __asm volatile("" ::: "memory"); }
}
void __not_in_flash_func(hal_dma_fill32)(void *dst, uint32_t word, uint32_t words) {
    if (in_psram(dst)) { hal_dma_wait(); cpu_fill((uint32_t *)dst, word, words); return; }
    if (pdma >= 0) dma_channel_wait_for_finish_blocking((uint)pdma);
    pdma_word = word;
    pdma_start(dst, &pdma_word, words, false);
}
void __not_in_flash_func(hal_dma_copy32)(void *dst, const void *src, uint32_t words) {
    if (in_psram(dst) || in_psram(src)) { hal_dma_wait(); cpu_copy((uint32_t *)dst, (const uint32_t *)src, words); return; }
    pdma_start(dst, src, words, true);
}
void __not_in_flash_func(hal_dma_copy16)(void *dst, const void *src, uint32_t halves) {
    if (in_psram(dst) || in_psram(src)) {       // (whole words from where the PSRAM side is aligned)
        hal_dma_wait();
        uint16_t *d = (uint16_t *)dst;
        const uint16_t *s = (const uint16_t *)src;
        if (halves && ((uintptr_t)d & 2)) { *d++ = *s++; halves--; }
        for (; halves >= 2; halves -= 2, d += 2, s += 2) *(uint32_t *)d = s[0] | (uint32_t)s[1] << 16;
        if (halves) *d = *s;
        return;
    }
    if (pdma < 0) pdma = dma_claim_unused_channel(true);
    else dma_channel_wait_for_finish_blocking((uint)pdma);
    dma_channel_config c = dma_channel_get_default_config((uint)pdma);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_16);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, true);
    channel_config_set_high_priority(&c, false);
    dma_channel_configure((uint)pdma, &c, dst, src, halves, true);
}
void __not_in_flash_func(hal_dma_wait)(void) { if (pdma >= 0) dma_channel_wait_for_finish_blocking((uint)pdma); }
bool hal_dma_busy(void) { return pdma >= 0 && dma_channel_is_busy((uint)pdma); }
uint32_t __not_in_flash_func(hal_card_memory_size)(void) { return (uint32_t)psram_size(); }

// Held for short times only (core 0 steps the chip a few us at a time)
// Interrupts stay on while it is held (no interrupt handler takes it): the DVI's scan-out
// interrupt has about a line (32 us) to queue each line, and a V9990 line drawn under the lock
// takes 25 us
void __not_in_flash_func(hal_v9990_lock)(void) {
    spin_lock_unsafe_blocking(v9990_lock);
}

void __not_in_flash_func(hal_v9990_unlock)(void) {
    spin_unlock_unsafe(v9990_lock);
}

// ---------------------------------------------------------------- the flash store
// 1 MB at the end of the 16 MB flash. While a sector is erased and programmed the flash is not
// readable, so core 1 (the bus core) waits in SRAM for those few milliseconds (multicore_lockout):
// the bus engine itself (PIO + DMA, SRAM tables and ROM slots) keeps answering the CPC. The DVI's
// scan-out interrupt (priority 0, all in SRAM) goes on too: every other one is held off (BASEPRI,
// not flash_safe_execute's all of them), so the picture doesn't lose step.
// The SDK leaves the flash read as the boot had it (its slow clock): main.c's timing is put back.
#include <string.h>
#include "hardware/flash.h"
#include "hardware/watchdog.h"
#include "hardware/structs/qmi.h"
#include "hardware/structs/xip_ctrl.h"
#include "pico/multicore.h"
#include "dvi.h"

#define STORE_SIZE   (1024u * 1024u)
#define STORE_OFFSET (PICO_FLASH_SIZE_BYTES - STORE_SIZE)

const uint8_t *hal_store_read(uint32_t offset) {
    if (offset >= STORE_SIZE) return 0;
    return (const uint8_t *)(XIP_BASE + STORE_OFFSET + offset);
}

typedef struct { uint32_t offset; const uint8_t *data; uint32_t len; } store_job_t;

static void __no_inline_not_in_flash_func(store_do)(const store_job_t *j) {
    const uint32_t timing = qmi_hw->m[0].timing;
    uint32_t was;
    __asm volatile("mrs %0, basepri\n msr basepri, %1\n isb" : "=&r"(was) : "r"(0x10u) : "memory");
    while (xip_ctrl_hw->stream_ctr) tight_loop_contents();   // (the live rows' fetch from PSRAM: its end)
    flash_range_erase(STORE_OFFSET + j->offset, j->len);
    qmi_hw->m[0].timing = timing;
    flash_range_program(STORE_OFFSET + j->offset, j->data, j->len);
    qmi_hw->m[0].timing = timing;
    __asm volatile("msr basepri, %0\n isb" : : "r"(was) : "memory");
}

bool hal_store_write(uint32_t offset, const uint8_t *data, uint32_t len) {
    if (offset % 4096u || len % 4096u || offset + len > STORE_SIZE) return false;
    store_job_t j = { offset, data, len };
    if (memcmp(hal_store_read(offset), data, len) == 0) return true;   // (there already: no wear)
    hal_dma_wait();
    watchdog_update();
    if (!multicore_lockout_start_timeout_us(500000)) return false;
    dvi_hold = true;                            // (seen at the start of a picture: none is half way through a change, that is
    __compiler_memory_barrier();                //  done in one interrupt)
    store_do(&j);
    dvi_hold = false;
    multicore_lockout_end_timeout_us(500000);
    watchdog_update();
    return memcmp(hal_store_read(offset), data, len) == 0;
}

// ---------------------------------------------------------------- the I2C and SPI ports
#include "hardware/i2c.h"
#include "hardware/spi.h"

#define I2C_PORT i2c0                   // GP44 / GP45 are I2C0's on the RP2350B
#define SPI_PORT spi1                   // GP40-43 are SPI1's
#define I2C_US_PER_BYTE 2000u           // a timeout: a byte at 10 kHz, with time to spare

static const uint spi_cs_pin[2] = { PIN_SPI_CS, PIN_GP46 };

void hal_i2c_setup(uint32_t hz) {
    if (!hz) {
        i2c_deinit(I2C_PORT);
        gpio_set_function(PIN_I2C_SDA, GPIO_FUNC_NULL);
        gpio_set_function(PIN_I2C_SCL, GPIO_FUNC_NULL);
        return;
    }
    i2c_init(I2C_PORT, hz);
    gpio_set_function(PIN_I2C_SDA, GPIO_FUNC_I2C);
    gpio_set_function(PIN_I2C_SCL, GPIO_FUNC_I2C);
    gpio_pull_up(PIN_I2C_SDA);          // the card's 4.7k pull-ups do the real work
    gpio_pull_up(PIN_I2C_SCL);
}

int hal_i2c_xfer(uint8_t addr, const uint8_t *w, uint32_t nw, uint8_t *r, uint32_t nr) {
    int rc = 0;
    if (nw == 0 && nr == 0) {           // is anybody there: a one-byte read (as the SDK's scan)
        uint8_t d;
        rc = i2c_read_timeout_per_char_us(I2C_PORT, addr, &d, 1, false, I2C_US_PER_BYTE);
    } else {
        if (nw) rc = i2c_write_timeout_per_char_us(I2C_PORT, addr, w, nw, nr > 0, I2C_US_PER_BYTE);
        if (rc >= 0 && nr) rc = i2c_read_timeout_per_char_us(I2C_PORT, addr, r, nr, false, I2C_US_PER_BYTE);
    }
    return rc >= 0 ? 0 : rc == PICO_ERROR_TIMEOUT ? 2 : 1;
}

void hal_spi_setup(uint32_t hz, uint8_t mode) {
    if (!hz) {
        spi_deinit(SPI_PORT);
        gpio_set_function(PIN_SPI_MISO, GPIO_FUNC_NULL);
        gpio_set_function(PIN_SPI_SCK, GPIO_FUNC_NULL);
        gpio_set_function(PIN_SPI_MOSI, GPIO_FUNC_NULL);
        for (int i = 0; i < 2; i++) gpio_deinit(spi_cs_pin[i]);
        return;
    }
    spi_init(SPI_PORT, hz);
    spi_set_format(SPI_PORT, 8, (mode & 2) ? SPI_CPOL_1 : SPI_CPOL_0,
                   (mode & 1) ? SPI_CPHA_1 : SPI_CPHA_0, SPI_MSB_FIRST);
    gpio_set_function(PIN_SPI_MISO, GPIO_FUNC_SPI);
    gpio_set_function(PIN_SPI_SCK, GPIO_FUNC_SPI);
    gpio_set_function(PIN_SPI_MOSI, GPIO_FUNC_SPI);
    for (int i = 0; i < 2; i++) {       // chip selects: plain outputs, high = not selected
        if (gpio_get_function(spi_cs_pin[i]) == GPIO_FUNC_SIO && gpio_get_dir(spi_cs_pin[i])) continue;
        gpio_init(spi_cs_pin[i]);
        gpio_put(spi_cs_pin[i], 1);
        gpio_set_dir(spi_cs_pin[i], GPIO_OUT);
    }
}

void hal_spi_cs(int cs, bool level) { gpio_put(spi_cs_pin[cs & 1], level); }

void hal_spi_xfer(const uint8_t *w, uint8_t fill, uint8_t *r, uint32_t n) {
    if (w && r) spi_write_read_blocking(SPI_PORT, w, r, n);
    else if (w) spi_write_blocking(SPI_PORT, w, n);
    else if (r) spi_read_blocking(SPI_PORT, fill, r, n);
    else for (uint32_t i = 0; i < n; i++) { uint8_t d; spi_read_blocking(SPI_PORT, fill, &d, 1); }
}
