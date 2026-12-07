#ifndef NYAN_COMMANDS_H
#define NYAN_COMMANDS_H

#include <stdint.h>

void commands_poll(void);

/* 最近一次收到 CDC 数据的时刻(ms): 主机灯效与空闲彩虹互斥用 */
uint32_t commands_last_rx_ms(void);

#endif
