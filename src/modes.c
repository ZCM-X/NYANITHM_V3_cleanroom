/* modes.c —— 键位 / 6K 鼠标 / 灯效
 *
 * 相对旧固件的改动只有三处, 全在"输出端":
 *   1) 判定统一走 touch_emit() —— 帧锁 + 迟滞 + 保持后的结果;
 *   2) HID 层加"最小驻留": 一个键一旦发出去至少按住 NYAN_HID_MIN_HOLD_MS,
 *      松手最多延后这么久. 解决两个真实丢键场景:
 *        a) 按下和松开落在同一个 USB 轮询间隔里 -> 只有最后一次状态被发出去,
 *           这一次按击对游戏等于不存在(短滑/快滑就是这样掉的);
 *        b) 游戏对过短的按键有最小判定长度, 1 帧按击直接被吞.
 *   3) 6K 鼠标按键同样走 touch_emit.
 */
#include "modes.h"

#include <string.h>

#include "air.h"
#include "board.h"
#include "commands.h"
#include "config.h"
#include "hid.h"
#include "lamp.h"
#include "leds.h"
#include "nyan_tune.h"
#include "pico/time.h"
#include "touch.h"

/* ---------- 4K / 6K 键位 ---------- */

static const uint8_t k4k_usage[4] = {0x0Eu, 0x0Du, 0x09u, 0x07u};       /* K J F D */
static const uint8_t k6k_usage[6] = {0x04u, 0x16u, 0x07u, 0x0Du, 0x0Eu, 0x0Fu}; /* A S D J K L */

/* 6K 每个键占两列(下排): 列 1-2 / 3-4 / 5-6 / 9-10 / 11-12 / 13-14 */
static const uint8_t k6k_first_col[6] = {1u, 3u, 5u, 9u, 11u, 13u};

/* ---------- HID 最小驻留 ---------- */

#define KBD_KEY_SLOTS    (0x65u - 0x04u + 1u)

static bool     key_held[KBD_KEY_SLOTS];
static uint32_t key_on_ms[KBD_KEY_SLOTS];

static void key_apply(uint8_t usage, bool want, uint32_t now)
{
    if (usage < 0x04u || usage > 0x65u) {
        return;
    }
    uint8_t slot = (uint8_t)(usage - 0x04u);

    if (want) {
        if (!key_held[slot]) {
            key_held[slot] = true;
            key_on_ms[slot] = now;
        }
        hid_kbd_add(usage);
        return;
    }

    if (!key_held[slot]) {
        return;
    }
    if ((now - key_on_ms[slot]) >= NYAN_HID_MIN_HOLD_MS) {
        key_held[slot] = false;
        return;                      /* 到点了, 真的松手 */
    }
    hid_kbd_add(usage);              /* 还没到最小驻留: 继续按住 */
}

/* ---------- 6K 鼠标参数 ---------- */
#define MOUSE_TICK_MS            5
#define MOUSE_POS_MIN_STRENGTH   24
#define MOUSE_POS_MIN_PEAK       10
#define MOUSE_POS_SMOOTH         1
#define MOUSE_TRAVEL_X4          20      /* 有效行程 5 列, 以第 7.5 列为中心 */
#define MOUSE_GAP_FIRST_COL      7
#define MOUSE_GAP_COLS           2
#define MOUSE_BTN_MIN_STRENGTH   30
#define MOUSE_Y_ABS              16384

static bool mouse_left_held = false;
static bool mouse_right_held = false;

/* ---------- 灯效状态 ---------- */
static bool marquee = false;
static uint8_t host_frame[LED_COUNT][3];
static bool host_active = false;

bool modes_mouse_left(void)  { return mouse_left_held; }
bool modes_mouse_right(void) { return mouse_right_held; }

void modes_marquee(bool on)
{
    marquee = on;
}

bool modes_marquee_active(void)
{
    return marquee;
}

static uint8_t scale8(uint8_t value, uint8_t factor)
{
    return (uint8_t)(((uint16_t)value * factor) / 255u);
}

void modes_host_payload(const uint8_t payload[96])
{
    const nyan_config_t *cfg = config_get();
    bool gap_dim = (cfg->cfg0 & CFG0_GAP_DIM) != 0;
    for (unsigned i = 0; i < LED_COUNT; ++i) {
        uint8_t b = payload[i * 3u + 0u];
        uint8_t r = payload[i * 3u + 1u];
        uint8_t g = payload[i * 3u + 2u];
        r = scale8(r, cfg->light_limit);
        g = scale8(g, cfg->light_limit);
        b = scale8(b, cfg->light_limit);
        if (gap_dim && (i % 2u) != 0u) {
            r >>= 2;
            g >>= 2;
            b >>= 2;
        }
        /* 主机载荷的序号与灯带物理序号相反(0xB2/灯阵口径一致) */
        host_frame[LED_COUNT - 1u - i][0] = r;
        host_frame[LED_COUNT - 1u - i][1] = g;
        host_frame[LED_COUNT - 1u - i][2] = b;
    }
    host_active = true;
    marquee = false;
}

/* 4K / 6K 键位可在配置面板里改: 配置里存的是 HID Keyboard usage,
 * 0 或超出键盘描述符范围(0x04..0x65)的按默认值走. */
static uint8_t key_usage_or_default(uint8_t usage, uint8_t def)
{
    if (usage >= 0x04u && usage <= 0x65u) {
        return usage;
    }
    return def;
}

/* ---------- 键盘 ---------- */

static void keyboard_task(void)
{
    const nyan_config_t *cfg = config_get();
    bool reverse = (cfg->cfg1 & CFG1_REVERSE_TOUCH) != 0;
    uint32_t now = to_ms_since_boot(get_absolute_time());

    hid_kbd_begin();

    if (cfg->mode == MODE_CHUNITHM) {
        if (cfg->cfg1 & CFG1_TOUCH_KEYBOARD) {
            for (unsigned ch = 0; ch < TOUCH_CHANNEL_COUNT; ++ch) {
                uint8_t index = reverse ? (uint8_t)(31u - ch) : (uint8_t)ch;
                uint8_t def = (uint8_t)(0x04u + index);
                key_apply(key_usage_or_default(cfg->key_chuni[ch], def),
                          touch_emit((uint8_t)ch), now);
            }
        }
    } else if (cfg->mode == MODE_4K) {
        for (unsigned i = 0; i < 4; ++i) {
            bool pressed = false;
            for (unsigned j = 0; j < 8; ++j) {
                if (touch_emit((uint8_t)(i * 8u + j))) {
                    pressed = true;
                    break;
                }
            }
            key_apply(key_usage_or_default(cfg->key4[i], k4k_usage[i]), pressed, now);
        }
    } else if (cfg->mode == MODE_6K) {
        for (unsigned i = 0; i < 6; ++i) {
            bool pressed = false;
            for (unsigned j = 0; j < 2; ++j) {
                if (touch_emit(touch_lower_channel(k6k_first_col[i] + j))) {
                    pressed = true;
                    break;
                }
            }
            key_apply(key_usage_or_default(cfg->key6[i], k6k_usage[i]), pressed, now);
        }
    }

    if (cfg->cfg1 & CFG1_AIR_KEYBOARD) {
        for (unsigned i = 0; i < 6; ++i) {
            key_apply(key_usage_or_default(cfg->key_air[i], (uint8_t)(0x3Cu + i)),
                      air_keys[i], now);   /* 默认 F3..F8 */
        }
    }

    hid_kbd_flush();
}

/* ---------- 6K 鼠标 ---------- */

static uint16_t mouse_slider_x(void)
{
    uint32_t weighted = 0, total = 0, peak = 0;
    uint32_t side_weighted = 0, side_total = 0;

    for (unsigned col = 0; col < TOUCH_COL_COUNT; ++col) {
        uint16_t strength = touch_strength(touch_upper_channel(col));
        weighted += (uint32_t)strength * col;
        total += strength;
        if (col < MOUSE_GAP_FIRST_COL ||
            col >= MOUSE_GAP_FIRST_COL + MOUSE_GAP_COLS) {
            side_weighted += (uint32_t)strength * col;
            side_total += strength;
        }
        if (strength > peak) {
            peak = strength;
        }
    }

    if (total < MOUSE_POS_MIN_STRENGTH || peak < MOUSE_POS_MIN_PEAK) {
        return 0xFFFFu;
    }
    if (side_total >= MOUSE_POS_MIN_STRENGTH) {
        weighted = side_weighted;
        total = side_total;
    }

    int32_t travel = MOUSE_TRAVEL_X4 * 16;
    if (travel < 64) {
        travel = 64;
    }
    int32_t pos64 = (int32_t)((weighted * 64u) / total) - (480 - travel / 2);
    pos64 = pos64 * 32767 / travel;
    if (pos64 < 0) {
        pos64 = 0;
    } else if (pos64 > 32767) {
        pos64 = 32767;
    }
    return (uint16_t)pos64;
}

static void mouse_task(void)
{
    static uint32_t last_report_ms = 0;
    static uint8_t last_buttons = 0;
    static int32_t smoothed_x = -1;
    static int32_t last_sent_x = -1;

    uint8_t left_ch = touch_lower_channel(0);                     /* 最左空闲列 */
    uint8_t right_ch = touch_lower_channel(TOUCH_COL_COUNT - 1u);  /* 最右空闲列 */

    mouse_left_held = touch_emit(left_ch) ||
                      (touch_strength(left_ch) >= MOUSE_BTN_MIN_STRENGTH);
    mouse_right_held = touch_emit(right_ch) ||
                       (touch_strength(right_ch) >= MOUSE_BTN_MIN_STRENGTH);

    uint8_t buttons = 0;
    if (mouse_left_held) {
        buttons |= 0x01u;
    }
    if (mouse_right_held) {
        buttons |= 0x02u;
    }

    uint16_t raw_x = mouse_slider_x();
    if (raw_x != 0xFFFFu) {
        if (smoothed_x < 0) {
            smoothed_x = raw_x;
        } else {
            smoothed_x = (smoothed_x * MOUSE_POS_SMOOTH + raw_x) / (MOUSE_POS_SMOOTH + 1);
        }
    }

    bool have_position = (smoothed_x >= 0);
    int32_t x = have_position ? smoothed_x : (last_sent_x >= 0 ? last_sent_x : 0);
    bool buttons_changed = (buttons != last_buttons);
    bool position_changed = have_position && (x != last_sent_x);

    uint32_t now = to_ms_since_boot(get_absolute_time());
    if (!buttons_changed && (!position_changed || now - last_report_ms < MOUSE_TICK_MS)) {
        return;
    }
    if (!hid_mouse_ready()) {
        return;
    }
    if (hid_mouse_send(buttons, (uint16_t)x, MOUSE_Y_ABS)) {
        last_buttons = buttons;
        last_sent_x = x;
        last_report_ms = now;
    }
}

/* ---------- 灯效 ---------- */

static void hsv_to_rgb(uint8_t h, uint8_t s, uint8_t v,
                       uint8_t *r, uint8_t *g, uint8_t *b)
{
    (void)s;
    uint8_t region = (uint8_t)(h / 43u);
    uint8_t frac = (uint8_t)((h - region * 43u) * 6u);
    uint8_t p = 0;
    uint8_t q = (uint8_t)((v * (255u - frac)) / 255u);
    uint8_t t = (uint8_t)((v * frac) / 255u);
    switch (region) {
    case 0: *r = v; *g = t; *b = p; break;
    case 1: *r = q; *g = v; *b = p; break;
    case 2: *r = p; *g = v; *b = t; break;
    case 3: *r = p; *g = q; *b = v; break;
    case 4: *r = t; *g = p; *b = v; break;
    default: *r = v; *g = p; *b = q; break;
    }
}

static void marquee_task(uint32_t now)
{
    const nyan_config_t *cfg = config_get();
    uint8_t level = cfg->light_limit;
    /* 跑马灯: 相位按时间推进. 原来写的是 now/4, 每 4ms 色相+1 -> 整条灯跑一圈只要
     * 约 1 秒, 明显"起飞". 现在放慢到 1/NYAN_MARQUEE_DIV, 一格/16ms(约 4 秒一圈). */
    uint8_t phase = (uint8_t)((now / NYAN_MARQUEE_DIV) & 0xFFu);
    for (unsigned i = 0; i < LED_COUNT; ++i) {
        uint8_t r, g, b;
        hsv_to_rgb((uint8_t)(phase + i * 8u), 255, level, &r, &g, &b);
        leds_set(i, r, g, b);
    }
}

/* 空闲彩虹流水: 主机/游戏没有连着时显示(官方 normal 模式同款),
 * 按时间推进色相(每 NYAN_RAINBOW_STEP_MS 一格), 不受主循环速度影响;
 * 被按住的列显示白光反馈.
 *
 * 白光反馈的判据: 原来用 touch_data[] > 65 —— 那是**模拟强度**的门限,
 * 跟"判定有没有按下"(50) 不是一回事, 于是出现"游戏认、灯不认".
 * 现在直接跟判定结果(touch_emit)走: 判定按下 = 白光, 与固件判定永远一致. */
static void rainbow_task(void)
{
    static uint32_t last_step_ms = 0u;
    static uint8_t offset = 0;

    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if (last_step_ms != 0u && (now - last_step_ms) < (uint32_t)NYAN_RAINBOW_STEP_MS) {
        return;
    }
    last_step_ms = now ? now : 1u;

    const nyan_config_t *cfg = config_get();
    uint8_t level = cfg->light_limit;

    for (unsigned i = 0; i < LED_COUNT; ++i) {
        uint8_t r, g, b;
        hsv_to_rgb((uint8_t)(i * 256u / LED_COUNT + offset), 255, level, &r, &g, &b);
        if ((i % 2u) == 0u &&
            (touch_emit((uint8_t)(31u - i)) || touch_emit((uint8_t)(30u - i)))) {
            r = level;
            g = level;
            b = level;
        }
        leds_set(i, r, g, b);
    }
    offset++;
}

/* 4K / 6K 灯效: 先把整帧算到 want[] 里再一次性写.
 * 以前是先 leds_fill(...) 再逐个改: fill 会把上一帧的值改掉(dirty 置位), 后面的
 * 逐灯写入又把它改回来 -> 最终帧没变但 dirty 一直是 true -> 主循环每圈都在重发整帧,
 * 相邻两帧之间没有 WS2812 需要的复位低电平 -> 灯带错位/频闪. 只改 4K/6K 会中招
 * (彩虹/主机灯帧都是一帧算好只写一次), 所以只有 4K/6K 闪. */
static void leds_4k_task(void)
{
    const nyan_config_t *cfg = config_get();
    uint8_t level = cfg->light_limit;
    uint8_t dim = scale8(8u, level);
    uint8_t want[LED_COUNT][3];

    for (unsigned i = 0; i < LED_COUNT; ++i) {
        want[i][0] = dim;
        want[i][1] = dim;
        want[i][2] = dim;
    }
    for (unsigned sep = 0; sep < 3; ++sep) {
        uint8_t index = (uint8_t)(7u + sep * 8u);
        want[index][0] = scale8(255u, level);
        want[index][1] = 0u;
        want[index][2] = scale8(255u, level);
    }

    for (unsigned key = 0; key < 4; ++key) {
        bool pressed = false;
        for (unsigned j = 0; j < 8; ++j) {
            unsigned ch = key * 8u + j;
            if (touch_emit((uint8_t)ch)) {
                pressed = true;
                break;
            }
        }
        uint8_t first = (uint8_t)(0u + (3u - key) * 8u);   /* key0 -> led24 */
        uint8_t value = pressed ? level : dim;
        for (unsigned j = 0; j < 7; ++j) {
            want[first + j][0] = value;
            want[first + j][1] = value;
            want[first + j][2] = 0u;
        }
    }
    for (unsigned i = 0; i < LED_COUNT; ++i) {
        leds_set(i, want[i][0], want[i][1], want[i][2]);
    }
}

static void leds_6k_task(void)
{
    const nyan_config_t *cfg = config_get();
    uint8_t level = cfg->light_limit;
    uint8_t dim = scale8(25u, level);
    uint8_t want[LED_COUNT][3];

    memset(want, 0, sizeof(want));

    /* 六个键的灯珠: 2,3,4 / 6,7,8 / 10,11,12 / 18,19,20 / 22,23,24 / 26,27,28 */
    static const uint8_t first[6] = {2u, 6u, 10u, 18u, 22u, 26u};
    static const uint8_t hue[6][3] = {
        {1u, 0u, 0u}, {0u, 1u, 0u}, {0u, 0u, 1u},
        {1u, 0u, 0u}, {0u, 1u, 0u}, {0u, 0u, 1u},
    };
    for (unsigned key = 0; key < 6; ++key) {
        bool pressed = false;
        for (unsigned j = 0; j < 2; ++j) {
            if (touch_emit(touch_lower_channel(k6k_first_col[key] + j))) {
                pressed = true;
                break;
            }
        }
        uint8_t value = pressed ? level : dim;
        for (unsigned j = 0; j < 3; ++j) {
            want[first[key] + j][0] = (uint8_t)(hue[key][0] * value);
            want[first[key] + j][1] = (uint8_t)(hue[key][1] * value);
            want[first[key] + j][2] = (uint8_t)(hue[key][2] * value);
        }
    }

    /* 鼠标左右键: 两端空闲区, 紫色 */
    uint8_t idle = scale8(25u, level);
    uint8_t left = mouse_left_held ? level : idle;
    uint8_t right = mouse_right_held ? level : idle;
    want[0][0] = left;   want[0][1] = 0u;    want[0][2] = left;
    want[1][0] = left;   want[1][1] = 0u;    want[1][2] = left;
    want[29][0] = right; want[29][1] = 0u;   want[29][2] = right;
    want[30][0] = right; want[30][1] = 0u;   want[30][2] = right;

    for (unsigned i = 0; i < LED_COUNT; ++i) {
        leds_set(i, want[i][0], want[i][1], want[i][2]);
    }
}

static void chunithm_leds_task(void)
{
    const nyan_config_t *cfg = config_get();
    uint32_t last_rx = commands_last_rx_ms();
    bool io_connected = (last_rx != 0u) &&
        (to_ms_since_boot(get_absolute_time()) - last_rx <= 2000u);

    if (io_connected) {
        /* 游戏连着时以主机 0xB2 灯帧为准(动态光此时不接管, 与官方一致) */
        if (host_active) {
            for (unsigned i = 0; i < LED_COUNT; ++i) {
                leds_set(i, host_frame[i][0], host_frame[i][1], host_frame[i][2]);
            }
        }
        return; /* 还没收到灯帧: 保持当前灯态 */
    }

    if (cfg->cfg0 & CFG0_DYNAMIC_LIGHT) {
        /* 未连接且启用动态光: 显示灯阵最新帧(还没有数据就保持) */
        if (lamp_is_active()) {
            const uint8_t (*lamp)[3] = lamp_frame();
            uint8_t level = cfg->light_limit;
            bool gap_dim = (cfg->cfg0 & CFG0_GAP_DIM) != 0;
            for (unsigned i = 0; i < LED_COUNT; ++i) {
                uint8_t r = scale8(lamp[i][0], level);
                uint8_t g = scale8(lamp[i][1], level);
                uint8_t b = scale8(lamp[i][2], level);
                if (gap_dim && (i & 1u) != 0u) {
                    r >>= 2;
                    g >>= 2;
                    b >>= 2;
                }
                leds_set(LED_COUNT - 1u - i, r, g, b);
            }
        }
        return;
    }

    /* 未连接且未启用动态光: 空闲彩虹 attract 灯效(官方 normal 模式同款) */
    rainbow_task();
}

static void status_led_task(void)
{
    const nyan_config_t *cfg = config_get();
    if (marquee) {
        leds_status(0u, scale8(128u, cfg->light_limit), 0u);
    } else if (cfg->mode == MODE_4K) {
        leds_status(0u, scale8(128u, cfg->light_limit), 0u);
    } else if (cfg->mode == MODE_6K) {
        leds_status(scale8(128u, cfg->light_limit), 0u, scale8(128u, cfg->light_limit));
    } else {
        leds_status(0u, 0u, scale8(64u, cfg->light_limit));
    }
}

/* ---------- 对外 ---------- */

void modes_init(void)
{
    host_active = false;
    marquee = false;
    memset(host_frame, 0, sizeof(host_frame));
    memset(key_held, 0, sizeof(key_held));
    memset(key_on_ms, 0, sizeof(key_on_ms));
    mouse_left_held = false;
    mouse_right_held = false;
}

void modes_update(void)
{
    const nyan_config_t *cfg = config_get();
    uint32_t now = to_ms_since_boot(get_absolute_time());

    /* 背面手掌抑制范围: 6K 上排是鼠标摇杆, 只允许隐藏下排键通道 */
    touch_backpalm_scope((cfg->mode == MODE_6K) ? 0xAAAAAAAAu : 0xFFFFFFFFu);

    keyboard_task();
    if (cfg->mode == MODE_6K) {
        mouse_task();
    } else {
        mouse_left_held = false;
        mouse_right_held = false;
    }

    if (marquee) {
        marquee_task(now);
    } else if (cfg->mode == MODE_4K) {
        leds_4k_task();
    } else if (cfg->mode == MODE_6K) {
        leds_6k_task();
    } else {
        chunithm_leds_task();
    }
    status_led_task();
    leds_flush();
}
