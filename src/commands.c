/* commands.c —— CDC 命令 (0xAF ~ 0xBD)
 *
 * AIR 标定(原 0xBC)已删除 —— 那是净室版自己加的废案, 与本固件无关.
 * 现在保留: 0xAF API / 0xB0 检测 / 0xB1 输入 / 0xB2 灯帧 / 0xB3~0xB6 配置 /
 *          0xB7 进 BOOTSEL / 0xB8 触摸复位 / 0xB9 跑马灯 / 0xBA AIR 调试 /
 *          0xBB 触摸原始值 / 0xBD 触摸统计
 */
#include "commands.h"

#include <string.h>

#include "air.h"
#include "config.h"
#include "modes.h"
#include "nyan_tune.h"
#include "pico/bootrom.h"
#include "pico/time.h"
#include "touch.h"
#include "tusb.h"

#define CMD_GET_API       0xAFu
#define CMD_DETECT        0xB0u
#define CMD_GET_INPUT     0xB1u
#define CMD_SET_LEDS      0xB2u
#define CMD_GET_CONFIG    0xB3u
#define CMD_SAVE_CONFIG   0xB4u
#define CMD_ERASE_CONFIG  0xB5u
#define CMD_SET_CONFIG    0xB6u
#define CMD_BOOTLOADER    0xB7u
#define CMD_TOUCH_RESET   0xB8u
#define CMD_MARQUEE       0xB9u
#define CMD_AIR_DEBUG     0xBAu
#define CMD_TOUCH_RAW     0xBBu
#define CMD_TOUCH_STATS   0xBDu
#define CMD_FW_ID         0xBEu   /* 读固件标识: 12 字节 ASCII */
#define CMD_TOUCH_DRIFT   0xBFu   /* 触摸漂移: 32 路 int16 base-base_init, 64 字节 */

static uint8_t state = 0;   /* 0 = 等命令, 1 = 收载荷 */
static uint8_t pending_cmd = 0;
static uint16_t need = 0;
static uint16_t got = 0;
static uint8_t payload[128];
static uint32_t last_rx_ms = 0;
static uint32_t payload_start_ms = 0;
static bool ever_rx = false;
#define CDC_PAYLOAD_TIMEOUT_MS 500u

static void cdc_write_all(const uint8_t *data, uint16_t len)
{
    uint16_t sent = 0;
    absolute_time_t deadline = make_timeout_time_ms(50);
    while (sent < len) {
        uint16_t chunk = (uint16_t)(len - sent);
        uint32_t written = tud_cdc_write(data + sent, chunk);
        sent = (uint16_t)(sent + written);
        if (written == 0u) {
            tud_cdc_write_flush();
            if (tud_cdc_connected() == 0u || time_reached(deadline)) {
                break;
            }
            tight_loop_contents();
        }
    }
    tud_cdc_write_flush();
}

static void build_input_report(uint8_t report[33])
{
    uint8_t *out = report;
#if NYAN_CDC_HYBRID
    /* 混合口径: 按下报真实强度, 松开报 0; 保持/桥接期间给活底, 免得游戏侧当松手 */
    for (unsigned i = 0; i < 32u; ++i) {
        if (!touch_emit((uint8_t)i)) {
            out[i] = 0u;
        } else {
            uint8_t v = touch_data[i];
            out[i] = (v > (uint8_t)NYAN_CDC_FLOOR) ? v : (uint8_t)NYAN_CDC_FLOOR;
        }
    }
#elif NYAN_CDC_BINARY
    /* 送判定后的按键状态 0/128 */
    for (unsigned i = 0; i < 32u; ++i) {
        out[i] = touch_emit((uint8_t)i) ? (uint8_t)NYAN_CDC_PRESS_VALUE : 0u;
    }
#else
    /* 模拟量口径(默认):
     *   判定为按下 -> 报强度, 但**至少 NYAN_CDC_ANALOG_FLOOR(96)**
     *   没判定按下 -> 报 0
     * 为什么要那个地板: 老固件报的是 0/128, 游戏侧阈值设 60 照样能过.
     * 只报模拟强度时, 轻按只有 46~59, 阈值 60 就会"打不上".
     * 加地板以后, 游戏侧阈值只要 <=96 都等价, 手感不再被阈值绑架;
     * 强按仍然能报 100~254, 力度信息还在. 蹭/靠近因为没判定按下, 一律报 0. */
    for (unsigned i = 0; i < 32u; ++i) {
        if (!touch_emit((uint8_t)i)) {
            out[i] = 0u;
            continue;
        }
        uint8_t v = touch_data[i];
        out[i] = (v > (uint8_t)NYAN_CDC_ANALOG_FLOOR) ? v
                                                      : (uint8_t)NYAN_CDC_ANALOG_FLOOR;
    }
#endif
    out[32] = air_bitmap();
}

/* ---------- 附加延迟 (配置 latency: 0~15 毫秒) ----------
 * 控制面板里有"附加延迟"滑条, 但 v3 只把 latency 存进配置, 从来没用过 ——
 * 等于这个旋钮是摆设. 这里按 v2 的做法: 1ms 一格延迟线, 第 latency 格的旧值.
 * 延迟线在主循环里每 1ms 推一格, 与 0xB1 被问的频率无关. */
#define INPUT_LAT_DEPTH 16u

static uint8_t  input_lat_line[INPUT_LAT_DEPTH][33];
static uint32_t input_lat_last_ms = 0u;
static bool     input_lat_have = false;

static void input_latency_tick(void)
{
    uint32_t now = to_ms_since_boot(get_absolute_time());
    if (input_lat_have && (now - input_lat_last_ms) < 1u) {
        return;
    }
    input_lat_have = true;
    input_lat_last_ms = now ? now : 1u;
    for (unsigned i = INPUT_LAT_DEPTH - 1u; i > 0u; --i) {
        memcpy(input_lat_line[i], input_lat_line[i - 1u], sizeof(input_lat_line[0]));
    }
    build_input_report(input_lat_line[0]);
}

static void input_report_delay(uint8_t out[33])
{
    uint8_t lat = config_get()->latency;
    if (lat == 0u || !input_lat_have) {
        build_input_report(out);
        return;
    }
    if (lat >= INPUT_LAT_DEPTH) {
        lat = (uint8_t)(INPUT_LAT_DEPTH - 1u);
    }
    /* 附加延迟只延迟 32 路滑条(与 v2 一致); AIR 位保持实时, 否则 AIR 会被一起拖 late. */
    memcpy(out, input_lat_line[lat], 32u);
    out[32] = air_bitmap();
}

static void execute(uint8_t command)
{
    switch (command) {
    case CMD_GET_API: {
        /* 与原版一致: 0x21 */
        uint8_t value = 0x21u;
        cdc_write_all(&value, 1u);
        break;
    }
    case CMD_DETECT: {
        uint8_t value = CMD_DETECT;
        cdc_write_all(&value, 1u);
        break;
    }
    case CMD_GET_INPUT: {
        uint8_t report[33];
        input_report_delay(report);
        cdc_write_all(report, sizeof(report));
        break;
    }
    case CMD_GET_CONFIG: {
        uint8_t raw[CONFIG_SIZE];
        config_read_raw(raw);
        cdc_write_all(raw, sizeof(raw));
        break;
    }
    case CMD_SAVE_CONFIG:
        config_save();
        break;
    case CMD_ERASE_CONFIG:
        config_reset();
        break;
    case CMD_BOOTLOADER:
        reset_usb_boot(0, 0);
        break;
    case CMD_TOUCH_RESET:
        touch_reset();
        break;
    case CMD_MARQUEE:
        modes_marquee(true);
        break;
    case CMD_AIR_DEBUG: {
        uint8_t out[27];
        unsigned p = 0;
        for (unsigned i = 0; i < 6; ++i) {
            out[p++] = (uint8_t)(air_raw[i] & 0xFFu);
            out[p++] = (uint8_t)(air_raw[i] >> 8);
        }
        for (unsigned i = 0; i < 6; ++i) {
            uint16_t h = (uint16_t)air_height[i];
            out[p++] = (uint8_t)(h & 0xFFu);
            out[p++] = (uint8_t)(h >> 8);
        }
        uint16_t merged = (uint16_t)air_merged;
        out[p++] = (uint8_t)(merged & 0xFFu);
        out[p++] = (uint8_t)(merged >> 8);
        out[p++] = air_bitmap();
        cdc_write_all(out, sizeof(out));
        break;
    }
    case CMD_TOUCH_RAW: {
        uint8_t out[128];
        touch_debug_raw(out);
        cdc_write_all(out, sizeof(out));
        break;
    }
    case CMD_TOUCH_STATS: {
        /* 12 字节: frames(u32) dt_ms(u16) timeouts(u32) polarity(u8) 保留(u8) */
        touch_stats_t s = touch_stats();
        uint8_t out[12];
        out[0] = (uint8_t)(s.frames & 0xFFu);
        out[1] = (uint8_t)((s.frames >> 8) & 0xFFu);
        out[2] = (uint8_t)((s.frames >> 16) & 0xFFu);
        out[3] = (uint8_t)((s.frames >> 24) & 0xFFu);
        out[4] = (uint8_t)(s.dt_ms & 0xFFu);
        out[5] = (uint8_t)(s.dt_ms >> 8);
        out[6] = (uint8_t)(s.timeouts & 0xFFu);
        out[7] = (uint8_t)((s.timeouts >> 8) & 0xFFu);
        out[8] = (uint8_t)((s.timeouts >> 16) & 0xFFu);
        out[9] = (uint8_t)((s.timeouts >> 24) & 0xFFu);
        out[10] = s.polarity;
        out[11] = s.drift_max;   /* 原来保留; 现在 = 最大漂移/32 (0..255) */
        cdc_write_all(out, sizeof(out));
        break;
    }
    case CMD_TOUCH_DRIFT: {
        /* 64 字节: 32 路 int16 小端, 值 = base - 标定完成时的 base_init */
        uint8_t out[64];
        touch_debug_drift(out);
        cdc_write_all(out, sizeof(out));
        break;
    }
    case CMD_FW_ID: {
        /* 测试号自报: 固定 12 字节 ASCII, 不足补 0 */
        uint8_t out[32];
        memset(out, 0, sizeof(out));
        const char *id = NYAN_FW_ID;
        for (unsigned i = 0; i < sizeof(out) && id[i] != 0; ++i) {
            out[i] = (uint8_t)id[i];
        }
        cdc_write_all(out, sizeof(out));
        break;
    }
    default:
        break;
    }
}

void commands_poll(void)
{
    input_latency_tick();

    if (state != 0u) {
        uint32_t now = to_ms_since_boot(get_absolute_time());
        if (!tud_cdc_connected() ||
            (now - payload_start_ms) >= CDC_PAYLOAD_TIMEOUT_MS) {
            state = 0u;
            pending_cmd = 0u;
            need = 0u;
            got = 0u;
            return;
        }
    }

    if (state == 0u) {
        uint8_t command = 0;
        if (tud_cdc_read(&command, 1u) == 1u) {
            last_rx_ms = to_ms_since_boot(get_absolute_time());
            ever_rx = true;
            if (command == CMD_SET_LEDS) {
                state = 1u;
                pending_cmd = command;
                payload_start_ms = to_ms_since_boot(get_absolute_time());
                need = 96u;
                got = 0u;
            } else if (command == CMD_SET_CONFIG) {
                state = 1u;
                pending_cmd = command;
                payload_start_ms = to_ms_since_boot(get_absolute_time());
                need = 128u;
                got = 0u;
            } else {
                execute(command);
            }
        }
        return;
    }

    while (got < need) {
        uint8_t chunk[64];
        uint16_t want = (uint16_t)(need - got);
        if (want > sizeof(chunk)) {
            want = sizeof(chunk);
        }
        uint32_t available = tud_cdc_available();
        if (available == 0u) {
            return;
        }
        if (available < want) {
            want = (uint16_t)available;
        }
        uint32_t n = tud_cdc_read(chunk, want);
        if (n == 0u) {
            return;
        }
        memcpy(payload + got, chunk, n);
        got = (uint16_t)(got + n);
    }

    if (pending_cmd == CMD_SET_LEDS) {
        modes_host_payload(payload);
    } else if (pending_cmd == CMD_SET_CONFIG) {
        config_apply_raw(payload);
    }
    last_rx_ms = to_ms_since_boot(get_absolute_time());
    ever_rx = true;
    state = 0u;
}

uint32_t commands_last_rx_ms(void)
{
    return ever_rx ? last_rx_ms : 0u;
}
