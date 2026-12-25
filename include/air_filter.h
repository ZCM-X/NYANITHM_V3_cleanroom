/* air_filter.h —— AIR 阶梯判定核心 (可移植, 不依赖 Pico SDK)
 *
 * 输入: 6 路高度(mm, 已含每路偏移; 30000 = 没看到手)
 * 输出: 0..10 档位 + 6 位键遮罩(官方 6 束阶梯)
 *
 * 为什么单独拆出来: 隔空触发的根因全在这个判定里, 而判定不该跟 I2C 绑在一起.
 */
#ifndef NYAN_AIR_FILTER_H
#define NYAN_AIR_FILTER_H

#include <stdbool.h>
#include <stdint.h>

#include "nyan_tune.h"

#define AF_SENSORS   6
#define AF_INVALID   30000
#define AF_STEPS     11

typedef struct {
    /* 每路 3 帧中值 */
    int16_t  hist[AF_SENSORS][NYAN_AIR_MEDIAN_N];
    uint8_t  hn[AF_SENSORS];
    uint8_t  hp[AF_SENSORS];

    /* 判定带迟滞 */
    uint8_t  in_band[AF_SENSORS];
    uint16_t band_cnt[AF_SENSORS];

    /* 死读数(反光/遮挡物)识别 */
    int16_t  stuck_ref[AF_SENSORS];
    uint32_t stuck_since[AF_SENSORS];
    uint8_t  stuck[AF_SENSORS];

    int16_t  h[AF_SENSORS];      /* 中值后的高度 */

    /* 合并与档位 */
    int16_t  merged;
    uint32_t merged_seq;
    uint8_t  gate_cnt;
    int8_t   step;
    int8_t   pend_step;
    uint8_t  pend_cnt;
    uint32_t lost_ms;

    uint32_t frames;
} af_t;

void af_reset(af_t *af);

/* 每个判定周期的判定. band_lo/band_hi 由 air.c 按配置算好传进来,
 * air_min/dh 用来把高度映射到官方阶梯.
 * fresh_mask: bit i = 这一路本期真的收到了新样本(中值只按新样本推进, 不按 tick) */
void af_update(af_t *af, const int16_t h_in[AF_SENSORS], uint8_t fresh_mask,
               int16_t band_lo, int16_t band_hi,
               int16_t air_min, int16_t dh,
               int32_t frame_ms, uint32_t now_ms);

int8_t  af_step(const af_t *af);
uint8_t af_mask(const af_t *af);
int16_t af_merged(const af_t *af);

#endif
