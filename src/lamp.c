/* lamp.c —— Windows HID LampArray (HID usage page 0x59)
 *
 * 只覆盖 31 颗主灯珠. 与 os/Linux/Windows 动态光的约定:
 *   报告 1 (Feature): LampArrayAttributesReport      设备 -> 主机, 灯数 + 几何
 *   报告 2 (Feature): LampAttributesRequestReport    主机 -> 设备, 请求某颗灯的属性
 *   报告 3 (Feature): LampAttributesResponseReport   设备 -> 主机, 该灯的属性
 *   报告 4 (Feature): LampMultiUpdateReport          主机 -> 设备, 多颗灯设色
 *   报告 5 (Feature): LampRangeUpdateReport          主机 -> 设备, 一段灯设色
 *   报告 6 (Feature): LampArrayControlReport         主机 -> 设备, 自动模式
 *
 * 之前这里只实现了报告 1/2/4/5, 而且:
 *   - 报告 2 返回的是"属性应答"的内容 (应该返回主机请求过的灯号);
 *   - 报告 3 (Windows 实际用来读灯属性的那个) 完全没实现;
 *   - 报告 4 的通道区偏移写成了 2 + count*2, 正确是固定的 18;
 *   - 没有 8 灯上限的夹取, 没有 intensity 通道, 没有自动模式.
 * 结果就是 Windows 动态光认不到这个灯阵. 现在按标准报告号补齐. */

#include "lamp.h"

#include <string.h>

#include "board.h"

#define LAMP_REPORT_ATTRIBUTES          1u
#define LAMP_REPORT_ATTRIBUTES_REQUEST  2u
#define LAMP_REPORT_ATTRIBUTES_RESPONSE 3u
#define LAMP_REPORT_MULTI_UPDATE        4u
#define LAMP_REPORT_RANGE_UPDATE        5u
#define LAMP_REPORT_CONTROL             6u

#define LAMP_MAX_MULTI    8u

static const uint32_t kBoxWidthUm   = 31000u;
static const uint32_t kBoxHeightUm  = 1000u;
static const uint32_t kBoxDepthUm   = 1000u;
static const uint32_t kKind         = 0u;
static const uint32_t kMinUpdateUs  = 2000u;
static const uint32_t kUpdateLatUs  = 2000u;
static const uint32_t kPurposes     = 0u;
static const uint8_t  kLevelCount   = 255u;

static uint8_t  frame[LED_COUNT][3];
static bool     active = false;
static bool     autonomous = false;
static uint16_t selected = 0u;

static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint16_t read_u16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint16_t clamp_id(uint16_t id)
{
    return (id < LED_COUNT) ? id : (uint16_t)(LED_COUNT - 1u);
}

static uint8_t scale8(uint8_t v, uint8_t intensity)
{
    return (uint8_t)(((uint16_t)v * (uint16_t)intensity) / 255u);
}

bool lamp_is_active(void)
{
    return active;
}

const uint8_t (*lamp_frame(void))[3]
{
    return frame;
}

/* 报告 1: 灯阵属性 */
static uint16_t build_attributes(uint8_t *buffer, uint16_t reqlen)
{
    uint8_t r[22];
    memset(r, 0, sizeof(r));
    put_u16(r + 0, (uint16_t)LED_COUNT);
    put_u32(r + 2, kBoxWidthUm);
    put_u32(r + 6, kBoxHeightUm);
    put_u32(r + 10, kBoxDepthUm);
    put_u32(r + 14, kKind);
    put_u32(r + 18, kMinUpdateUs);
    uint16_t n = (reqlen < sizeof(r)) ? reqlen : (uint16_t)sizeof(r);
    memcpy(buffer, r, n);
    return n;
}

/* 报告 3: 单颗灯属性 */
static uint16_t build_attributes_response(uint8_t *buffer, uint16_t reqlen)
{
    uint8_t r[28];
    memset(r, 0, sizeof(r));
    uint16_t id = clamp_id(selected);
    put_u16(r + 0, id);
    put_u32(r + 2, ((uint32_t)id * kBoxWidthUm) / (LED_COUNT - 1u));
    put_u32(r + 6, 0u);
    put_u32(r + 10, 0u);
    put_u32(r + 14, kUpdateLatUs);
    put_u32(r + 18, kPurposes);
    r[22] = kLevelCount;   /* RedLevelCount */
    r[23] = kLevelCount;   /* GreenLevelCount */
    r[24] = kLevelCount;   /* BlueLevelCount */
    r[25] = kLevelCount;   /* IntensityLevelCount */
    r[26] = 1u;            /* IsProgrammable */
    r[27] = 0u;            /* InputBinding */
    uint16_t n = (reqlen < sizeof(r)) ? reqlen : (uint16_t)sizeof(r);
    memcpy(buffer, r, n);
    return n;
}

uint16_t lamp_get_report(uint8_t report_id, uint8_t *buffer, uint16_t reqlen)
{
    if (buffer == NULL || reqlen == 0u) {
        return 0u;
    }
    switch (report_id) {
    case LAMP_REPORT_ATTRIBUTES:
        return build_attributes(buffer, reqlen);
    case LAMP_REPORT_ATTRIBUTES_REQUEST:
        if (reqlen < 2u) {
            return 0u;
        }
        put_u16(buffer, selected);
        return 2u;
    case LAMP_REPORT_ATTRIBUTES_RESPONSE:
        return build_attributes_response(buffer, reqlen);
    case LAMP_REPORT_CONTROL:
        buffer[0] = autonomous ? 1u : 0u;
        return 1u;
    case LAMP_REPORT_MULTI_UPDATE: {
        /* 主机探测时给一个空模板 (count=0), 免得 GET_FEATURE 卡住 */
        const uint16_t len = 50u;
        uint16_t n = (reqlen < len) ? reqlen : len;
        memset(buffer, 0, n);
        return n;
    }
    case LAMP_REPORT_RANGE_UPDATE: {
        const uint16_t len = 9u;
        uint16_t n = (reqlen < len) ? reqlen : len;
        memset(buffer, 0, n);
        return n;
    }
    default:
        return 0u;
    }
}

static void apply_color(uint16_t id, uint8_t r, uint8_t g, uint8_t b, uint8_t intensity)
{
    id = clamp_id(id);
    frame[id][0] = scale8(r, intensity);
    frame[id][1] = scale8(g, intensity);
    frame[id][2] = scale8(b, intensity);
}

void lamp_set_report(uint8_t report_id, const uint8_t *buffer, uint16_t len)
{
    if (buffer == NULL || len == 0u) {
        return;
    }
    switch (report_id) {
    case LAMP_REPORT_ATTRIBUTES_REQUEST:
        if (len >= 2u) {
            selected = clamp_id(read_u16(buffer));
        }
        return;
    case LAMP_REPORT_MULTI_UPDATE: {
        /* [count:1][flags:1][8 x id:u16][8 x RGBI]
         * 通道区偏移固定 18, 不是 2 + count*2. */
        if (len < 50u || autonomous) {
            return;
        }
        uint8_t count = buffer[0];
        if (count > LAMP_MAX_MULTI) {
            count = LAMP_MAX_MULTI;
        }
        const uint8_t *ids = buffer + 2u;
        const uint8_t *ch = buffer + 18u;
        for (unsigned i = 0; i < count; ++i) {
            uint16_t id = read_u16(ids + i * 2u);
            apply_color(id, ch[i * 4u + 0u], ch[i * 4u + 1u],
                        ch[i * 4u + 2u], ch[i * 4u + 3u]);
        }
        active = true;
        return;
    }
    case LAMP_REPORT_RANGE_UPDATE: {
        /* [flags:1][start:u16][end:u16][r][g][b][i] */
        if (len < 9u || autonomous) {
            return;
        }
        uint16_t start = clamp_id(read_u16(buffer + 1u));
        uint16_t end = clamp_id(read_u16(buffer + 3u));
        if (end < start) {
            uint16_t t = start;
            start = end;
            end = t;
        }
        for (uint16_t id = start; id <= end; ++id) {
            apply_color(id, buffer[5], buffer[6], buffer[7], buffer[8]);
        }
        active = true;
        return;
    }
    case LAMP_REPORT_CONTROL:
        autonomous = (buffer[0] & 0x01u) != 0u;
        return;
    default:
        return;
    }
}
