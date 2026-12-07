#ifndef NYAN_VL53L0X_H
#define NYAN_VL53L0X_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t address;
    uint8_t stop_variable;   /* 每片独立(旧驱动为类成员), init 时从 0x91 读出 */
} vl53_t;

void vl53_bus_init(void);

/* PCA954X 通道选择(0x70, 写 1<<channel) */
bool vl53_mux_select(unsigned channel);

/* 六路传感器上场: 逐路切换 → 型号校验 → 标准初始化 */
bool vl53_init(vl53_t *dev, uint32_t budget_us);
bool vl53_model_ok(const vl53_t *dev);

/* 测距时间预算(微秒, 最小 20000): 越短刷新越快、噪声越大 */
bool vl53_set_timing_budget(vl53_t *dev, uint32_t budget_us);

/* 连续测距(back-to-back)启动/停止 与 非阻塞读取 */
bool vl53_start_continuous(vl53_t *dev);
void vl53_stop_continuous(vl53_t *dev);
bool vl53_read_if_ready(vl53_t *dev, uint16_t *range_mm);

#endif
