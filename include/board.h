#ifndef NYAN_BOARD_H
#define NYAN_BOARD_H

#include <stdint.h>

/*
 * Nyanithm V3 硬件接口 (全部来自净室观测资料, 非源码):
 *   - 触摸板: UART0, 115200 8N1, 包头 0xBB + 通道号 + 16bit 小端
 *   - AIR:    I2C1 (GPIO6/7), 6x VL53L0X(0x29) 经 PCA954X 通道切换(0x70)
 *   - 灯带:   WS2812, GPIO8 主灯带 31 颗, GPIO16 状态灯 1 颗
 *   - 配置:   flash 末尾区域, 32 个 256 字节槽轮转
 */

#define PIN_I2C_SDA             6u
#define PIN_I2C_SCL             7u
#define PIN_AIR_MUX_RESET       4u      /* PCA954X 复位(低有效脉冲, 旧驱动 pca954x.init) */
#define PIN_TOUCH_TX            14u
#define PIN_TOUCH_RX            13u
#define PIN_LED_MAIN            8u
#define PIN_LED_STATUS          16u

#define LED_COUNT               31u
#define STATUS_LED_COUNT        1u

#define TOUCH_CHANNEL_COUNT     32u
#define TOUCH_UART_BAUD         115200u
#define TOUCH_CALIBRATION_MS    400u

#define AIR_SENSOR_COUNT        6u
#define AIR_MUX_ADDRESS         0x70u
#define AIR_SENSOR_ADDRESS      0x29u

/* 配置存储对齐官方 v3: flash 末尾往前 4 个扇区中的前 2 个扇区(8KB), 32 页 x 256 轮转.
 *  (之前按 v2 写在 0x101FF000/16 页 —— 和官方 v3 不互通; 旧位置的配置上电时读一次迁移.) */
#define CONFIG_FLASH_BASE       0x101FC000u
#define CONFIG_FLASH_OFFSET     (CONFIG_FLASH_BASE - 0x10000000u)
#define CONFIG_SLOT_STRIDE      0x100u
#define CONFIG_SLOT_COUNT       32u
#define CONFIG_FLASH_BYTES      (2u * 0x1000u)   /* 2 个扇区 */
/* 旧版(v2 位置)配置, 只读不写, 用于迁移 */
#define CONFIG_LEGACY_BASE      0x101FF000u
#define CONFIG_LEGACY_OFFSET    (CONFIG_LEGACY_BASE - 0x10000000u)
#define CONFIG_LEGACY_SLOTS     16u

/*
 * 触摸板几何: 16 列, 每列上下两个电极(上排 = 偶数列, 下排 = 奇数列).
 * 第 0 列在最左边, 通道号越大越靠左: 上排 col c = 30-2c, 下排 col c = 31-2c.
 * 6K 六个键各横跨两列: 列 1-2 / 3-4 / 5-6 / 9-10 / 11-12 / 13-14;
 * 列 7-8 是板子中间那条缝, 列 0 和列 15 是两端空闲区(6K 鼠标左右键).
 */
#define TOUCH_COL_COUNT         16u
#define TOUCH6K_GAP_FIRST_COL   7u
#define TOUCH6K_GAP_COLS        2u

static inline uint8_t touch_upper_channel(unsigned col)
{
    return (uint8_t)(30u - 2u * col);
}

static inline uint8_t touch_lower_channel(unsigned col)
{
    return (uint8_t)(31u - 2u * col);
}

#endif
