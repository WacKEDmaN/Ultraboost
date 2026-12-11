// bus.c - CPC bus engine: upper ROM emulation + I/O decode
//
// ROM read:  /ROMEN low -> rom_addr (PIO0) pushes (rom base | A0..A13)
//            -> DMA E -> DMA F READ_ADDR trigger -> DMA F: 1 byte -> data_drive (PIO0) drives D0-D7
// I/O read:  io_strobe (PIO1) -> irq -> io_read_addr (PIO2) pushes &io_read_table[port]
//            -> DMA A -> DMA B READ_ADDR trigger -> DMA B: 1 byte -> data_drive
// Records:   io_strobe pushes a tag (DMA D -> tag ring), io_rec (PIO2) pushes a raw GPIO 0..31
//            sample (DMA C -> raw ring). Entry k of both rings is one bus event.
// Writes:    every /WR (memory or I/O): wr_strobe (PIO1) pushes A14, A15, /IORQ (DMA H -> a byte
//            ring), wr_rec (PIO2) a raw sample (DMA G -> raw ring): the CPC's screen copy.
//
// No CPU work is in any bus cycle. Core 1 only reads the rings and updates tables.
#include "bus.h"

#include "pico/stdlib.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/resets.h"
#include "hardware/ticks.h"
#include "hardware/structs/timer.h"
#include "bus.pio.h"

uint8_t io_read_table[256] __attribute__((aligned(256)));
static uint32_t ring_raw[BUS_RING_WORDS] __attribute__((aligned(BUS_RING_WORDS * 4)));
static uint8_t  ring_tag[BUS_RING_WORDS] __attribute__((aligned(BUS_RING_WORDS)));       // (a byte: 0 write, &FF read)
static uint16_t ring_ts[BUS_RING_WORDS] __attribute__((aligned(BUS_RING_WORDS * 2)));   // their times (TIMER1's low half)
static uint32_t ring_read;
#define WR_RING 512u                     // writes: entries (a word, a half word and a byte each)
static uint32_t wring_raw[WR_RING] __attribute__((aligned(WR_RING * 4)));
static uint16_t wring_ts[WR_RING] __attribute__((aligned(WR_RING * 2)));
static uint8_t  wring_tag[WR_RING] __attribute__((aligned(WR_RING)));
static uint32_t wring_read;
#define INT_RING 64u                     // /INT edges' times (the GPIO interrupt)
static volatile uint32_t int_ts[INT_RING];
static volatile uint32_t int_in;
static uint32_t int_out;

#define PIO_ROM pio0                    // rom_addr, data_drive
#define PIO_STB pio1                    // io_strobe, romdis
#define PIO_IOA pio2                    // io_read_addr, io_rec

static uint sm_rom, sm_drive, sm_strobe, sm_romdis, sm_ioaddr, sm_rec, sm_wstrobe, sm_wrec;
static uint dma_a, dma_b, dma_c, dma_d, dma_e, dma_f, dma_g, dma_h, dma_ct, dma_gt;

static bool     rom_pending;            // a ROM switch waits for room in rom_addr's TX FIFO
static uint32_t rom_pending_x;

// RP2350 DMA TRANS_COUNT bits 31:28 = MODE; 0xF = ENDLESS
#define DMA_ENDLESS ((0xFu << 28) | 1u)

static void input_pin(uint pin) {
    gpio_init(pin);
    gpio_disable_pulls(pin);
}

static void pins_init(void) {
    for (uint p = PIN_A3; p <= PIN_ROMEN; p++) input_pin(p);       // A3..A13, /ROMEN
    for (uint p = PIN_A0; p < PIN_A0 + 3; p++) input_pin(p);       // A0..A2
    for (uint p = PIN_A14; p <= PIN_WR; p++) input_pin(p);         // A14, A15, strobes
    // the active-low strobes pulled up (weakly, about 50k: nothing to a CPC's drivers): with no
    // CPC on the port they floated, and hum on them looked like bus cycles
    gpio_pull_up(PIN_ROMEN); gpio_pull_up(PIN_IORQ); gpio_pull_up(PIN_RD); gpio_pull_up(PIN_WR);
    for (uint p = PIN_D0; p < PIN_D0 + 8; p++) {                   // D0..D7: PIO0
        pio_gpio_init(PIO_ROM, p);
        gpio_disable_pulls(p);
    }
    pio_gpio_init(PIO_STB, PIN_ROMDIS);                            // ROMDIS: PIO1
    gpio_pull_down(PIN_ROMDIS);         // backs up the CPC pull-down while released
}

static uint add(PIO pio, const pio_program_t *prog, uint *sm) {
    *sm = pio_claim_unused_sm(pio, true);
    return pio_add_program(pio, prog);
}

static void pio0_init(void) {
    hard_assert(pio_set_gpio_base(PIO_ROM, 0) == PICO_OK);

    uint off = add(PIO_ROM, &rom_addr_program, &sm_rom);
    pio_sm_config c = rom_addr_program_get_default_config(off);
    sm_config_set_in_pins(&c, PIN_A0);
    sm_config_set_jmp_pin(&c, PIN_ROMDIS);
    sm_config_set_in_shift(&c, false, true, 32);
    sm_config_set_out_shift(&c, true, false, 32);
    pio_sm_init(PIO_ROM, sm_rom, off, &c);

    off = add(PIO_ROM, &data_drive_program, &sm_drive);
    c = data_drive_program_get_default_config(off);
    sm_config_set_out_pins(&c, PIN_D0, 8);
    sm_config_set_out_shift(&c, true, false, 32);
    pio_sm_set_consecutive_pindirs(PIO_ROM, sm_drive, PIN_D0, 8, false);
    pio_sm_init(PIO_ROM, sm_drive, off, &c);
}

static void pio1_init(void) {
    hard_assert(pio_set_gpio_base(PIO_STB, 16) == PICO_OK);

    uint off = add(PIO_STB, &io_strobe_program, &sm_strobe);
    pio_sm_config c = io_strobe_program_get_default_config(off);
    sm_config_set_in_pins(&c, PIN_A14);
    sm_config_set_in_shift(&c, false, false, 32);
    sm_config_set_out_shift(&c, true, false, 32);
    pio_sm_init(PIO_STB, sm_strobe, off, &c);

    off = add(PIO_STB, &romdis_program, &sm_romdis);
    c = romdis_program_get_default_config(off);
    sm_config_set_in_pins(&c, PIN_A15);
    sm_config_set_out_pins(&c, PIN_ROMDIS, 1);
    sm_config_set_out_shift(&c, true, false, 32);
    pio_sm_set_pins_with_mask64(PIO_STB, sm_romdis, 1ull << PIN_ROMDIS, 1ull << PIN_ROMDIS);
    pio_sm_set_pindirs_with_mask64(PIO_STB, sm_romdis, 0, 1ull << PIN_ROMDIS);
    pio_sm_init(PIO_STB, sm_romdis, off, &c);

    off = add(PIO_STB, &wr_strobe_program, &sm_wstrobe);
    c = wr_strobe_program_get_default_config(off);
    sm_config_set_in_pins(&c, PIN_A14);
    sm_config_set_in_shift(&c, false, true, 3);
    pio_sm_init(PIO_STB, sm_wstrobe, off, &c);
}

static void pio2_init(void) {
    hard_assert(pio_set_gpio_base(PIO_IOA, 0) == PICO_OK);

    uint off = add(PIO_IOA, &io_read_addr_program, &sm_ioaddr);
    pio_sm_config c = io_read_addr_program_get_default_config(off);
    sm_config_set_in_pins(&c, PIN_A0);
    sm_config_set_in_shift(&c, false, true, 32);
    sm_config_set_out_shift(&c, true, false, 32);
    pio_sm_init(PIO_IOA, sm_ioaddr, off, &c);
    pio_sm_put(PIO_IOA, sm_ioaddr, (uint32_t)(uintptr_t)io_read_table >> 8);

    off = add(PIO_IOA, &io_rec_program, &sm_rec);
    c = io_rec_program_get_default_config(off);
    sm_config_set_in_pins(&c, 0);
    sm_config_set_in_shift(&c, false, true, 32);
    pio_sm_init(PIO_IOA, sm_rec, off, &c);

    off = add(PIO_IOA, &wr_rec_program, &sm_wrec);
    c = wr_rec_program_get_default_config(off);
    sm_config_set_in_pins(&c, 0);
    sm_config_set_in_shift(&c, false, true, 32);
    pio_sm_init(PIO_IOA, sm_wrec, off, &c);
}

// src FIFO word = an address -> written to `next`'s READ_ADDR trigger (runs for ever)
static void dma_fetch_pair(uint first, uint second, PIO src_pio, uint src_sm,
                           const void *table) {
    dma_channel_config cb = dma_channel_get_default_config(second);
    channel_config_set_transfer_data_size(&cb, DMA_SIZE_8);
    channel_config_set_read_increment(&cb, false);
    channel_config_set_write_increment(&cb, false);
    channel_config_set_dreq(&cb, pio_get_dreq(PIO_ROM, sm_drive, true));
    channel_config_set_high_priority(&cb, true);
    dma_channel_configure(second, &cb, &PIO_ROM->txf[sm_drive], table, 1, false);

    dma_channel_config ca = dma_channel_get_default_config(first);
    channel_config_set_transfer_data_size(&ca, DMA_SIZE_32);
    channel_config_set_read_increment(&ca, false);
    channel_config_set_write_increment(&ca, false);
    channel_config_set_dreq(&ca, pio_get_dreq(src_pio, src_sm, false));
    channel_config_set_high_priority(&ca, true);
    dma_channel_configure(first, &ca, &dma_hw->ch[second].al3_read_addr_trig,
                          &src_pio->rxf[src_sm], DMA_ENDLESS, true);
}

static void dma_ring8(uint ch, PIO src_pio, uint src_sm, uint8_t *ring, uint ring_bits) {   // a byte an entry
    dma_channel_config c = dma_channel_get_default_config(ch);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_8);   // (the FIFO word's low byte)
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, true);
    channel_config_set_ring(&c, true, ring_bits);
    channel_config_set_dreq(&c, pio_get_dreq(src_pio, src_sm, false));
    dma_channel_configure(ch, &c, ring, &src_pio->rxf[src_sm], DMA_ENDLESS, true);
}

// The FIFO's word into the ring, then TIMER1 into the time ring beside it: two channels of one
// transfer each, each starting the other (a channel started again reloads its count; the write
// addresses run on round their rings)
static void dma_ring_timed(uint ch, uint tch, PIO src_pio, uint src_sm, uint32_t *ring, uint16_t *ts, uint ring_bits) {
    dma_channel_config c = dma_channel_get_default_config(ch);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, true);
    channel_config_set_ring(&c, true, ring_bits);
    channel_config_set_dreq(&c, pio_get_dreq(src_pio, src_sm, false));
    channel_config_set_chain_to(&c, tch);
    channel_config_set_high_priority(&c, true);
    dma_channel_configure(ch, &c, ring, &src_pio->rxf[src_sm], 1, false);
    dma_channel_config t = dma_channel_get_default_config(tch);
    channel_config_set_transfer_data_size(&t, DMA_SIZE_16);   // (TIMER1's low half: core 1 takes the rest from now)
    channel_config_set_read_increment(&t, false);
    channel_config_set_write_increment(&t, true);
    channel_config_set_ring(&t, true, ring_bits - 1);
    channel_config_set_dreq(&t, DREQ_FORCE);
    channel_config_set_chain_to(&t, ch);
    channel_config_set_high_priority(&t, true);
    dma_channel_configure(tch, &t, ts, &timer1_hw->timerawl, 1, false);
    dma_channel_start(ch);
}

static void dma_init(void) {
    dma_a = dma_claim_unused_channel(true);
    dma_b = dma_claim_unused_channel(true);
    dma_c = dma_claim_unused_channel(true);
    dma_d = dma_claim_unused_channel(true);
    dma_e = dma_claim_unused_channel(true);
    dma_f = dma_claim_unused_channel(true);
    dma_g = dma_claim_unused_channel(true);
    dma_h = dma_claim_unused_channel(true);
    dma_ct = dma_claim_unused_channel(true);
    dma_gt = dma_claim_unused_channel(true);

    dma_fetch_pair(dma_e, dma_f, PIO_ROM, sm_rom, NULL);         // ROM reads
    dma_fetch_pair(dma_a, dma_b, PIO_IOA, sm_ioaddr, io_read_table); // I/O reads
    dma_ring_timed(dma_c, dma_ct, PIO_IOA, sm_rec, ring_raw, ring_ts, BUS_RING_BITS);
    dma_ring8(dma_d, PIO_STB, sm_strobe, ring_tag, BUS_RING_BITS - 2);
    dma_ring_timed(dma_g, dma_gt, PIO_IOA, sm_wrec, wring_raw, wring_ts, 11);   // writes: raw samples (2K)
    dma_ring8(dma_h, PIO_STB, sm_wstrobe, wring_tag, 9);      // and their tags (512)
}

uint32_t __not_in_flash_func(bus_now)(void) { return timer1_hw->timerawl; }

// /INT fell: the Gate Array's interrupt, unless the card drives it (hal_set_int)
extern volatile bool hal_int_driven;
static void __not_in_flash_func(int_edge)(void) {
    const uint32_t t = timer1_hw->timerawl;
    if (gpio_get_irq_event_mask(PIN_INT) & GPIO_IRQ_EDGE_FALL) {
        gpio_acknowledge_irq(PIN_INT, GPIO_IRQ_EDGE_FALL);
        if (!hal_int_driven) { int_ts[int_in & (INT_RING - 1)] = t; int_in++; }
    }
}

bool __not_in_flash_func(bus_peek_int)(uint32_t *t) {
    if (int_out == int_in) return false;
    *t = int_ts[int_out & (INT_RING - 1)];
    return true;
}
void __not_in_flash_func(bus_pop_int)(void) { int_out++; }

void bus_init(void) {
    for (int i = 0; i < 256; i++) io_read_table[i] = 0xFF;
    ring_read = 0;
    wring_read = 0;
    rom_pending = false;

    // TIMER1: a tick each clk_ref cycle (12 MHz), the records' times
    reset_unreset_block_num_wait_blocking(RESET_TIMER1);
    tick_start(TICK_TIMER1, 1);
    timer1_hw->pause = 0;
    int_in = int_out = 0;
    gpio_set_irq_enabled(PIN_INT, GPIO_IRQ_EDGE_FALL, true);
    gpio_add_raw_irq_handler(PIN_INT, int_edge);
    irq_set_enabled(IO_IRQ_BANK0, true);

    pins_init();
    pio0_init();
    pio1_init();
    pio2_init();
    dma_init();

    // Consumers first, so no IRQ flag is raised before its waiter runs
    pio_sm_set_enabled(PIO_ROM, sm_drive, true);
    pio_sm_set_enabled(PIO_IOA, sm_rec, true);
    pio_sm_set_enabled(PIO_IOA, sm_wrec, true);
    pio_sm_set_enabled(PIO_IOA, sm_ioaddr, true);
    pio_sm_set_enabled(PIO_ROM, sm_rom, true);
    // (romdis runs while a card ROM is selected: bus_select_rom)
    pio_sm_set_enabled(PIO_STB, sm_strobe, true);
    pio_sm_set_enabled(PIO_STB, sm_wstrobe, true);
}

static inline uint32_t ring_write_index(uint ch, const void *ring, unsigned shift) {   // (shift: log2 of an entry's bytes)
    return (((uint32_t)dma_hw->ch[ch].write_addr - (uint32_t)(uintptr_t)ring) >> shift)
           & (BUS_RING_WORDS - 1);
}
// A 16-bit time made whole: the record is less than 5.4 ms old (65536 ticks)
static inline uint32_t whole_time(uint16_t t16) {
    const uint32_t now = timer1_hw->timerawl;
    return now - (uint16_t)((uint16_t)now - t16);
}

bool __not_in_flash_func(bus_next_event)(bus_event_t *ev) {
    // A record is complete when both rings have it (the tag is always pushed first)
    if (ring_write_index(dma_ct, ring_ts, 1) == ring_read) return false;   // (its time: the last word written)
    if (ring_write_index(dma_d, ring_tag, 0) == ring_read) return false;
    uint32_t raw = ring_raw[ring_read];
    ev->t = whole_time(ring_ts[ring_read]);
    ev->is_read = ring_tag[ring_read] != 0;
    ev->addr = (uint16_t)raw_addr14(raw);
    ev->data = (uint8_t)raw_data(raw);
    ring_read = (ring_read + 1) & (BUS_RING_WORDS - 1);
    return true;
}

bool __not_in_flash_func(bus_next_write)(bus_write_t *w) {
    // complete when both rings have it (the tag ring is bytes: its index from the byte address)
    const uint32_t raw_at = (((uint32_t)dma_hw->ch[dma_gt].write_addr - (uint32_t)(uintptr_t)wring_ts) >> 1) & (WR_RING - 1);   // (its time: the last word written)
    const uint32_t tag_at = ((uint32_t)dma_hw->ch[dma_h].write_addr - (uint32_t)(uintptr_t)wring_tag) & (WR_RING - 1);
    if (raw_at == wring_read || tag_at == wring_read) return false;
    const uint32_t raw = wring_raw[wring_read];
    const unsigned tag = wring_tag[wring_read];    // A14, A15, /IORQ
    w->addr = (uint16_t)(raw_addr14(raw) | (tag & 3u) << 14);
    w->data = (uint8_t)raw_data(raw);
    w->io = !(tag & 4u);
    w->t = whole_time(wring_ts[wring_read]);
    wring_read = (wring_read + 1) & (WR_RING - 1);
    return true;
}

void __not_in_flash_func(bus_select_rom)(const uint8_t *image) {
    uint32_t x = image ? ((uint32_t)(uintptr_t)image >> 14) : 0;
    // romdis runs while one is selected (ROMDIS follows A15 at once); stopped, ROMDIS let go
    if (image) pio_sm_set_enabled(PIO_STB, sm_romdis, true);
    else {
        pio_sm_set_enabled(PIO_STB, sm_romdis, false);
        pio_sm_exec(PIO_STB, sm_romdis, pio_encode_mov(pio_pindirs, pio_null));
    }
    // rom_addr takes the new base at its next /ROMEN cycle
    rom_pending_x = x;
    rom_pending = true;
    bus_poll();
}

// ---------------------------------------------------------------- the USB console
#include <stdio.h>

static void dump_sm(const char *name, PIO pio, uint sm) {
    const uint32_t fd = pio->fdebug;
    printf("  %-13s pio%u sm%u  %s  pc %2u  tx %u/4  rx %u/4%s%s%s%s\n", name, pio_get_index(pio), sm,
           (pio->ctrl >> sm) & 1u ? "on " : "OFF", pio_sm_get_pc(pio, sm),
           pio_sm_get_tx_fifo_level(pio, sm), pio_sm_get_rx_fifo_level(pio, sm),
           fd >> (PIO_FDEBUG_TXSTALL_LSB + sm) & 1u ? "  tx-stalled" : "",
           fd >> (PIO_FDEBUG_TXOVER_LSB + sm) & 1u ? "  TX-OVERFLOW" : "",
           fd >> (PIO_FDEBUG_RXUNDER_LSB + sm) & 1u ? "  RX-UNDERFLOW" : "",
           fd >> (PIO_FDEBUG_RXSTALL_LSB + sm) & 1u ? "  RX-STALLED(full)" : "");
}

static void dump_dma(const char *name, uint ch) {
    const uint32_t c = dma_hw->ch[ch].ctrl_trig;
    printf("  %-13s dma%-2u %s%s%s\n", name, ch, c & DMA_CH0_CTRL_TRIG_EN_BITS ? "on " : "OFF",
           c & DMA_CH0_CTRL_TRIG_BUSY_BITS ? " busy" : " idle",
           c & (DMA_CH0_CTRL_TRIG_READ_ERROR_BITS | DMA_CH0_CTRL_TRIG_WRITE_ERROR_BITS) ? "  BUS ERROR" : "");
}

void bus_dump(void) {
    printf("PIO state machines (pc = where it is in its program; a stalled tx is normal when idle):\n");
    dump_sm("rom_addr", PIO_ROM, sm_rom);
    dump_sm("data_drive", PIO_ROM, sm_drive);
    dump_sm("io_strobe", PIO_STB, sm_strobe);
    dump_sm("romdis", PIO_STB, sm_romdis);
    dump_sm("io_read_addr", PIO_IOA, sm_ioaddr);
    dump_sm("io_rec", PIO_IOA, sm_rec);
    dump_sm("wr_strobe", PIO_STB, sm_wstrobe);
    dump_sm("wr_rec", PIO_IOA, sm_wrec);
    PIO_ROM->fdebug = 0xFFFFFFFFu;      // sticky flags: cleared, so the next dump shows new ones
    PIO_STB->fdebug = 0xFFFFFFFFu;
    PIO_IOA->fdebug = 0xFFFFFFFFu;
    printf("DMA:\n");
    dump_dma("rom fetch", dma_e);
    dump_dma("rom byte", dma_f);
    dump_dma("io fetch", dma_a);
    dump_dma("io byte", dma_b);
    dump_dma("rec ring", dma_c);
    dump_dma("tag ring", dma_d);
    dump_dma("write raw", dma_g);
    dump_dma("write tag", dma_h);
    const uint32_t raw = ring_write_index(dma_c, ring_raw, 2), tag = ring_write_index(dma_d, ring_tag, 0);
    printf("Record rings: raw at %lu, tag at %lu, core 1 at %lu (%lu waiting)%s\n",
           (unsigned long)raw, (unsigned long)tag, (unsigned long)ring_read,
           (unsigned long)((raw - ring_read) & (BUS_RING_WORDS - 1)),
           raw != tag ? "  (raw and tag differ: a record half in)" : "");
}

void __not_in_flash_func(bus_poll)(void) {
    if (rom_pending && !pio_sm_is_tx_fifo_full(PIO_ROM, sm_rom)) {
        pio_sm_put(PIO_ROM, sm_rom, rom_pending_x);
        rom_pending = false;
    }
}
