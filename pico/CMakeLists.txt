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
         ${SRC}/console.c ${SRC}/lcd.c ${SRC}/flashfs.c ${SRC}/net.c ${SRC}/ssh.c ${NL}/src/nl.c ${SRC}/plat_pico.c ${SRC}/core.c ${SRC}/clock.c ${SRC}/lang.c ${SRC}/web.c ${SRC}/http.c ${SRC}/pipe.c ${SRC}/ask.c ${SRC}/link.c ${SRC}/roots.c ${SRC}/mail.c ${SRC}/tg.c ${SRC}/inflate.c ${SRC}/find.c ${SRC}/hints.c ${SRC}/hidkeys.c ${SRC}/bt_pico.c ${SRC}/share.c)
# the parts of mbedTLS that ssh and web need (their warnings are not ours)
set(TLS $ENV{PICO_MBEDTLS_PATH}/library)
set(THEIRS ${TLS}/aes.c ${TLS}/bignum.c ${TLS}/bignum_core.c ${TLS}/constant_time.c ${TLS}/ecp.c ${TLS}/ecp_curves.c
    ${TLS}/ecdsa.c ${TLS}/sha256.c ${TLS}/asn1parse.c ${TLS}/asn1write.c ${TLS}/platform.c ${TLS}/platform_util.c)
foreach(f ssl_tls ssl_client ssl_msg ssl_ciphersuites ssl_tls12_client ssl_debug_helpers_generated x509 x509_crt pk pk_wrap pk_ecc pkparse oid rsa rsa_alt_helpers ecdh md sha1 sha512 cipher cipher_wrap gcm)
    list(APPEND THEIRS ${TLS}/${f}.c)
endforeach()
# tinycue (Apache-2.0, generated model): the ARM compiler warns about a path the Mac build proves unreachable
set(THEIRS ${THEIRS} ${NL}/src/tinycue.c ${NL}/src/model_data.c)
add_executable(picoos ${OURS} ${THEIRS})
target_include_directories(picoos PRIVATE ${SRC} ${NL}/src $ENV{PICO_MBEDTLS_PATH}/include)
target_compile_definitions(picoos PRIVATE MBEDTLS_CONFIG_FILE="ssh_mbedtls.h" CYW43_CHIPSET_FIRMWARE_INCLUDE_FILE="wifi_fw.h")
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
target_include_directories(picoos PRIVATE ${CMAKE_CURRENT_LIST_DIR} $ENV{PICO_SDK_PATH}/lib/cyw43-driver/firmware) # lwipopts.h, wifi_fw.h
target_compile_definitions(picoos PRIVATE
    PICO_FLASH_BANK_STORAGE_OFFSET=0x30C000 # the paired keyboard, 8 KB (src/layout.h)
    PICO_MALLOC_PANIC=0              # a full heap is an error message, not a crash
    PICO_STACK_SIZE=0x1000           # all of scratch Y
    PICO_FLASH_ASSUME_CORE1_SAFE=1)  # core 1 is not used
target_link_libraries(picoos pico_stdlib pico_flash pico_rand hardware_watchdog hardware_pwm pico_aon_timer hardware_dma hardware_spi hardware_flash hardware_clocks
    pico_cyw43_arch_lwip_threadsafe_background pico_btstack_classic pico_btstack_cyw43)
pico_enable_stdio_usb(picoos 1)
pico_enable_stdio_uart(picoos 0)
pico_add_extra_outputs(picoos)
