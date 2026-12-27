#include "leds.h"

#include <string.h>

#include "board.h"
#include "hardware/clocks.h"
#include "hardware/pio.h"
#include "pico/time.h"
/*
 * WS2812 PIO 程序(标准 800kHz 时序, 由 ws2812.pio 手工汇编得到,
 * 避免构建期依赖 pioasm):
 *   out x, 1       side 0 [2]
 *   jmp !x do_zero side 1 [1]
 *   jmp bitloop    side 1 [4]
 *   nop            side 0 [4]
 */
static const uint16_t ws2812_program_instructions[] = {
    0x6221, 0x1123, 0x1400, 0xA442,
};
static const pio_program_t ws2812_program = {
    .instructions = ws2812_program_instructions,
    .length = 4,
    .origin = -1,
    .pio_version = 0,
};
#define WS2812_WRAP_TOP   0u
#define WS2812_WRAP_BOTTOM 3u
#define WS2812_CYCLES_PER_BIT 10u

static uint8_t frame[LED_COUNT][3];
static uint8_t status[3];
static bool dirty = true;
static bool status_dirty = true;

static void ws2812_sm_init(PIO pio, unsigned sm, uint offset, unsigned pin)
{
    pio_gpio_init(pio, pin);
    pio_sm_set_consecutive_pindirs(pio, sm, pin, 1, true);
    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, offset + WS2812_WRAP_TOP, offset + WS2812_WRAP_BOTTOM);
    sm_config_set_sideset(&c, 1, false, false);
    sm_config_set_sideset_pins(&c, pin);
    sm_config_set_out_shift(&c, false, true, 24);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
    float div = (float)clock_get_hz(clk_sys) / (800000.0f * (float)WS2812_CYCLES_PER_BIT);
    sm_config_set_clkdiv(&c, div);
    pio_sm_init(pio, sm, offset, &c);
    pio_sm_set_enabled(pio, sm, true);
}

void leds_init(void)
{
    uint offset = pio_add_program(pio0, &ws2812_program);
    ws2812_sm_init(pio0, 0, offset, PIN_LED_MAIN);
    ws2812_sm_init(pio0, 1, offset, PIN_LED_STATUS);
    memset(frame, 0, sizeof(frame));
    memset(status, 0, sizeof(status));
    dirty = true;
    status_dirty = true;
}

void leds_set(unsigned index, uint8_t r, uint8_t g, uint8_t b)
{
    if (index >= LED_COUNT) {
        return;
    }
    if (frame[index][0] == r && frame[index][1] == g && frame[index][2] == b) {
        return;
    }
    frame[index][0] = r;
    frame[index][1] = g;
    frame[index][2] = b;
    dirty = true;
}

void leds_fill(uint8_t r, uint8_t g, uint8_t b)
{
    for (unsigned i = 0; i < LED_COUNT; ++i) {
        leds_set(i, r, g, b);
    }
}

void leds_status(uint8_t r, uint8_t g, uint8_t b)
{
    if (status[0] == r && status[1] == g && status[2] == b) {
        return;
    }
    status[0] = r;
    status[1] = g;
    status[2] = b;
    status_dirty = true;
}

void leds_flush(void)
{
    /* WS2812 每帧结束需要 >50us 的低电平复位才会锁存新数据. 主循环很快, 如果连续两圈
     * 都 dirty(同一帧被反复重写), 两帧之间没有复位间隙, 灯带会错位/频闪.
     * 这里限制最少 1ms 才发下一帧, 保证帧间有足够长的空闲低电平. */
    static uint32_t last_flush_ms = 0u;
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if (dirty && (last_flush_ms == 0u || (now - last_flush_ms) >= 1u)) {
        for (unsigned i = 0; i < LED_COUNT; ++i) {
            uint32_t grb = ((uint32_t)frame[i][1] << 16) |
                           ((uint32_t)frame[i][0] << 8) |
                           (uint32_t)frame[i][2];
            pio_sm_put_blocking(pio0, 0, grb << 8u);
        }
        dirty = false;
        last_flush_ms = now ? now : 1u;
    }
    if (status_dirty) {
        uint32_t grb = ((uint32_t)status[1] << 16) |
                       ((uint32_t)status[0] << 8) |
                       (uint32_t)status[2];
        pio_sm_put_blocking(pio0, 1, grb << 8u);
        status_dirty = false;
    }
}
