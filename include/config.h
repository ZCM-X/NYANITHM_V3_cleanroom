#ifndef NYAN_CONFIG_H
#define NYAN_CONFIG_H

#include <stdbool.h>
#include <stdint.h>

/* 128 字节配置块布局(与协议观测一致), 存储时按槽轮转写入 flash. */

#define CONFIG_MAGIC            0x88u
#define CONFIG_VERSION          0x04u
#define CONFIG_HW_VERSION       0x05u
#define CONFIG_SIZE             128u
/* 保留区里放按键映射时用的标记(offset 36). 没有这个标记的老配置按默认键位走. */
#define CONFIG_KEYMAP_MAGIC     0x4Bu

/* cfg0 功能位 */
#define CFG0_GAP_DIM            0x02u   /* 缝隙降亮 */
#define CFG0_DYNAMIC_LIGHT      0x04u   /* Windows 动态光 */

/* cfg1 功能位 */
#define CFG1_TOUCH_KEYBOARD     0x01u   /* 触摸当键盘 */
#define CFG1_AIR_KEYBOARD       0x02u   /* AIR 当键盘 */
#define CFG1_REVERSE_TOUCH      0x04u   /* 触摸方向左右翻转 */
#define CFG1_ENABLE_IIR         0x08u   /* 触摸 IIR 滤波(官方位, 暂未实现) */
#define CFG1_ENABLE_MERGE_GAP   0x10u   /* 拍缝优化(官方算法) */

/* control mode */
#define MODE_CHUNITHM           0u
#define MODE_4K                 1u
#define MODE_6K                 2u

/* 128 字节配置块布局(对齐官方 v3):
 *   [0]magic [1]cfgVer [2]hwVer [3]cfg0 [4]cfg1 [5]cfg2 [6]cfg3 [7]mode
 *   [8..9]airMax  [10..11]airMin
 *   [12..23] heightOffset[6]
 *   [24]lightLimit [25]latency
 *   [26..57] threshold[32]  [58]threshold_mg   ← 官方字段
 *   [59..126] reserved[68]  ← 按键映射放在这里: 59..62 key4, 63..68 key6,
 *                               69..100 key_chuni, 101..106 key_air, 107 标记 0x4B
 *   [127]xor */
typedef struct {
    uint8_t  cfg0;
    uint8_t  cfg1;
    uint8_t  cfg2;
    uint8_t  cfg3;
    uint8_t  mode;
    uint16_t air_max;        /* mm, 对应 UI 的 airHigh */
    uint16_t air_min;        /* mm, 对应 UI 的 airLow  */
    int16_t  height_offset[6];
    uint8_t  light_limit;
    uint8_t  latency;
    uint8_t  threshold[32];  /* 每通道阈值(官方 26..57), 判定时从 value 里减掉 */
    uint8_t  threshold_mg;   /* 拍缝合并阈值(官方 58) */
    /* 4K / 6K / CHUNITHM 32 路 / AIR 的键盘输出键位(HID Keyboard usage, 0 = 用默认值).
     * 存在保留区 59..106, 标记在 107 (旧版 26..74 + 36 标记的配置会读时迁移). */
    uint8_t  key4[4];
    uint8_t  key6[6];
    uint8_t  key_chuni[32];
    uint8_t  key_air[6];
    uint8_t  cfg_ver;        /* 读进来的原始 cfgVer, 存回时原样写出去 */
} nyan_config_t;

void config_init(void);

const nyan_config_t *config_get(void);

/* 0xB3: 打包当前配置为 128 字节 */
void config_read_raw(uint8_t out[CONFIG_SIZE]);

/* 0xB6: 校验并采用主机下发的 128 字节配置 */
bool config_apply_raw(const uint8_t in[CONFIG_SIZE]);

/* 0xB4 / 0xB5 */
void config_save(void);
void config_reset(void);

#endif
