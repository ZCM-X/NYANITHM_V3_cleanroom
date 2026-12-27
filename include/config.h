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

/* control mode */
#define MODE_CHUNITHM           0u
#define MODE_4K                 1u
#define MODE_6K                 2u

/* 128 字节配置块布局(v3, 按出厂行为):
 *   [0]magic [1]cfgVer [2]hwVer [3]cfg0 [4]cfg1 [5]cfg2 [6]cfg3 [7]mode
 *   [8..9]airMax  [10..11]airMin
 *   [12..23] heightOffset[6]   ← v3 是 6 个(出厂配置 #12/#14/#16/#18/#20 之后还有 #22)
 *   [24]lightLimit [25]latency [26..126]reserved [127]xor
 * 注意: v2 是 5 个偏移 + 亮度@22, 两者不同! 之前照 v2 改过一次,
 * 结果亮度读成 heightOffset[5] 的低字节 -> 灯全灭且调不回来. */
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
    /* 4K / 6K / CHUNITHM 32 路 / AIR 的键盘输出键位(HID Keyboard usage, 0 = 用默认值).
     * 存在保留区: 26..29 key4, 30..35 key6, 36 标记 0x4B, 37..68 key_chuni, 69..74 key_air.
     * 配置面板里可视化改. */
    uint8_t  key4[4];
    uint8_t  key6[6];
    uint8_t  key_chuni[32];
    uint8_t  key_air[6];
    /* 触摸悬停(扣桌)校准偏移: 每路一个 8bit, 单位 = 8 计数 (0..254 → 0..2032).
     * 存在保留区 75..106. 判定时从差值里扣掉, 等于把触发点从"靠近"推近到"贴上",
     * 但不改 1472 计数这个相对判定门限(音符不丢). 0 = 不校准(原行为). */
    uint8_t  hover_off[32];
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
