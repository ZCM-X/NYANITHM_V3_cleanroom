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

# A 版(默认): 0xB1 送判定后的 0/128
# B 版: -DNYAN_CDC_ANALOG=ON -> 送模拟强度 + 40 门限(照常见做法 口径), 用于对比测试
option(NYAN_CDC_ANALOG "0xB1 送模拟强度(相邻口径)而不是 0/128" OFF)
if(NYAN_CDC_ANALOG)
    target_compile_definitions(nyanithm_v3 PRIVATE NYAN_CDC_BINARY=0)
    set_property(TARGET nyanithm_v3 PROPERTY OUTPUT_NAME "nyanithm_v3_B_analog")
endif()

# flick 加强档: -DNYAN_FLICK_BOOST=ON -> 滑动跟随放松一档(起手 26->20, 相邻比 2/3->3/4)
option(NYAN_FLICK_BOOST "滑动跟随放松一档, 治快速甩动" OFF)
if(NYAN_FLICK_BOOST)
    target_compile_definitions(nyanithm_v3 PRIVATE NYAN_FLICK_BOOST=1)
    set_property(TARGET nyanithm_v3 PROPERTY OUTPUT_NAME "nyanithm_v3_A_flick")
endif()

# 混合口径(推荐): -DNYAN_CDC_HYBRID=ON -> 按下报真实强度(带 96 活底), 松开报 0
option(NYAN_CDC_HYBRID "0xB1 报真实强度+活底(手感自然, 判定仍在固件)" OFF)
if(NYAN_CDC_HYBRID)
    target_compile_definitions(nyanithm_v3 PRIVATE NYAN_CDC_HYBRID=1)
    set_property(TARGET nyanithm_v3 PROPERTY OUTPUT_NAME "nyanithm_v3_hybrid")
endif()

# 纯真实值: 按下报真实强度, 不加活底(96 那层去掉)
option(NYAN_CDC_NOFLOOR "活底设 0, 按下就报真实强度" OFF)
if(NYAN_CDC_NOFLOOR)
    target_compile_definitions(nyanithm_v3 PRIVATE NYAN_CDC_HYBRID=1 NYAN_CDC_FLOOR=0)
    set_property(TARGET nyanithm_v3 PROPERTY OUTPUT_NAME "nyanithm_v3_real")
endif()

# 最跟手变体: -DNYAN_FAST_RAW=ON -> 不做中值(NYAN_MEDIAN_N=1), 等于原版那种"立刻反应"
option(NYAN_FAST_RAW "不做中值, 最跟手" OFF)
if(NYAN_FAST_RAW)
    target_compile_definitions(nyanithm_v3 PRIVATE NYAN_MEDIAN_N=1)
    set_property(TARGET nyanithm_v3 PROPERTY OUTPUT_NAME "nyanithm_v3_fast")
endif()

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
