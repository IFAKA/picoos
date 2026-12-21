# picoos for the Pico 2 W. Built by `make pico`.
cmake_minimum_required(VERSION 3.13)
set(PICO_BOARD pico2_w CACHE STRING "")
include($ENV{PICO_SDK_PATH}/external/pico_sdk_import.cmake)
project(picoos C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

set(SRC ${CMAKE_CURRENT_LIST_DIR}/../src)
set(OURS ${SRC}/shell.c ${SRC}/edit.c ${SRC}/fs.c ${SRC}/term.c ${SRC}/keys.c
         ${SRC}/console.c ${SRC}/lcd.c ${SRC}/flashfs.c ${SRC}/net.c ${SRC}/plat_pico.c)
add_executable(picoos ${OURS} ${SRC}/video_pico.c)
# not in OURS: it includes the JPEG decoder, which is not warning-clean
set_source_files_properties(${SRC}/video_pico.c PROPERTIES COMPILE_OPTIONS "-O3")
set_source_files_properties(${OURS} PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror;-Wframe-larger-than=1024")
target_include_directories(picoos PRIVATE ${CMAKE_CURRENT_LIST_DIR}) # lwipopts.h
target_include_directories(picoos PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../third_party/jpegdec)
target_compile_definitions(picoos PRIVATE
    PICO_STACK_SIZE=0x1000           # all of scratch Y
    PICO_FLASH_ASSUME_CORE1_SAFE=1)  # core 1 runs only during yt, which writes no flash
target_link_libraries(picoos pico_stdlib pico_flash pico_multicore pico_util hardware_dma hardware_spi hardware_flash hardware_clocks
    pico_cyw43_arch_lwip_threadsafe_background)
pico_enable_stdio_usb(picoos 1)
pico_enable_stdio_uart(picoos 0)
pico_add_extra_outputs(picoos)
