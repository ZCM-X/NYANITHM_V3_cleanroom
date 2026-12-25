#include "lamp.h"

#include <string.h>

#include "board.h"

static uint8_t frame[LED_COUNT][3];
static bool active = false;

bool lamp_is_active(void)
{
    return active;
}

const uint8_t (*lamp_frame(void))[3]
{
    return frame;
}

static void put_u32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
    p[2] = (uint8_t)((value >> 16) & 0xFFu);
    p[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static void apply_color(unsigned id, uint8_t r, uint8_t g, uint8_t b)
{
    if (id < LED_COUNT) {
        frame[id][0] = r;
        frame[id][1] = g;
        frame[id][2] = b;
    }
}

uint16_t lamp_get_report(uint8_t report_id, uint8_t *buffer, uint16_t reqlen)
{
    if (report_id == 1u) {
        /* LampArrayAttributesReport: count + 5 x u32 */
        if (reqlen < 22u) {
            return 0;
        }
        memset(buffer, 0, 22u);
        buffer[0] = (uint8_t)LED_COUNT;
        buffer[1] = 0u;
        put_u32(buffer + 2u, 400000u);   /* 灯带长度, 微米 */
        put_u32(buffer + 6u, 30000u);
        put_u32(buffer + 10u, 30000u);
        put_u32(buffer + 14u, 1u);       /* LampArrayKind */
        put_u32(buffer + 18u, 0u);       /* MinUpdateInterval */
        return 22u;
    }
    if (report_id == 2u) {
        /* LampAttributesResponseReport: id + 5 x u32 + 6 x u8 */
        if (reqlen < 28u) {
            return 0;
        }
        /* GET_REPORT 回调拿到的是设备输出缓冲区，里面没有主机请求的 lamp id。
         * 不能读取未初始化的 buffer[0:1] 作为 id，否则主机会收到随机灯号。 */
        uint16_t id = 0u;
        memset(buffer, 0, 28u);
        buffer[0] = (uint8_t)(id & 0xFFu);
        buffer[1] = (uint8_t)(id >> 8);
        put_u32(buffer + 2u, (uint32_t)id * 12000u);  /* 位置 X, 微米 */
        put_u32(buffer + 6u, 0u);
        put_u32(buffer + 10u, 0u);
        put_u32(buffer + 14u, 0u);       /* UpdateLatency */
        put_u32(buffer + 18u, 1u);       /* LampPurposes */
        return 28u;
    }
    return 0;
}

void lamp_set_report(uint8_t report_id, const uint8_t *buffer, uint16_t len)
{
    if (report_id == 4u && len >= 2u) {
        /* LampMultiUpdateReport: count, flags, count x id, count x RGBA */
        uint8_t count = buffer[0];
        if (count > 8u) {
            count = 8u;
        }
        const uint8_t *ids = buffer + 2u;
        const uint8_t *colors = buffer + 2u + (uint16_t)count * 2u;
        if (len < (uint16_t)(2u + count * 6u)) {
            return;
        }
        for (unsigned i = 0; i < count; ++i) {
            uint16_t id = (uint16_t)ids[i * 2u] | ((uint16_t)ids[i * 2u + 1u] << 8);
            apply_color(id, colors[i * 4u], colors[i * 4u + 1u], colors[i * 4u + 2u]);
        }
        active = true;
    } else if (report_id == 5u && len >= 9u) {
        /* LampRangeUpdateReport: flags, start id, end id, R,G,B,I */
        uint16_t start = (uint16_t)buffer[1] | ((uint16_t)buffer[2] << 8);
        uint16_t end = (uint16_t)buffer[3] | ((uint16_t)buffer[4] << 8);
        if (end >= LED_COUNT) {
            end = LED_COUNT - 1u;
        }
        for (uint16_t id = start; id <= end; ++id) {
            apply_color(id, buffer[5], buffer[6], buffer[7]);
        }
        active = true;
    }
}
