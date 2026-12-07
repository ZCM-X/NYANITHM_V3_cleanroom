/* main.c —— 主循环
 *
 * 顺序有意为之:
 *   1) tud_task()          USB 栈优先, 报告不在队列里排队(延迟直接体现在这里)
 *   2) commands_poll()     处理主机命令(0xB1 要被读走才算发出)
 *   3) touch_update()      帧锁: 没有完整新帧就立刻返回
 *   4) air_update()        内部 10ms tick + 增量采样
 *   5) modes_update()      键码/鼠标/灯效, 只读判定结果
 *   6) boot_hotkey_task()  待机时按住四个角 -> 进 BOOTSEL
 *
 * 相对旧固件: touch_update() 不再每轮重算, 主循环多跑几次也不会把判定跑乱
 * (旧固件每次迭代都重算一遍, 那才是参数失真的根因).
 */
#include "air.h"

#include "pico/bootrom.h"
#include "hardware/watchdog.h"
#include "pico/time.h"

#include "commands.h"
#include "config.h"
#include "leds.h"
#include "modes.h"
#include "nyan_tune.h"
#include "touch.h"
#include "tusb.h"

/* 是不是"待机" = 彩虹灯那套(2 秒内没收到游戏发来的 CDC 命令).
 * 和 modes.c 里 io_connected 的判据完全一致: io 接管时不认任何组合键,
 * 免得打着歌手碰一下就重启/进刷写. */
static bool idle_now(uint32_t now)
{
    const uint32_t last_rx = commands_last_rx_ms();
    return (last_rx == 0u) || ((now - last_rx) > 2000u);
}

/* ---- 按住四个角(面板标号 1 / 2 / 31 / 32 = 通道 0 / 1 / 30 / 31)
 *      超过 NYAN_BOOT_HOTKEY_MS -> 进 BOOTSEL ----
 * 只在待机(彩虹灯)时认, io 接管时不认. */
static void boot_hotkey_task(void)
{
    static uint32_t since_ms = 0u;

    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if (!idle_now(now)) {
        since_ms = 0u;
        return;
    }

    /* 同时按下的点数上限: 巴掌糊上去会亮一大片, 那样不算热键(宁可不触发也不能误进) */
    unsigned active = 0u;
    for (unsigned i = 0; i < 32u; ++i) {
        if (touch_emit((uint8_t)i)) {
            active++;
        }
    }

    const bool all = touch_emit((uint8_t)NYAN_BOOT_HOTKEY_CH_0) &&
                     touch_emit((uint8_t)NYAN_BOOT_HOTKEY_CH_1) &&
                     touch_emit((uint8_t)NYAN_BOOT_HOTKEY_CH_2) &&
                     touch_emit((uint8_t)NYAN_BOOT_HOTKEY_CH_3) &&
                     (active <= NYAN_BOOT_HOTKEY_MAX_CH);
    if (!all) {
        since_ms = 0u;
        return;
    }

    if (since_ms == 0u) {
        since_ms = now;
    } else if ((now - since_ms) >= NYAN_BOOT_HOTKEY_MS) {
        leds_status(0u, 0u, 96u);
        leds_flush();
        reset_usb_boot(0, 0);
    }
}

/* ---- 按住中间两整列(面板标号 15/16/17/18 = 通道 14..17)2 秒 -> 重启板子 ----
 * 等于按一下硬件 RESET: 重新初始化 + 重新校准基线, 配置块不动.
 * 打久了手感跑偏、想重新校准, 不用拔线. */
static void reboot_hotkey_task(void)
{
    static uint32_t since_ms = 0u;

    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if (!idle_now(now)) {
        since_ms = 0u;
        return;
    }

    unsigned active = 0u;
    for (unsigned i = 0; i < 32u; ++i) {
        if (touch_emit((uint8_t)i)) {
            active++;
        }
    }

    const bool all = touch_emit((uint8_t)NYAN_REBOOT_HOTKEY_CH_0) &&
                     touch_emit((uint8_t)NYAN_REBOOT_HOTKEY_CH_1) &&
                     touch_emit((uint8_t)NYAN_REBOOT_HOTKEY_CH_2) &&
                     touch_emit((uint8_t)NYAN_REBOOT_HOTKEY_CH_3) &&
                     (active <= NYAN_REBOOT_HOTKEY_MAX_CH);
    if (!all) {
        since_ms = 0u;
        return;
    }

    if (since_ms == 0u) {
        since_ms = now;
    } else if ((now - since_ms) >= NYAN_REBOOT_HOTKEY_MS) {
        /* 红灯闪一下再重启, 让人知道是按键触发的 */
        leds_status(60u, 0u, 0u);
        leds_flush();
        sleep_ms(80);
        watchdog_reboot(0, 0, 10);
    }
}

int main(void)
{
    config_init();
    leds_init();
    touch_init();
    air_init();
    modes_init();
    tusb_init();

    while (true) {
        tud_task();        /* USB 栈优先: 报告别在队列里排队 */
        commands_poll();
        touch_update();    /* 帧锁: 没有完整新帧就立刻返回 */
        air_update();      /* 内部 10ms tick + 增量采样 */
        modes_update();    /* 键码/鼠标/灯效, 只读判定结果 */
        boot_hotkey_task();/* 待机时按住四个角 -> BOOTSEL */
        reboot_hotkey_task();      /* 按住中间两整列 2 秒 -> 重启板子 */
    }
}
