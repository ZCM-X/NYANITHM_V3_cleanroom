#ifndef NYAN_MODES_H
#define NYAN_MODES_H

#include <stdbool.h>
#include <stdint.h>

void modes_init(void);
void modes_update(void);

/* 0xB9: 配置模式跑马灯 */
void modes_marquee(bool on);
bool modes_marquee_active(void);

/* 0xB2: 主机下发的 96 字节灯效 (B,R,G 顺序) */
void modes_host_payload(const uint8_t payload[96]);

/* 6K 鼠标左右键状态(供灯效) */
bool modes_mouse_left(void);
bool modes_mouse_right(void);

#endif
