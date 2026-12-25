/* air.c —— AIR 硬件层 + 判定, 判定逻辑照搬 v2 原版
 *
 * 为什么改成 v2 原版:
 *   净室版(v3)自己发明了一套"多路合并成单一高度 -> 游戏阶梯 -> kGameMask"的映射.
 *   而 v2 原版是"6 个高度带, 一个带命中就点亮对应 bit", 直接把 6bit 位图发上去.
 *   信号对不上就先回到已知能跑的那套, 这是唯一能证伪的做法.
 *
 * v2 原版判定(逐字照搬, 见 Nyanithm_firmware 的 src/hw_devices.cpp: updateAir):
 *   1. 每路异步读; 只有真的来了新样本才更新该路高度(= raw + heightOffset)
 *   2. dH = ((airMax - airMin) * 21) >> 7
 *   3. 对 j = 0..5: 只要 ANY 一-路的高度落在
 *        [airMin + dH*j - heightRange, airMin + dH*(j+1) + heightRange]
 *      里, 就让 airKeys[j] = true
 *   4. 这一轮没有任何新样本 -> 直接返回(不重算)
 *
 * 说明: 这一版**不做**中值/成立确认/掉档保持/死读数识别.
 * 那些是优化, 但先把"能出档"这件事做实; 要加也是一条一条加, 一次只加一条.
 */
#include "air.h"

#include "board.h"
#include "config.h"
#include "nyan_tune.h"
#include "pico/time.h"
#include "vl53l0x.h"

/* 上场/自愈(保留) */
#define AIR_BOOT_SETTLE_MS       10
#define AIR_INIT_TRIES           3u
#define AIR_INIT_RETRY_MS        5u
#define AIR_START_SPREAD_MS      3u
#define AIR_REVIVE_SILENT_MS     8000u
#define AIR_REVIVE_COOLDOWN_MS   8000u
#define AIR_REVIVE_MAX_TRIES     3u

/* v2 原版的 heightRange: 带上下各留 10mm 的搭接 */
#define AIR_BAND_SLACK           10

#define AIR_INVALID_MM           30000

static vl53_t sensors[AIR_SENSOR_COUNT];

uint16_t air_raw[AIR_SENSOR_COUNT];
int16_t air_height[AIR_SENSOR_COUNT];
int16_t air_merged = AIR_INVALID_MM;
bool air_keys[6];

static uint32_t last_sample_ms[AIR_SENSOR_COUNT];
static uint32_t arm_ms[AIR_SENSOR_COUNT];
static uint32_t revive_ms[AIR_SENSOR_COUNT];
static uint8_t revive_tries[AIR_SENSOR_COUNT];
static uint32_t last_air_update_ms;

/* 每个档位自己的输出状态与翻转计时(去抖用) */

/* 单路"初始化 -> 启动连续测距", 失败自动重试.
 * 六路同一时刻开始测距会互相串扰, 逐路启动把测量窗口摊开. */
static bool air_boot_sensor(unsigned index)
{
    uint32_t now = to_ms_since_boot(get_absolute_time());
    bool ok = false;
    for (unsigned attempt = 0; attempt < AIR_INIT_TRIES && !ok; ++attempt) {
        if (!vl53_mux_select(index)) {
            continue;
        }
        ok = vl53_init(&sensors[index], index == 5u ? 30000u : 20000u);
        if (!ok) {
            sleep_ms(AIR_INIT_RETRY_MS);
        }
    }
    if (!ok) {
        return false;
    }
    vl53_start_continuous(&sensors[index]);
    arm_ms[index] = now ? now : 1u;
    return true;
}

void air_init(void)
{
    last_air_update_ms = 0u;
    vl53_bus_init();
    sleep_ms(AIR_BOOT_SETTLE_MS);

    for (unsigned i = 0; i < AIR_SENSOR_COUNT; ++i) {
        sensors[i].address = AIR_SENSOR_ADDRESS;
        air_raw[i] = 4093u;
        air_height[i] = 4094;
        last_sample_ms[i] = 0u;
        arm_ms[i] = 0u;
        revive_ms[i] = 0u;
        revive_tries[i] = 0u;
    }
    air_merged = AIR_INVALID_MM;
    for (unsigned j = 0; j < 6; ++j) {
        air_keys[j] = false;
    }

    for (unsigned i = 0; i < AIR_SENSOR_COUNT; ++i) {
        air_boot_sensor(i);
        sleep_ms(AIR_START_SPREAD_MS);
    }
}

/* 掉线自愈: 某路完全没有样本才重初始化 */
static void air_revive_check(uint32_t now)
{
    /* 不要要求先有一颗传感器成功出数。
     * 所有路同时初始化失败时，旧代码 bus_alive 永远为 false，导致自愈逻辑
     * 永远不执行，只有整机重启才能恢复。每一路按 arm_ms/last_sample_ms
     * 自己计时即可覆盖“全失败”和“单路掉线”两种情况。 */
    for (unsigned i = 0; i < AIR_SENSOR_COUNT; ++i) {
        if (revive_tries[i] >= AIR_REVIVE_MAX_TRIES) {
            continue;
        }
        bool silent = (last_sample_ms[i] != 0u)
                          ? ((now - last_sample_ms[i]) >= AIR_REVIVE_SILENT_MS)
                          : ((now - arm_ms[i]) >= AIR_REVIVE_SILENT_MS);
        if (!silent) {
            continue;
        }
        if (revive_ms[i] != 0u && (now - revive_ms[i]) < AIR_REVIVE_COOLDOWN_MS) {
            continue;
        }
        revive_tries[i]++;
        revive_ms[i] = now ? now : 1u;
        air_boot_sensor(i);
        return;
    }
}

void air_update(void)
{
    uint32_t now = to_ms_since_boot(get_absolute_time());
    if (last_air_update_ms != 0u &&
        (now - last_air_update_ms) < 10u) {
        return;
    }
    last_air_update_ms = now;

    const nyan_config_t *cfg = config_get();

    /* ---- 1. 每路异步读, 只有来了新样本才更新该路 ---- */
    bool updated = false;
    for (unsigned i = 0; i < AIR_SENSOR_COUNT; ++i) {
        if (!vl53_mux_select(i)) {
            continue;
        }
        uint16_t range = 0;
        if (vl53_read_if_ready(&sensors[i], &range)) {
            air_raw[i] = range;
            last_sample_ms[i] = now ? now : 1u;
            revive_tries[i] = 0u;
            int32_t h = (int32_t)range + (int32_t)cfg->height_offset[i];
            if (h < 0) {
                h = 0;
            } else if (h > AIR_INVALID_MM) {
                h = AIR_INVALID_MM;
            }
            air_height[i] = (int16_t)h;
            updated = true;
        }
    }

    air_revive_check(now);

        /* 没有新样本时保持输出，但传感器全部超时就清掉旧 AIR，避免粘档。 */
    if (!updated) {
        bool all_stale = true;
        for (unsigned i = 0; i < AIR_SENSOR_COUNT; ++i) {
            if (last_sample_ms[i] != 0u &&
                (now - last_sample_ms[i]) < NYAN_AIR_SAMPLE_STALE_MS) {
                all_stale = false;
                break;
            }
        }
        if (all_stale) {
            air_merged = AIR_INVALID_MM;
            for (unsigned j = 0; j < 6u; ++j) {
                air_keys[j] = false;
            }
        }
        return;
    }

    int32_t air_min = (int32_t)cfg->air_min;
    int32_t air_max = (int32_t)cfg->air_max;
    if (air_max <= air_min) {
        air_min = 55;
        air_max = 255;
    }
    int32_t d_h = (((int32_t)air_max - (int32_t)air_min) * 21) >> 7;
    if (d_h <= 0) {
        d_h = 1;
    }

    /* ---- 2. 6 个高度带, 任一路命中就点亮对应 bit ----
     * 这是 v2 原版 `updateAir()` 的判定, 逐字照搬:
     *   dH = ((airMax - airMin) * 21) >> 7
     *   for j: 任一路 airMin+dH*j-10 <= h <= airMin+dH*(j+1)+10  ->  bit j
     * 没有任何中值/确认/保持/迟滞. 之前加过"起手 30ms 确认", 实测会把快速抬手漏成
     * "air 灰了", 所以全部撤掉. */
    int16_t best = AIR_INVALID_MM;
    for (int j = 0; j < 6; ++j) {
        int32_t lo = (int32_t)air_min + d_h * j - AIR_BAND_SLACK;
        int32_t hi = (int32_t)air_min + d_h * (j + 1) + AIR_BAND_SLACK;
        bool detected = false;
        for (unsigned i = 0; i < AIR_SENSOR_COUNT; ++i) {
            int32_t h = (int32_t)air_height[i];
            if (h >= lo && h <= hi) {
                detected = true;
                if ((int16_t)h > best) {
                    best = (int16_t)h;   /* 0xBA 调试用的"最高命中高度" */
                }
                break;
            }
        }
        air_keys[j] = detected;
    }
    air_merged = best;
}

uint8_t air_bitmap(void)
{
    uint8_t mask = 0;
    for (unsigned i = 0; i < 6; ++i) {
        if (air_keys[i]) {
            mask |= (uint8_t)(1u << i);
        }
    }
    return mask;
}
