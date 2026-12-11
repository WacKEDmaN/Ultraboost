// Board file: Waveshare Core2350B2 (RP2350B, 16 MB flash, 8 MB PSRAM) on the Ultraboost card

// pico_cmake_set PICO_PLATFORM=rp2350

#ifndef _BOARDS_ULTRABOOST_CORE2350B_H
#define _BOARDS_ULTRABOOST_CORE2350B_H

// RP2350B = QFN-80, 48 GPIO
#define PICO_RP2350A 0

#ifndef PICO_DEFAULT_LED_PIN
#define PICO_DEFAULT_LED_PIN 39
#endif

// No default UART pins: stdio goes over USB (see CMakeLists.txt)

#ifndef PICO_FLASH_SPI_CLKDIV
#define PICO_FLASH_SPI_CLKDIV 3   // 252 MHz / 3 = 84 MHz QSPI
#endif

// pico_cmake_set_default PICO_FLASH_SIZE_BYTES = (16 * 1024 * 1024)
#ifndef PICO_FLASH_SIZE_BYTES
#define PICO_FLASH_SIZE_BYTES (16 * 1024 * 1024)
#endif

// PSRAM (8 MB) chip select, QMI CS1. Not an SDK setting: used by our PSRAM init.
#define ULTRABOOST_PSRAM_CS_PIN 47

#ifndef PICO_RP2350_A2_SUPPORTED
#define PICO_RP2350_A2_SUPPORTED 1
#endif

#endif
