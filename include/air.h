#ifndef NYAN_AIR_H
#define NYAN_AIR_H

#include <stdbool.h>
#include <stdint.h>

void air_init(void);
void air_update(void);

uint8_t air_bitmap(void);

/* 0xBA 调试用 */
extern uint16_t air_raw[6];      /* 最近一次原始读数 */
extern int16_t air_height[6];    /* 中值+偏移后的高度, 30000 = 没有手 */
extern int16_t air_merged;       /* 多路合并后的单一高度 */
extern bool air_keys[6];         /* 最终 air 输出(游戏阶梯) */

#endif
