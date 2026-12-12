cmake_minimum_required(VERSION 3.13)

# Pico SDK: -DPICO_SDK_PATH=..., $PICO_SDK_PATH, or lib/pico-sdk
if (NOT DEFINED PICO_SDK_PATH AND NOT DEFINED ENV{PICO_SDK_PATH})
    set(PICO_SDK_PATH ${CMAKE_CURRENT_LIST_DIR}/lib/pico-sdk)
endif()

# FreeRTOS kernel: -DFREERTOS_KERNEL_PATH=..., $FREERTOS_KERNEL_PATH, or lib/freertos
if (NOT DEFINED FREERTOS_KERNEL_PATH)
    if (DEFINED ENV{FREERTOS_KERNEL_PATH})
        set(FREERTOS_KERNEL_PATH $ENV{FREERTOS_KERNEL_PATH})
    else()
        set(FREERTOS_KERNEL_PATH ${CMAKE_CURRENT_LIST_DIR}/lib/freertos)
    endif()
endif()
# Resolve ~ and relative paths, the same way pico_sdk_import.cmake does for the SDK
get_filename_component(FREERTOS_KERNEL_PATH "${FREERTOS_KERNEL_PATH}" REALPATH BASE_DIR "${CMAKE_BINARY_DIR}")

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Needs a board with the CYW43 wireless chip: pico_w or pico2_w
set(PICO_BOARD pico_w CACHE STRING "Board type")

include(pico_sdk_import.cmake)

# Pick the FreeRTOS port for the chip; the ports live in a different spot depending on the kernel version
if (PICO_PLATFORM MATCHES "^rp2040")
    set(FREERTOS_PORT_NAME RP2040)
else()
    set(FREERTOS_PORT_NAME RP2350_ARM_NTZ)
endif()
set(FREERTOS_PORT_DIRS
    ${FREERTOS_KERNEL_PATH}/portable/ThirdParty/GCC/${FREERTOS_PORT_NAME}
    ${FREERTOS_KERNEL_PATH}/portable/ThirdParty/Community-Supported-Ports/GCC/${FREERTOS_PORT_NAME}
)
foreach(dir ${FREERTOS_PORT_DIRS})
    if (EXISTS ${dir}/FreeRTOS_Kernel_import.cmake)
        set(FREERTOS_PORT_DIR ${dir})
        break()
    endif()
endforeach()
if (NOT FREERTOS_PORT_DIR)
    message(FATAL_ERROR "No ${FREERTOS_PORT_NAME} port found under FREERTOS_KERNEL_PATH (${FREERTOS_KERNEL_PATH})")
endif()
include(${FREERTOS_PORT_DIR}/FreeRTOS_Kernel_import.cmake)

project(wifi_motor C CXX ASM)

pico_sdk_init()

if (NOT PICO_CYW43_SUPPORTED)
    message(FATAL_ERROR "wifi_motor needs a Pico W (PICO_BOARD=pico_w or pico2_w), got ${PICO_BOARD}")
endif()

# Wi-Fi network the Pico broadcasts. Override with -DAP_SSID=... -DAP_PASSWORD=...
set(AP_SSID     "SmartTrigger" CACHE STRING "Access point network name")
set(AP_PASSWORD "smarttrigger" CACHE STRING "Access point WPA2 password (8+ characters)")
string(LENGTH "${AP_PASSWORD}" AP_PASSWORD_LEN)
if (AP_PASSWORD_LEN LESS 8)
    message(FATAL_ERROR "AP_PASSWORD must be at least 8 characters")
endif()

add_executable(wifi_motor
    src/main.c
    src/stepper.c
    src/web.c
    src/rfid.c
    src/dhcpserver.c
)

# The 10 data chars of the valid tag, e.g. -DRFID_VALID_TAG=BEAD101000 (default is in include/rfid.h)
set(RFID_VALID_TAG "" CACHE STRING "10 hex data chars of the valid RFID tag")
if (RFID_VALID_TAG)
    target_compile_definitions(wifi_motor PRIVATE RFID_VALID_TAG="${RFID_VALID_TAG}")
endif()

# RFID self-test without a card: 0 = off, 1 = internal loopback, 2 = jumper GP0 -> GP1 (see include/rfid.h)
set(RFID_SELFTEST 0 CACHE STRING "RFID self-test mode (0, 1 or 2)")
# 1 = print every byte from the reader and the GP1 line level on the console
set(RFID_DEBUG_STREAM 0 CACHE STRING "RFID raw byte logging (0 or 1)")
target_compile_definitions(wifi_motor PRIVATE
    RFID_SELFTEST=${RFID_SELFTEST}
    RFID_DEBUG_STREAM=${RFID_DEBUG_STREAM}
)

target_include_directories(wifi_motor PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/include
)

target_compile_definitions(wifi_motor PRIVATE
    configNUMBER_OF_CORES=1
    NO_SYS=0                        # lwIP runs in its own FreeRTOS thread
    CYW43_TASK_STACK_SIZE=1024
    AP_SSID=\"${AP_SSID}\"
    AP_PASSWORD=\"${AP_PASSWORD}\"
)

target_link_libraries(wifi_motor PRIVATE
    pico_stdlib
    FreeRTOS-Kernel-Heap4
    pico_cyw43_arch_lwip_sys_freertos
)

pico_set_program_name(wifi_motor "wifi_motor")
pico_set_program_description(wifi_motor "RFID + web page lock/unlock of an SAA1042 stepper, on the Pico W's own Wi-Fi network")

pico_enable_stdio_uart(wifi_motor 1)   # console output on GP4 (UART1 TX) for a USB-UART adapter, set up in main.c
pico_enable_stdio_usb(wifi_motor 1)    # USB serial: prints and commands, and lets picotool reboot into BOOTSEL

pico_add_extra_outputs(wifi_motor)

# `cmake --build build --target flash` loads over USB
find_program(PICOTOOL picotool)
if (PICOTOOL)
    add_custom_target(flash ${PICOTOOL} load -fx $<TARGET_FILE:wifi_motor> DEPENDS wifi_motor)
endif()
