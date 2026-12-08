/* touch_logic.h —— 触摸判定核心 (可移植, 不依赖 Pico SDK)
 *
 * 为什么单独拆出来:
 *   判定逻辑是"掉滑/隔空触发"的唯一战场, 把它跟 UART/I2C 分开以后
 *   既能在固件里跑, 也能在 PC 上跑单元测试和场景回放(见 tests/ 和 tools/).
 *
 * 数据流:
 *   IRQ: tl_note_sample()  每收到一路就记一笔(只做 O(1))
 *   主循环: tl_evaluate()  32 路收齐(或超时)才跑一次, 一次跑完所有判定
 */
#ifndef NYAN_TOUCH_LOGIC_H
#define NYAN_TOUCH_LOGIC_H

#include <stdbool.h>
#include <stdint.h>

#include "board.h"
#include "nyan_tune.h"

#define TL_CH   TOUCH_CHANNEL_COUNT
#define TL_COL  TOUCH_COL_COUNT

typedef struct {
    /* ---- 输入侧 ---- */
    uint16_t raw[TL_CH];        /* 最近一次收到的原始值 */
    uint16_t filt[TL_CH];       /* 3 帧中值(抑制单帧毛刺) */
    uint16_t hist[TL_CH][3];
    uint8_t  hist_n[TL_CH];
    uint8_t  hist_p[TL_CH];
    /* 起手用的"快值": 最近 2 个样本里的极大(极性向下取极小).
     * 3 帧中值天然要 3 个样本才反映一次按压, 起手就用它会让每个键晚 1 帧(~11ms),
     * 和弦尤其吃亏. 所以起手判据改用这个 2 样本极值(单帧毛刺依然进不来),
     * 松手/保持/桥接仍旧用中值(要稳). 这就是"快起手、慢放手". */
    uint16_t fast[TL_CH];
    uint8_t  value_arm[TL_CH];   /* 由 fast[] 算出来的起手强度 */
    volatile uint32_t fresh;    /* bit = 本帧已收到的通道; IRQ 里只置位 */
    uint32_t last_any_ms;       /* 最近一次收到任何样本的时刻(断流检测) */

    /* ---- 校准/基线 ---- */
    bool     ready;
    uint32_t cal_start_ms;
    uint32_t cal_sum[TL_CH];
    uint16_t cal_min[TL_CH];
    uint16_t cal_max[TL_CH];
    uint16_t cal_n[TL_CH];

    uint16_t base[TL_CH];
    uint16_t noise[TL_CH];
    uint16_t vmin[TL_CH];       /* 空闲电平(只降不升, 缓慢回涨) */
    uint16_t vmax[TL_CH];       /* 饱和电平(只升, 带死区) */
    uint8_t  low_cnt[TL_CH];    /* 往下跟新的确认计数 */
    uint16_t idle_frames[TL_CH];
    uint16_t weak_ms[TL_CH];    /* 按着但强度在迟滞带(26~49)里持续了多久 */

    /* ---- 判定 ---- */
    uint8_t  value[TL_CH];      /* 0..255, 与旧固件 touch_data 同口径 */
    uint8_t  strength[TL_CH];   /* 平滑后的值(给 6K 滑块用) */
    uint8_t  on[TL_CH];
    uint8_t  arm_cnt[TL_CH];
    uint8_t  rel_cnt[TL_CH];
    uint8_t  freeze[TL_CH];     /* 下一帧禁止跟基线 */
    /* 这一路是被"滑动跟随"点亮的(不是自己按出来的).
     * 它不能再当其它通道的佐证: 否则一个弱通道被点亮后又能点亮下一个, 链条沿整排烧起来
     * (实测就是"触摸乱飞"). 有了这个身份标记, 佐证门槛就能放低(点滑/轻滑也带得起来),
     * 而链条结构上仍然走不出第二跳. */
    uint8_t  assisted[TL_CH];
    uint32_t last_strong_ms[TL_CH];
    uint32_t on_ms[TL_CH];

    /* ---- 环境/异常保护 ---- */
    uint32_t mass_start_ms;
    uint32_t rise_win_ms;
    uint32_t rise_mask;         /* 本窗口内新升起的通道 */
    uint16_t rise_cnt;
    uint32_t neg_since[TL_CH];
    uint8_t  on_prev[TL_CH];

    /* ---- 背板手掌抑制 ---- */
    uint8_t  backpalm_suppress;
    uint32_t backpalm_since;
    uint32_t backpalm_scope;
    uint8_t  hide[TL_CH];
    uint8_t  bp_lo;
    uint8_t  bp_hi;
    uint8_t  bp_region;

    /* ---- 极性自动判定 ---- */
    uint8_t  polarity;          /* POLARITY_UP / POLARITY_DOWN */
    uint8_t  pol_locked;
    uint8_t  pol_vote_up;
    uint8_t  pol_vote_down;

    /* ---- 统计(0xBA 调试用) ---- */
    uint32_t frames;
    uint32_t timeouts;
    uint16_t dt_ms;             /* 最近一帧间隔 */
    uint32_t last_eval_ms;

    /* ---- 基线自愈 ---- */
    uint32_t bad_since_ms;      /* 整板异常(全按/全不按)起始时刻 */
    uint16_t cal_prev[TL_CH];   /* 上一帧 raw(用来判断前端稳没稳) */
    uint8_t  cal_stable_cnt;    /* 连续"帧间差很小"的帧数 */
    uint8_t  cal_settled;       /* 1 = 已经稳了, 开始采均值 */
    uint32_t cal_win_ms;        /* 采样窗口起点 */
    uint8_t  cal_retries;       /* 校准窗口被污染重来的次数 */
} tl_t;

/* 上电/复位: 清空全部状态, 进入校准窗口 */
void tl_reset(tl_t *tl, uint32_t now_ms);

/* 重新开一窗校准(判到基线废了时用) */
void tl_restart_calibration(tl_t *tl, uint32_t now_ms);

/* IRQ 侧: 收到一路样本. 只置位 + 存值, 不做任何运算 */
void tl_note_sample(tl_t *tl, uint8_t ch, uint16_t raw, uint32_t now_ms);

/* 主循环侧: 把 fresh 交给调用者清(需要临界区), 判据如下:
 *   fresh == 全 1   -> 一帧收齐
 *   距上一帧超过 NYAN_FRAME_STALE_MS -> 强制判一次(resync)
 * 返回 true 表示这一帧该评估了(且已被本函数消费). */
bool tl_frame_due(tl_t *tl, uint32_t now_ms);

/* 评估一帧. now_ms 单调递增毫秒. */
void tl_evaluate(tl_t *tl, uint32_t now_ms);

/* ---- 输出 ---- */
bool     tl_ready(const tl_t *tl);
bool     tl_emit(const tl_t *tl, uint8_t ch);      /* 最终按键状态(带迟滞/保持) */
uint8_t  tl_value(const tl_t *tl, uint8_t ch);     /* 0..255 强度 */
uint8_t  tl_strength(const tl_t *tl, uint8_t ch);  /* 平滑强度 */
uint16_t tl_raw(const tl_t *tl, uint8_t ch);
uint16_t tl_baseline(const tl_t *tl, uint8_t ch);
uint8_t  tl_polarity(const tl_t *tl);
void     tl_force_polarity(tl_t *tl, uint8_t pol);

void tl_set_backpalm_scope(tl_t *tl, uint32_t mask);

#endif /* NYAN_TOUCH_LOGIC_H */
