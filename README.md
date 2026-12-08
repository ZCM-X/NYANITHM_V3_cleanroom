# NYANITHM V3 — 固件优化版

Nyanithm**v3 硬件**固件。基于社区净室版重写了整层触摸判定，
AIR 判定保持与原版一致，配置块布局与存储位置与出厂配置一致。

- MCU：RP2040（Pico SDK 2.2.0，`arm-none-eabi-gcc`）
- 触摸板：UART 输入，`0xBB + 通道号 + 16bit` 帧，32 通道（16 列 × 上下两排）
- AIR：VL53L0X × 5，PCA954x 多路切换
- 灯：WS2812（主灯 30 颗 + 状态灯 1 颗）

## 一、这套相对原版改了什么

### 触摸判定（整层重写，`src/touch_logic.c`）

原版是"每轮循环拿手上现有数据重算一遍"，参数随帧率漂移。现在：

| 机制 | 解决什么 |
|---|---|
| 帧锁：32 路收齐（或看门狗超时）才评估一次 | 参数不再随帧率漂移 |
| 极性自动投票（触摸时 raw 变大还是变小） | 换板子/换批次不用改代码 |
| 每路 3 样本中值 | 单帧毛刺（静电、总线抖动）进不来 |
| **2 样本快值只用于起手** | 起手比中值早 1 帧（约 11ms），慢放手快起手 |
| 迟滞 + 松手保持 12ms | 掉 tap、掉大滑 |
| 邻域桥接 / 滑动跟随 | 滑过两列交界时电荷被平分导致的断档 |
| 交接（handoff） | B 列亮的同一帧松掉 A 列，位置跳动而不是"磨"，flick 才判得出 |
| 基线随漂移（噪声+200 窗口）+ 共模补偿时 vmin/vmax 整体平移 | 打 20~30 分钟后面板发热漂移导致的自触发 |
| 共模突变/跨台阶帧整帧跳过 + 背面手掌否决 | 隔空触发、背面手 |
| **粘键双兜底**：强度掉到迟滞带 400ms 强制释放；连续按住 15s 强制释放 | 某一路永久 ON（游戏输入检查画面可见 `ON 40/254`） |

### AIR

判定**与原版一致**（6 个高度带，任一路命中即点亮，±10mm 搭接），不做时间滤波。
之前几轮加的中值/起手确认/迟滞全部撤掉 —— 实测会把"快速抬手"漏成没反应。
只额外加了 ToF 掉线自愈（某一路长时间无新样本就重新初始化）。

### 配置块

与出厂配置对齐（这点踩过坑）：

```
[0]magic [1]cfgVer [2]hwVer [3..6]cfg0..3 [7]mode
[8..9]airMax  [10..11]airMin
[12..23] heightOffset[6]      ← v3 是 6 个（v2 只有 5 个 + 亮度@22，两者不同！）
[24]lightLimit  [25]latency
[26..126]reserved  [127]xor
```

存储位置：`0x101FF000`（flash 最后 4KB，16 页 × 256 轮转，与出厂配置同位置）。
`cfgVer` 同时接受 `0x03`（v2）与 `0x04`，存回时保留原样。

## 二、CDC 命令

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
| `0xBE` | 读固件标识（12 字节 ASCII，例如 `NYAN-V3 t01`） |

> 固件标识（测试号）在 `include/nyan_tune.h` 的 `NYAN_FW_TAG`，每发一版 +1，
> 并在 `docs/04_测试版本.md` 记一行改了什么。

**0xB1 上报口径有两版**（编译期选）：

- 默认：模拟强度，`<=39` 清 0（照常见做法 口径）
- `-DNYAN_CDC_NOFLOOR=ON`：按下报真实强度、松开报 0（判定仍由固件决定，不带假底）

## 三、面板组合键

| 按什么 | 干什么 | 时长 | 生效条件 |
|---|---|---|---|
| 四个角（标号 1 / 2 / 31 / 32 = 通道 0 / 1 / 30 / 31） | 进 **BOOTSEL** 刷写 | 2s | 仅彩虹灯（io 未接管） |
| 中间两整列（标号 15/16/17/18 = 通道 14..17） | **重启**（等于硬件 RESET） | 2s | 仅彩虹灯（io 未接管） |

> 面板标号是 1 起算，通道号是 0 起算 —— 写 `32` 会越界（`touch_emit(32)` 恒 false）。

## 四、编译

需要 `arm-none-eabi-gcc`、CMake ≥ 3.13、Ninja、Pico SDK 2.2.0（含 tinyusb / cyw43 / lwip / mbedtls / btstack）。

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DPICO_SDK_PATH=/path/to/pico-sdk -DPICO_PLATFORM=rp2040 -DPICO_BOARD=pico \
      -DPICO_NO_PICOTOOL=1 -DNYAN_USE_CHECKEDIN_PIO=ON
cmake --build build
```

产物 `build/*.bin` 需自己打成 UF2（`tools/mkuf2.py`，RP2040 family `0xE48BFF56`）：

```bash
python tools/mkuf2.py build/nyanithm_v3_B_analog.bin dist/nyanithm_v3.uf2 rp2040
```

### 编译选项

| 选项 | 说明 |
|---|---|
| `NYAN_CDC_ANALOG=ON` | 0xB1 上报模拟强度 + 40 门限（默认满强度二进制由 `NYAN_CDC_BINARY` 控制） |
| `NYAN_CDC_NOFLOOR=ON` | 按下报真实强度、松开报 0（判定仍归固件） |
| `NYAN_FLICK_BOOST=ON` | 滑动跟随放松一档 |

参数全在 `include/nyan_tune.h`，每一项都有"调大/调小会怎样"的注释。

## 五、工具

| 脚本 | 用途 |
|---|---|
| `tools/mkuf2.py` | bin → UF2（不依赖 picotool） |
| `tools/touch_model.py` | 触摸判定的 Python 镜像 + 物理面板模型，出 `docs/sim_report.txt` |
| `tools/c_sanity.py` | 机械检查（宏是否都在 `nyan_tune.h`、有没有硬编码魔数） |
| `tools/makediff.py` | 生成 `patch/*.diff` |
| `tools/dl_toolchain.py` / `fetch_sdk_libs.py` | 从零拉工具链与 SDK 依赖 |

## 六、状态与免责

- 触摸判定、粘键、AIR、配置布局、组合键：**已在真机验证过**（含整板常亮、AIR 无反应、
  亮度读成 0、某一路永久 ON 等回归）
- `0xBD` 触摸统计、`NYAN_FLICK_BOOST`：仅编译通过，未上机验证
- 固件按"改一处、验一处"迭代；`docs/01_根因对照.md` 记录了每个改动针对的现象
