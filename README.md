# NYANITHM V3 — 社区版固件

Nyanithm（中二节奏手台）**v3 硬件**固件。触摸判定整层重写，AIR 判定与原版一致，
配置块布局与存储位置与出厂配置一致。

- MCU：RP2040（Pico SDK 2.2.0，`arm-none-eabi-gcc`）
- 触摸板：UART 输入，`0xBB + 通道号 + 16bit` 帧，32 通道（16 列 × 上下两排）
- AIR：VL53L0X × 6，PCA954x 多路切换
- 灯：WS2812（主灯 30 颗 + 状态灯 1 颗）

## 只有一个固件

```
nyanithm_v3_community_<构建号>.uf2
```

- `community` = 版本来源（`include/nyan_tune.h` 的 `NYAN_FW_EDITION`）
- 构建号 = `beta_yyyyMMddHHmm`（构建时间，`NYAN_FW_TAG`，由 `build.ps1` 自动写入）
- 上位机发 **`0xBE`** 读回同一串：`NYAN-V3 community beta_202612082150`
- 上报口径固定：模拟强度 + 40 门限（`NYAN_CDC_BINARY 0`）；没有对比变体

刷机：按住面板四个角（标号 1/2/31/32）2 秒 → 出现 `RPI-RP2` → 双击 `dist/flash.bat`。

## 触摸判定（`src/touch_logic.c`）

设计优先级：1 样本的 tap 必须判到且上报可见 → flick 零延迟 + 交接 → 滑条不断 →
环境事件不成按键 → 不粘键 → 打久了不漂。

```
每帧/每样本触发:
  逐通道   d = 极性 × (raw - 基线)  →  减噪声  →  value(瞬时强度)      <- 判定用, 零延迟
  状态机   起手(零确认帧) → 桥接/跟随 → 交接 → 迟滞松手 → 两个硬兜底
  整帧才做 共模环境否决 / 基线跟随 / 背面手掌否决
  上报     level = max(value, level/2)                                <- 唯一的时间滤波器
```

- **判定路径上没有任何多帧平均**（早先的 3 样本中值会把 1 样本的 tap 吃掉）
- 判定触发不要求 32 路收齐：有新样本且距上次判定 ≥ `NYAN_FRAME_MIN_MS`(3ms) 就判
  → 判定约 300Hz，延迟上限 3ms
- 交接：B 列起手的同一帧松掉 A 列，触摸点位置"跳"而不是"磨"（flick 靠这个）
- 滑动跟随的佐证必须是**自己按出来的**通道（`assisted` 标记），被跟随点亮的路不能当佐证
  → 链条结构上走不出第二跳
- 粘键双兜底：强度落在迟滞带（26~45）持续 400ms 强制松手并重定基线；连续按住 15s 强制松手
- 动态基线：未冻结通道在 `|raw - 基线| ≤ noise + 200` 内每 3ms 跟 `diff/64`（至少 ±1）；
  `lim = vmin + 30%·(vmax−vmin)` 钳制；vmin 连续 3 个新样本才下探、vmax +100 死区、
  空闲 vmin 回涨、标定 vmin=cal_min / vmax=mean+3000
- 每通道阈值 `threshold[32]`（判定时从 value 减掉）；拍缝优化（cfg1 bit4，官方算法）：
  相邻/隔一格强度差 <10 且两路和 > threshold_mg 时本路 +20（上限 255）

## AIR

判定与原版一致：6 个高度带，任一路落在带内即点亮，带边 ±10mm 搭接，**不做时间滤波**。
只额外加传感器掉线自愈（某路长时间无新样本就重新初始化）。

## 配置块

对齐官方 v3 的 128 字节布局：

```
[0]magic [1]cfgVer [2]hwVer [3..6]cfg0..3 [7]mode
[8..9]airMax  [10..11]airMin
[12..23] heightOffset[6]
[24]lightLimit  [25]latency
[26..57] threshold[32]   [58] threshold_mg
[59..106] 按键映射（59..62 key4、63..68 key6、69..100 key_chuni、101..106 key_air）
[107] 按键映射标记 0x4B
[127]xor
```

存储位置 `0x101FC000`（flash 末尾往前 4 个扇区中的前 2 个 = 8KB，32 页 × 256 轮转，写满整区擦除）。
旧位置 `0x101FF000`（16 页）只在开机时读一次做迁移；`0xB5` 擦除两处。
`cfgVer` 接受 `0x03` 与 `0x04`，存回时保留原样。

## CDC 命令

| 命令 | 作用 |
|---|---|
| `0xAF` | 读 API level（回 `0x21`） |
| `0xB0` | 检测 |
| `0xB1` | 读输入：32 字节滑条 + 1 字节 AIR 位图 |
| `0xB2` | 下发灯帧（96 字节） |
| `0xB3` | 读配置（128 字节） |
| `0xB4` | 保存配置 |
| `0xB5` | 擦除配置（回默认） |
| `0xB6` | 写配置（128 字节） |
| `0xB7` | 进 BOOTSEL |
| `0xB8` | 触摸复位 + 重新校准 |
| `0xB9` | 跑马灯 |
| `0xBA` | AIR 调试（6 路 raw + 6 路高度 + 合并值 + 位图，27 字节） |
| `0xBB` | 触摸原始值 + 基线（各 32 路 × 16bit，128 字节） |
| `0xBD` | 触摸统计（帧数 / 帧间隔 / 超时次数 / 极性，12 字节） |
| `0xBE` | 读固件标识（32 字节 ASCII） |

## 面板组合键（仅彩虹灯 / io 未接管时生效）

| 按什么 | 作用 | 时长 |
|---|---|---|
| 四个角（标号 1/2/31/32 = 通道 0/1/30/31） | 进 BOOTSEL 刷写 | 2s |
| 中间两整列（标号 15/16/17/18 = 通道 14..17） | 重启板子（等于硬件 RESET） | 2s |

> 面板标号是 1 起算，通道号是 0 起算；写 `32` 会越界且恒为 false。

## 编译

需要 `arm-none-eabi-gcc`、CMake ≥ 3.13、Ninja、Pico SDK 2.2.0（含 tinyusb / cyw43 / lwip / mbedtls / btstack）。

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DPICO_SDK_PATH=/path/to/pico-sdk -DPICO_PLATFORM=rp2040 -DPICO_BOARD=pico \
      -DPICO_NO_PICOTOOL=1 -DNYAN_USE_CHECKEDIN_PIO=ON
cmake --build build
python tools/mkuf2.py build/nyanithm_v3.bin dist/nyanithm_v3_community_xxx.uf2 rp2040
```

Windows 上一键：`powershell -ExecutionPolicy Bypass -File build.ps1`
（自动写构建号、编译、打包，只产出一个 uf2）

参数全在 `include/nyan_tune.h`，每项都写了"调大/调小会怎样"。

## 工具

| 脚本 | 用途 |
|---|---|
| `tools/mkuf2.py` | bin → UF2（不依赖 picotool） |
| `tools/touch_model.py` | 判定逻辑的 Python 镜像 + 面板模型，出 `docs/sim_report.txt` |
| `tools/c_sanity.py` | 机械检查（宏是否都在 `nyan_tune.h`、有无硬编码魔数） |
| `tools/makediff.py` | 生成 `patch/*.diff` |
| `tools/flash.ps1` | 找 BOOTSEL 盘并刷最新固件 |

## 状态

- 已上机验证：触摸判定（tap / flick / 大滑 / 粘键 / 漂移）、AIR、配置块、组合键
- 未上机验证：`0xBD` 触摸统计、`0xBA` AIR 调试的口径细节
- 改动原则：一次只动一处，每处都能单独验证；`docs/01_根因对照.md` 记录了现象与根因
