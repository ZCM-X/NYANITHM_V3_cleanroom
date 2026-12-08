cmake_minimum_required(VERSION 3.13)

# Nyanithm V3 净室固件 (独立重写版)
# 只依赖 Pico SDK 与 TinyUSB, 不使用任何原有固件源码.
set(PICO_SDK_PATH "C:/Users/93543/.pico-sdk/sdk/2.2.0" CACHE PATH "Pico SDK path")
include(pico_sdk_import.cmake)

project(nyanithm_v3_cleanroom C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

pico_sdk_init()

add_executable(nyanithm_v3
    src/main.c
    src/config.c
    src/touch.c
    src/touch_logic.c
    src/air.c
    src/vl53l0x.c
    src/leds.c
    src/hid.c
    src/modes.c
    src/lamp.c
    src/commands.c
    src/usb_descriptors.c
)

target_include_directories(nyanithm_v3 PRIVATE include ${CMAKE_CURRENT_LIST_DIR})

# 只有一个固件: 上报口径固定写在 include/nyan_tune.h (模拟强度 + 40 门限).
# 以前那些对比变体(二进制 / 真实值 / 混合 / 最跟手 / flick 加强)全部删除:
# 只发一个固件, 避免测试的人拿错版本, 也免掉"这是哪一版"的沟通成本.

target_link_libraries(nyanithm_v3 PRIVATE
    pico_stdlib
    pico_unique_id
    pico_flash
    hardware_flash
    hardware_irq
    hardware_uart
    hardware_i2c
    hardware_pio
    tinyusb_device
    tinyusb_board
)

pico_enable_stdio_usb(nyanithm_v3 0)
pico_enable_stdio_uart(nyanithm_v3 0)
pico_add_extra_outputs(nyanithm_v3)

target_compile_options(nyanithm_v3 PRIVATE -Wall -Wextra -Wno-unused-parameter)
