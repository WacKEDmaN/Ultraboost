// psram.c - the Core2350B2's 8 MB PSRAM (APS6404-class, QMI chip select 1 on GPIO47)
//
// The usual RP2350 sequence (as in SparkFun's sfe_psram.c, MIT): read the ID in SPI, put
// the chip in QPI, set QMI window 1's timing and read/write formats, allow writes. After
// this the PSRAM is memory at 0x11000000 (cached through the XIP cache).
#include "psram.h"

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/structs/qmi.h"
#include "hardware/structs/xip_ctrl.h"
#include "hardware/sync.h"

static size_t found;
uint8_t psram_id[8];                    // the last ID read (psram.h): for a fault report

// one byte in SPI (one data line) as a command of its own (chip select round it)
static void __no_inline_not_in_flash_func(spi_cmd)(uint8_t c) {
    qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
    qmi_hw->direct_tx = c;
    while (!(qmi_hw->direct_csr & QMI_DIRECT_CSR_TXEMPTY_BITS)) {}
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {}
    (void)qmi_hw->direct_rx;
    qmi_hw->direct_csr &= ~QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
}
static void __no_inline_not_in_flash_func(qpi_cmd)(uint8_t c) {   // one byte on four lines
    qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
    qmi_hw->direct_tx = QMI_DIRECT_TX_OE_BITS | QMI_DIRECT_TX_IWIDTH_VALUE_Q << QMI_DIRECT_TX_IWIDTH_LSB | c;
    while (!(qmi_hw->direct_csr & QMI_DIRECT_CSR_TXEMPTY_BITS)) {}
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {}
    (void)qmi_hw->direct_rx;
    qmi_hw->direct_csr &= ~QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
}
static void __no_inline_not_in_flash_func(pause)(void) { for (volatile int i = 0; i < 60000; i++) {} }   // about 1 ms

static void __no_inline_not_in_flash_func(drain)(void) {      // stale RX bytes out (a warm reset)
    while (!(qmi_hw->direct_csr & QMI_DIRECT_CSR_RXEMPTY_BITS)) (void)qmi_hw->direct_rx;
}

// The ID (0x9F in SPI): byte 5 = KGD (0x5D = good die), byte 6 = EID (size in b7-5)
static uint8_t __no_inline_not_in_flash_func(read_id)(uint8_t *eid) {
    drain();
    qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
    uint8_t kgd = 0;
    for (int i = 0; i < 7; i++) {
        qmi_hw->direct_tx = i == 0 ? 0x9F : 0xFF;
        while (!(qmi_hw->direct_csr & QMI_DIRECT_CSR_TXEMPTY_BITS)) {}
        while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {}
        const uint8_t v = (uint8_t)qmi_hw->direct_rx;
        psram_id[i] = v;
        if (i == 5) kgd = v;
        if (i == 6) *eid = v;
    }
    qmi_hw->direct_csr &= ~QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
    return kgd;
}

uint8_t psram_tries[4];                 // each attempt's KGD byte (psram.h), for a fault report

static size_t __no_inline_not_in_flash_func(detect)(void) {
    qmi_hw->direct_csr = 30 << QMI_DIRECT_CSR_CLKDIV_LSB | QMI_DIRECT_CSR_EN_BITS;
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {}
    drain();
    // A reset that kept the power leaves the chip as the last run set it (QPI, maybe in the
    // middle of a burst). Up to four tries, each a stronger way back to SPI:
    //   1 leave QPI (0xF5 on four lines)      2 that, then reset (0x66 0x99) in QPI and SPI
    //   3 as 2, slower (clock / 60)           4 as 3, all of it twice
    // first a select pulse and a wait: that wakes the chip from half sleep (which stray commands
    // can put it in while its select line floated, before the start-up drove it), 150 us
    qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
    pause();
    qmi_hw->direct_csr &= ~QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
    pause();
    uint8_t kgd = 0, eid = 0;
    for (int t = 0; t < 4; t++) {
        if (t >= 2) qmi_hw->direct_csr = (qmi_hw->direct_csr & ~QMI_DIRECT_CSR_CLKDIV_BITS) | 60 << QMI_DIRECT_CSR_CLKDIV_LSB;
        for (int k = 0; k < (t == 3 ? 2 : 1); k++) {
            qpi_cmd(0xF5);
            pause();
            if (t >= 1) { qpi_cmd(0x66); qpi_cmd(0x99); pause(); spi_cmd(0x66); spi_cmd(0x99); pause(); }
        }
        kgd = read_id(&eid);
        psram_tries[t] = kgd;
        if (kgd == 0x5D) break;
    }
    qmi_hw->direct_csr &= ~(QMI_DIRECT_CSR_ASSERT_CS1N_BITS | QMI_DIRECT_CSR_EN_BITS);

    if (kgd != 0x5D) return 0;
    const unsigned size_id = eid >> 5;
    size_t size = 1024 * 1024;
    if (eid == 0x26 || size_id == 2) size *= 8;
    else if (size_id == 0) size *= 2;
    else if (size_id == 1) size *= 4;
    return size;
}

// Safe mode's "probe": one way back to SPI, then the ID read raw (7 bytes into out).
// v: 0 nothing, 1 0xF5 quad, 2 0x66 0x99 quad, 3 0x66 0x99 SPI, 4 select pulse + wait,
// 5 all of them, 6 0xFF x 8 in SPI (ends any command), 7 0xF5 quad at clock / 200
void __no_inline_not_in_flash_func(psram_probe)(int v, uint8_t *out) {
    const uint32_t irq = save_and_disable_interrupts();
    qmi_hw->direct_csr = 30 << QMI_DIRECT_CSR_CLKDIV_LSB | QMI_DIRECT_CSR_EN_BITS;
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {}
    drain();
    if (v == 7) qmi_hw->direct_csr = 200 << QMI_DIRECT_CSR_CLKDIV_LSB | QMI_DIRECT_CSR_EN_BITS;
    if (v == 1 || v == 5 || v == 7) { qpi_cmd(0xF5); pause(); }
    if (v == 2 || v == 5) { qpi_cmd(0x66); qpi_cmd(0x99); pause(); }
    if (v == 3 || v == 5) { spi_cmd(0x66); spi_cmd(0x99); pause(); }
    if (v == 4 || v == 5) { qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS; pause(); qmi_hw->direct_csr &= ~QMI_DIRECT_CSR_ASSERT_CS1N_BITS; pause(); }
    if (v == 6) {
        qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
        for (int i = 0; i < 8; i++) {
            qmi_hw->direct_tx = 0xFF;
            while (!(qmi_hw->direct_csr & QMI_DIRECT_CSR_TXEMPTY_BITS)) {}
            while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {}
            (void)qmi_hw->direct_rx;
        }
        qmi_hw->direct_csr &= ~QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
        pause();
    }
    uint8_t eid;
    (void)read_id(&eid);
    for (int i = 0; i < 7; i++) out[i] = psram_id[i];
    qmi_hw->direct_csr &= ~(QMI_DIRECT_CSR_ASSERT_CS1N_BITS | QMI_DIRECT_CSR_EN_BITS);
    restore_interrupts(irq);
}
// the QMI's set-up for window 1 (the PSRAM), as it is now
void psram_regs(uint32_t *r) { r[0] = qmi_hw->m[1].timing; r[1] = qmi_hw->m[1].rfmt; r[2] = qmi_hw->m[1].rcmd; r[3] = qmi_hw->direct_csr; r[4] = qmi_hw->m[0].timing; }

// QMI window 1's timing for clk_sys now: the PSRAM at 133 MHz at most; max select 8 us (in 64
// clk_sys units); min deselect 18 ns. psram_init sets it; call again after clk_sys changes.
void __no_inline_not_in_flash_func(psram_retime)(void) {
    const int max_hz = 133000000;
    const int sys_hz = (int)clock_get_hz(clk_sys);
    int div = (sys_hz + max_hz - 1) / max_hz;
    if (div == 1 && sys_hz > 100000000) div = 2;
    int rxdelay = div;
    if (sys_hz / div > 100000000) rxdelay += 1;
    const int period_fs = (int)(1000000000000000ll / sys_hz);
    const int max_select = (125 * 1000000) / period_fs;
    const int min_deselect = (18 * 1000000 + (period_fs - 1)) / period_fs - (div + 1) / 2;

    qmi_hw->m[1].timing = 1u << QMI_M1_TIMING_COOLDOWN_LSB
                        | QMI_M1_TIMING_PAGEBREAK_VALUE_1024 << QMI_M1_TIMING_PAGEBREAK_LSB
                        | (uint32_t)max_select << QMI_M1_TIMING_MAX_SELECT_LSB
                        | (uint32_t)min_deselect << QMI_M1_TIMING_MIN_DESELECT_LSB
                        | (uint32_t)rxdelay << QMI_M1_TIMING_RXDELAY_LSB
                        | (uint32_t)div << QMI_M1_TIMING_CLKDIV_LSB;
}

size_t __no_inline_not_in_flash_func(psram_init)(unsigned cs_pin) {
    gpio_set_function(cs_pin, GPIO_FUNC_XIP_CS1);
    const uint32_t irq = save_and_disable_interrupts();

    const size_t size = detect();
    if (!size) { restore_interrupts(irq); return 0; }

    // QPI on
    qmi_hw->direct_csr = 10 << QMI_DIRECT_CSR_CLKDIV_LSB | QMI_DIRECT_CSR_EN_BITS | QMI_DIRECT_CSR_AUTO_CS1N_BITS;
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {}
    qmi_hw->direct_tx = QMI_DIRECT_TX_NOPUSH_BITS | 0x35;
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {}

    // Read: 0xEB quad, 6 wait clocks. Write: 0x38 quad.
    qmi_hw->m[1].rfmt = QMI_M0_RFMT_PREFIX_WIDTH_VALUE_Q << QMI_M0_RFMT_PREFIX_WIDTH_LSB
                      | QMI_M0_RFMT_ADDR_WIDTH_VALUE_Q << QMI_M0_RFMT_ADDR_WIDTH_LSB
                      | QMI_M0_RFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M0_RFMT_SUFFIX_WIDTH_LSB
                      | QMI_M0_RFMT_DUMMY_WIDTH_VALUE_Q << QMI_M0_RFMT_DUMMY_WIDTH_LSB
                      | QMI_M0_RFMT_DATA_WIDTH_VALUE_Q << QMI_M0_RFMT_DATA_WIDTH_LSB
                      | QMI_M0_RFMT_PREFIX_LEN_VALUE_8 << QMI_M0_RFMT_PREFIX_LEN_LSB
                      | 6u << QMI_M0_RFMT_DUMMY_LEN_LSB;
    qmi_hw->m[1].rcmd = 0xEB;
    qmi_hw->m[1].wfmt = QMI_M0_WFMT_PREFIX_WIDTH_VALUE_Q << QMI_M0_WFMT_PREFIX_WIDTH_LSB
                      | QMI_M0_WFMT_ADDR_WIDTH_VALUE_Q << QMI_M0_WFMT_ADDR_WIDTH_LSB
                      | QMI_M0_WFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M0_WFMT_SUFFIX_WIDTH_LSB
                      | QMI_M0_WFMT_DUMMY_WIDTH_VALUE_Q << QMI_M0_WFMT_DUMMY_WIDTH_LSB
                      | QMI_M0_WFMT_DATA_WIDTH_VALUE_Q << QMI_M0_WFMT_DATA_WIDTH_LSB
                      | QMI_M0_WFMT_PREFIX_LEN_VALUE_8 << QMI_M0_WFMT_PREFIX_LEN_LSB;
    qmi_hw->m[1].wcmd = 0x38;

    qmi_hw->direct_csr = 0;
    // Its timing only now: psram_retime asks clock_get_hz, which is in flash, and nothing may run
    // from flash while the QMI is in direct mode (it worked while that code sat in the XIP cache;
    // a build where it didn't hung here, and left the PSRAM in the middle of a command)
    psram_retime();
    hw_set_bits(&xip_ctrl_hw->ctrl, XIP_CTRL_WRITABLE_M1_BITS);
    restore_interrupts(irq);
    found = size;
    return size;
}

// The PSRAM through its UNCACHED alias: measured on the card (the console's "memspeed"), the XIP
// cache barely helps the PSRAM (each 8-byte line is a QSPI transfer of its own; a write first
// reads the line in) and every PSRAM byte through it pushes code out. Uncached: a byte read at
// random 206 ns (cached 252), a byte written 50 ns (cached 86). Everything uses this one alias,
// so nothing can see a stale copy.
#include "hardware/regs/addressmap.h"
uint8_t *__not_in_flash_func(psram_base)(void) { return (uint8_t *)(XIP_NOCACHE_NOALLOC_BASE + (PSRAM_BASE_ADDR - XIP_BASE)); }
size_t __not_in_flash_func(psram_size)(void) { return found; }
