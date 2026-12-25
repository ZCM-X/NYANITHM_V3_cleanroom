/* air_filter.c —— AIR 阶梯判定
 *
 * 旧固件为什么隔空触发:
 *   1) AIR_MEDIAN_N = 1, 等于完全不过滤, 单帧毛刺(TOF 回声串扰/亚克力反光)直接进判定;
 *   2) AIR_MERGE_MIN_VALID = 1, 一路有效就成立 —— 一颗传感器被相邻激光串扰打出
 *      一个 100mm 的假读数, 手根本没抬就直接出一档.
 * 这里改成: 每路 3 帧中值 -> 判定带迟滞 -> 至少 2 路互相印证(或单路连续稳定
 * 3 帧) -> 有效路必须连续相邻(六束是竖着叠在同一位置上, 真手挡出来的一定是
 * 连续一段) -> 死读数识别(某路 60 秒不变 = 反光物, 不参与).
 */
#include "air_filter.h"

#include <string.h>

/* 官方 6 束 -> 高度阶梯(游戏本体判定表) */
static const int16_t kGameH[AF_STEPS] = {
    75, 95, 110, 120, 130, 140, 150, 160, 170, 185, 205
};
static const uint8_t kGameMask[AF_STEPS] = {
    0x01u, 0x03u, 0x02u, 0x06u, 0x04u, 0x0Cu, 0x08u, 0x18u, 0x10u, 0x30u, 0x20u
};

void af_reset(af_t *af)
{
    memset(af, 0, sizeof(*af));
    af->step = -1;
    af->pend_step = -1;
    af->merged = AF_INVALID;
    for (unsigned i = 0; i < AF_SENSORS; ++i) {
        af->h[i] = AF_INVALID;
        af->stuck_ref[i] = AF_INVALID;
        for (unsigned k = 0; k < NYAN_AIR_MEDIAN_N; ++k) {
            af->hist[i][k] = AF_INVALID;
        }
    }
}

static int16_t median_i16(const int16_t *src, unsigned n)
{
    /* 注意: 必须拷贝到临时数组再排序, 环缓冲的顺序不能动 */
    int16_t v[NYAN_AIR_MEDIAN_N];
    if (n == 0u) {
        return AF_INVALID;
    }
    if (n > NYAN_AIR_MEDIAN_N) {
        n = NYAN_AIR_MEDIAN_N;
    }
    for (unsigned i = 0; i < n; ++i) {
        v[i] = src[i];
    }
    for (unsigned i = 1; i < n; ++i) {
        int16_t key = v[i];
        unsigned j = i;
        while (j > 0u && v[j - 1u] > key) {
            v[j] = v[j - 1u];
            --j;
        }
        v[j] = key;
    }
    return v[n / 2u];
}

static int8_t nearest_step(int16_t target)
{
    int8_t best = 0;
    int32_t best_diff = 0x7FFFFFFF;
    for (int i = 0; i < AF_STEPS; ++i) {
        int32_t diff = (int32_t)kGameH[i] - (int32_t)target;
        if (diff < 0) {
            diff = -diff;
        }
        if (diff < best_diff) {
            best_diff = diff;
            best = (int8_t)i;
        }
    }
    return best;
}

void af_update(af_t *af, const int16_t h_in[AF_SENSORS], uint8_t fresh_mask,
               int16_t band_lo, int16_t band_hi,
               int16_t air_min, int16_t dh,
               int32_t frame_ms, uint32_t now_ms)
{
    af->frames++;

    /* ---- 1. 每路 3 帧(3 个样本)中值 + 死读数识别 ---- */
    for (unsigned i = 0; i < AF_SENSORS; ++i) {
        int16_t v = h_in[i];
        if (v <= 0) {
            v = AF_INVALID;
        }
        /* 中值只按"真的来了新样本"推进: 传感器 20ms 出一个数, 判定 tick 更快,
         * 按 tick 推进等于把同一个数塞三遍, 中值就失效了. */
        if ((fresh_mask & (uint8_t)(1u << i)) != 0u) {
            af->hist[i][af->hp[i]] = v;
            af->hp[i] = (uint8_t)((af->hp[i] + 1u) % NYAN_AIR_MEDIAN_N);
            if (af->hn[i] < NYAN_AIR_MEDIAN_N) {
                af->hn[i]++;
            }
        }
        int16_t med = (af->hn[i] == 0u) ? (int16_t)AF_INVALID
                                        : median_i16(af->hist[i], af->hn[i]);
        af->h[i] = med;

        /* 60 秒读数不动 = 反光物/遮挡, 不参与判定; 一旦动了超过 RESET_MM 立刻恢复 */
        int16_t ref = af->stuck_ref[i];
        int32_t dev = (int32_t)med - (int32_t)ref;
        if (dev < 0) {
            dev = -dev;
        }
        if (af->stuck[i]) {
            if (dev > NYAN_AIR_STUCK_RESET_MM) {
                af->stuck[i] = 0u;
                af->stuck_ref[i] = med;
                af->stuck_since[i] = now_ms;
            }
        } else if (dev > NYAN_AIR_STUCK_MM) {
            af->stuck_ref[i] = med;
            af->stuck_since[i] = now_ms;
        } else if (af->stuck_since[i] != 0u &&
                   (now_ms - af->stuck_since[i]) >= NYAN_AIR_STUCK_MS) {
            af->stuck[i] = 1u;
        }
    }

    /* ---- 2. 判定带(带迟滞) ---- */
    for (unsigned i = 0; i < AF_SENSORS; ++i) {
        int16_t v = af->h[i];
        bool inside = (v >= band_lo && v <= band_hi);
        bool still = (v >= (int16_t)(band_lo - NYAN_AIR_BAND_HYST_MM) &&
                      v <= (int16_t)(band_hi + NYAN_AIR_BAND_HYST_MM));
        if (inside) {
            if (!af->in_band[i]) {
                af->band_cnt[i] = 0u;
            }
            af->in_band[i] = 1u;
        } else if (!(af->in_band[i] && still)) {
            af->in_band[i] = 0u;
            af->band_cnt[i] = 0u;
        }
        if (af->in_band[i] && af->band_cnt[i] < 0xFFFFu) {
            af->band_cnt[i]++;
        }
    }

    /* ---- 3. 连续段 + 互相印证 ---- */
    int16_t merged = AF_INVALID;
    {
        unsigned best_len = 0u, best_end = 0u, run = 0u;
        for (unsigned i = 0; i < AF_SENSORS; ++i) {
            bool ok = af->in_band[i] && !af->stuck[i];
            if (!ok) {
                run = 0u;
                continue;
            }
            if (++run > best_len) {
                best_len = run;
                best_end = i;
            }
        }
        if (best_len > 0u) {
            unsigned lo = best_end + 1u - best_len;
            int16_t top = AF_INVALID;
            for (unsigned i = lo; i <= best_end; ++i) {
                if (af->h[i] > top) {
                    top = af->h[i];
                }
            }
            bool ok;
            if (best_len >= NYAN_AIR_MIN_VALID) {
                ok = true;
            } else {
                /* 只认到一路: 必须自己连续稳定够多帧才算(单帧毛刺进不来) */
                ok = (af->band_cnt[best_end] >= NYAN_AIR_SINGLE_STABLE);
            }
            if (ok) {
                merged = top;
            }
        }
    }

    /* ---- 4. 跳变门限: 大跳要连续两帧才跟 ---- */
    if (merged >= AF_INVALID) {
        af->merged = AF_INVALID;
        af->gate_cnt = 0u;
    } else if (af->merged >= AF_INVALID) {
        af->merged = merged;
        af->gate_cnt = 0u;
    } else {
        int32_t diff = (int32_t)merged - (int32_t)af->merged;
        if (diff < 0) {
            diff = -diff;
        }
        if (diff <= NYAN_AIR_GATE_MM) {
            af->merged = merged;
            af->gate_cnt = 0u;
        } else if (++af->gate_cnt >= 2u) {
            af->merged = merged;
            af->gate_cnt = 0u;
        }
    }

    /* ---- 5. 高度 -> 官方阶梯档位 ---- */
    int16_t h = af->merged;
    bool valid = (h > 0 && h < AF_INVALID);
    if (valid) {
        int16_t span = (dh > 0) ? dh : 1;
        int32_t rel = (int32_t)h - (int32_t)air_min;
        if (rel < 0) {
            rel = 0;
        }
        int32_t band = rel / span;
        int32_t target;
        if (band >= 5) {
            target = kGameH[AF_STEPS - 1];
        } else {
            int32_t frac = rel - band * span;
            int32_t low = kGameH[band * 2];
            int32_t high = kGameH[band * 2 + 2];
            target = low + (high - low) * frac / span;
        }

        int8_t want;
        if (af->step < 0) {
            want = nearest_step((int16_t)target);
        } else {
            /* 带迟滞地往上/往下走: 越过两档中点再加 HYST 才动, 不抖 */
            want = af->step;
            while (want < AF_STEPS - 1 &&
                   (int32_t)target > (int32_t)kGameH[want] + NYAN_AIR_GAME_HYST +
                                         ((int32_t)kGameH[want + 1] - kGameH[want]) / 2) {
                want++;
            }
            while (want > 0 &&
                   (int32_t)target < (int32_t)kGameH[want] - NYAN_AIR_GAME_HYST -
                                         ((int32_t)kGameH[want] - kGameH[want - 1]) / 2) {
                want--;
            }
        }

        if (af->step < 0) {
            af->step = want;
            af->pend_cnt = 0u;
        } else if (want != af->step) {
            int8_t delta = (int8_t)(want - af->step);
            int8_t mag = (delta < 0) ? (int8_t)-delta : delta;
            if (mag > (int8_t)NYAN_AIR_MAX_STEP) {
                mag = (int8_t)NYAN_AIR_MAX_STEP;
            }
            if (mag <= 1) {
                af->step = (int8_t)(af->step + ((delta < 0) ? -mag : mag));
                af->pend_cnt = 0u;
            } else if (++af->pend_cnt >= 2u) {
                /* 一帧窜好几档(手甩一下)不允许, 连续两帧才认 */
                af->step = (int8_t)(af->step + ((delta < 0) ? -mag : mag));
                af->pend_cnt = 0u;
            }
        } else {
            af->pend_cnt = 0u;
        }
        af->lost_ms = 0u;
    } else if (af->step >= 0) {
        /* 掉帧保持: 手经过两束交界时会有那么一两帧谁都读不到,
         * 旧固件 25ms 就松, 这一档就断了; 这里给到 45ms. */
        af->lost_ms += (frame_ms > 0) ? (uint32_t)frame_ms : 15u;
        if (af->lost_ms >= NYAN_AIR_RELEASE_MS) {
            af->step = -1;
            af->pend_cnt = 0u;
            af->lost_ms = 0u;
        }
    }
}

int8_t af_step(const af_t *af)
{
    return af->step;
}

uint8_t af_mask(const af_t *af)
{
    return (af->step >= 0 && af->step < AF_STEPS) ? kGameMask[af->step] : 0u;
}

int16_t af_merged(const af_t *af)
{
    return af->merged;
}
