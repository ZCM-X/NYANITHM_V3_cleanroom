/* tests/host/test_logic.c —— 判定核心的主机端单测
 *
 * 这里链接的是 src/touch_logic.c 和 src/air_filter.c —— 它们不依赖 Pico SDK,
 * 所以任何一台有 C 编译器的机器都能跑:
 *
 *     cc -std=c11 -O2 -Iinclude tests/host/test_logic.c \
 *        src/touch_logic.c src/air_filter.c -o test_logic && ./test_logic
 *
 * 注意: 本机(写这份代码的机器)没有 C 编译器, 所以这份测试没有在本机跑过;
 * 同等的场景验证走的是 tools/touch_model.py(逐行镜像 + 物理模型, 已跑出结果).
 * 这份文件的用处是: 换到有编译器的机器上时, 一条命令就能守住这些行为不被改坏.
 */
#include <stdio.h>
#include <string.h>

#include "air_filter.h"
#include "board.h"
#include "nyan_tune.h"
#include "touch_logic.h"

static int g_fail = 0;

#define CHECK(cond, msg)                                            \
    do {                                                            \
        if (!(cond)) {                                              \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, msg);    \
            g_fail++;                                               \
        }                                                           \
    } while (0)

/* ------------------------------------------------------------------ */
/* 触摸: 逐字节灌一帧                                                  */
/* ------------------------------------------------------------------ */
static uint16_t g_idle[TL_CH];

static void panel_init(uint16_t idle)
{
    for (unsigned i = 0; i < TL_CH; ++i) {
        g_idle[i] = idle;
    }
}

/* delta[ch] 是这一帧每路的增量; 返回用掉之后的 now */
static uint32_t feed_frame(tl_t *tl, const int16_t delta[TL_CH], uint32_t now)
{
    for (unsigned ch = 0; ch < TL_CH; ++ch) {
        int32_t v = (int32_t)g_idle[ch] + delta[ch];
        if (v < 0) {
            v = 0;
        }
        if (v > 0xFFFF) {
            v = 0xFFFF;
        }
        tl_note_sample(tl, (uint8_t)ch, (uint16_t)v, now);
        now += 1u;                       /* 通道是逐个到的, 一帧 ~11ms */
    }
    return now;
}

static void boot(tl_t *tl, uint32_t *now)
{
    int16_t zero[TL_CH];
    memset(zero, 0, sizeof(zero));
    tl_reset(tl, 1u);
    *now = 10u;
    while (!tl_ready(tl)) {
        *now = feed_frame(tl, zero, *now);
        if (tl_frame_due(tl, *now)) {
            tl_evaluate(tl, *now);
        }
        *now += 1u;
    }
}

static void step(tl_t *tl, const int16_t delta[TL_CH], uint32_t *now, int frames)
{
    for (int k = 0; k < frames; ++k) {
        *now = feed_frame(tl, delta, *now);
        if (tl_frame_due(tl, *now)) {
            tl_evaluate(tl, *now);
        }
        *now += 2u;
    }
}

/* ------------------------------------------------------------------ */
/* 1. 点击 -> 按下 -> 松手                                              */
/* ------------------------------------------------------------------ */
static void test_frame_gate_and_calibration(void)
{
    tl_t tl;
    uint32_t now;
    panel_init(12000u);
    boot(&tl, &now);

    /* 校准窗口累加超过 16 位后，基线仍应接近空闲值。 */
    CHECK(tl_baseline(&tl, 0u) >= 11980u && tl_baseline(&tl, 0u) <= 12020u,
          "校准累加不能溢出 16 位");

    /* 没有新 UART 样本时，主循环重复调用 frame_due 不得重复判定。 */
    CHECK(!tl_frame_due(&tl, now + 100u), "无新样本不能重复消费旧帧");
}

static void test_downward_baseline_follow(void)
{
    tl_t tl;
    uint32_t now;
    panel_init(12000u);
    boot(&tl, &now);
    tl_force_polarity(&tl, NYAN_POLARITY_UP);

    int16_t d[TL_CH];
    memset(d, 0, sizeof(d));
    for (int k = 0; k < 80; ++k) {
        d[0] = (int16_t)(-k);
        step(&tl, d, &now, 1);
    }
    CHECK(tl_baseline(&tl, 0u) < 12000u, "基线向下漂移也必须跟随");
}

static void test_tap(void)
{
    tl_t tl;
    uint32_t now;
    panel_init(12000u);
    boot(&tl, &now);

    int16_t d[TL_CH];
    memset(d, 0, sizeof(d));
    d[30 - 2 * 5] = 2400;      /* 第 5 列上排 */
    d[31 - 2 * 5] = 2200;

    step(&tl, d, &now, 3);
    CHECK(tl_emit(&tl, (uint8_t)(30 - 2 * 5)), "轻拍 60ms: 应该按下");
    CHECK(tl_value(&tl, (uint8_t)(30 - 2 * 5)) >= NYAN_PRESS_VALUE, "轻拍: 强度应过门限");

    memset(d, 0, sizeof(d));
    step(&tl, d, &now, 8);
    CHECK(!tl_emit(&tl, (uint8_t)(30 - 2 * 5)), "松手 8 帧后应释放");
}

/* ------------------------------------------------------------------ */
/* 2. 单帧毛刺不许出键                                                 */
/* ------------------------------------------------------------------ */
static void test_spike(void)
{
    tl_t tl;
    uint32_t now;
    panel_init(12000u);
    boot(&tl, &now);

    int16_t d[TL_CH];
    memset(d, 0, sizeof(d));
    d[30 - 2 * 6] = 3200;
    d[31 - 2 * 6] = 3000;
    step(&tl, d, &now, 1);      /* 只有一帧 */

    for (unsigned i = 0; i < TL_CH; ++i) {
        CHECK(!tl_emit(&tl, (uint8_t)i), "单帧 3200 毛刺不许出键(3 帧中值应该吃掉)");
    }
}

/* ------------------------------------------------------------------ */
/* 3. 负方向耦合(手在面板背面)不许出键                                  */
/* ------------------------------------------------------------------ */
static void test_negative_coupling(void)
{
    tl_t tl;
    uint32_t now;
    panel_init(12000u);
    boot(&tl, &now);

    int16_t d[TL_CH];
    memset(d, 0, sizeof(d));
    for (unsigned c = 4; c <= 8; ++c) {
        d[30 - 2 * c] = -1800;
        d[31 - 2 * c] = -1700;
    }
    for (int k = 0; k < 20; ++k) {
        step(&tl, d, &now, 1);
        for (unsigned i = 0; i < TL_CH; ++i) {
            CHECK(!tl_emit(&tl, (uint8_t)i), "反方向耦合不许当成按下(极性判定)");
        }
    }
}

/* ------------------------------------------------------------------ */
/* 4. 滑动经过交界时不许断                                              */
/* ------------------------------------------------------------------ */
static void test_slide(void)
{
    tl_t tl;
    uint32_t now;
    panel_init(12000u);
    boot(&tl, &now);

    /* 手指从第 2 列滑到第 12 列, 每帧走 0.5 列, 模拟电荷在两列之间平分 */
    for (unsigned k = 0; k <= 20; ++k) {
        double pos = 2.0 + 0.5 * (double)k;
        int16_t d[TL_CH];
        memset(d, 0, sizeof(d));
        for (unsigned c = 0; c < TOUCH_COL_COUNT; ++c) {
            double w = 1.0 - (double)((c > pos) ? (c - pos) : (pos - c)) / 1.5;
            if (w <= 0.0) {
                continue;
            }
            uint16_t amp = (uint16_t)(2400.0 * w);
            d[30 - 2 * c] = (int16_t)amp;
            d[31 - 2 * c] = (int16_t)((amp * 92u) / 100u);
        }
        step(&tl, d, &now, 1);

        /* 这一帧至少要有某一列是按下的, 否则游戏就"滑空了" */
        int any = 0;
        for (unsigned i = 0; i < TL_CH; ++i) {
            if (tl_emit(&tl, (uint8_t)i)) {
                any = 1;
            }
        }
        CHECK(any, "滑动过程中每一帧都必须有按键, 否则滑条会断");
    }
}

/* ------------------------------------------------------------------ */
/* 5. AIR: 单帧毛刺不许出档 / 单路孤立不许出档                          */
/* ------------------------------------------------------------------ */
static void test_air(void)
{
    af_t af;
    af_reset(&af);

    int16_t h[AF_SENSORS];
    for (int k = 0; k < 6; ++k) {
        h[k] = AF_INVALID;
        af_update(&af, h, 0xFFu, 80, 270, 87, 27, 10, (uint32_t)k * 10u);
    }
    CHECK(af_mask(&af) == 0u, "没有手时不许出 AIR");

    /* 单帧假读数 120mm */
    h[2] = 120;
    af_update(&af, h, 0x04u, 80, 270, 87, 27, 10, 100u);
    CHECK(af_mask(&af) == 0u, "单帧 120mm 假读数不许出档(3 样本中值)");
    h[2] = AF_INVALID;
    af_update(&af, h, 0x00u, 80, 270, 87, 27, 10, 110u);
    CHECK(af_mask(&af) == 0u, "毛刺之后也不许出档");

    /* 真手: 连续 4 路压在 150mm, 连续 3 个样本 */
    for (int r = 0; r < 4; ++r) {
        for (int k = 0; k < 6; ++k) {
            h[k] = AF_INVALID;
        }
        h[2] = 150;
        h[3] = 148;
        h[4] = 152;
        h[5] = 149;
        af_update(&af, h, 0x3Cu, 80, 270, 87, 27, 10, (uint32_t)(200 + r * 10));
    }
    CHECK(af_mask(&af) != 0u, "四路连续印证应该出 AIR 档位");
}

int main(void)
{
    test_frame_gate_and_calibration();
    test_downward_baseline_follow();
    test_tap();
    test_spike();
    test_negative_coupling();
    test_slide();
    test_air();
    if (g_fail == 0) {
        printf("ALL PASS\n");
        return 0;
    }
    printf("%d FAILED\n", g_fail);
    return 1;
}
