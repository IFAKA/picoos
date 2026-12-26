# picoos for the Pico 2 W. Built by `make pico`.
cmake_minimum_required(VERSION 3.13)
set(PICO_BOARD pico2_w CACHE STRING "")
include($ENV{PICO_SDK_PATH}/external/pico_sdk_import.cmake)
project(picoos C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

set(SRC ${CMAKE_CURRENT_LIST_DIR}/../src)
set(NL ${CMAKE_CURRENT_LIST_DIR}/../../nl CACHE PATH "the nl repo") # make passes -DNL=
set(OURS ${SRC}/shell.c ${SRC}/edit.c ${SRC}/fs.c ${SRC}/term.c ${SRC}/keys.c
         ${SRC}/console.c ${SRC}/lcd.c ${SRC}/flashfs.c ${SRC}/net.c ${SRC}/ssh.c ${NL}/src/nl.c ${SRC}/plat_pico.c ${SRC}/core.c ${SRC}/clock.c ${SRC}/lang.c ${SRC}/web.c ${SRC}/http.c ${SRC}/pipe.c ${SRC}/ask.c ${SRC}/link.c ${SRC}/roots.c ${SRC}/mail.c ${SRC}/tg.c ${SRC}/inflate.c ${SRC}/find.c ${SRC}/hints.c ${SRC}/hidkeys.c ${SRC}/bt_pico.c ${SRC}/share.c ${SRC}/swap.c ${SRC}/update.c ${SRC}/sound.c ${SRC}/sound_pico.c ${SRC}/talk.c ${SRC}/mic_pico.c)
# the parts of Mbed TLS that ssh and web need (their warnings are not ours)
file(STRINGS ${CMAKE_CURRENT_LIST_DIR}/mbedtls.txt THEIRS REGEX "^[a-z].*[.]c$")
file(STRINGS ${CMAKE_CURRENT_LIST_DIR}/mbedtls.txt TLS_DIRS REGEX "^[a-z].*/$")
list(TRANSFORM THEIRS PREPEND $ENV{PICO_MBEDTLS_PATH}/)
list(TRANSFORM TLS_DIRS PREPEND $ENV{PICO_MBEDTLS_PATH}/)
# tinycue (Apache-2.0, generated model): the ARM compiler warns about a path the Mac build proves unreachable
set(THEIRS ${THEIRS} ${NL}/src/tinycue.c ${NL}/src/model_data.c ${NL}/src/voice.c ${NL}/src/hear.c)
add_executable(picoos ${OURS} ${THEIRS})
target_include_directories(picoos PRIVATE ${SRC} ${NL}/src ${TLS_DIRS})
target_compile_definitions(picoos PRIVATE MBEDTLS_CONFIG_FILE="ssh_mbedtls.h" TF_PSA_CRYPTO_CONFIG_FILE="ssh_mbedtls.h"
    MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS= CYW43_CHIPSET_FIRMWARE_INCLUDE_FILE="wifi_fw.h")
target_link_options(picoos PRIVATE -Wl,--section-start=.wifi_fw=0x100C0000) # one copy for all programs, wifi_fw.h
set_source_files_properties(${OURS} PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror;-Wframe-larger-than=1024;-Wno-format-truncation")
# small for every file, the SDK's too; fast only for those hot.txt names (a source's own option comes last, so it wins)
file(STRINGS ${CMAKE_CURRENT_LIST_DIR}/hot.txt HOT REGEX "^[^#]")
foreach(line ${HOT})
    separate_arguments(line UNIX_COMMAND "${line}")
    list(GET line 0 name)
    list(GET line 1 level)
    if(name STREQUAL "*")
        target_compile_options(picoos PRIVATE ${level})
    else()
        set(files ${OURS} ${THEIRS})
        list(FILTER files INCLUDE REGEX "/${name}$")
        if(NOT files)
            message(FATAL_ERROR "hot.txt: no source file ${name}")
        endif()
        set_property(SOURCE ${files} APPEND PROPERTY COMPILE_OPTIONS ${level})
    endif()
endforeach()
# packets that come in take memory of their own size from the heap (net_packet_in() in plat_pico.c)
set_property(SOURCE $ENV{PICO_SDK_PATH}/lib/cyw43-driver/src/cyw43_lwip.c APPEND PROPERTY COMPILE_DEFINITIONS pbuf_alloc=net_packet_in)
target_include_directories(picoos BEFORE PRIVATE ${CMAKE_CURRENT_LIST_DIR}) # cyw43_btfw_43439.h, before the SDK's own
target_include_directories(picoos PRIVATE ${CMAKE_CURRENT_LIST_DIR} $ENV{PICO_SDK_PATH}/lib/cyw43-driver/firmware) # lwipopts.h, wifi_fw.h
target_compile_definitions(picoos PRIVATE
    PICO_FLASH_BANK_STORAGE_OFFSET=0x30C000 # the paired keyboard, 8 KB (src/layout.h)
    PICO_MALLOC_PANIC=0              # a full heap is an error message, not a crash
    PICO_STACK_SIZE=0x1000           # all of scratch Y
    PICO_CORE1_STACK_SIZE=0          # an app brings core 1's stack (core.h)
    PICO_USE_MALLOC_MUTEX=0          # pico_multicore turns it on; the radio's interrupt would wait for it for ever
    )  # flash writes and core 1: get_flash_safety_helper() in plat_pico.c
target_link_libraries(picoos pico_stdlib pico_flash pico_rand hardware_watchdog hardware_pwm pico_aon_timer hardware_dma hardware_spi hardware_flash hardware_clocks
    pico_cyw43_arch_lwip_threadsafe_background pico_btstack_classic pico_btstack_cyw43
    pico_btstack_sbc_encoder pico_btstack_sbc_decoder pico_multicore) # sound.c: an app plays to headphones; multicore: the video's second core
# What an app may borrow (core.h's lend) stands in one piece of .bss, so it is zeroed at boot like the rest
file(READ $ENV{PICO_SDK_PATH}/src/rp2_common/pico_crt0/rp2350/memmap_default.ld MAIN_LD)
set(BSS_ALL "*(SORT_BY_ALIGNMENT(SORT_BY_NAME(.bss*)))")
string(FIND "${MAIN_LD}" "${BSS_ALL}" found)
if(found EQUAL -1)
    message(FATAL_ERROR "memmap_default.ld changed: no place for the lent memory")
endif()
string(REPLACE "${BSS_ALL}" ". = ALIGN(8);
        __lend_start__ = .;
        */nl.c.o(.bss*) */lang.c.o(.bss*) */find.c.o(.bss*) */ssh.c.o(.bss*) */pipe.c.o(.bss*) */plat_pico.c.o(.bss.note)
        . = ALIGN(8);
        __lend_end__ = .;
        ${BSS_ALL}" MAIN_LD "${MAIN_LD}")
file(WRITE ${CMAKE_BINARY_DIR}/picoos.ld "${MAIN_LD}")
pico_set_linker_script(picoos ${CMAKE_BINARY_DIR}/picoos.ld)
pico_enable_stdio_usb(picoos 1)
pico_enable_stdio_uart(picoos 0)
pico_add_extra_outputs(picoos)

# stage0 (stage0.c) has the first 4 KB of flash and picoos starts right behind it (src/swap.h)
file(WRITE ${CMAKE_BINARY_DIR}/pico_flash_region.ld "FLASH(rx) : ORIGIN = 0x10001000, LENGTH = 4092k\n")
file(READ $ENV{PICO_SDK_PATH}/src/rp2_common/pico_crt0/rp2350/memmap_copy_to_ram.ld LD)
string(REPLACE "INCLUDE \"pico_flash_region.ld\"" "FLASH(rx) : ORIGIN = 0x10000000, LENGTH = 4k" LD "${LD}")
file(WRITE ${CMAKE_BINARY_DIR}/stage0.ld "${LD}")
add_executable(stage0 stage0.c ${SRC}/swap.c)
target_include_directories(stage0 PRIVATE ${SRC})
target_compile_options(stage0 PRIVATE -Os -Wall -Wextra -Werror)
pico_set_binary_type(stage0 copy_to_ram)
pico_set_linker_script(stage0 ${CMAKE_BINARY_DIR}/stage0.ld)
pico_minimize_runtime(stage0)
# no clock setup: the chip goes on to picoos as the boot ROM left it, and 4 KB is not much
# it leaves the clocks to picoos, so it must not wait either for the parts that need them (SPI, USB, ...): that wait never ends
target_compile_definitions(stage0 PRIVATE PICO_RUNTIME_SKIP_INIT_CLOCKS=1 PICO_RUNTIME_SKIP_INIT_POST_CLOCK_RESETS=1
    PICO_HEAP_SIZE=0 PICO_NO_BINARY_INFO=1)
target_link_libraries(stage0 pico_stdlib hardware_flash)
pico_enable_stdio_usb(stage0 0)
pico_enable_stdio_uart(stage0 0)
pico_add_extra_outputs(stage0)
