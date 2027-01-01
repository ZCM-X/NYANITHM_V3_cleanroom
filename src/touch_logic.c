/* touch_logic.c —— 触摸判定层(重写版)
 *
 * 这一版刻意做"减法": 判定路径上没有任何多帧平均.
 * 之前那版的 3 样本中值吃掉了两次反馈(掉 tap / flick 判不上), 所以这里:
 *   - 判定用当帧瞬时强度 value(零延迟)
 *   - 只有上报用的 level 做峰值保持(= 起手零延迟, 松手缓降)
 *
 * 每帧顺序:
 *   0) 校准(等前端稳定 -> 采窗口均值 -> 起步基线)
 *   1) 极性投票(锁一次, 之后不再改)
 *   2) 逐通道: d = sign*(raw-base) -> 减噪声 -> 归一化 value
 *   3) 环境帧(整板共模跳变): 只搬基线, 本帧不跑状态机
 *   4) 状态机: 起手 -> 桥接/跟随 -> 交接 -> 迟滞松手 -> 两个硬兜底
 *   5) 基线跟随(含热漂) + 量程钳制
 *   6) 背面手掌否决(简化)
 *   7) 峰值保持
 */
#include "touch_logic.h"

#include <string.h>

#include "nyan_tune.h"

/* ------------------------------------------------------------------ */
/* 小工具                                                              */
/* ------------------------------------------------------------------ */

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static int32_t median_i32(int32_t *v, unsigned n)
{
    for (unsigned i = 1; i < n; ++i) {
        int32_t key = v[i];
        unsigned j = i;
        while (j > 0u && v[j - 1u] > key) {
            v[j] = v[j - 1u];
            --j;
        }
        v[j] = key;
    }
    return (n & 1u) ? v[n / 2u] : (v[n / 2u - 1u] + v[n / 2u]) / 2;
}

/* 极性方向: +1 / -1 */
static int32_t pol_sign(const tl_t *tl)
{
    return (tl->polarity == NYAN_POLARITY_DOWN) ? -1 : 1;
}

/* 减基线后的有符号差值(已按极性取向: 正值 = 按下) */
static int32_t signed_delta(const tl_t *tl, unsigned ch, uint16_t sample)
{
    return ((int32_t)sample - (int32_t)tl->base[ch]) * pol_sign(tl);
}

/* 差值 -> 强度(0..254): 减噪声底, 再 >>5(与旧固件 touch_data 同口径) */
static uint8_t delta_to_value(const tl_t *tl, unsigned ch, int32_t d)
{
    int32_t dd = d - (int32_t)tl->noise[ch];
    if (dd <= 0) {
        return 0u;
    }
    if ((uint32_t)dd < (uint32_t)NYAN_ABS_MIN_COUNTS) {
        return 0u;
    }
    uint32_t v = (uint32_t)dd >> 5;
    return (v > 254u) ? 254u : (uint8_t)v;
}

/* 几何邻居: 同列另一排(i^1) + 左右同排(i±2) */
static void neighbours(unsigned ch, unsigned out[3])
{
    out[0] = ch ^ 1u;
    out[1] = (ch >= 2u) ? (ch - 2u) : 0xFFFFu;
    out[2] = (ch + 2u < TL_CH) ? (ch + 2u) : 0xFFFFu;
}

/* ------------------------------------------------------------------ */
/* 复位 / 校准                                                         */
/* ------------------------------------------------------------------ */

void tl_reset(tl_t *tl, uint32_t now_ms)
{
    memset(tl, 0, sizeof(*tl));
    tl->polarity = NYAN_POLARITY_UP;
    tl->backpalm_scope = 0xFFFFFFFFu;
    for (unsigned i = 0; i < TL_CH; ++i) {
        tl->vmin[i] = 0xFFFFu;
        tl->vmax[i] = 0u;
        tl->noise[i] = (uint16_t)NYAN_NOISE_MIN;
        tl->cal_min[i] = 0xFFFFu;
        tl->cal_max[i] = 0u;
    }
    tl->cal_start_ms = now_ms ? now_ms : 1u;
    tl->last_eval_ms = now_ms ? now_ms : 1u;
    tl->cal_retries = (uint8_t)NYAN_CAL_RETRIES;
}

void tl_restart_calibration(tl_t *tl, uint32_t now_ms)
{
    tl_reset(tl, now_ms);
}

static bool calibration_retry(tl_t *tl, uint32_t now_ms)
{
    if (tl->cal_retries == 0u) {
        return false;
    }
    uint8_t left = (uint8_t)(tl->cal_retries - 1u);
    tl_reset(tl, now_ms);
    tl->cal_retries = left;
    return true;
}

/* 校准: 先等前端稳定(连续 NYAN_CAL_STABLE_FRAMES 帧 |raw-prev| <= 带宽),
 * 再采 NYAN_CAL_MS 的均值当基线.
 * 之前"上电即采"采到的是上电上升沿 -> 整板常亮.
 *
 * 注意: tl_evaluate 被调用时 fresh 已经由 tl_frame_due 清掉了, 这里绝不能再拿
 * fresh 当"本帧是否完整"的判据(上一版就是这么把触摸判死的: 校准永远不结束 ->
 * ready 永远 false -> 对外全 0). 完整性由 tl_frame_due 保证. */
static void calibration_step(tl_t *tl, uint32_t now_ms)
{
    if (!tl->cal_settled) {
        bool stable = (tl->last_any_ms != 0u);
        for (unsigned i = 0; i < TL_CH; ++i) {
            int32_t diff = (int32_t)tl->raw[i] - (int32_t)tl->cal_prev[i];
            if (diff < 0) {
                diff = -diff;
            }
            tl->cal_prev[i] = tl->raw[i];
            if (diff > (int32_t)NYAN_CAL_STABLE_BW) {
                stable = false;
            }
        }
        if (stable) {
            if (tl->cal_stable_cnt < 255u) {
                tl->cal_stable_cnt++;
            }
            if (tl->cal_stable_cnt >= (uint8_t)NYAN_CAL_STABLE_FRAMES) {
                tl->cal_settled = true;
                tl->cal_win_ms = now_ms;
                memset(tl->cal_sum, 0, sizeof(tl->cal_sum));
                memset(tl->cal_n, 0, sizeof(tl->cal_n));
                for (unsigned i = 0; i < TL_CH; ++i) {
                    tl->cal_min[i] = 0xFFFFu;
                    tl->cal_max[i] = 0u;
                }
            }
        } else if (tl->cal_stable_cnt > 0u) {
            tl->cal_stable_cnt--;
        }
        /* 硬兜底: 一直稳不下来就用当前值直接起步.
         * 宁可基线不完美, 也绝不能出现"板子完全没触摸". */
        if ((now_ms - tl->cal_start_ms) > (uint32_t)(NYAN_CAL_TIMEOUT_MS * 2u)) {
            tl->cal_settled = true;
            tl->cal_win_ms = now_ms;
            memset(tl->cal_sum, 0, sizeof(tl->cal_sum));
            memset(tl->cal_n, 0, sizeof(tl->cal_n));
            for (unsigned i = 0; i < TL_CH; ++i) {
                tl->cal_min[i] = 0xFFFFu;
                tl->cal_max[i] = 0u;
            }
        }
        return;
    }

    for (unsigned i = 0; i < TL_CH; ++i) {
        if (tl->sample_ms[i] == 0u ||
            (now_ms - tl->sample_ms[i]) > (uint32_t)NYAN_FRAME_STALE_MS) {
            continue;
        }
        tl->cal_sum[i] += tl->raw[i];
        if (tl->cal_n[i] < 0xFFFFu) {
            tl->cal_n[i]++;
        }
        if (tl->raw[i] < tl->cal_min[i]) {
            tl->cal_min[i] = tl->raw[i];
        }
        if (tl->raw[i] > tl->cal_max[i]) {
            tl->cal_max[i] = tl->raw[i];
        }
    }
    if ((now_ms - tl->cal_win_ms) < (uint32_t)NYAN_CAL_MS) {
        return;
    }

    bool window_bad = false;
    uint16_t mn = 0xFFFFu, mx = 0u;
    for (unsigned i = 0; i < TL_CH; ++i) {
        if (tl->cal_n[i] == 0u) {
            window_bad = true;
            continue;
        }
        uint32_t n = tl->cal_n[i];
        uint16_t mean = (uint16_t)(tl->cal_sum[i] / n);
        if (tl->cal_min[i] != 0xFFFFu &&
            (uint32_t)tl->cal_max[i] - (uint32_t)tl->cal_min[i] >
                (uint32_t)NYAN_CAL_MAX_P2P) {
            window_bad = true;
        }
        tl->base[i] = mean;
        tl->base_init[i] = mean;   /* 漂移参照: 标定完成时的基线 */
        /* 量程起点: vmin 取标定窗口里这路自己的最低值, vmax 给一个初始量程.
         * 如果只把 vmin/vmax 设成 mean, 之后又无条件接受单次新低/新高, 时间一长
         * (大力拍打/毛刺) vmin 被拉得很低 -> span 变 -> lim = vmin + 30%*span 掉到
         * 基线以下 -> 基线被 clamp 一路往下拽 -> 差值自己涨起来 -> 卡键/自己一直触发.
         * 这正是"基线还是有问题"的根, 不能只改回 mean. */
        tl->vmin[i] = (tl->cal_min[i] != 0xFFFFu) ? tl->cal_min[i] : mean;
        {
            uint32_t vm = (uint32_t)mean + (uint32_t)NYAN_SPAN_DEFAULT;
            tl->vmax[i] = (vm > 0xFFFFu) ? 0xFFFFu : (uint16_t)vm;
        }
        tl->low_cnt[i] = 0u;
        tl->idle_frames[i] = 0u;
        if (mean < mn) {
            mn = mean;
        }
        if (mean > mx) {
            mx = mean;
        }
    }

    /* 校准窗口被触摸/强烈抖动污染时，丢弃整窗重来。 */
    unsigned verify_bad = 0u;
    for (unsigned i = 0; i < TL_CH; ++i) {
        int32_t dev = (int32_t)tl->raw[i] - (int32_t)tl->base[i];
        if (dev < 0) {
            dev = -dev;
        }
        if (dev >= (int32_t)NYAN_CAL_VERIFY_COUNTS) {
            verify_bad++;
        }
    }
    if (verify_bad >= (unsigned)NYAN_CAL_VERIFY_COUNT) {
        window_bad = true;
    }
    if (window_bad && calibration_retry(tl, now_ms)) {
        return;
    }
    /* 噪声底: 通道均值极差/8, 卡在 [下限, 上限]. 目标只是"没碰时 value = 0".
     * 极差为 0(所有通道一模一样, 常见于还没开始送数据)时用下限. */
    const uint32_t spread = (mx > mn) ? ((uint32_t)mx - (uint32_t)mn) : 0u;
    uint16_t noise = (uint16_t)(spread / 8u);
    noise = (uint16_t)clamp_i32((int32_t)noise, (int32_t)NYAN_NOISE_MIN,
                               (int32_t)NYAN_NOISE_MAX);
    for (unsigned i = 0; i < TL_CH; ++i) {
        tl->noise[i] = noise;
    }
    tl->ready = true;
}

/* ------------------------------------------------------------------ */
/* 采样入队 / 帧锁                                                     */
/* ------------------------------------------------------------------ */

void tl_note_sample(tl_t *tl, uint8_t ch, uint16_t raw, uint32_t now_ms)
{
    if (ch >= TL_CH) {
        return;
    }
    tl->raw[ch] = raw;
    tl->fresh |= (uint32_t)1u << ch;
    tl->seq[ch]++;          /* 标记"这一路来了新样本", 起手确认要按样本数算, 不能按判定次数算 */
    tl->sample_ms[ch] = now_ms;
    tl->last_any_ms = now_ms;
}

bool tl_frame_due(tl_t *tl, uint32_t now_ms)
{
    if (tl->last_any_ms == 0u) {
        return false;
    }
    /* 完整帧到齐: 立刻判(最理想的情况). */
    if (tl->fresh == 0xFFFFFFFFu) {
        tl->fresh = 0u;
        return true;
    }
    /* 没齐也判, 但必须真的收到新样本.
     * 旧实现只看 last_any_ms, 导致 UART 停止后主循环每 3ms 重复消费同一组 raw,
     * 让松手/粘键计时器在没有新数据时继续跑, 也会把旧值误当成持续信号.
     * 这里保留 3ms 节流, 同时把 fresh 作为新样本闸门. */
    if (tl->fresh != 0u &&
        (now_ms - tl->last_eval_ms) >= (uint32_t)NYAN_FRAME_MIN_MS) {
        if ((now_ms - tl->last_any_ms) >= (uint32_t)NYAN_FRAME_STALE_MS) {
            tl->timeouts++;
        }
        tl->fresh = 0u;
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* 主判定                                                             */
/* ------------------------------------------------------------------ */

void tl_evaluate(tl_t *tl, uint32_t now_ms)
{
    if (now_ms == 0u) {
        now_ms = 1u;
    }
    uint32_t dt = now_ms - tl->last_eval_ms;
    if (dt > (uint32_t)NYAN_FRAME_MAX_DT_MS) {
        dt = NYAN_FRAME_MAX_DT_MS;
    }
    if (dt == 0u) {
        dt = 1u;
    }
    tl->dt_ms = (uint16_t)dt;
    tl->last_eval_ms = now_ms;
    tl->frames++;

    /* ---- 0. 校准 ---- */
    if (!tl->ready) {
        calibration_step(tl, now_ms);
        return;
    }

    /* ---- 1. 极性投票(锁一次) ---- */
    if (!tl->pol_locked) {
        unsigned up = 0u, dn = 0u, quiet = 0u;
        for (unsigned i = 0; i < TL_CH; ++i) {
            /* 极性证据必须相对当前基线计算。
             * 用 vmin 会把向下变化永远截掉, 因为 vmin 本身只会向更小的 raw 更新,
             * 所以 DOWN 极性在自动模式下永远投不出票. */
            int32_t dev = (int32_t)tl->raw[i] - (int32_t)tl->base[i];
            if (dev >= (int32_t)NYAN_POLARITY_EVIDENCE_COUNTS) {
                up++;
            } else if (dev <= -(int32_t)NYAN_POLARITY_EVIDENCE_COUNTS) {
                dn++;
            } else {
                quiet++;
            }
        }
        if ((up + dn) >= 1u &&
            (up + dn) <= (unsigned)NYAN_POLARITY_MAX_CHANS &&
            quiet >= (TL_CH - 8u)) {
            if (up != 0u && dn == 0u && tl->pol_vote_up < 255u) {
                tl->pol_vote_up++;
            } else if (dn != 0u && up == 0u && tl->pol_vote_dn < 255u) {
                tl->pol_vote_dn++;
            }
        }
        if (tl->pol_vote_up >= (uint8_t)NYAN_POLARITY_VOTES && tl->pol_vote_dn == 0u) {
            tl->polarity = NYAN_POLARITY_UP;
            tl->pol_locked = true;
        } else if (tl->pol_vote_dn >= (uint8_t)NYAN_POLARITY_VOTES &&
                   tl->pol_vote_up == 0u) {
            tl->polarity = NYAN_POLARITY_DOWN;
            tl->pol_locked = true;
        }
    }

    /* ---- 2. 逐通道强度(无中值, 零延迟) ---- */
    int32_t d[TL_CH];
    for (unsigned i = 0; i < TL_CH; ++i) {
        const bool sample_valid = tl->sample_ms[i] != 0u &&
            (now_ms - tl->sample_ms[i]) <= (uint32_t)NYAN_FRAME_STALE_MS;
        d[i] = signed_delta(tl, i, tl->raw[i]);
        tl->value[i] = sample_valid ? delta_to_value(tl, i, d[i]) : 0u;
    }

    /* ---- 2b. 拍缝优化(官方算法, cfg1 bit4 / threshold_mg) ----
     * 官方 psoc.cpp: 相邻一格或隔一格的强度接近(差<10)且和 > threshold_mg 时,
     * 给本路 +20 —— 补"手指压在拍缝上左右两路各分一半"的那一下. */
    if (tl->merge_gap) {
        for (unsigned i = 0; i + 2u < TL_CH; ++i) {
            const uint8_t a = tl->value[i];
            uint8_t b = tl->value[i + 1u];
            bool merged = false;
            if ((unsigned)a + (unsigned)b > (unsigned)tl->thr_mg) {
                const bool close = (a > b) ? ((unsigned)(a - b) < 10u)
                                           : ((unsigned)(b - a) < 10u);
                if (close) {
                    tl->value[i] = (uint8_t)(((unsigned)a + 20u > 255u)
                                                 ? 255u : (unsigned)a + 20u);
                    merged = true;
                }
            }
            if (!merged) {
                b = tl->value[i + 2u];
                if ((unsigned)a + (unsigned)b > (unsigned)tl->thr_mg) {
                    const bool close = (a > b) ? ((unsigned)(a - b) < 10u)
                                               : ((unsigned)(b - a) < 10u);
                    if (close) {
                        tl->value[i] = (uint8_t)(((unsigned)a + 20u > 255u)
                                                     ? 255u : (unsigned)a + 20u);
                    }
                }
            }
        }
    }
    /* 每通道阈值(官方 threshold[32]): 从 value 里减掉, 不够减归零 */
    for (unsigned i = 0; i < TL_CH; ++i) {
        if (tl->value[i] > tl->thr[i]) {
            tl->value[i] = (uint8_t)(tl->value[i] - tl->thr[i]);
        } else {
            tl->value[i] = 0u;
        }
    }

    /* ---- 3. 环境帧: 整板共模跳变 ----
     * 判据: 未按通道的差值中值够大, 且大部分未按通道都贴着这个中值(一起跳的).
     * 这是环境, 不是按键: 只搬基线(量程上下限一起搬), 本帧不跑状态机. */
    bool env_frame = false;
    {
        int32_t rest[TL_CH];
        unsigned n = 0u;
        for (unsigned i = 0; i < TL_CH; ++i) {
            if (!tl->on[i]) {
                rest[n++] = d[i];
            }
        }
        if (n >= 8u) {
            int32_t tmp[TL_CH];
            memcpy(tmp, rest, (size_t)n * sizeof(int32_t));
            const int32_t med = median_i32(tmp, n);
            const int32_t absmed = (med < 0) ? -med : med;
            if (absmed >= (int32_t)NYAN_COMMON_JUMP_COUNTS) {
                unsigned agree = 0u;
                for (unsigned i = 0; i < TL_CH; ++i) {
                    if (tl->on[i]) {
                        continue;
                    }
                    int32_t dev = d[i] - med;
                    if (dev < 0) {
                        dev = -dev;
                    }
                    if ((uint32_t)dev <= (uint32_t)tl->noise[i] + NYAN_COMMON_AGREE_BAND) {
                        agree++;
                    }
                }
                if (agree >= NYAN_COMMON_AGREE_MIN) {
                    for (unsigned i = 0; i < TL_CH; ++i) {
                        if (tl->on[i]) {
                            continue;
                        }
                        tl->base[i] = (uint16_t)clamp_i32((int32_t)tl->base[i] + med, 0, 0xFFFF);
                        tl->vmin[i] = (uint16_t)clamp_i32((int32_t)tl->vmin[i] + med, 0, 0xFFFF);
                        tl->vmax[i] = (uint16_t)clamp_i32((int32_t)tl->vmax[i] + med, 0, 0xFFFF);
                        tl->value[i] = 0u;
                    }
                    env_frame = true;
                }
            }
        }
    }

    /* ---- 4. 状态机 ---- */
    uint32_t handoff = 0u;
    if (!env_frame) {
        for (unsigned i = 0; i < TL_CH; ++i) {
            const uint8_t v = tl->value[i];

            if (!tl->on[i]) {
                /* 相邻佐证: 必须是"自己按出来的"通道(assisted == false).
                 * 否则被跟随点亮的弱通道又能当别人的佐证 -> 整排链式点亮(触摸乱飞). */
                uint8_t nb_best = 0u;
                unsigned nb[3];
                neighbours(i, nb);
                for (unsigned k = 0; k < 3u; ++k) {
                    const unsigned c = nb[k];
                    if (c < TL_CH && tl->on[c] && !tl->assisted[c] &&
                        tl->value[c] >= (uint8_t)NYAN_SLIDE_NEIGHBOUR_MIN &&
                        tl->value[c] > nb_best) {
                        nb_best = tl->value[c];
                    }
                }
                /* 跟随的三个硬条件(少一条就会"一次按下点亮一片" = 爆绿):
                 *   1) 相邻那路是**真按出来的**(上面已保证 assisted == 0)
                 *   2) 本路必须比相邻**弱**   —— 跟随是用来补"滑过去的尾巴",
                 *      不是用来点亮一按就亮的邻居; 只卡"≥2/3"会一次点亮两三个邻居
                 *   3) 相邻必须够强: 弱邻居自己都还没坐实, 不能当佐证 */
                bool assist = false;
                if (nb_best != 0u && v >= (uint8_t)NYAN_SLIDE_ASSIST_VALUE &&
                    nb_best >= (uint8_t)NYAN_PRESS_VALUE && v < nb_best &&
                    (uint32_t)v * NYAN_SLIDE_ASSIST_RATIO >=
                        (uint32_t)nb_best * (NYAN_SLIDE_ASSIST_RATIO - 1u)) {
                    assist = true;
                }

                /* 起手: 强信号(v >= FAST_VALUE)立刻判; 弱信号(PRESS..FAST)要求上一个样本也过门限.
                 * 全单样本起手会让噪声尖峰/手指刚靠近那一帧直接起手 -> 判定偏快且不稳;
                 * 全双样本又让每次轻拍都晚一个 PSoC 样本周期(~11ms) -> 一片 LATE.
                 * 把 FAST_VALUE 调到"正常拍子"的强度, 只有擦边弱信号才吃确认. */
                const bool is_new = (tl->seq[i] != tl->seq_seen[i]);
                const bool strong = (v >= (uint8_t)NYAN_FAST_VALUE);
                const bool weak_confirmed = (v >= (uint8_t)NYAN_PRESS_VALUE) &&
                                            (tl->value_prev[i] >= (uint8_t)NYAN_PRESS_VALUE);
                if (strong || weak_confirmed || assist) {
                    tl->on[i] = true;
                    tl->assisted[i] = assist;
                    tl->rel_ms[i] = 0u;
                    tl->weak_ms[i] = 0u;
                    tl->on_ms[i] = now_ms;
                    if (assist) {
                        handoff |= (uint32_t)1u << i;
                    }
                }
                /* 记录"上一个样本"的值: 只在新样本到达时更新 */
                if (is_new) {
                    tl->seq_seen[i] = tl->seq[i];
                    tl->value_prev[i] = v;
                }
            } else {
                /* 松手: 门限分两档 —— 有真实相邻按压时用桥接档(滑过交界电荷被平分) */
                bool neigh_genuine = false;
                unsigned nb[3];
                neighbours(i, nb);
                for (unsigned k = 0; k < 3u; ++k) {
                    const unsigned c = nb[k];
                    if (c < TL_CH && tl->on[c] &&
                        tl->value[c] >= (uint8_t)NYAN_PRESS_VALUE) {
                        neigh_genuine = true;
                    }
                }
                const uint8_t rth = neigh_genuine ? (uint8_t)NYAN_BRIDGE_VALUE
                                                  : (uint8_t)NYAN_RELEASE_VALUE;
                if (v >= rth) {
                    tl->rel_ms[i] = 0u;
                } else {
                    tl->rel_ms[i] = (uint16_t)(tl->rel_ms[i] + dt);
                    if (tl->rel_ms[i] >= (uint16_t)NYAN_RELEASE_MS) {
                        tl->on[i] = false;
                        tl->assisted[i] = false;
                        tl->rel_ms[i] = 0u;
                        tl->weak_ms[i] = 0u;
                    }
                }
            }
        }

        /* 交接: A 还在松手保持里, B 本帧靠跟随起手 -> A 当帧就松.
         * 让触摸点位置"跳"过去而不是"磨"过去(flick 靠这个判). */
        if (handoff != 0u) {
            for (unsigned i = 0; i < TL_CH; ++i) {
                if ((handoff & ((uint32_t)1u << i)) == 0u) {
                    continue;
                }
                unsigned nb[3];
                neighbours(i, nb);
                for (unsigned k = 0; k < 3u; ++k) {
                    const unsigned c = nb[k];
                    if (c < TL_CH && tl->on[c] && !tl->assisted[c] &&
                        tl->value[c] < (uint8_t)NYAN_RELEASE_VALUE) {
                        tl->on[c] = false;
                        tl->rel_ms[c] = 0u;
                        tl->weak_ms[c] = 0u;
                    }
                }
            }
        }

        /* 硬兜底 1: 按着但强度在迟滞带里太久 -> 手指其实已经离开.
         * 没有这条会自锁: 值 >= 松手门限 -> 不松手 -> "按着"冻住基线 -> 值永不衰减. */
        for (unsigned i = 0; i < TL_CH; ++i) {
            if (tl->on[i] && tl->value[i] < (uint8_t)NYAN_PRESS_VALUE) {
                tl->weak_ms[i] = (uint16_t)(tl->weak_ms[i] + dt);
                if (tl->weak_ms[i] >= (uint16_t)NYAN_STUCK_LOW_MS) {
                    tl->on[i] = false;
                    tl->assisted[i] = false;
                    tl->weak_ms[i] = 0u;
                    tl->rel_ms[i] = 0u;
                    tl->base[i] = tl->raw[i];   /* 基线重定 -> 数值必然归零 */
                }
            } else {
                tl->weak_ms[i] = 0u;
            }
        }

        /* 硬兜底 2: 连续按住超过 NYAN_STUCK_HARD_MS -> 强制松手 */
        for (unsigned i = 0; i < TL_CH; ++i) {
            if (tl->on[i] && (now_ms - tl->on_ms[i]) >= (uint32_t)NYAN_STUCK_HARD_MS) {
                tl->on[i] = false;
                tl->assisted[i] = false;
                tl->base[i] = tl->raw[i];
            }
        }
    }

    /* ---- 5. 基线跟随(含热漂) + 量程钳制 ----
     * 只跟"没按住、邻域也没按"的通道, 且差值在 噪声 + NYAN_BASE_SLEW_BAND 以内.
     * 真实按压远超这个带宽, 不会被吃掉; 面板发热的慢漂正好落在带宽里. */
    for (unsigned i = 0; i < TL_CH; ++i) {
        bool frozen = tl->on[i];
        if (!frozen) {
            unsigned nb[3];
            neighbours(i, nb);
            for (unsigned k = 0; k < 3u; ++k) {
                const unsigned c = nb[k];
                if (c < TL_CH && tl->on[c]) {
                    frozen = true;
                }
            }
        }
        if (frozen) {
            continue;
        }
        int32_t diff = (int32_t)tl->raw[i] - (int32_t)tl->base[i];
        int32_t adiff = (diff < 0) ? -diff : diff;
        if ((uint32_t)adiff <= (uint32_t)tl->noise[i] + (uint32_t)NYAN_BASE_SLEW_BAND) {
            const int32_t quantum = (int32_t)(1u << NYAN_BASE_SLEW_SHIFT);
            /* C 的有符号整数除法向零截断, 原式会让 -1..-(quantum-1)
             * 永远得到 0, 于是基线只能向上跟随, 向下漂移会累积成高阈值.
             * 对小于一个量化步长的漂移也至少移动 1 count, 保持双向对称. */
            int32_t step = diff / quantum;
            if (step == 0 && diff != 0) {
                step = (diff > 0) ? 1 : -1;
            }
            tl->base[i] = (uint16_t)clamp_i32((int32_t)tl->base[i] + step,
                                              0, 0xFFFF);
        }
        /* vmin 只认"连续 3 个新样本都在往下"才算新低(单帧下探/毛刺不能算, 否则
         * 一次低毛刺就把 vmin 永久拉低); vmax 只认明显超出(死区 100)才更新.
         * 确认按样本序号算: 3ms 判定一次, 同一路样本会被看 3~4 次, 按次数算等于没确认. */
        if (tl->seq[i] != tl->range_seq[i]) {
            tl->range_seq[i] = tl->seq[i];
            if (tl->raw[i] < tl->vmin[i]) {
                if (++tl->low_cnt[i] >= 3u) {
                    tl->vmin[i] = tl->raw[i];
                    tl->low_cnt[i] = 0u;
                }
            } else {
                tl->low_cnt[i] = 0u;
            }
            if ((uint32_t)tl->raw[i] > (uint32_t)tl->vmax[i] + 100u) {
                tl->vmax[i] = tl->raw[i];
            }
        }
        /* 空闲足够久 & 当前 raw 高于 vmin -> 让 vmin 慢慢回涨, 防止量程被低毛刺永久拉爆.
         * 按时间算: 原实现是每次判定(3ms) +1; 判定节流改成 1ms 后不能按次数算. */
        if (tl->on[i] || tl->value[i] != 0u) {
            tl->idle_frames[i] = 0u;
        } else if ((uint32_t)tl->idle_frames[i] + tl->dt_ms <= 0xFFFFu) {
            tl->idle_frames[i] = (uint16_t)(tl->idle_frames[i] + tl->dt_ms);
        }
        if (tl->idle_frames[i] > 900u && (int32_t)tl->raw[i] > (int32_t)tl->vmin[i] &&
            (tl->idle_frames[i] % 3u) == 0u) {
            tl->vmin[i]++;
        }
        int32_t span = (int32_t)tl->vmax[i] - (int32_t)tl->vmin[i];
        if (span <= 0) {
            span = (int32_t)NYAN_SPAN_DEFAULT;
        }
        const int32_t lim = (int32_t)tl->vmin[i] + (span * (int32_t)NYAN_BASE_LIMIT_PCT) / 100;
        /* 钳制只准把基线往下压到"仍不低于当前 raw"的位置(lim >= raw).
         * 若 lim 掉到 raw 下面(说明 vmin/量程是陈旧数据), 这条不许生效 —— 否则
         * 基线被一路拖到 raw 底下, 差值自己涨过门限 -> 卡键 / 某个区一直触发.
         * 这是"粘键"的根: 基线只允许被跟随环(带宽内 1/64)和校准/兜底改, 不准被钳制拖走. */
        if (lim >= (int32_t)tl->raw[i] && (int32_t)tl->base[i] > lim) {
            tl->base[i] = (uint16_t)(tl->base[i] - (uint16_t)((tl->base[i] - lim + 3) / 4));
        }
    }

    /* ---- 6. 背面手掌否决(简化): 只在"一个都没按"且一片弱信号时介入,
     * 一旦出现真实按压立刻解除. 只做隐藏, 不动基线. */
    {
        unsigned weak = 0u;
        bool any_on = false;
        bool any_strong = false;
        for (unsigned i = 0; i < TL_CH; ++i) {
            if (tl->on[i]) {
                any_on = true;
            }
            if (tl->value[i] >= (uint8_t)NYAN_STRONG_VALUE) {
                any_strong = true;
            }
            if (!tl->on[i] && tl->value[i] > (uint8_t)NYAN_PRESS_VALUE &&
                tl->value[i] <= (uint8_t)NYAN_BACKPALM_WEAK_MAX) {
                weak++;
            }
        }
        if (!any_on && !any_strong && weak >= (unsigned)NYAN_BACKPALM_ENTER_CH) {
            if (tl->bp_since_ms == 0u) {
                tl->bp_since_ms = now_ms;
            } else if ((now_ms - tl->bp_since_ms) >= (uint32_t)NYAN_BACKPALM_ENTER_MS) {
                tl->bp_suppress = true;
            }
        } else {
            tl->bp_since_ms = 0u;
            tl->bp_suppress = false;
        }
        for (unsigned i = 0; i < TL_CH; ++i) {
            tl->hide[i] = tl->bp_suppress && (((tl->backpalm_scope >> i) & 1u) != 0u);
        }
    }

    /* ---- 7. 峰值保持(上报) ---- */
    for (unsigned i = 0; i < TL_CH; ++i) {
        const uint8_t v = tl->hide[i] ? 0u : tl->value[i];
        if (v >= tl->level[i]) {
            tl->level[i] = v;
        } else {
            /* 按时间衰减: 原来是每次判定(3ms)减一半; 判定节流变成 1ms 后要按 dt 折算,
             * 否则判定频率一变, 上报强度的回落速度就跟着变 3 倍. */
            uint32_t fall = ((uint32_t)tl->level[i] * (uint32_t)tl->dt_ms) /
                            ((uint32_t)NYAN_STRENGTH_FALL_DIV * 3u);
            if (fall == 0u) {
                fall = 1u;
            }
            if (fall >= (uint32_t)tl->level[i]) {
                tl->level[i] = 0u;
            } else {
                tl->level[i] = (uint8_t)(tl->level[i] - fall);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* 查询                                                               */
/* ------------------------------------------------------------------ */

bool tl_ready(const tl_t *tl)
{
    return tl->ready;
}

bool tl_emit(const tl_t *tl, uint8_t ch)
{
    if (ch >= TL_CH) {
        return false;
    }
    return tl->on[ch] && !tl->hide[ch];
}

uint8_t tl_value(const tl_t *tl, uint8_t ch)
{
    if (ch >= TL_CH) {
        return 0u;
    }
    return tl->hide[ch] ? 0u : tl->value[ch];
}

uint8_t tl_strength(const tl_t *tl, uint8_t ch)
{
    if (ch >= TL_CH) {
        return 0u;
    }
    return tl->hide[ch] ? 0u : tl->level[ch];
}

uint16_t tl_raw(const tl_t *tl, uint8_t ch)
{
    return (ch < TL_CH) ? tl->raw[ch] : 0u;
}

uint16_t tl_baseline(const tl_t *tl, uint8_t ch)
{
    return (ch < TL_CH) ? tl->base[ch] : 0u;
}

uint16_t tl_base_init(const tl_t *tl, uint8_t ch)
{
    return (ch < TL_CH) ? tl->base_init[ch] : 0u;
}

uint8_t tl_polarity(const tl_t *tl)
{
    return tl->pol_locked ? tl->polarity : 0xFFu;
}

void tl_force_polarity(tl_t *tl, uint8_t pol)
{
    tl->polarity = (pol == NYAN_POLARITY_DOWN) ? NYAN_POLARITY_DOWN : NYAN_POLARITY_UP;
    tl->pol_locked = true;
}

void tl_set_backpalm_scope(tl_t *tl, uint32_t mask)
{
    tl->backpalm_scope = mask;
}

void tl_set_thresholds(tl_t *tl, const uint8_t thr[TL_CH],
                       uint8_t thr_mg, bool merge_gap)
{
    for (unsigned i = 0; i < TL_CH; ++i) {
        tl->thr[i] = (thr != NULL) ? thr[i] : 0u;
    }
    tl->thr_mg = thr_mg;
    tl->merge_gap = merge_gap;
}
