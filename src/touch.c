/* touch.c —— 触摸板硬件层
 *
 * 这里只做三件事: 收字节、按帧锁调度、把判定结果挂到对外接口上.
 * 所有"判得多准"的逻辑都在 touch_logic.c, 那边可以脱离硬件跑测试.
 */
#include "touch.h"

#include <string.h>

#include "board.h"
#include "config.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "hardware/uart.h"
#include "leds.h"
#include "nyan_tune.h"
#include "pico/time.h"
#include "touch_logic.h"

static tl_t tl;

uint8_t touch_data[TOUCH_CHANNEL_COUNT];

/* ---- UART 接收: 0xBB + 通道号 + 16bit 小端 ---- */

static uint8_t rx_state = 0;
static uint8_t rx_index = 0;
static uint8_t rx_data[2];

static void touch_process_byte(uint8_t byte, uint32_t now)
{
    switch (rx_state) {
    case 0:
        if (byte == 0xBBu) {
            rx_state = 1;
        }
        break;
    case 1:
        rx_index = byte;
        rx_state = 2;
        break;
    case 2:
        rx_data[0] = byte;
        rx_state = 3;
        break;
    case 3:
        rx_data[1] = byte;
        rx_state = 0;
        if (rx_index < TOUCH_CHANNEL_COUNT) {
            uint16_t value = (uint16_t)rx_data[0] | ((uint16_t)rx_data[1] << 8);
            tl_note_sample(&tl, rx_index, value, now);
        }
        break;
    default:
        rx_state = 0;
        break;
    }
}

static void touch_irq_handler(void)
{
    /* 一帧 128 字节在 115200 下要 11ms, 时间戳取一次就够(单帧内抖动不影响判定) */
    uint32_t now = to_ms_since_boot(get_absolute_time());
    while (uart_is_readable(uart0)) {
        touch_process_byte((uint8_t)uart_getc(uart0), now);
    }
}

void touch_init(void)
{
    uart_init(uart0, TOUCH_UART_BAUD);
    gpio_set_function(PIN_TOUCH_RX, GPIO_FUNC_UART);
    gpio_set_function(PIN_TOUCH_TX, GPIO_FUNC_UART);
    uart_set_format(uart0, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(uart0, true);
    irq_set_exclusive_handler(UART0_IRQ, touch_irq_handler);
    irq_set_enabled(UART0_IRQ, true);
    uart_set_irq_enables(uart0, true, false);

    /* 必须显式复位判定状态: 靠静态变量全零的话 cal_start_ms = 0,
     * 第一帧算下来 (now - 0) 早就超过校准窗口, 会在"只采了1帧"的情况下直接定基线
     * (上一版就是这么把整板送成常亮的). 这里从 now 开始正经开一窗. */
    tl_reset(&tl, to_ms_since_boot(get_absolute_time()));
}

void touch_reset(void)
{
    uart_set_irq_enables(uart0, false, false);
    uart_deinit(uart0);

    /* 官方 0xB8 行为: 在触摸前端复位脚(GPIO14)上打一个低脉冲, 然后重新校准 */
    gpio_init(PIN_TOUCH_TX);
    gpio_set_dir(PIN_TOUCH_TX, GPIO_OUT);
    gpio_put(PIN_TOUCH_TX, 1);
    sleep_ms(10);
    gpio_put(PIN_TOUCH_TX, 0);
    sleep_ms(10);
    gpio_put(PIN_TOUCH_TX, 1);

    memset(touch_data, 0, sizeof(touch_data));
    rx_state = 0;
    tl_reset(&tl, to_ms_since_boot(get_absolute_time()));

    touch_init();
}

void touch_update(void)
{
    uint32_t now = to_ms_since_boot(get_absolute_time());

    /* 每通道阈值(官方 threshold[32]) + 拍缝优化参数: 每圈从配置同步, 面板改完立即生效 */
    {
        const nyan_config_t *cfg = config_get();
        tl_set_thresholds(&tl, cfg->threshold, cfg->threshold_mg,
                          (cfg->cfg1 & CFG1_ENABLE_MERGE_GAP) != 0u);
    }

    /* fresh 是 IRQ 里置位的; 取走它必须原子, 否则会漏掉同一瞬间到达的那一路,
     * 那一帧就永远收不齐. 临界区只有几条指令, 不会丢 UART 数据(有 32 字节 FIFO). */
    uint32_t save = save_and_disable_interrupts();
    bool due = tl_frame_due(&tl, now);
    restore_interrupts(save);

    if (!due) {
        return;
    }

    /* 评估期间也暂时屏蔽 UART IRQ，避免 evaluator 读到一半时 raw 被另一半样本改写。
     * 评估只遍历 32 路，耗时远小于 UART FIFO 可承受的窗口。 */
    save = save_and_disable_interrupts();
    tl_evaluate(&tl, now);

    if (!tl_ready(&tl)) {
        restore_interrupts(save);
        memset(touch_data, 0, sizeof(touch_data));
        return;
    }
    for (unsigned i = 0; i < TOUCH_CHANNEL_COUNT; ++i) {
        touch_data[i] = tl_strength(&tl, i);
    }
    restore_interrupts(save);

}

void touch_backpalm_scope(uint32_t mask)
{
    tl_set_backpalm_scope(&tl, mask);}

bool touch_emit(uint8_t channel)
{
    return tl_emit(&tl, channel);
}

bool touch_instant(uint8_t channel)
{
    return tl_emit(&tl, channel);
}

bool touch_active(uint8_t channel)
{
    return tl_emit(&tl, channel);
}

uint16_t touch_strength(uint8_t channel)
{
    return tl_strength(&tl, channel);
}

/* 调试输出(0xBB): 32 路原始值 + 32 路基线(各 16bit 小端, 共 128 字节)
 * 格式与旧固件完全一致, 抓数工具不用改. */
void touch_debug_raw(uint8_t out[128])
{
    unsigned p = 0;
    for (unsigned i = 0; i < TOUCH_CHANNEL_COUNT; ++i) {
        uint16_t v = tl_raw(&tl, (uint8_t)i);
        out[p++] = (uint8_t)(v & 0xFFu);
        out[p++] = (uint8_t)(v >> 8);
    }
    for (unsigned i = 0; i < TOUCH_CHANNEL_COUNT; ++i) {
        uint16_t v = tl_baseline(&tl, (uint8_t)i);
        out[p++] = (uint8_t)(v & 0xFFu);
        out[p++] = (uint8_t)(v >> 8);
    }
}

touch_stats_t touch_stats(void)
{
    touch_stats_t s;
    s.frames = tl.frames;
    s.dt_ms = tl.dt_ms;
    s.timeouts = tl.timeouts;
    s.polarity = tl_polarity(&tl);
    unsigned max_abs = 0u;
    for (unsigned i = 0; i < TOUCH_CHANNEL_COUNT; ++i) {
        int32_t d = (int32_t)tl_baseline(&tl, (uint8_t)i) -
                    (int32_t)tl_base_init(&tl, (uint8_t)i);
        if (d < 0) {
            d = -d;
        }
        if ((unsigned)d > max_abs) {
            max_abs = (unsigned)d;
        }
    }
    unsigned u = max_abs / 32u;
    s.drift_max = (u > 255u) ? 255u : (uint8_t)u;
    return s;
}

void touch_debug_drift(uint8_t out[64])
{
    unsigned p = 0;
    for (unsigned i = 0; i < TOUCH_CHANNEL_COUNT; ++i) {
        int32_t dr = (int32_t)tl_baseline(&tl, (uint8_t)i) -
                     (int32_t)tl_base_init(&tl, (uint8_t)i);
        if (dr > 32767) {
            dr = 32767;
        } else if (dr < -32768) {
            dr = -32768;
        }
        const int16_t v = (int16_t)dr;
        out[p++] = (uint8_t)((uint16_t)v & 0xFFu);
        out[p++] = (uint8_t)((uint16_t)v >> 8);
    }
}
