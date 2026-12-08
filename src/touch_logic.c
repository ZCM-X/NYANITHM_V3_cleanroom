/* touch_logic.c —— 触摸判定核心
 *
 * 一次 tl_evaluate() 的固定顺序(顺序本身就是设计的一部分, 别乱调):
 *   0. 未校准 -> 只累积统计量, 到点后一次性定出 base/noise
 *   1. 量程跟踪 (vmin/vmax)
 *   2. 极性投票 (隔空触发第一道闸)
 *   3. 共模漂移补偿 (环境突变)
 *   4. 每路归一化强度 value
 *   5. 邻域佐证 + 迟滞/保持状态机 (掉滑的主保险)
 *   6. 环境事件否决 (整板乱触发兜底)
 *   7. 基线跟随 + 上限钳制 (掉滑的第二道保险)
 *   8. 背板手掌抑制 (带硬否决)
 */
#include "touch_logic.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* 小工具                                                              */
/* ------------------------------------------------------------------ */

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static uint32_t ceil_div_u32(uint32_t a, uint32_t b)
{
    if (b == 0u) {
        return 1u;
    }
    return (a + b - 1u) / b;
}

/* 帧数换算: 屏率会变(触摸板掉帧/主循环卡顿), 所以所有时间常数都换算成帧数,
 * 而不是写死"第几帧". 这样 50Hz 和 90Hz 下的手感一致. */
static uint8_t ms_to_frames(uint32_t ms, uint32_t dt_ms, uint8_t max_frames)
{
    uint32_t f = ceil_div_u32(ms, dt_ms ? dt_ms : 1u);
    if (f < 1u) {
        f = 1u;
    }
    if (f > max_frames) {
        f = max_frames;
    }
    return (uint8_t)f;
}

static int32_t median_i32(const int32_t *src, unsigned n)
{
    int32_t w[TL_CH];
    if (n == 0u) {
        return 0;
    }
    if (n > TL_CH) {
        n = TL_CH;
    }
    for (unsigned i = 0; i < n; ++i) {
        w[i] = src[i];
    }
    for (unsigned i = 1; i < n; ++i) {
        int32_t key = w[i];
        unsigned j = i;
        while (j > 0u && w[j - 1u] > key) {
            w[j] = w[j - 1u];
            --j;
        }
        w[j] = key;
    }
    return w[n / 2u];
}

static uint16_t median_u16(const uint16_t *src, unsigned n)
{
    uint16_t w[3];
    if (n == 0u) {
        return 0;
    }
    if (n > 3u) {
        n = 3u;
    }
    for (unsigned i = 0; i < n; ++i) {
        w[i] = src[i];
    }
    for (unsigned i = 1; i < n; ++i) {
        uint16_t key = w[i];
        unsigned j = i;
        while (j > 0u && w[j - 1u] > key) {
            w[j] = w[j - 1u];
            --j;
        }
        w[j] = key;
    }
    return w[n / 2u];
}

static uint16_t span_of(const tl_t *tl, unsigned ch)
{
    int32_t span = (int32_t)tl->vmax[ch] - (int32_t)tl->vmin[ch];
    if (span < (int32_t)NYAN_SPAN_MIN) {
        span = (int32_t)NYAN_SPAN_MIN;
    }
    if (span > (int32_t)NYAN_SPAN_MAX) {
        span = (int32_t)NYAN_SPAN_MAX;
    }
    return (uint16_t)span;
}

/* 极性修正后的有符号差值: >0 就是"往触摸方向走" */
static int32_t signed_delta(const tl_t *tl, unsigned ch, uint16_t raw)
{
    int32_t d = (int32_t)raw - (int32_t)tl->base[ch];
    if (tl->polarity == NYAN_POLARITY_DOWN) {
        d = -d;
    }
    return d;
}

/* ------------------------------------------------------------------ */
/* 生命周期                                                            */
/* ------------------------------------------------------------------ */

void tl_reset(tl_t *tl, uint32_t now_ms)
{
    memset(tl, 0, sizeof(*tl));
    tl->cal_start_ms = now_ms ? now_ms : 1u;
    tl->backpalm_scope = 0xFFFFFFFFu;
#if NYAN_TOUCH_POLARITY == NYAN_POLARITY_AUTO
    tl->polarity = NYAN_POLARITY_UP;
    tl->pol_locked = 0u;
#else
    tl->polarity = (uint8_t)NYAN_TOUCH_POLARITY;
    tl->pol_locked = 1u;
#endif
    for (unsigned i = 0; i < TL_CH; ++i) {
        tl->cal_min[i] = 0xFFFFu;
        tl->vmin[i] = 0xFFFFu;
        tl->vmax[i] = 0u;
        tl->noise[i] = NYAN_NOISE_MIN;
        tl->base[i] = 0u;
    }
}

void tl_force_polarity(tl_t *tl, uint8_t pol)
{
    tl->polarity = (pol == NYAN_POLARITY_DOWN) ? NYAN_POLARITY_DOWN : NYAN_POLARITY_UP;
    tl->pol_locked = 1u;
}

void tl_set_backpalm_scope(tl_t *tl, uint32_t mask)
{
    tl->backpalm_scope = mask;
}

void tl_note_sample(tl_t *tl, uint8_t ch, uint16_t raw, uint32_t now_ms)
{
    if (ch >= TL_CH) {
        return;
    }
    tl->raw[ch] = raw;
    tl->last_any_ms = now_ms ? now_ms : 1u;
    tl->fresh |= (uint32_t)1u << ch;
}

bool tl_frame_due(tl_t *tl, uint32_t now_ms)
{
#if NYAN_FRAME_LOCK
    if (tl->fresh == 0xFFFFFFFFu) {
        tl->fresh = 0u;
        return true;
    }
    uint32_t ref = tl->last_eval_ms ? tl->last_eval_ms : tl->last_any_ms;
    if (ref != 0u && (now_ms - ref) >= NYAN_FRAME_STALE_MS) {
        tl->timeouts++;
        tl->fresh = 0u;
        return true;
    }
    return false;
#else
    (void)now_ms;
    tl->fresh = 0u;
    return true;
#endif
}

/* ------------------------------------------------------------------ */
/* 校准                                                                */
/* ------------------------------------------------------------------ */

/* 重新开一窗校准: 上电时 / 校准验收不过时都用它 */
void tl_restart_calibration(tl_t *tl, uint32_t now_ms)
{
    tl->ready = false;
    tl->cal_start_ms = now_ms ? now_ms : 1u;
    tl->cal_win_ms = 0u;
    tl->cal_stable_cnt = 0u;
    tl->cal_settled = 0u;
    tl->bad_since_ms = 0u;
    for (unsigned i = 0; i < TL_CH; ++i) {
        tl->cal_sum[i] = 0u;
        tl->cal_min[i] = 0xFFFFu;
        tl->cal_max[i] = 0u;
        tl->cal_n[i] = 0u;
        tl->cal_prev[i] = tl->raw[i];
        tl->value[i] = 0u;
        tl->strength[i] = 0u;
        tl->on[i] = 0u;
        tl->on_prev[i] = 0u;
        tl->arm_cnt[i] = 0u;
        tl->rel_cnt[i] = 0u;
        tl->freeze[i] = 0u;
        tl->hide[i] = 0u;
        tl->idle_frames[i] = 0u;
        tl->neg_since[i] = 0u;
    }
}

static void calibrate(tl_t *tl, uint32_t now_ms)
{
    /* ---- 阶段1: 等前端稳下来, 判据是数据不是时间 ----
     * 逐帧统计 max|raw - 上一帧 raw|; 连续 NYAN_CAL_STABLE_FRAMES 帧都 <=
     * NYAN_CAL_STABLE_BW 才算稳. 一直稳不下来就 NYAN_CAL_TIMEOUT_MS 后强制开始.
     * 这一步是整板常亮的病根所在: 没稳就采, 采到的是上电斜坡, 而且每路偏的量
     * 还不一样 -> 32 路各带一个大偏移、中值却接近 0 -> 共模补偿够不着 -> 全亮. */
    if (!tl->cal_settled) {
        uint16_t worst = 0u;
        for (unsigned i = 0; i < TL_CH; ++i) {
            uint16_t prev = tl->cal_prev[i];
            uint16_t v = tl->raw[i];
            uint16_t dch = (v > prev) ? (uint16_t)(v - prev) : (uint16_t)(prev - v);
            if (dch > worst) {
                worst = dch;
            }
            tl->cal_prev[i] = v;
        }
        if (worst <= NYAN_CAL_STABLE_BW) {
            if (tl->cal_stable_cnt < 255u) {
                tl->cal_stable_cnt++;
            }
        } else {
            tl->cal_stable_cnt = 0u;
        }
        bool timeout = (now_ms - tl->cal_start_ms) >= NYAN_CAL_TIMEOUT_MS;
        if (tl->cal_stable_cnt >= NYAN_CAL_STABLE_FRAMES || timeout) {
            tl->cal_settled = 1u;
            tl->cal_win_ms = now_ms;
            for (unsigned i = 0; i < TL_CH; ++i) {
                tl->cal_sum[i] = 0u;
                tl->cal_min[i] = 0xFFFFu;
                tl->cal_max[i] = 0u;
                tl->cal_n[i] = 0u;
            }
        }
        return;
    }

    /* ---- 阶段2: 采均值窗口 ---- */
    for (unsigned i = 0; i < TL_CH; ++i) {
        uint16_t v = tl->raw[i];
        if (v < tl->cal_min[i]) {
            tl->cal_min[i] = v;
        }
        if (v > tl->cal_max[i]) {
            tl->cal_max[i] = v;
        }
        tl->cal_sum[i] += v;
        if (tl->cal_n[i] < 0xFFFEu) {
            tl->cal_n[i]++;
        }
    }
    if ((now_ms - tl->cal_win_ms) < NYAN_CAL_MS) {
        return;
    }

    /* ---- 阶段3: 收尾 + 验收 ----
     * 验收两条:
     *   (a) 任何一路峰峰值超过 NYAN_CAL_MAX_P2P  -> 这窗在跳, 作废;
     *   (b) 用刚算出来的基线立刻算一遍当前帧差值, 12 路以上偏出 1600 计数
     *       -> 基线明显是歪的, 作废.
     * 这是校准自身的验收; 过不了就整窗重来(最多 NYAN_CAL_RETRIES 次). */
    for (unsigned i = 0; i < TL_CH; ++i) {
        uint16_t mean = (uint16_t)(tl->cal_sum[i] / (tl->cal_n[i] ? tl->cal_n[i] : 1u));
        uint16_t p2p = (uint16_t)(tl->cal_max[i] > tl->cal_min[i]
                                      ? (uint16_t)(tl->cal_max[i] - tl->cal_min[i])
                                      : 0u);
        tl->base[i] = mean;
        uint32_t noise = (uint32_t)p2p * 2u + 16u;
        if (noise < NYAN_NOISE_MIN) {
            noise = NYAN_NOISE_MIN;
        }
        if (noise > NYAN_NOISE_MAX) {
            noise = NYAN_NOISE_MAX;
        }
        tl->noise[i] = (uint16_t)noise;
    }

    bool bad = false;
    unsigned drift_cnt = 0u;
    for (unsigned i = 0; i < TL_CH; ++i) {
        uint16_t p2p = (uint16_t)(tl->cal_max[i] > tl->cal_min[i]
                                      ? (uint16_t)(tl->cal_max[i] - tl->cal_min[i])
                                      : 0u);
        if (p2p > NYAN_CAL_MAX_P2P) {
            bad = true;
        }
        int32_t dd = (int32_t)tl->raw[i] - (int32_t)tl->base[i];
        if (dd < 0) {
            dd = -dd;
        }
        if (dd > (int32_t)NYAN_CAL_VERIFY_COUNTS) {
            drift_cnt++;
        }
    }
    if (drift_cnt >= NYAN_CAL_VERIFY_COUNT) {
        bad = true;
    }
    if (bad && tl->cal_retries < NYAN_CAL_RETRIES) {
        tl->cal_retries++;
        tl_restart_calibration(tl, now_ms);
        return;
    }

    for (unsigned i = 0; i < TL_CH; ++i) {
        tl->vmin[i] = (tl->cal_min[i] != 0xFFFFu) ? tl->cal_min[i] : tl->base[i];
        uint32_t vmax = (uint32_t)tl->base[i] + NYAN_SPAN_DEFAULT;
        if (vmax > 0xFFFFu) {
            vmax = 0xFFFFu;
        }
        tl->vmax[i] = (uint16_t)vmax;
    }
    tl->mass_start_ms = 0u;
    tl->rise_win_ms = now_ms ? now_ms : 1u;
    tl->rise_mask = 0u;
    tl->rise_cnt = 0u;
    tl->ready = true;
}

/* ------------------------------------------------------------------ */
/* 8. 背板手掌抑制                                                     */
/* ------------------------------------------------------------------ */

static void backpalm_task(tl_t *tl, uint32_t now_ms)
{
#if NYAN_BACKPALM_ENABLE
    uint8_t weak_on[TL_CH];
    uint8_t col_any[TL_COL];
    uint8_t col_full[TL_COL];
    unsigned weak_count = 0u;
    bool any_on = false;
    bool any_strong = false;

    for (unsigned i = 0; i < TL_COL; ++i) {
        col_any[i] = 0u;
        col_full[i] = 0u;
    }
    for (unsigned i = 0; i < TL_CH; ++i) {
        uint8_t v = tl->value[i];
        bool active = (v > NYAN_PRESS_VALUE) || tl->on[i];
        weak_on[i] = (active && v <= NYAN_BACKPALM_WEAK_MAX) ? 1u : 0u;
        if (tl->on[i]) {
            any_on = true;
        }
        if (v >= NYAN_STRONG_VALUE || (now_ms - tl->last_strong_ms[i]) < NYAN_BACKPALM_VETO_MS) {
            any_strong = true;
        }
        if (weak_on[i]) {
            weak_count++;
            col_any[(TL_CH - 1u - i) / 2u] = 1u;
        }
    }
    for (unsigned i = 0; i < TL_COL; ++i) {
        if (weak_on[TL_CH - 2u - 2u * i] && weak_on[TL_CH - 1u - 2u * i]) {
            col_full[i] = 1u;
        }
    }

    unsigned best_run = 0u, best_end = 0u, run = 0u;
    for (unsigned i = 0; i < TL_COL; ++i) {
        if (col_full[i]) {
            if (++run > best_run) {
                best_run = run;
                best_end = i;
            }
        } else {
            run = 0u;
        }
    }

    if (!tl->backpalm_suppress) {
        bool enter = (weak_count >= NYAN_BACKPALM_ENTER_CH) &&
                     (best_run >= NYAN_BACKPALM_ENTER_COLS) &&
                     !any_on && !any_strong;
        if (enter) {
            if (tl->backpalm_since == 0u) {
                tl->backpalm_since = now_ms ? now_ms : 1u;
            } else if ((now_ms - tl->backpalm_since) >= NYAN_BACKPALM_ENTER_MS) {
                tl->backpalm_suppress = 1u;
            }
        } else {
            tl->backpalm_since = 0u;
        }
    } else if (weak_count < NYAN_BACKPALM_KEEP_CH || any_on || any_strong) {
        /* 只要区内真的有人按、或者出现强信号, 立刻解除: 绝不跟真实输入抢 */
        tl->backpalm_suppress = 0u;
        tl->backpalm_since = 0u;
        tl->bp_region = 0u;
    }

    for (unsigned i = 0; i < TL_CH; ++i) {
        tl->hide[i] = 0u;
    }
    if (!tl->backpalm_suppress) {
        tl->bp_region = 0u;
        return;
    }

    unsigned lo = 0u, hi = 0u;
    bool has_blob = false;
    if (best_run > 0u) {
        lo = best_end + 1u - best_run;
        hi = best_end;
        has_blob = true;
    } else {
        unsigned any_run = 0u, any_end = 0u;
        run = 0u;
        for (unsigned i = 0; i < TL_COL; ++i) {
            if (col_any[i]) {
                if (++run > any_run) {
                    any_run = run;
                    any_end = i;
                }
            } else {
                run = 0u;
            }
        }
        if (any_run > 0u) {
            lo = any_end + 1u - any_run;
            hi = any_end;
            has_blob = true;
        }
    }
    if (has_blob) {
        while (lo > 0u && col_any[lo - 1u]) {
            lo--;
        }
        while (hi + 1u < TL_COL && col_any[hi + 1u]) {
            hi++;
        }
        if (!tl->bp_region) {
            tl->bp_lo = (uint8_t)lo;
            tl->bp_hi = (uint8_t)hi;
            tl->bp_region = 1u;
        } else {
            if (lo < tl->bp_lo) {
                tl->bp_lo = (uint8_t)lo;
            }
            if (hi > tl->bp_hi) {
                tl->bp_hi = (uint8_t)hi;
            }
        }
    }
    if (!tl->bp_region) {
        return;
    }

    for (unsigned i = 0; i < TL_CH; ++i) {
        if (!weak_on[i]) {
            continue;
        }
        if ((tl->backpalm_scope & ((uint32_t)1u << i)) == 0u) {
            continue;
        }
        /* 否决票 1: 这个通道最近 2 秒出过真信号(>WEAK_MAX), 不是手掌 */
        if ((now_ms - tl->last_strong_ms[i]) < NYAN_BACKPALM_VETO_MS) {
            continue;
        }
        unsigned col = (TL_CH - 1u - i) / 2u;
        if (col < tl->bp_lo || col > tl->bp_hi) {
            continue;
        }
        tl->hide[i] = 1u;
    }
#else
    (void)tl;
    (void)now_ms;
#endif
}

/* ------------------------------------------------------------------ */
/* 环境事件证据                                                        */
/* ------------------------------------------------------------------ */
static bool env_evidence(const int32_t *rest, unsigned n)
{
    if (n < 4u) {
        return false;
    }
    int32_t med = median_i32(rest, n);
    if (med < 0) {
        med = -med;
    }
    if (med < (int32_t)NYAN_COMMON_JUMP_COUNTS) {
        return false;
    }
    int32_t lo = rest[0], hi = rest[0];
    for (unsigned k = 1u; k < n; ++k) {
        if (rest[k] < lo) {
            lo = rest[k];
        }
        if (rest[k] > hi) {
            hi = rest[k];
        }
    }
    return (uint32_t)(hi - lo) <= (uint32_t)NYAN_COMMON_AGREE_BAND;
}

/* ------------------------------------------------------------------ */
/* 主评估                                                              */
/* ------------------------------------------------------------------ */

/* 强制松开一个通道: 基线重定到当前值(不是按时间屏蔽), 立刻归零又真正解决问题 */
static void force_release(tl_t *tl, unsigned i)
{
    tl->base[i] = tl->filt[i];
    tl->value[i] = 0u;
    tl->on[i] = 0u;
    tl->assisted[i] = 0u;
    tl->arm_cnt[i] = 0u;
    tl->rel_cnt[i] = 0u;
}

void tl_evaluate(tl_t *tl, uint32_t now_ms)
{
    if (now_ms == 0u) {
        now_ms = 1u;
    }

    /* ---- 0. 校准窗口 ---- */
    if (!tl->ready) {
        calibrate(tl, now_ms);
        return;
    }

    /* ---- 帧间隔 ---- */
    uint32_t dt = 15u;
    if (tl->last_eval_ms != 0u) {
        dt = now_ms - tl->last_eval_ms;
        if (dt == 0u) {
            dt = 1u;
        }
        if (dt > NYAN_FRAME_MAX_DT_MS) {
            dt = NYAN_FRAME_MAX_DT_MS;
        }
    }
    tl->last_eval_ms = now_ms;
    tl->dt_ms = (uint16_t)dt;
    tl->frames++;

    const uint8_t arm_frames = ms_to_frames(NYAN_ARM_MS, dt, NYAN_ARM_MAX_FRAMES);
    const uint8_t rel_frames = ms_to_frames(NYAN_RELEASE_MS, dt, NYAN_RELEASE_MAX_FRAMES);

    /* ---- 1. 每路 3 帧中值 + 量程跟踪 ---- */
    for (unsigned i = 0; i < TL_CH; ++i) {
        tl->hist[i][tl->hist_p[i]] = tl->raw[i];
        tl->hist_p[i] = (uint8_t)((tl->hist_p[i] + 1u) % 3u);
        if (tl->hist_n[i] < 3u) {
            tl->hist_n[i]++;
        }
        tl->filt[i] = median_u16(tl->hist[i], tl->hist_n[i]);

        /* 快值: 最近两个样本的极值(极性没锁定前按"越大越按"处理).
         * 中值要 3 个样本才动, 起手用它会晚 1 帧; 这里用 2 个样本的极值,
         * 单帧毛刺最多只占 1 个样本, 所以照样进不来. */
        {
            const uint8_t p0 = tl->hist_p[i];
            const uint8_t p1 = (uint8_t)((p0 + 2u) % 3u);   /* 上一个样本 */
            const uint16_t a = tl->hist[i][p0];             /* 最新 */
            const uint16_t b = tl->hist[i][p1];
            if (tl->polarity == NYAN_POLARITY_DOWN) {
                tl->fast[i] = (a < b) ? a : b;
            } else {
                tl->fast[i] = (a > b) ? a : b;
            }
        }

        uint16_t f = tl->filt[i];
        /* vmin 只认"连续 3 帧都在往下"才算新低(单帧下落是噪声) */
        if (f < tl->vmin[i]) {
            if (++tl->low_cnt[i] >= 3u) {
                tl->vmin[i] = f;
                tl->low_cnt[i] = 0u;
            }
        } else {
            tl->low_cnt[i] = 0u;
        }
        /* vmax 只认明显超出(死区 100) */
        if ((uint32_t)f > (uint32_t)tl->vmax[i] + 100u) {
            tl->vmax[i] = f;
        }
    }

    /* ---- 2. 极性投票 ---- */
    if (!tl->pol_locked) {
        unsigned up = 0u, dn = 0u, quiet = 0u;
        for (unsigned i = 0; i < TL_CH; ++i) {
            int32_t dev = (int32_t)tl->filt[i] - (int32_t)tl->vmin[i];
            if (dev >= NYAN_POLARITY_EVIDENCE_COUNTS) {
                up++;
            } else if (dev <= -(int32_t)NYAN_POLARITY_EVIDENCE_COUNTS) {
                dn++;
            } else {
                quiet++;
            }
        }
        unsigned moved = up + dn;
        if (moved >= 1u && moved <= NYAN_POLARITY_MAX_CHANS && quiet >= (TL_CH - 8u)) {
            if (up != 0u && dn == 0u) {
                if (tl->pol_vote_up < 255u) {
                    tl->pol_vote_up++;
                }
            } else if (dn != 0u && up == 0u) {
                if (tl->pol_vote_down < 255u) {
                    tl->pol_vote_down++;
                }
            }
        }
        if (tl->pol_vote_up >= NYAN_POLARITY_VOTES && tl->pol_vote_down == 0u) {
            tl->polarity = NYAN_POLARITY_UP;
            tl->pol_locked = 1u;
        } else if (tl->pol_vote_down >= NYAN_POLARITY_VOTES && tl->pol_vote_up == 0u) {
            tl->polarity = NYAN_POLARITY_DOWN;
            tl->pol_locked = 1u;
        }
    }

    /* ---- 3. 共模漂移: 整块面板被拿起/换桌子/整只手罩上来 ---- */
    int32_t d[TL_CH];
    bool env_frame = false;
    for (unsigned i = 0; i < TL_CH; ++i) {
        d[i] = signed_delta(tl, i, tl->filt[i]);
    }
    int32_t common = median_i32(d, TL_CH);
    if (common >= (int32_t)NYAN_COMMON_JUMP_COUNTS ||
        common <= -(int32_t)NYAN_COMMON_JUMP_COUNTS) {
        unsigned agree = 0u;
        unsigned tight = 0u;    /* 紧贴中值的通道(环境突变是"整板一致") */
        unsigned quiet = 0u;    /* 还在原位的通道 */
        for (unsigned i = 0; i < TL_CH; ++i) {
            int32_t dev = d[i] - common;
            if (dev < 0) {
                dev = -dev;
            }
            if ((uint32_t)dev <= (uint32_t)tl->noise[i] + NYAN_COMMON_AGREE_BAND) {
                agree++;
            }
            if ((uint32_t)dev <= (uint32_t)tl->noise[i] + 64u) {
                tight++;
            }
            int32_t absd = d[i] < 0 ? -d[i] : d[i];
            if ((uint32_t)absd <= (uint32_t)tl->noise[i] + 64u) {
                quiet++;
            }
        }
        /* 两组都在 = 这一帧正跨在台阶上(一部分通道已经跳过去了, 一部分还没).
         * 这种帧既不能拿来改基线, 更不能拿来判按键 —— 上一帧改基线,
         * 这一帧就会有一半通道凭空多出 common 的差值, 全靠它就够冒一堆假按下了. */
        bool straddle = (tight >= 8u && quiet >= 8u);
        if (straddle) {
            env_frame = true;
        } else if (agree >= NYAN_COMMON_AGREE_MIN) {
            for (unsigned i = 0; i < TL_CH; ++i) {
                /* 正在按的、或者刚按过的通道, 基线一律不动:
                 * 旧固件在这里把真按击的基线一起搬走, 是"按住突然断"的来源之一. */
                if (tl->on[i] || tl->freeze[i]) {
                    continue;
                }
                int32_t dev = d[i] - common;
                if (dev < 0) {
                    dev = -dev;
                }
                if ((uint32_t)dev > (uint32_t)tl->noise[i] + NYAN_COMMON_AGREE_BAND) {
                    continue;
                }
                int32_t next = (int32_t)tl->base[i] + common;
                tl->base[i] = (uint16_t)clamp_i32(next, 0, 0xFFFF);
                /* 重要: vmin/vmax 必须跟着一起平移.
                 * 否则 `lim = vmin + 30%*量程` 这个上限还卡在开机时的空闲底上,
                 * 基线被共模补偿搬到新环境后会被第 7 步每帧往回拽 1/4 -> 差值越来越大
                 * -> 打久了(面板发热、电容整体漂移)就开始自己触发. */
                tl->vmin[i] = (uint16_t)clamp_i32((int32_t)tl->vmin[i] + common, 0, 0xFFFF);
                tl->vmax[i] = (uint16_t)clamp_i32((int32_t)tl->vmax[i] + common, 0, 0xFFFF);
                tl->value[i] = 0u;
                tl->arm_cnt[i] = 0u;
                tl->rel_cnt[i] = 0u;
            }
            tl->mass_start_ms = 0u;
            /* 基线整体搬过以后, 本帧的 d 全部失效, 直接按新基线重算 */
            for (unsigned i = 0; i < TL_CH; ++i) {
                d[i] = signed_delta(tl, i, tl->filt[i]);
            }
            /* 这一帧是"环境事件帧": 整板在跳, 而 32 路是一路一路到的,
             * 帧内必然半新半旧, 任何按键判定都没有意义
             * (旧固件正是在这种帧上一次冒出十几个假按下 = 隔空触发).
             * 所以本帧只修正基线, 不跑按键状态机. 代价是 1 帧(~11ms)按键冻结. */
            env_frame = true;
        }
    }

    /* ---- 3b. 基线悬挂兜底 ---- */
    for (unsigned i = 0; i < TL_CH; ++i) {
        if (d[i] <= -(int32_t)NYAN_NEG_HANG_COUNTS) {
            if (tl->neg_since[i] == 0u) {
                tl->neg_since[i] = now_ms;
            } else if ((now_ms - tl->neg_since[i]) >= NYAN_NEG_HANG_MS) {
                tl->base[i] = tl->filt[i];
                tl->value[i] = 0u;
                tl->arm_cnt[i] = 0u;
                tl->rel_cnt[i] = 0u;
                tl->neg_since[i] = 0u;
                d[i] = 0;
            }
        } else {
            tl->neg_since[i] = 0u;
        }
    }

    /* ---- 4. 归一化强度 ---- */
    for (unsigned i = 0; i < TL_CH; ++i) {
        int32_t dd = d[i] - (int32_t)tl->noise[i];
        uint32_t counts = (dd > 0) ? (uint32_t)dd : 0u;
        uint32_t v;
#if NYAN_ADAPTIVE_GAIN
        v = (counts * 765u) / span_of(tl, i);
#else
        v = counts >> 5;
#endif
        if (v > 254u) {
            v = 254u;
        }
        if (counts < (uint32_t)NYAN_ABS_MIN_COUNTS) {
            v = 0u;
        }
        tl->value[i] = (uint8_t)v;
        /* 起手强度: 用 2 样本快值算, 比中值早 1 帧(只给"起手"用, 松手仍走中值) */
        {
            int32_t df = signed_delta(tl, i, tl->fast[i]);
            int32_t ddf = df - (int32_t)tl->noise[i];
            uint32_t cf = (ddf > 0) ? (uint32_t)ddf : 0u;
            uint32_t vf = cf >> 5;
            if (vf > 254u) {
                vf = 254u;
            }
            if (cf < (uint32_t)NYAN_ABS_MIN_COUNTS) {
                vf = 0u;
            }
            tl->value_arm[i] = (uint8_t)vf;
        }
        if (v >= NYAN_BACKPALM_WEAK_MAX) {
            tl->last_strong_ms[i] = now_ms;
        }
        /* 滑块平滑: 起手立刻跟, 松手缓落, 位置不抖 */
        if (v >= tl->strength[i]) {
            tl->strength[i] = (uint8_t)v;
        } else {
            uint8_t fall = (uint8_t)(tl->strength[i] / NYAN_STRENGTH_FALL_DIV);
            tl->strength[i] = (uint8_t)(tl->strength[i] - (fall ? fall : 1u));
        }
    }

    /* ---- 5. 迟滞 + 保持 + 邻域佐证 ----
     * env_frame(整板共模突变)时整帧跳过: 那一帧的 32 路是半新半旧的混合数据,
     * 拿它改按键状态就会凭空冒出假按下. 跳过 = 保持上一帧的按键状态 1 帧. */
    uint32_t assist_mask = 0u;   /* 本帧靠 assist 起手的通道(用于后面的"交接") */
    for (unsigned i = 0; i < TL_CH && !env_frame; ++i) {
        uint8_t v = tl->value[i];
        /* 起手相关的判据用快值(比中值早 1 帧); 松手/保持/桥接仍用中值 v */
        uint8_t va = tl->value_arm[i];
        if (va < v) {
            va = v;   /* 中值已经够了就不用等 */
        }
        bool on = tl->on[i] != 0u;

        if (!on) {
            /* 滑动跟随: 相邻已经按着, 且本通道不弱于相邻的 RATIO 关系, 就用低门限起手.
             * 这一条专门吃"滑过两列交界那一帧两边各一半"的空档.
             *
             * 关键约束: 佐证必须是**自己按出来的**通道(assisted == 0), 不能是被跟随
             * 顶上去的通道. 否则会链式传染 —— 一个弱通道被点亮后又成了相邻的佐证,
             * 整排一起烧起来(实测就是"触摸乱飞").
             * 佐证强度门槛可以放低到 NYAN_SLIDE_NEIGHBOUR_MIN, 因为"身份"这一层已经
             * 把链条掐死了; 点滑/轻滑(flick)正是需要这个更低的门槛才带得动. */
            uint8_t pth = (uint8_t)NYAN_PRESS_VALUE;
            uint8_t nb_best = 0u;
            for (unsigned k = 0; k < 3u; ++k) {
                unsigned nb = (k == 0u) ? (i ^ 1u) : ((k == 1u) ? (i - 2u) : (i + 2u));
                if (nb < TL_CH && tl->on[nb] && (tl->assisted[nb] == 0u) &&
                    tl->value[nb] >= (uint8_t)NYAN_SLIDE_NEIGHBOUR_MIN &&
                    tl->value[nb] > nb_best) {
                    nb_best = tl->value[nb];
                }
            }
            bool assist = false;
            if (nb_best != 0u && va >= NYAN_SLIDE_ASSIST_VALUE &&
                (uint32_t)va * NYAN_SLIDE_ASSIST_RATIO >=
                    (uint32_t)nb_best * (NYAN_SLIDE_ASSIST_RATIO - 1u)) {
                pth = (uint8_t)NYAN_SLIDE_ASSIST_VALUE;
                assist = true;   /* 相邻已经真按着, 不用再等确认帧 */
            }
            if (va >= NYAN_FAST_VALUE || assist) {
                tl->on[i] = 1u;
                tl->assisted[i] = assist ? 1u : 0u;   /* 记录"是跟随来的还是真按的" */
                tl->arm_cnt[i] = 0u;
                tl->rel_cnt[i] = 0u;
                tl->on_ms[i] = now_ms;
                if (assist) {
                    assist_mask |= (uint32_t)1u << i;
                }
            } else if (va >= pth) {
                if (tl->arm_cnt[i] < 255u) {
                    tl->arm_cnt[i]++;
                }
                if (tl->arm_cnt[i] >= arm_frames) {
                    tl->on[i] = 1u;
                    tl->assisted[i] = 0u;
                    tl->arm_cnt[i] = 0u;
                    tl->rel_cnt[i] = 0u;
                    tl->on_ms[i] = now_ms;
                }
            } else {
                tl->arm_cnt[i] = 0u;
            }
        } else {
            /* 相邻(同列另一排 / 相邻同排)正压着 -> 松开门限再降一档.
             * 滑动经过两列交界时电荷被平分, 单列必然塌一下, 这一档就是拿来吃这口的. */
            bool neigh = false;
            unsigned nb[3];
            nb[0] = i ^ 1u;
            nb[1] = (i >= 2u) ? (i - 2u) : 0xFFFFu;
            nb[2] = (i + 2u < TL_CH) ? (i + 2u) : 0xFFFFu;
            for (unsigned k = 0; k < 3u; ++k) {
                if (nb[k] < TL_CH && tl->value[nb[k]] >= NYAN_PRESS_VALUE) {
                    neigh = true;
                }
            }
            uint8_t rth = neigh ? (uint8_t)NYAN_BRIDGE_VALUE : (uint8_t)NYAN_RELEASE_VALUE;
            if (v >= rth) {
                tl->rel_cnt[i] = 0u;
            } else {
                if (tl->rel_cnt[i] < 255u) {
                    tl->rel_cnt[i]++;
                }
                if (tl->rel_cnt[i] >= rel_frames) {
                    tl->on[i] = 0u;
                    tl->assisted[i] = 0u;
                    tl->arm_cnt[i] = 0u;
                    tl->rel_cnt[i] = 0u;
                }
            }
        }
    }

    /* ---- 5a. 交接(handoff): 让位置"跳"而不是"磨" ----
     * 为什么需要: flick 在游戏侧是拿"触摸点位置的移动"判的. 如果 A 列松手前还保持
     * 12ms、B 列先亮, 两列会同时亮 1~2 帧 -> 位置停在两列中间 -> 不够"跳" -> 判不出 flick.
     * 反过来, 如果不保���, 交界那一帧会"什么都不亮" -> 滑条断.
     *
     * 两个需求其实可以同时满足: B 亮的**同一帧**, 把 A 立刻松掉.
     *   零空档(不丢滑条) + 零停留(位置当帧跳过去, flick 判得出).
     * 只对"本帧靠 assist 起手"的通道做, 而且只松那些**已经低于松开阈值**的邻居 ——
     * 只释放, 不点亮, 所以不可能造成乱触. */
    if (assist_mask != 0u && !env_frame) {
        for (unsigned i = 0; i < TL_CH; ++i) {
            if ((assist_mask & ((uint32_t)1u << i)) == 0u) {
                continue;
            }
            for (unsigned k = 0; k < 3u; ++k) {
                unsigned nb = (k == 0u) ? (i ^ 1u) : ((k == 1u) ? (i - 2u) : (i + 2u));
                if (nb >= TL_CH) {
                    continue;
                }
                if (tl->on[nb] && tl->value[nb] < NYAN_RELEASE_VALUE) {
                    tl->on[nb] = 0u;
                    tl->assisted[nb] = 0u;
                    tl->rel_cnt[nb] = 0u;
                }
            }
        }
    }

    /* ---- 5c. 迟滞带卡死保护 ----
     * 通道"按着"但强度已经掉到迟滞带(value < PRESS_VALUE, 即 26~49)超过 NYAN_STUCK_LOW_MS,
     * 说明手指其实已经离开了, 只是残留强度够不到松手门限. 强制释放并把基线重定到当前值.
     * 实测症状: 搓两下之后某一路永久 ON 40/254(游戏输入检查画面能直接看到). */
    if (!env_frame) {
        for (unsigned i = 0; i < TL_CH; ++i) {
            if (tl->on[i] && tl->value[i] < (uint8_t)NYAN_PRESS_VALUE) {
                if (tl->weak_ms[i] < 0xFFFFu) {
                    tl->weak_ms[i] = (uint16_t)(tl->weak_ms[i] + tl->dt_ms);
                }
                if (tl->weak_ms[i] >= NYAN_STUCK_LOW_MS) {
                    force_release(tl, i);
                    tl->weak_ms[i] = 0u;
                }
            } else {
                tl->weak_ms[i] = 0u;
            }
        }
    }

    /* ---- 5b. 冻结掩码: 本轮按下的通道 + 几何邻居, 下一轮不许跟基线 ---- */
    for (unsigned i = 0; i < TL_CH; ++i) {
        uint8_t fz = tl->on[i];
#if NYAN_FREEZE_NEIGHBOURS
        if (!fz && tl->on[i ^ 1u]) {
            fz = 1u;
        }
        if (!fz && i >= 2u && tl->on[i - 2u]) {
            fz = 1u;
        }
        if (!fz && (i + 2u < TL_CH) && tl->on[i + 2u]) {
            fz = 1u;
        }
#endif
        tl->freeze[i] = fz;
    }

    /* ---- 6. 环境事件否决 ---- */
    {
        unsigned active = 0u;
        for (unsigned i = 0; i < TL_CH; ++i) {
            if (tl->on[i]) {
                active++;
            }
        }
        /* 多路同时新升起: 只有"没参与的那些通道也整体一致地漂着"才算环境事件 */
        uint32_t rose = 0u;
        for (unsigned i = 0; i < TL_CH; ++i) {
            if (tl->on[i] && !tl->on_prev[i]) {
                rose |= (uint32_t)1u << i;
            }
        }
        if ((now_ms - tl->rise_win_ms) >= NYAN_MASS_RISE_MS) {
            tl->rise_win_ms = now_ms;
            tl->rise_mask = 0u;
            tl->rise_cnt = 0u;
        }
        if (rose) {
            for (unsigned i = 0; i < TL_CH; ++i) {
                if ((rose & ((uint32_t)1u << i)) == 0u) {
                    continue;
                }
                if ((tl->rise_mask & ((uint32_t)1u << i)) == 0u) {
                    tl->rise_mask |= (uint32_t)1u << i;
                    if (tl->rise_cnt < 0xFFFFu) {
                        tl->rise_cnt++;
                    }
                }
            }
            if (tl->rise_cnt >= NYAN_MASS_RISE_COUNT) {
                int32_t rest[TL_CH];
                unsigned n = 0u;
                for (unsigned i = 0; i < TL_CH; ++i) {
                    if ((tl->rise_mask & ((uint32_t)1u << i)) == 0u) {
                        rest[n++] = d[i];
                    }
                }
                if (env_evidence(rest, n)) {
                    for (unsigned i = 0; i < TL_CH; ++i) {
                        if ((tl->rise_mask & ((uint32_t)1u << i)) == 0u) {
                            continue;
                        }
                        if (tl->value[i] >= NYAN_STRONG_VALUE) {
                            continue;   /* 否决: 真按击不吃清理 */
                        }
                        tl->base[i] = tl->filt[i];
                        tl->value[i] = 0u;
                        tl->on[i] = 0u;
                        tl->arm_cnt[i] = 0u;
                        tl->rel_cnt[i] = 0u;
                    }
                }
                tl->rise_mask = 0u;
                tl->rise_cnt = 0u;
                tl->rise_win_ms = now_ms;
            }
        }

        if (active >= NYAN_MASS_ACTIVE_COUNT) {
            if (tl->mass_start_ms == 0u) {
                tl->mass_start_ms = now_ms;
            } else if ((now_ms - tl->mass_start_ms) >= NYAN_MASS_ACTIVE_MS) {
                int32_t rest[TL_CH];
                unsigned n = 0u;
                for (unsigned i = 0; i < TL_CH; ++i) {
                    if (!tl->on[i]) {
                        rest[n++] = d[i];
                    }
                }
                if (env_evidence(rest, n)) {
                    for (unsigned i = 0; i < TL_CH; ++i) {
                        if (tl->value[i] >= NYAN_STRONG_VALUE) {
                            continue;
                        }
                        tl->base[i] = tl->filt[i];
                        tl->value[i] = 0u;
                        tl->on[i] = 0u;
                        tl->arm_cnt[i] = 0u;
                        tl->rel_cnt[i] = 0u;
                    }
                    tl->mass_start_ms = 0u;
                }
            }
        } else {
            tl->mass_start_ms = 0u;
        }

        /* 弱信号长按 = 基线被顶起来的假按下.
         * NYAN_LATCH_WEAK_MS 填 0 = 关闭这条保护(默认关闭, 见 nyan_tune.h 的说明). */
        for (unsigned i = 0; i < TL_CH; ++i) {
            if (!tl->on[i]) {
                tl->idle_frames[i] = 0u;
                continue;
            }
            uint32_t held = now_ms - tl->on_ms[i];
#if NYAN_LATCH_WEAK_MS > 0
            if (tl->value[i] <= NYAN_LATCH_WEAK_VALUE && held >= NYAN_LATCH_WEAK_MS) {
                force_release(tl, i);
            } else if (held >= NYAN_STUCK_HARD_MS) {
                force_release(tl, i);
            }
#else
            if (held >= NYAN_STUCK_HARD_MS) {
                force_release(tl, i);
            }
#endif
        }
    }

    /* ---- 6b. 整板异常自愈(可选, 默认关) ----
     * 默认 NYAN_SELF_HEAL = 0: 它是保险不是修复. 基线逻辑对了就永远不该触发;
     * 触发只会把"基线歪了"这个症状糊成"闪一下然后能用", 更难查.
     * 调试期间保持关闭, 让问题暴露; 要上机保命再临时打开. */
#if NYAN_SELF_HEAL
    {
        unsigned on_cnt = 0u;
        for (unsigned i = 0; i < TL_CH; ++i) {
            if (tl->on[i]) {
                on_cnt++;
            }
        }
        int32_t med_d = median_i32(d, TL_CH);
        bool bad = (on_cnt >= NYAN_ALL_ON_COUNT) ||
                   (med_d <= (int32_t)NYAN_ALL_OFF_MED_COUNTS);
        if (bad) {
            if (tl->bad_since_ms == 0u) {
                tl->bad_since_ms = now_ms;
            } else if ((now_ms - tl->bad_since_ms) >= NYAN_ALL_ON_MS) {
                tl_restart_calibration(tl, now_ms);
                return;
            }
        } else {
            tl->bad_since_ms = 0u;
        }
    }
#endif

    /* ---- 7. 基线跟随 + 上限钳制 ---- */
    for (unsigned i = 0; i < TL_CH; ++i) {
        int32_t raw_d = (int32_t)tl->filt[i] - (int32_t)tl->base[i];
        int32_t abs_d = raw_d < 0 ? -raw_d : raw_d;

        /* 跟随窗口从"噪声"放宽到"噪声 + NYAN_BASE_SLEW_BAND":
         * 面板发热后每一路的漂移量不一样(不是单纯的共模), 只按噪声带宽跟的话
         * 跟不动 -> 偏得越来越远 -> 打久了就开始自己触发.
         * 真实按压 >=1600 计数, 远大于这个带宽, 所以不会把按压吃掉.
         *
         * 另外: 强度低于起手门限(value < PRESS_VALUE)的通道, 即使还"按着"也允许跟.
         * 否则会死锁 —— 手指离开后残留落在迟滞带(26~49)时, 值 >= 松手门限永远不松,
         * 而"按着"又冻结基线 -> 差值永远不掉 -> 某一路永久 ON 40/254(实测踩过). */
        if (!tl->freeze[i] &&
            tl->value[i] < (uint8_t)NYAN_PRESS_VALUE &&
            abs_d <= (int32_t)tl->noise[i] + (int32_t)NYAN_BASE_SLEW_BAND) {
            tl->base[i] = (uint16_t)clamp_i32((int32_t)tl->base[i] +
                                                  (raw_d / (int32_t)(1 << NYAN_BASE_SLEW_SHIFT)),
                                              0, 0xFFFF);
        }
        if (tl->on[i]) {
            tl->idle_frames[i] = 0u;
        } else if (tl->value[i] == 0u) {
            if (tl->idle_frames[i] < 0xFFFFu) {
                tl->idle_frames[i]++;
            }
        }

        /* 上限: 基线最多爬到量程的 30%. 这一条是"按住/长滑不断"的核心:
         * 没有上限时基线会朝手指爬, 差值越来越小, 最后自己把自己判成松手.
         * 但只对空闲通道生效 —— 正在按的通道动它的基线只会把强度虚抬. */
        if (!tl->on[i] && !tl->freeze[i]) {
            int32_t lim = (int32_t)tl->vmin[i] +
                          ((int32_t)span_of(tl, i) * (int32_t)NYAN_BASE_LIMIT_PCT) / 100;
            if ((int32_t)tl->base[i] > lim) {
                tl->base[i] = (uint16_t)(tl->base[i] - (uint16_t)((tl->base[i] - lim + 3) / 4));
            }
            if ((int32_t)tl->base[i] < (int32_t)tl->vmin[i]) {
                tl->base[i] = tl->vmin[i];
            }
        }
        /* 空闲足够久 & 明显高于历史最低 -> 让 vmin 慢慢回涨, 防止量程被拉爆 */
        if (tl->idle_frames[i] > 300u && (int32_t)tl->filt[i] > (int32_t)tl->vmin[i]) {
            tl->vmin[i]++;
        }
    }

    /* ---- 8. 背板手掌 ---- */
    backpalm_task(tl, now_ms);

    for (unsigned i = 0; i < TL_CH; ++i) {
        tl->on_prev[i] = tl->on[i];
    }
}

/* ------------------------------------------------------------------ */
/* 输出                                                                */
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
    return tl->on[ch] != 0u && tl->hide[ch] == 0u;
}

uint8_t tl_value(const tl_t *tl, uint8_t ch)
{
    return (ch < TL_CH) ? tl->value[ch] : 0u;
}

uint8_t tl_strength(const tl_t *tl, uint8_t ch)
{
    return (ch < TL_CH) ? tl->strength[ch] : 0u;
}

uint16_t tl_raw(const tl_t *tl, uint8_t ch)
{
    return (ch < TL_CH) ? tl->raw[ch] : 0u;
}

uint16_t tl_baseline(const tl_t *tl, uint8_t ch)
{
    return (ch < TL_CH) ? tl->base[ch] : 0u;
}

uint8_t tl_polarity(const tl_t *tl)
{
    return tl->polarity;
}
