/* config.c —— 128 字节配置块, 布局与存储位置与出厂配置一致
 *
 * 之前净室版有两处硬伤, 直接导致"AIR 乱、灯不对劲":
 *   1) 字段偏移错位: 净室版按 6 个 heightOffset + lightLimit@24 解析,
 *      而出厂配置是 5 个 heightOffset + lightLimit@22 + latency@23.
 *      => 读进来的是错位的垃圾: AIR 偏移全错、灯亮度读成 0.
 *   2) 存储位置不同: 净室版写 0x101FC000/32 槽, 原厂写最后 4KB(0x101FF000)/16 页.
 *      => 自己的固件永远看不到机器上已有的 airMin/airMax, 一直跑默认 55/255.
 * 现在两边都按原厂来: 位置 0x101FF000, 16 页 x 256, 遇到第一个坏页就停(和原厂同款).
 */
#include "config.h"

#include <string.h>

#include "board.h"
#include "hardware/flash.h"
#include "hardware/sync.h"

/* 原厂 v2 的版本号; 净室版是 0x04. 两个都接受, 存回时保留原样. */
#define CFG_VER_V2      0x03u

static nyan_config_t g_cfg;
static bool g_has_saved = false;
static uint8_t g_slot = 0;
static uint8_t g_ver = CONFIG_VERSION;
/* 原始 128 字节配置块(最近一次从 flash 读到 / 从主机 0xB6 收到的完整内容).
 * 我们只解释其中 0..25 这些字段, 后面的保留区(26..126)可能被原版固件/配置软件
 * 拿来存别的东西(原版固件里能看到对 cfg[58] 的读取). 所以回写时必须原样保留,
 * 不能 memset 成 0 —— 一旦清零, 刷回原版固件后那些位置就变成了 0. */
static uint8_t g_raw[CONFIG_SIZE];
static bool g_have_raw = false;

static const uint8_t *slot_ptr(unsigned index)
{
    return (const uint8_t *)(CONFIG_FLASH_BASE + (uintptr_t)index * CONFIG_SLOT_STRIDE);
}

static bool raw_valid(const uint8_t raw[CONFIG_SIZE])
{
    if (raw[0] != CONFIG_MAGIC) {
        return false;
    }
    if (raw[1] != CFG_VER_V2 && raw[1] != CONFIG_VERSION) {
        return false;
    }
    uint8_t x = 0;
    for (unsigned i = 0; i < CONFIG_SIZE - 1u; ++i) {
        x ^= raw[i];
    }
    return x == raw[CONFIG_SIZE - 1u];
}

/* 偏移 12..23 = heightOffset[0..5] (v3 是 6 路! 出厂配置里 12..23 是 6 个 16bit 值), 24 = lightLimit, 25 = latency.
 * 之前按 v2 的"5 偏移 + 亮度@22"改过一次, 结果是亮度读成了 heightOffset[5] 的低字节
 * (通常 0) -> 灯全灭, 而配置软件写 raw[24] 又读不到 -> 调不回来. */
static void raw_unpack(const uint8_t raw[CONFIG_SIZE], nyan_config_t *cfg)
{
    cfg->cfg0 = raw[3];
    cfg->cfg1 = raw[4];
    cfg->cfg2 = raw[5];
    cfg->cfg3 = raw[6];
    cfg->mode = raw[7];
    cfg->air_max = (uint16_t)raw[8] | ((uint16_t)raw[9] << 8);
    cfg->air_min = (uint16_t)raw[10] | ((uint16_t)raw[11] << 8);
    for (unsigned i = 0; i < 6u; ++i) {
        cfg->height_offset[i] = (int16_t)((uint16_t)raw[12u + 2u * i] |
                                          ((uint16_t)raw[13u + 2u * i] << 8));
    }
    cfg->light_limit = raw[24];
    cfg->latency = raw[25];
    /* 官方字段: 26..57 threshold[32], 58 threshold_mg */
    cfg->threshold_mg = raw[58];
    for (unsigned i = 0; i < 32u; ++i) {
        cfg->threshold[i] = raw[26u + i];
    }
    /* 按键映射: 新位置 (保留区 59..106, 标记 107); 旧位置 (26..74, 标记 36) 读时迁移 */
    {
        const bool keymap_new = (raw[107] == CONFIG_KEYMAP_MAGIC);
        const bool keymap_old = (!keymap_new && raw[36] == CONFIG_KEYMAP_MAGIC);
        if (keymap_old) {
            /* 旧布局下 26..57 是键位不是阈值 -> 阈值按 0 处理 */
            for (unsigned i = 0; i < 32u; ++i) {
                cfg->threshold[i] = 0u;
            }
            cfg->threshold_mg = 30u;
        }
        for (unsigned i = 0; i < 4u; ++i) {
            cfg->key4[i] = keymap_new ? raw[59u + i]
                                       : (keymap_old ? raw[26u + i] : 0u);
        }
        for (unsigned i = 0; i < 6u; ++i) {
            cfg->key6[i] = keymap_new ? raw[63u + i]
                                       : (keymap_old ? raw[30u + i] : 0u);
        }
        for (unsigned i = 0; i < 32u; ++i) {
            cfg->key_chuni[i] = keymap_new ? raw[69u + i]
                                            : (keymap_old ? raw[37u + i] : 0u);
        }
        for (unsigned i = 0; i < 6u; ++i) {
            cfg->key_air[i] = keymap_new ? raw[101u + i]
                                          : (keymap_old ? raw[69u + i] : 0u);
        }
    }
    cfg->cfg_ver = raw[1];
}

static void raw_pack(const nyan_config_t *cfg, uint8_t raw[CONFIG_SIZE])
{
    /* 先保留上次的原始块(含我们不认识的保留区), 再覆盖我们认识的字段 */
    if (g_have_raw) {
        memcpy(raw, g_raw, CONFIG_SIZE);
    } else {
        memset(raw, 0, CONFIG_SIZE);
    }
    raw[0] = CONFIG_MAGIC;
    raw[1] = cfg->cfg_ver ? cfg->cfg_ver : CONFIG_VERSION;
    raw[2] = CONFIG_HW_VERSION;
    raw[3] = cfg->cfg0;
    raw[4] = cfg->cfg1;
    raw[5] = cfg->cfg2;
    raw[6] = cfg->cfg3;
    raw[7] = cfg->mode;
    raw[8] = (uint8_t)(cfg->air_max & 0xFFu);
    raw[9] = (uint8_t)(cfg->air_max >> 8);
    raw[10] = (uint8_t)(cfg->air_min & 0xFFu);
    raw[11] = (uint8_t)(cfg->air_min >> 8);
    for (unsigned i = 0; i < 6u; ++i) {
        uint16_t v = (uint16_t)cfg->height_offset[i];
        raw[12u + 2u * i] = (uint8_t)(v & 0xFFu);
        raw[13u + 2u * i] = (uint8_t)(v >> 8);
    }
    raw[24] = cfg->light_limit;
    raw[25] = cfg->latency;
    for (unsigned i = 0; i < 32u; ++i) {
        raw[26u + i] = cfg->threshold[i];
    }
    raw[58] = cfg->threshold_mg;
    for (unsigned i = 0; i < 4u; ++i) {
        raw[59u + i] = cfg->key4[i];
    }
    for (unsigned i = 0; i < 6u; ++i) {
        raw[63u + i] = cfg->key6[i];
    }
    for (unsigned i = 0; i < 32u; ++i) {
        raw[69u + i] = cfg->key_chuni[i];
    }
    for (unsigned i = 0; i < 6u; ++i) {
        raw[101u + i] = cfg->key_air[i];
    }
    raw[107] = CONFIG_KEYMAP_MAGIC;
    uint8_t x = 0;
    for (unsigned i = 0; i < CONFIG_SIZE - 1u; ++i) {
        x ^= raw[i];
    }
    raw[CONFIG_SIZE - 1u] = x;
}

static void config_defaults(nyan_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->mode = MODE_CHUNITHM;
    cfg->air_max = 255u;
    cfg->air_min = 55u;
    cfg->light_limit = 255u;
    cfg->threshold_mg = 30u;
    cfg->cfg_ver = CONFIG_VERSION;
}

void config_init(void)
{
    config_defaults(&g_cfg);
    g_has_saved = false;

    /* 官方同款扫描: 从第 0 页往后, 遇到第一个坏页就停, 取最后一张好页.
     * (官方就是"顺序写、顺序读、读到坏页为止", 不靠计数器.) */
    bool found = false;
    for (unsigned i = 0; i < CONFIG_SLOT_COUNT; ++i) {
        if (!raw_valid(slot_ptr(i))) {
            break;
        }
        g_slot = (uint8_t)i;
        found = true;
    }
    if (!found) {
        /* 旧版(v2 位置 0x101FF000 / 16 页)配置迁移: 读一次, 下次保存写到官方位置 */
        for (unsigned i = 0; i < CONFIG_LEGACY_SLOTS; ++i) {
            const uint8_t *p = (const uint8_t *)(CONFIG_LEGACY_BASE +
                                                 (uintptr_t)i * CONFIG_SLOT_STRIDE);
            if (!raw_valid(p)) {
                break;
            }
            memcpy(g_raw, p, CONFIG_SIZE);
            g_have_raw = true;
            raw_unpack(p, &g_cfg);
            g_ver = g_cfg.cfg_ver;
            found = true;
        }
        if (found) {
            g_has_saved = false;   /* 下次保存写官方区, 从第 0 页重来 */
            g_slot = 0;
            return;
        }
    }
    if (found) {
        memcpy(g_raw, slot_ptr(g_slot), CONFIG_SIZE);
        g_have_raw = true;
        raw_unpack(slot_ptr(g_slot), &g_cfg);
        g_ver = g_cfg.cfg_ver;
        g_has_saved = true;
    }
}

const nyan_config_t *config_get(void)
{
    return &g_cfg;
}

void config_read_raw(uint8_t out[CONFIG_SIZE])
{
    raw_pack(&g_cfg, out);
}

bool config_apply_raw(const uint8_t in[CONFIG_SIZE])
{
    if (!raw_valid(in)) {
        return false;
    }
    memcpy(g_raw, in, CONFIG_SIZE);
    g_have_raw = true;
    raw_unpack(in, &g_cfg);
    return true;
}

void config_save(void)
{
    /* flash_range_program() 要求按整页(256B)写入。
     * 原实现只有 128B 的 raw，却传入 CONFIG_SLOT_STRIDE=256，
     * 会从栈上继续读取 128B 未定义数据写入 Flash。 */
    uint8_t page[CONFIG_SLOT_STRIDE];
    g_cfg.cfg_ver = g_ver;
    memset(page, 0xFF, sizeof(page));
    raw_pack(&g_cfg, page);

    /* 官方同款轮转: 已有内容就写下一页; 写满 32 页就整区(2 扇区)擦掉从第 0 页重来 */
    uint8_t next = g_has_saved ? (uint8_t)((g_slot + 1u) % CONFIG_SLOT_COUNT) : 0u;
    uint32_t offset = CONFIG_FLASH_OFFSET + (uint32_t)next * CONFIG_SLOT_STRIDE;

    uint32_t ints = save_and_disable_interrupts();
    if (next == 0u) {
        flash_range_erase(CONFIG_FLASH_OFFSET, CONFIG_FLASH_BYTES);
    }
    flash_range_program(offset, page, CONFIG_SLOT_STRIDE);
    restore_interrupts(ints);

    g_slot = next;
    g_has_saved = true;
}

void config_reset(void)
{
    /* 0xB5 的语义是擦除持久化配置。
     * 原实现只清 RAM，重启后旧配置又会从 Flash 读回来。 */
    uint32_t ints = save_and_disable_interrupts();
    flash_range_erase(CONFIG_FLASH_OFFSET, CONFIG_FLASH_BYTES);
    /* 旧的 v2 位置也擦掉, 否则重启后迁移逻辑会把旧配置又读回来 */
    flash_range_erase(CONFIG_LEGACY_OFFSET, FLASH_SECTOR_SIZE);
    restore_interrupts(ints);

    config_defaults(&g_cfg);
    memset(g_raw, 0, sizeof(g_raw));
    g_have_raw = false;
    g_has_saved = false;
    g_slot = 0;
    g_ver = CONFIG_VERSION;
}
