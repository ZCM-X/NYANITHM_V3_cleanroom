/* touch.h —— 触摸板对外接口 (优化版)
 *
 * 与旧固件保持兼容的部分(commands.c / modes.c 不用改就能编):
 *   touch_init / touch_update / touch_reset
 *   touch_data[32]      0xB1 上报, 0..255, 与旧固件同口径
 *   touch_instant() / touch_strength() / touch_active()
 *   touch_backpalm_scope() / touch_debug_raw()   (0xBB 仍是 raw+baseline 128 字节)
 *
 * 新增:
 *   touch_emit()     最终按键状态(迟滞 + 保持 + 邻域桥接), 游戏判定请用这个
 *   touch_stats()    帧率/超时/极性, 0xBD 调试用
 */
#ifndef NYAN_TOUCH_H
#define NYAN_TOUCH_H

#include <stdbool.h>
#include <stdint.h>

void touch_init(void);
void touch_update(void);
void touch_reset(void);


/* 这一帧的滤波值(0xB1 上报用, 0..255) */
extern uint8_t touch_data[32];

/* 旧接口保留: 现在两个都等价于 touch_emit(帧锁 + 迟滞后的判定) */
bool touch_instant(uint8_t channel);
bool touch_active(uint8_t channel);

/* 最终按键状态 —— 游戏/键码判定请用这个 */
bool touch_emit(uint8_t channel);

/* 平滑强度(6K 鼠标坐标用, 0..255) */
uint16_t touch_strength(uint8_t channel);

/* 背面手掌抑制范围: bit=1 的通道允许被隐藏, 默认全部.
 * 6K 模式下上排是鼠标摇杆, 应传 0xAAAAAAAA 只允许隐藏下排键通道. */
void touch_backpalm_scope(uint32_t mask);

/* 调试(0xBB): 32 路原始值 + 32 路基线(各 16bit 小端), 共 128 字节 */
void touch_debug_raw(uint8_t out[128]);

/* 调试(0xBF): 32 路漂移量(base - 标定基线), int16 小端, 共 64 字节 */
void touch_debug_drift(uint8_t out[64]);

typedef struct {
    uint32_t frames;      /* 已评估帧数 */
    uint16_t dt_ms;       /* 最近一帧间隔 */
    uint32_t timeouts;    /* 收不满一帧被迫超时评估的次数 */
    uint8_t  polarity;    /* 0 = 触摸时 raw 变大, 1 = 变小 */
    uint8_t  drift_max;   /* 32 路里最大 |base - base_init| / 32, 饱和 255 */
} touch_stats_t;

touch_stats_t touch_stats(void);

#endif
