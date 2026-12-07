/* VL53L0X 驱动 — 与 H:\Nyanithm_v3_rebuild 上验证过可用的那套实现逐段对齐
 * (Pololu/SparkFun vl53l0x 一脉的 vl53l0x.cpp).
 *
 * 2026-10-07 换用旧版实现: 净室自研驱动真机 air 一直不可用, 定位到两处硬伤:
 *   1) 16bit 寄存器读成小端(器件/旧驱动都是大端 MSB first) -> 距离读数全错;
 *   2) 读出距离又被 & 0x0FFF 掩码 -> 无目标哨兵 8190/8191 截成 4094/4095,
 *      被判定管线当成有效读数(随机爆/常亮的来源之一).
 * 另外补齐旧驱动差异: 每路独立 stop_variable、完整 forceInit 序列
 * (信号速率限值 0.25MCPS / getSpadInfo / 时序预算回写 / 参考校准)、
 * PCA954X 复位脉冲、完整的 stopContinuous 序列. 判定/滤波参数(air.c)一个字未动.
 *
 * 保留自研版的两点增强(不改变旧驱动的结果):
 *   - 单次 I2C 事务失败重试 2 次(总线毛刺时保住这一帧);
 *   - getSpadInfo / 参考校准 100ms 截止时间兜底(旧驱动 setTimeout(0) 理论无超时).
 */

#include "vl53l0x.h"

#include "board.h"
#include "hardware/gpio.h"
#include "hardware/i2c.h"
#include "pico/time.h"

#define VL53_I2C_TIMEOUT_US 3000
#define VL53_I2C_RETRY      2u    /* 单次 I2C 失败重试次数(总线毛刺时保住这一帧样本) */

/* "写寄存器号 -> 读数据"之间必须留间隔: 紧接着写就读会拿到脏数据.
 * 旧驱动与官方固件都在 8bit 读这里等 50us(16bit 读同样不等, 保持一致). */
#define VL53_REG_GAP_US     50u

/* 旧驱动 setTimeout(0) 时 getSpadInfo / 参考校准的轮询理论无超时, 加截止兜底防挂死 */
#define VL53_SPAD_TIMEOUT_MS 100u
#define VL53_CAL_TIMEOUT_MS  100u

/* ---- 寄存器 ---- */
#define REG_SYSRANGE_START                        0x00u
#define REG_SYSTEM_SEQUENCE_CONFIG                0x01u
#define REG_SYSTEM_INTERRUPT_CLEAR                0x0Bu
#define REG_RESULT_INTERRUPT_STATUS               0x13u
#define REG_RESULT_RANGE_MM                       0x1Eu   /* 0x1E/0x1F, 大端(MSB first) */
#define REG_SYSTEM_INTERRUPT_CONFIG_GPIO          0x0Au
#define REG_GPIO_HV_MUX_ACTIVE_HIGH               0x84u
#define REG_MSRC_CONFIG_CONTROL                   0x60u
#define REG_MSRC_CONFIG_TIMEOUT_MACROP            0x46u
#define REG_FINAL_RANGE_CONFIG_MIN_COUNT_RATE_RTN_LIMIT 0x44u
#define REG_PRE_RANGE_CONFIG_VCSEL_PERIOD         0x50u
#define REG_PRE_RANGE_CONFIG_TIMEOUT_MACROP_HI    0x51u
#define REG_FINAL_RANGE_CONFIG_VCSEL_PERIOD       0x70u
#define REG_FINAL_RANGE_CONFIG_TIMEOUT_MACROP_HI  0x71u
#define REG_VHV_CONFIG_PAD_SCL_SDA_EXTSUP_HV      0x89u
#define REG_MODEL_ID                              0xC0u

/* ST 公开的默认调优表(与旧驱动 vl53l0x.cpp 完全一致) */
static const uint8_t TUNING[][2] = {
    {0xFFu, 0x01u}, {0x00u, 0x00u}, {0xFFu, 0x00u}, {0x09u, 0x00u},
    {0x10u, 0x00u}, {0x11u, 0x00u}, {0x24u, 0x01u}, {0x25u, 0xFFu},
    {0x75u, 0x00u}, {0xFFu, 0x01u}, {0x4Eu, 0x2Cu}, {0x48u, 0x00u},
    {0x30u, 0x20u}, {0xFFu, 0x00u}, {0x30u, 0x09u}, {0x54u, 0x00u},
    {0x31u, 0x04u}, {0x32u, 0x03u}, {0x40u, 0x83u}, {0x46u, 0x25u},
    {0x60u, 0x00u}, {0x27u, 0x00u}, {0x50u, 0x06u}, {0x51u, 0x00u},
    {0x52u, 0x96u}, {0x56u, 0x08u}, {0x57u, 0x30u}, {0x61u, 0x00u},
    {0x62u, 0x00u}, {0x64u, 0x00u}, {0x65u, 0x00u}, {0x66u, 0xA0u},
    {0xFFu, 0x01u}, {0x22u, 0x32u}, {0x47u, 0x14u}, {0x49u, 0xFFu},
    {0x4Au, 0x00u}, {0xFFu, 0x00u}, {0x7Au, 0x0Au}, {0x7Bu, 0x00u},
    {0x78u, 0x21u}, {0xFFu, 0x01u}, {0x23u, 0x34u}, {0x42u, 0x00u},
    {0x44u, 0xFFu}, {0x45u, 0x26u}, {0x46u, 0x05u}, {0x40u, 0x40u},
    {0x0Eu, 0x06u}, {0x20u, 0x1Au}, {0x43u, 0x40u}, {0xFFu, 0x00u},
    {0x34u, 0x03u}, {0x35u, 0x44u}, {0xFFu, 0x01u}, {0x31u, 0x04u},
    {0x4Bu, 0x09u}, {0x4Cu, 0x05u}, {0x4Du, 0x04u}, {0xFFu, 0x00u},
    {0x44u, 0x00u}, {0x45u, 0x20u}, {0x47u, 0x08u}, {0x48u, 0x28u},
    {0x67u, 0x00u}, {0x70u, 0x04u}, {0x71u, 0x01u}, {0x72u, 0xFEu},
    {0x76u, 0x00u}, {0x77u, 0x00u}, {0xFFu, 0x01u}, {0x0Du, 0x01u},
    {0xFFu, 0x00u}, {0x80u, 0x01u}, {0x01u, 0xF8u}, {0xFFu, 0x01u},
    {0x8Eu, 0x01u}, {0x00u, 0x01u}, {0xFFu, 0x00u}, {0x80u, 0x00u},
};

/* ---- 低层 I2C: 与旧驱动相同的两笔独立事务 ----
 * 写: 一次事务写 reg+data
 * 读 8bit: 写 reg 收 STOP -> 等 50us -> 单独读 1 字节
 * 读 16bit: 写 reg -> 读 2 字节, 高字节在前
 * 失败重试若干次(自研版增强) */

static bool wr8(const vl53_t *dev, uint8_t reg, uint8_t value)
{
    uint8_t buf[2] = {reg, value};
    for (unsigned attempt = 0; attempt < VL53_I2C_RETRY; ++attempt) {
        if (i2c_write_timeout_us(i2c1, dev->address, buf, 2, false,
                                 VL53_I2C_TIMEOUT_US) == 2) {
            return true;
        }
    }
    return false;
}

static bool rd8(const vl53_t *dev, uint8_t reg, uint8_t *value)
{
    for (unsigned attempt = 0; attempt < VL53_I2C_RETRY; ++attempt) {
        if (i2c_write_timeout_us(i2c1, dev->address, &reg, 1, false,
                                 VL53_I2C_TIMEOUT_US) != 1) {
            continue;
        }
        sleep_us(VL53_REG_GAP_US);
        if (i2c_read_timeout_us(i2c1, dev->address, value, 1, false,
                                VL53_I2C_TIMEOUT_US) == 1) {
            return true;
        }
    }
    return false;
}

/* 16bit 高字节在前(旧驱动 readReg16Bit 行为); 读回的原始值不做任何掩码 */
static bool rd16(const vl53_t *dev, uint8_t reg, uint16_t *value)
{
    uint8_t buf[2];
    for (unsigned attempt = 0; attempt < VL53_I2C_RETRY; ++attempt) {
        if (i2c_write_timeout_us(i2c1, dev->address, &reg, 1, false,
                                 VL53_I2C_TIMEOUT_US) != 1) {
            continue;
        }
        if (i2c_read_timeout_us(i2c1, dev->address, buf, 2, false,
                                VL53_I2C_TIMEOUT_US) == 2) {
            *value = ((uint16_t)buf[0] << 8) | (uint16_t)buf[1];
            return true;
        }
    }
    return false;
}

static bool wr16(const vl53_t *dev, uint8_t reg, uint16_t value)
{
    uint8_t buf[3] = {reg, (uint8_t)(value >> 8), (uint8_t)(value & 0xFFu)};
    return i2c_write_timeout_us(i2c1, dev->address, buf, 3, false,
                                VL53_I2C_TIMEOUT_US) == 3;
}

/* ---- 测距时间预算(ST 公开算法): 决定一次测距的总时长, 越短刷新越快 ---- */

static uint32_t vl53_macro_period_ns(uint8_t vcsel_period_pclks)
{
    return ((uint32_t)2304u * vcsel_period_pclks * 1655u + 500u) / 1000u;
}

static uint16_t vl53_decode_timeout(uint16_t reg_val)
{
    return (uint16_t)(((reg_val & 0x00FFu) << ((reg_val & 0xFF00u) >> 8)) + 1u);
}

static uint16_t vl53_encode_timeout(uint32_t timeout_mclks)
{
    if (timeout_mclks == 0u) {
        return 0u;
    }
    uint32_t ls_byte = timeout_mclks - 1u;
    uint16_t ms_byte = 0u;
    while ((ls_byte & 0xFFFFFF00u) != 0u) {
        ls_byte >>= 1;
        ++ms_byte;
    }
    return (uint16_t)((ms_byte << 8) | (ls_byte & 0xFFu));
}

static uint32_t vl53_mclks_to_us(uint16_t timeout_mclks, uint8_t vcsel_period_pclks)
{
    return ((uint32_t)timeout_mclks * vl53_macro_period_ns(vcsel_period_pclks) + 500u) / 1000u;
}

static uint32_t vl53_us_to_mclks(uint32_t timeout_us, uint8_t vcsel_period_pclks)
{
    uint32_t macro_ns = vl53_macro_period_ns(vcsel_period_pclks);
    return ((timeout_us * 1000u) + macro_ns / 2u) / macro_ns;
}

static uint8_t vl53_decode_vcsel_period(uint8_t reg_val)
{
    return (uint8_t)((reg_val + 1u) << 1);
}

typedef struct {
    bool tcc;
    bool dss;
    bool msrc;
    bool pre_range;
    bool final_range;
} vl53_seq_enables_t;

typedef struct {
    uint8_t pre_range_vcsel_period_pclks;
    uint16_t msrc_dss_tcc_mclks;
    uint32_t msrc_dss_tcc_us;
    uint16_t pre_range_mclks;
    uint32_t pre_range_us;
    uint8_t final_range_vcsel_period_pclks;
    uint16_t final_range_mclks;
    uint32_t final_range_us;
} vl53_seq_timeouts_t;

static bool vl53_get_sequence_enables(const vl53_t *dev, vl53_seq_enables_t *en)
{
    uint8_t cfg = 0;
    if (!rd8(dev, REG_SYSTEM_SEQUENCE_CONFIG, &cfg)) {
        return false;
    }
    en->tcc = ((cfg >> 4) & 0x01u) != 0u;
    en->dss = ((cfg >> 3) & 0x01u) != 0u;
    en->msrc = ((cfg >> 2) & 0x01u) != 0u;
    en->pre_range = ((cfg >> 6) & 0x01u) != 0u;
    en->final_range = ((cfg >> 7) & 0x01u) != 0u;
    return true;
}

static bool vl53_get_sequence_timeouts(const vl53_t *dev, const vl53_seq_enables_t *en,
                                       vl53_seq_timeouts_t *t)
{
    uint8_t reg8 = 0;
    uint16_t reg16 = 0;

    if (!rd8(dev, REG_PRE_RANGE_CONFIG_VCSEL_PERIOD, &reg8)) {
        return false;
    }
    t->pre_range_vcsel_period_pclks = vl53_decode_vcsel_period(reg8);

    if (!rd8(dev, REG_MSRC_CONFIG_TIMEOUT_MACROP, &reg8)) {
        return false;
    }
    t->msrc_dss_tcc_mclks = (uint16_t)(reg8 + 1u);
    t->msrc_dss_tcc_us = vl53_mclks_to_us(t->msrc_dss_tcc_mclks,
                                          t->pre_range_vcsel_period_pclks);

    if (!rd16(dev, REG_PRE_RANGE_CONFIG_TIMEOUT_MACROP_HI, &reg16)) {
        return false;
    }
    t->pre_range_mclks = vl53_decode_timeout(reg16);
    t->pre_range_us = vl53_mclks_to_us(t->pre_range_mclks,
                                       t->pre_range_vcsel_period_pclks);

    if (!rd8(dev, REG_FINAL_RANGE_CONFIG_VCSEL_PERIOD, &reg8)) {
        return false;
    }
    t->final_range_vcsel_period_pclks = vl53_decode_vcsel_period(reg8);

    if (!rd16(dev, REG_FINAL_RANGE_CONFIG_TIMEOUT_MACROP_HI, &reg16)) {
        return false;
    }
    t->final_range_mclks = vl53_decode_timeout(reg16);
    if (en->pre_range) {
        t->final_range_mclks = (uint16_t)(t->final_range_mclks - t->pre_range_mclks);
    }
    t->final_range_us = vl53_mclks_to_us(t->final_range_mclks,
                                         t->final_range_vcsel_period_pclks);
    return true;
}

/* 计算当前配置下的测距时间预算(us) — 旧驱动 getMeasurementTimingBudget */
static bool vl53_get_timing_budget(const vl53_t *dev, uint32_t *budget_us)
{
    vl53_seq_enables_t en;
    vl53_seq_timeouts_t t;
    if (!vl53_get_sequence_enables(dev, &en) ||
        !vl53_get_sequence_timeouts(dev, &en, &t)) {
        return false;
    }

    uint32_t budget = 1910u + 960u;
    if (en.tcc) {
        budget += t.msrc_dss_tcc_us + 590u;
    }
    if (en.dss) {
        budget += 2u * (t.msrc_dss_tcc_us + 690u);
    } else if (en.msrc) {
        budget += t.msrc_dss_tcc_us + 660u;
    }
    if (en.pre_range) {
        budget += t.pre_range_us + 660u;
    }
    if (en.final_range) {
        budget += t.final_range_us + 550u;
    }
    *budget_us = budget;
    return true;
}

bool vl53_set_timing_budget(vl53_t *dev, uint32_t budget_us)
{
    vl53_seq_enables_t en;
    vl53_seq_timeouts_t t;
    if (!vl53_get_sequence_enables(dev, &en) ||
        !vl53_get_sequence_timeouts(dev, &en, &t)) {
        return false;
    }

    uint32_t used_us = 1910u + 960u;
    if (en.tcc) {
        used_us += t.msrc_dss_tcc_us + 590u;
    }
    if (en.dss) {
        used_us += 2u * (t.msrc_dss_tcc_us + 690u);
    } else if (en.msrc) {
        used_us += t.msrc_dss_tcc_us + 660u;
    }
    if (en.pre_range) {
        used_us += t.pre_range_us + 660u;
    }

    if (en.final_range) {
        used_us += 550u;
        if (used_us > budget_us) {
            return false;
        }
        uint32_t final_range_timeout_us = budget_us - used_us;
        uint32_t final_range_timeout_mclks =
            vl53_us_to_mclks(final_range_timeout_us, t.final_range_vcsel_period_pclks);
        if (en.pre_range) {
            final_range_timeout_mclks += t.pre_range_mclks;
        }
        return wr16(dev, REG_FINAL_RANGE_CONFIG_TIMEOUT_MACROP_HI,
                    vl53_encode_timeout(final_range_timeout_mclks));
    }
    return true;
}

/* 读取参考 SPAD 数量与类型(旧驱动 getSpadInfo; 轮询带 100ms 截止兜底) */
static bool vl53_get_spad_info(const vl53_t *dev, uint8_t *count, bool *type_is_aperture)
{
    uint8_t tmp = 0;
    uint8_t value = 0;

    wr8(dev, 0x80u, 0x01u);
    wr8(dev, 0xFFu, 0x01u);
    wr8(dev, 0x00u, 0x00u);

    wr8(dev, 0xFFu, 0x06u);
    if (!rd8(dev, 0x83u, &value)) {
        return false;
    }
    wr8(dev, 0x83u, (uint8_t)(value | 0x04u));
    wr8(dev, 0xFFu, 0x07u);
    wr8(dev, 0x81u, 0x01u);

    wr8(dev, 0x80u, 0x01u);

    wr8(dev, 0x94u, 0x6Bu);
    wr8(dev, 0x83u, 0x00u);
    absolute_time_t deadline = make_timeout_time_ms(VL53_SPAD_TIMEOUT_MS);
    for (;;) {
        if (!rd8(dev, 0x83u, &value)) {
            return false;
        }
        if (value != 0x00u) {
            break;
        }
        if (time_reached(deadline)) {
            return false;
        }
    }
    wr8(dev, 0x83u, 0x01u);
    if (!rd8(dev, 0x92u, &tmp)) {
        return false;
    }

    *count = (uint8_t)(tmp & 0x7Fu);
    *type_is_aperture = ((tmp >> 7) & 0x01u) != 0u;

    wr8(dev, 0x81u, 0x00u);
    wr8(dev, 0xFFu, 0x06u);
    if (!rd8(dev, 0x83u, &value)) {
        return false;
    }
    wr8(dev, 0x83u, (uint8_t)(value & (uint8_t)~0x04u));
    wr8(dev, 0xFFu, 0x01u);
    wr8(dev, 0x00u, 0x01u);

    wr8(dev, 0xFFu, 0x00u);
    wr8(dev, 0x80u, 0x00u);
    return true;
}

/* 单次参考校准(0x40 = VHV / 0x00 = 相位), 轮询带 100ms 截止兜底 */
static bool vl53_perform_single_ref_calibration(const vl53_t *dev, uint8_t vhv_init_byte)
{
    if (!wr8(dev, REG_SYSRANGE_START, (uint8_t)(0x01u | vhv_init_byte))) {
        return false;
    }
    absolute_time_t deadline = make_timeout_time_ms(VL53_CAL_TIMEOUT_MS);
    uint8_t status = 0;
    for (;;) {
        if (!rd8(dev, REG_RESULT_INTERRUPT_STATUS, &status)) {
            return false;
        }
        if ((status & 0x07u) != 0u) {
            break;
        }
        if (time_reached(deadline)) {
            return false;
        }
    }
    wr8(dev, REG_SYSTEM_INTERRUPT_CLEAR, 0x01u);
    return wr8(dev, REG_SYSRANGE_START, 0x00u);
}

void vl53_bus_init(void)
{
    i2c_init(i2c1, 400000);
    gpio_set_function(PIN_I2C_SDA, GPIO_FUNC_I2C);
    gpio_set_function(PIN_I2C_SCL, GPIO_FUNC_I2C);
    gpio_pull_up(PIN_I2C_SDA);
    gpio_pull_up(PIN_I2C_SCL);

    /* PCA954X 复位脉冲(GPIO4, 旧驱动 pca954x.init(): 高 -> 低 1ms -> 高) */
    gpio_init(PIN_AIR_MUX_RESET);
    gpio_set_dir(PIN_AIR_MUX_RESET, true);
    gpio_pull_up(PIN_AIR_MUX_RESET);
    gpio_put(PIN_AIR_MUX_RESET, 1);
    sleep_ms(1);
    gpio_put(PIN_AIR_MUX_RESET, 0);
    sleep_ms(1);
    gpio_put(PIN_AIR_MUX_RESET, 1);
}

bool vl53_mux_select(unsigned channel)
{
    uint8_t value = (uint8_t)(1u << channel);
    int rc = i2c_write_timeout_us(i2c1, AIR_MUX_ADDRESS, &value, 1, false,
                                  VL53_I2C_TIMEOUT_US);
    return rc == 1;
}

bool vl53_model_ok(const vl53_t *dev)
{
    uint8_t id = 0;
    return rd8(dev, REG_MODEL_ID, &id) && id == 0xEEu;
}

/* 完整初始化: 旧驱动 forceInit(DataInit + StaticInit + 参考校准),
 * 末尾再显式设置外部指定的测距预算(旧固件 initToF 的 20ms/30ms). */
bool vl53_init(vl53_t *dev, uint32_t budget_us)
{
    if (!vl53_model_ok(dev)) {
        return false;
    }

    /* ---- 数据初始化(DataInit): 2v8 模式 + 保存 stop variable ---- */
    uint8_t value = 0;
    if (!rd8(dev, REG_VHV_CONFIG_PAD_SCL_SDA_EXTSUP_HV, &value)) {
        return false;
    }
    wr8(dev, REG_VHV_CONFIG_PAD_SCL_SDA_EXTSUP_HV, (uint8_t)(value | 0x01u));

    wr8(dev, 0x88u, 0x00u);
    wr8(dev, 0x80u, 0x01u);
    wr8(dev, 0xFFu, 0x01u);
    wr8(dev, 0x00u, 0x00u);
    if (!rd8(dev, 0x91u, &dev->stop_variable)) {
        return false;
    }
    wr8(dev, 0x00u, 0x01u);
    wr8(dev, 0xFFu, 0x00u);
    wr8(dev, 0x80u, 0x00u);

    /* 关掉 SIGNAL_RATE_MSRC(bit1)/SIGNAL_RATE_PRE_RANGE(bit4) 限制检查 */
    if (!rd8(dev, REG_MSRC_CONFIG_CONTROL, &value)) {
        return false;
    }
    wr8(dev, REG_MSRC_CONFIG_CONTROL, (uint8_t)(value | 0x12u));

    /* 最终测距信号速率下限(0x44/0x45, Q9.7 定点):
     * 旧驱动/ST 默认 0.25 MCPS = 32. airv3 实验(2026-10-07): 降到 0.125 MCPS = 16,
     * 让手背/弱反射/斜角度的手更容易被测到, 针对"手停住几乎读不到、晃动才偶尔有"的问题.
     * 副作用: 远处弱反射物也更容易形成读数(会被合并窗口挡掉). */
    wr16(dev, REG_FINAL_RANGE_CONFIG_MIN_COUNT_RATE_RTN_LIMIT, 16u);

    wr8(dev, REG_SYSTEM_SEQUENCE_CONFIG, 0xFFu);

    /* ---- 静态初始化(StaticInit): 读取 SPAD 信息 + 调优表 ---- */
    uint8_t spad_count = 0;
    bool spad_is_aperture = false;
    if (!vl53_get_spad_info(dev, &spad_count, &spad_is_aperture)) {
        return false;
    }
    (void)spad_count;        /* 旧驱动 forceInit 不再改写参考 SPAD 图, 仅保留读取副作用 */
    (void)spad_is_aperture;

    for (unsigned i = 0; i < sizeof(TUNING) / sizeof(TUNING[0]); ++i) {
        if (!wr8(dev, TUNING[i][0], TUNING[i][1])) {
            return false;
        }
    }

    wr8(dev, REG_SYSTEM_INTERRUPT_CONFIG_GPIO, 0x04u);
    if (rd8(dev, REG_GPIO_HV_MUX_ACTIVE_HIGH, &value)) {
        wr8(dev, REG_GPIO_HV_MUX_ACTIVE_HIGH, (uint8_t)(value & (uint8_t)~0x10u));
    }
    wr8(dev, REG_SYSTEM_INTERRUPT_CLEAR, 0x01u);

    /* 保存默认时序预算 -> 切 0xE8 段配置 -> 回写预算(旧驱动同顺序) */
    uint32_t saved_budget = 0;
    bool have_saved = vl53_get_timing_budget(dev, &saved_budget);
    wr8(dev, REG_SYSTEM_SEQUENCE_CONFIG, 0xE8u);
    if (have_saved) {
        vl53_set_timing_budget(dev, saved_budget);
    }

    /* ---- 参考校准: VHV(0x40) 与相位(0x00) ---- */
    wr8(dev, REG_SYSTEM_SEQUENCE_CONFIG, 0x01u);
    if (!vl53_perform_single_ref_calibration(dev, 0x40u)) {
        return false;
    }
    wr8(dev, REG_SYSTEM_SEQUENCE_CONFIG, 0x02u);
    if (!vl53_perform_single_ref_calibration(dev, 0x00u)) {
        return false;
    }
    wr8(dev, REG_SYSTEM_SEQUENCE_CONFIG, 0xE8u);

    /* 外部显式预算: 0~4 路 20ms / 第 5 路 30ms(旧固件 initToF 一致) */
    vl53_set_timing_budget(dev, budget_us);
    return true;
}

bool vl53_start_continuous(vl53_t *dev)
{
    wr8(dev, 0x80u, 0x01u);
    wr8(dev, 0xFFu, 0x01u);
    wr8(dev, 0x00u, 0x00u);
    wr8(dev, 0x91u, dev->stop_variable);
    wr8(dev, 0x00u, 0x01u);
    wr8(dev, 0xFFu, 0x00u);
    wr8(dev, 0x80u, 0x00u);
    return wr8(dev, REG_SYSRANGE_START, 0x02u);
}

void vl53_stop_continuous(vl53_t *dev)
{
    wr8(dev, REG_SYSRANGE_START, 0x01u);
    wr8(dev, 0xFFu, 0x01u);
    wr8(dev, 0x00u, 0x00u);
    wr8(dev, 0x91u, 0x00u);
    wr8(dev, 0x00u, 0x01u);
    wr8(dev, 0xFFu, 0x00u);
}

bool vl53_read_if_ready(vl53_t *dev, uint16_t *range_mm)
{
    uint8_t status = 0;
    if (!rd8(dev, REG_RESULT_INTERRUPT_STATUS, &status) || (status & 0x07u) == 0u) {
        return false;
    }
    uint16_t value = 0;
    if (!rd16(dev, REG_RESULT_RANGE_MM, &value)) {
        return false;
    }
    wr8(dev, REG_SYSTEM_INTERRUPT_CLEAR, 0x01u);
    *range_mm = value;   /* 不掩码: 8190/8191 原样交给管线判无效 */
    return true;
}