/* touch_logic.h —— 触摸判定层(重写版 v2)
 *
 * 设计目标(按优先级):
 *   1) 一次 1 样本的 tap 必须判到, 而且上报值必须看得见      <- 之前的 3 样本中值把这条废了
 *   2) flick 要跟手: 起手零延迟, 位置当帧跳过去(交接)
 *   3) 滑条不能断: 交界用桥接/跟随兜住
 *   4) 环境事件(手在板上方/背面、整板共模跳变)不能变成按键
 *   5) 不能粘键: 迟滞带/长时间按住都有硬兜底
 *   6) 打久不漂: 基线跟热漂, 量程上下限一起平移
 *
 * 只有一个时间滤波器: 峰值保持(level)。它在报出去的那条路上, 不在判定路径上,
 * 所以起手是零延迟; 判定用的是当帧瞬时强度 value。
 *
 * 判定链(每帧一次, 因为共模统计需要 32 路同时刻):
 *   raw -> 减基线 -> 减噪声 -> 归一化 value
 *        -> 状态机(起手/桥接/跟随/交接/松手)
 *        -> 基线跟随 + 环境帧否决 + 背面手掌
 *        -> level = max(value, level/2)   (上报用)
 */
#ifndef NYAN_TOUCH_LOGIC_H
#define NYAN_TOUCH_LOGIC_H

#include <stdbool.h>
#include <stdint.h>

#define TL_CH   32u
#define TL_COL  (TL_CH / 2u)

/* 极性: 触摸时 raw 变大(UP) 还是变小(DOWN) */
#define NYAN_POLARITY_UP    0u
#define NYAN_POLARITY_DOWN  1u

typedef struct {
    /* ---- 输入侧(IRQ 写) ---- */
    uint16_t raw[TL_CH];
    volatile uint32_t fresh;      /* bit = 本帧已收到的通道 */
    uint32_t last_any_ms;

    /* ---- 校准 ---- */
    bool     ready;
    uint32_t cal_start_ms;
    uint16_t cal_prev[TL_CH];
    uint8_t  cal_stable_cnt;
    bool     cal_settled;
    uint32_t cal_win_ms;
    uint32_t cal_sum[TL_CH];
    uint16_t cal_n[TL_CH];
    uint16_t cal_min[TL_CH];
    uint16_t cal_max[TL_CH];

    /* 每路最后一次真实样本，用于丢路隔离 */
    uint32_t sample_ms[TL_CH];
    uint8_t  cal_retries;

    /* ---- 基线 / 量程 ---- */
    uint16_t base[TL_CH];
    uint16_t base_init[TL_CH]; /* 标定完成时的基线快照(0xBF 漂移 = base - base_init) */
    uint16_t noise[TL_CH];
    uint8_t  thr[TL_CH];       /* 每通道阈值(官方 threshold[32]), 判定时从 value 减掉 */
    uint8_t  thr_mg;           /* 拍缝合并阈值(官方 threshold_mg) */
    bool     merge_gap;        /* 拍缝优化开关(cfg1 bit4) */
    uint16_t vmin[TL_CH];
    uint16_t vmax[TL_CH];
    uint8_t  low_cnt[TL_CH];   /* vmin 向下确认计数: 必须连续 3 次新低才算, 单次毛刺不算 */
    uint16_t range_seq[TL_CH]; /* 量程更新用的样本序号: 同一路样本被看多次只能算一次 */
    uint16_t idle_frames[TL_CH];

    /* ---- 极性投票 ---- */
    uint8_t  polarity;
    bool     pol_locked;
    uint8_t  pol_vote_up;
    uint8_t  pol_vote_dn;

    /* ---- 强度 ---- */
    uint8_t  value[TL_CH];        /* 当帧瞬时强度(判定用) */
    uint8_t  level[TL_CH];        /* 峰值保持(上报用) */
    /* 上一个**样本**的强度(不是上一次判定). 弱信号起手要求连续两个样本都过门限,
     * 用来挡"手指刚靠近那一下"的弱信号(表现为提前绿 / 一蹭就亮).
     * 强信号(>= FAST_VALUE)不用等, 直接判 —— 硬拍不吃延迟. */
    uint8_t  value_prev[TL_CH];
    uint16_t seq[TL_CH];          /* IRQ 里每来一个样本 +1, 用来区分"是不是新样本" */
    uint16_t seq_seen[TL_CH];

    /* ---- 按键状态 ---- */
    bool     on[TL_CH];
    bool     assisted[TL_CH];     /* 由"跟随"点亮, 不能当别人的佐证 */
    uint16_t rel_ms[TL_CH];       /* 松手计时 */
    uint16_t weak_ms[TL_CH];      /* 迟滞带里待了多久 */
    uint32_t on_ms[TL_CH];        /* 按下的起始时刻 */
    bool     hide[TL_CH];         /* 被背面手掌否决 */

    /* ---- 背面手掌 ---- */
    uint32_t backpalm_scope;
    bool     bp_suppress;
    uint32_t bp_since_ms;

    /* ---- 统计 ---- */
    uint32_t frames;
    uint16_t dt_ms;
    uint32_t timeouts;
    uint32_t last_eval_ms;
} tl_t;

void tl_reset(tl_t *tl, uint32_t now_ms);
void tl_restart_calibration(tl_t *tl, uint32_t now_ms);

/* UART 里收到一个通道样本(IRQ 上下文) */
void tl_note_sample(tl_t *tl, uint8_t ch, uint16_t raw, uint32_t now_ms);

/* 32 路收齐(或等超时)时返回 true, 主循环据此决定是否调用 tl_evaluate */
bool tl_frame_due(tl_t *tl, uint32_t now_ms);

/* 跑一次完整判定 */
void tl_evaluate(tl_t *tl, uint32_t now_ms);

bool     tl_ready(const tl_t *tl);
bool     tl_emit(const tl_t *tl, uint8_t ch);      /* 最终按键状态 */
uint8_t  tl_value(const tl_t *tl, uint8_t ch);     /* 当帧瞬时强度 0..255 */
uint8_t  tl_strength(const tl_t *tl, uint8_t ch);  /* 峰值保持(上报用) 0..255 */
uint16_t tl_raw(const tl_t *tl, uint8_t ch);
uint16_t tl_baseline(const tl_t *tl, uint8_t ch);
uint16_t tl_base_init(const tl_t *tl, uint8_t ch);  /* 标定基线快照(漂移参照) */
uint8_t  tl_polarity(const tl_t *tl);
void     tl_force_polarity(tl_t *tl, uint8_t pol);
void     tl_set_backpalm_scope(tl_t *tl, uint32_t mask);
/* 每通道阈值 + 拍缝优化参数(官方配置字段), 每次 config 更新时同步 */
void     tl_set_thresholds(tl_t *tl, const uint8_t thr[TL_CH],
                           uint8_t thr_mg, bool merge_gap);

#endif /* NYAN_TOUCH_LOGIC_H */
