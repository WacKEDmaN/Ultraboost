cmake_minimum_required(VERSION 3.13)

set(PICO_BOARD ultraboost_core2350b)
set(PICO_BOARD_HEADER_DIRS ${CMAKE_CURRENT_LIST_DIR}/boards)

include(pico_sdk_import.cmake)
include(cmake/embed_roms.cmake)

project(ultraboost C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if (PICO_SDK_VERSION_STRING VERSION_LESS "2.1.0")
    message(FATAL_ERROR "pico-sdk 2.1.0 or later is needed (found ${PICO_SDK_VERSION_STRING})")
endif()

pico_sdk_init()

ultraboost_embed_roms(${CMAKE_CURRENT_LIST_DIR}/roms ${CMAKE_CURRENT_BINARY_DIR}/roms_builtin.c)

add_executable(ultraboost
    src/main.c
    src/bus.c
    src/devices.c
    src/hal_pico.c
    src/rom.c
    src/v9990_core.cpp
    src/v9990_port.cpp
    src/copro.c
    src/font_ub8.c
    src/help_text.c
    src/splash.c
    src/splash_art.c
    src/psram.c
    src/dvi.c
    src/cpcvid.c
    src/console.c
    src/bench.c
    ${CMAKE_CURRENT_BINARY_DIR}/roms_builtin.c
)

target_include_directories(ultraboost PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src)
# -DUB_SYS_CLOCK_KHZ=336000 (a whole multiple of 48000) for another system clock; main.c picks
# the core voltage for it (UB_VCORE_MV to set that too)
if(UB_SYS_CLOCK_KHZ)
    target_compile_definitions(ultraboost PRIVATE SYS_CLOCK_KHZ=${UB_SYS_CLOCK_KHZ})
endif()
if(UB_VCORE_MV)
    target_compile_definitions(ultraboost PRIVATE UB_VCORE_MV=${UB_VCORE_MV})
endif()
target_compile_definitions(ultraboost PRIVATE UB_DEVICE=1
    PICO_STACK_SIZE=0x1000      # core 0: all 4K of scratch Y (2K overran into core 1's stack, measured)
    PICO_DOUBLE_IN_RAM=1        # the maths engine's doubles from SRAM (from flash they fight the XIP cache)
    PICO_FLOAT_IN_RAM=1         # and the floats (atan2f, floorf ...)
    PICO_STDIO_USB_ENABLE_IRQ_BACKGROUND_TASK=0   # USB serviced by the main loop between commands (main.c)
    UB_V9990_PICTURE=0          # no field picture: DVI draws lines on demand
    UB_V9990_EXTERNAL_VRAM=1)   # VRAM in PSRAM
target_compile_options(ultraboost PRIVATE -Wall -Wextra -Wno-unused-parameter)
# the ROM slots in a fixed region at the top of SRAM (ld/): no alignment padding in .bss
pico_add_linker_script_override_path(ultraboost ${CMAKE_CURRENT_LIST_DIR}/ld)
# Every function in the hot files on a 32-byte boundary (and each loop on 16): a loop's place inside its function, and so
# which SRAM banks its fetches hit, then doesn't move when code before it changes (measured: moving
# the code 56 bytes alone moved fills and lines by up to 2%, ten times the bench's own noise)
set_source_files_properties(src/copro.c src/v9990_core.cpp src/v9990_port.cpp src/dvi.c src/hal_pico.c src/cpcvid.c
    PROPERTIES COMPILE_OPTIONS "-falign-functions=32;-falign-loops=16")
# (and the CPC picture's lines with no loop turned into a call to the library's memcpy, in flash)
set_source_files_properties(src/cpcvid.c
    PROPERTIES COMPILE_OPTIONS "-falign-functions=32;-falign-loops=16;-fno-tree-loop-distribute-patterns")

pico_generate_pio_header(ultraboost ${CMAKE_CURRENT_LIST_DIR}/src/bus.pio)

target_link_libraries(ultraboost
    pico_stdlib
    pico_multicore
    hardware_pio
    hardware_dma
    hardware_vreg
    hardware_adc
    hardware_clocks
    hardware_irq
    hardware_sync
    hardware_exception
    hardware_flash
    hardware_i2c
    hardware_spi
    hardware_watchdog
    hardware_xip_cache
    pico_bootrom
    pico_flash
)

pico_enable_stdio_usb(ultraboost 1)
pico_enable_stdio_uart(ultraboost 0)
pico_add_extra_outputs(ultraboost)
