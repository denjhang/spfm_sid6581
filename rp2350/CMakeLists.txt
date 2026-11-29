cmake_minimum_required(VERSION 3.13)

# RP2350A SID 6581 controller firmware, derived from RPFM
# (E:\working\vscode-projects\YM2163-Midi\RPFM).
#
# Build:
#   export PATH=/d/msys64/ucrt64/bin:/d/msys64/mingw64/bin:/d/msys64/usr/bin:/usr/bin:/bin
#   cmake -S . -B build -G "Unix Makefiles" \
#         -DCMAKE_MAKE_PROGRAM=/d/msys64/usr/bin/make.exe \
#         -DPICO_PLATFORM=rp2350-arm-s -DPICO_BOARD=pico2
#   cmake --build build -j8

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

if(NOT DEFINED ENV{PICO_SDK_PATH} AND NOT PICO_SDK_PATH)
    get_filename_component(PICO_SDK_PATH "${CMAKE_CURRENT_SOURCE_DIR}/pico-sdk-2.2.0" ABSOLUTE)
    message("Using local PICO_SDK_PATH: ${PICO_SDK_PATH}")
endif()

include(pico_sdk_import.cmake)

project(rpfm_sid_player C CXX ASM)

pico_sdk_init()

# The player. 11-bit bus behind 2x 74LVC245, PIO-generated PHI2 at the PAL
# colourburst frequency (985248 Hz).
add_executable(rpfm_sid_player
    src/main.c
    src/usb_descriptors.c
    src/rpfm_fs.c
    src/rpfm_fs_cmd.c
    src/app_loader.c
    src/blob_loader.c
    src/sched.c
    src/sid_source.c
    src/sid_hw.c
    src/bus_sink.c
    src/littlefs/lfs.c
    src/littlefs/lfs_util.c
    src/emu/scc.c
    src/lcd.c
)

# Bring-up target: WS2812 marquee + heartbeat LED only. Same USB descriptors,
# so CMD_BOOTSEL still works and flashing stays hands-free.
add_executable(led_test
    src/led_test.c
    src/usb_descriptors.c
)

# QSPI flash identification probe. Reports JEDEC ID, SFDP, unique ID, and does
# one erase-program-readback test at 0xF00000 to prove whether the full 16 MB
# address range is really there. Same USB descriptors, so both flash.sh and the
# host probe find it. Deliberately does NOT play anything, and does no flash
# work after tud_init(), so there is no second core to lock out.
add_executable(flashprobe
    src/flashprobe.c
    src/usb_descriptors.c
)

# littlefs on-board self test. Formats the tail of flash on first run, writes a
# file, reads it back, then relies on a boot counter to prove the data really
# persisted across a reboot. No second core, no flash work after tud_init().
add_executable(lfstest
    src/lfstest.c
    src/usb_descriptors.c
    src/rpfm_fs.c
    src/littlefs/lfs.c
    src/littlefs/lfs_util.c
)

# ---- demo APP -------------------------------------------------------------
#
# A loadable ELF, not a Pico program: no crt0, no SDK, no flash startup. It is
# linked at base 0 and the loader adds the load address to every relocation, so
# moving the APP region (or growing the kernel) never requires rebuilding APPs.
# That is why --emit-relocs is here: without it the ELF carries no .rel.*
# sections and the loader would have nothing to apply, leaving every absolute
# pointer at its base-0 offset.
#
# Doing this with add_executable would drag in the SDK's startup code and
# memmap, hence the explicit compiler invocation.
set(APP_LD   ${CMAKE_CURRENT_SOURCE_DIR}/src/app.ld)
set(APP_ELF  ${CMAKE_CURRENT_BINARY_DIR}/demo_app.elf)
set(APP_BIN  ${CMAKE_CURRENT_BINARY_DIR}/demo_app.bin)

add_custom_command(
    OUTPUT ${APP_ELF} ${APP_BIN}
    COMMAND ${CMAKE_C_COMPILER}
            -mcpu=cortex-m33 -mthumb -O2 -ffreestanding -fno-common
            -nostdlib -nostartfiles
            -T ${APP_LD}
            -Wl,--emit-relocs
            -Wl,--build-id=none
            -o ${APP_ELF}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/demo_app.c
    COMMAND ${CMAKE_OBJCOPY} -O binary ${APP_ELF} ${APP_BIN}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/demo_app.c ${APP_LD}
    COMMENT "Building demo APP ELF (position independent, linked at 0)"
)

add_custom_target(demo_app ALL DEPENDS ${APP_ELF} ${APP_BIN})

# tusb_config.h has to win over the SDK's own copy.
include_directories(BEFORE ${CMAKE_CURRENT_SOURCE_DIR}/src)

pico_generate_pio_header(rpfm_sid_player ${CMAKE_CURRENT_SOURCE_DIR}/src/spfm_bus.pio)
pico_generate_pio_header(rpfm_sid_player ${CMAKE_CURRENT_SOURCE_DIR}/src/pio_cs.pio)
pico_generate_pio_header(rpfm_sid_player ${CMAKE_CURRENT_SOURCE_DIR}/src/phi2.pio)
pico_generate_pio_header(rpfm_sid_player ${CMAKE_CURRENT_SOURCE_DIR}/src/ws2812.pio)

pico_generate_pio_header(led_test ${CMAKE_CURRENT_SOURCE_DIR}/src/ws2812.pio)

target_link_libraries(rpfm_sid_player PRIVATE
    pico_stdlib
    hardware_gpio
    hardware_pio
    hardware_pwm
    hardware_i2c
    hardware_flash
    pico_multicore
    tinyusb_device
)

# The QSPI flash tail holds littlefs, so the erase range check inside
# flash_range_erase() has to be told the chip is 16 MB.
# Measured: Boya BY25Q128AS, JEDEC 68 40 18, full 16 MB addressable.
# Keeping pico2's 4 MB default makes flash_range_erase() hard_assert on
# anything past 0x400000, which looks like "the chip is broken".
target_compile_definitions(rpfm_sid_player PRIVATE
    PICO_FLASH_SIZE_BYTES=16777216
)

target_link_libraries(led_test PRIVATE
    pico_stdlib
    hardware_gpio
    hardware_pio
    tinyusb_device
)

# flash_range_erase() has hard_assert(offset + count <= PICO_FLASH_SIZE_BYTES),
# and pico2.h defaults that to 4 MB. The whole point of this probe is to write
# at 0xF00000, which is past 4 MB, so the target has to be told the chip might
# be 16 MB. If it turns out not to be, the probe's alias check at 0x300000 is
# what reports that - it never touches anything below 3 MB.
target_link_libraries(flashprobe PRIVATE
    pico_stdlib
    hardware_gpio
    hardware_flash
    tinyusb_device
)
target_compile_definitions(flashprobe PRIVATE PICO_FLASH_SIZE_BYTES=16777216)

# littlefs self test. Needs flash (both the block device glue and the erase
# range assertion) and the 16 MB size, same reason as the player.
target_link_libraries(lfstest PRIVATE
    pico_stdlib
    hardware_gpio
    hardware_flash
    tinyusb_device
)
target_compile_definitions(lfstest PRIVATE PICO_FLASH_SIZE_BYTES=16777216)

# The USB stack is the only console; UART stdio would fight the pins.
pico_enable_stdio_usb(rpfm_sid_player 0)
pico_enable_stdio_uart(rpfm_sid_player 0)

pico_enable_stdio_usb(led_test 0)
pico_enable_stdio_uart(led_test 0)

pico_enable_stdio_usb(flashprobe 0)
pico_enable_stdio_uart(flashprobe 0)

pico_enable_stdio_usb(lfstest 0)
pico_enable_stdio_uart(lfstest 0)

pico_add_extra_outputs(rpfm_sid_player)
pico_add_extra_outputs(led_test)
pico_add_extra_outputs(flashprobe)
pico_add_extra_outputs(lfstest)
