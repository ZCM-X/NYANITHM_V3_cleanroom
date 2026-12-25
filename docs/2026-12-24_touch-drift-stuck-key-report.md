# PSoC 触摸阈值漂移与粘键修复报告

## 结论

本次问题由三处状态处理缺陷叠加造成。

1. 校准窗口使用 `uint16_t` 累加原始值，采样超过约 5 帧后会回绕，导致部分区域基线被算错。
2. `tl_frame_due()` 只看“最近曾经收到过样本”，不检查当前是否有新样本，UART 停止或丢帧后主循环会反复消费同一个 raw 值，松手计时和粘键计时继续推进。
3. 基线跟随使用 C 有符号除法向零截断，负向漂移在 1 到 63 count 范围内永远得到 0，基线只能向上跟，负向漂移会逐渐表现为区域阈值变高。

另外，自动极性投票原来相对 `vmin` 计算，向下变化被 `vmin` 吃掉，DOWN 极性无法自动锁定。本次一并修正。

## 已修改

- `include/touch_logic.h`
  - `cal_sum[32]` 从 `uint16_t` 改为 `uint32_t`。
- `src/touch_logic.c`
  - 不存在新样本时 `tl_frame_due()` 返回 `false`。
  - 发生长时间断流后递增 `timeouts` 统计。
  - 极性投票改为相对 `base` 计算。
  - `NYAN_TOUCH_POLARITY` 设为 UP 或 DOWN 时，复位阶段直接锁定对应极性。
  - 基线跟随对小幅负向漂移至少移动 1 count，保证双向对称。
- `tests/host/test_logic.c`
  - 增加校准累加不溢出回归测试。
  - 增加无新样本不重复判定测试。
  - 增加负向基线漂移跟随测试。

## 数据流

```mermaid
flowchart LR
    uart[UART 原始采样] --> frame[新样本闸门]
    frame --> baseline[基线与噪声计算]
    baseline --> polarity[相对基线的极性判断]
    baseline --> value[瞬时触摸强度]
    value --> state[按下/松手/粘键状态机]
    state --> output[USB 与 HID 输出]
```

## 验证结果

完整工程已在全新目录 `build_fix` 完成配置、编译和链接，99 个构建步骤全部成功，无编译警告。

卡住的原因不是工程代码：旧构建卡在受限文件沙箱里的 CMake/Ninja 子进程管道，表现为 Ninja 进程存在但没有拉起 GCC 子进程。放开完整访问权限后同一工程 3 秒内编译完成。

产物：

- `build_fix/nyanithm_v3.elf` 934124 字节
- `build_fix/nyanithm_v3.bin` 47196 字节
- `dist/nyanithm_v3_community_fix.uf2` 94720 字节（185 块 × 512，family 0xE48BFF56 rp2040）

完整构建命令：

```powershell
$tc='C:\Users\93543\Documents\deepseek-harness\default-workspace\toolchain'
$py='C:\Users\93543\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe'
$env:TMP="$tc\tmp"; $env:TEMP="$tc\tmp"
$env:PATH="$tc\xpack-arm-none-eabi-gcc-15.2.1-1.1\bin;$tc;$env:PATH"
& "$tc\cmake-4.5.1-windows-x86_64\bin\cmake.exe" -S . -B build_fix -G Ninja `
  -DCMAKE_BUILD_TYPE=Release "-DPICO_SDK_PATH=$tc\pico-sdk" `
  -DPICO_PLATFORM=rp2040 -DPICO_BOARD=pico -DPICO_NO_PICOTOOL=1 `
  "-DCMAKE_MAKE_PROGRAM=$tc\ninja.exe" "-DPython3_EXECUTABLE=$py"
& "$tc\cmake-4.5.1-windows-x86_64\bin\cmake.exe" --build build_fix --parallel 1
& $py tools\mkuf2.py build_fix\nyanithm_v3.bin dist\nyanithm_v3_community_fix.uf2 rp2040
```

新增主机回归用例（`tests/host/test_logic.c`）已通过 ARM GCC 语法检查；本机没有宿主 C 编译器，主机端可执行测试未运行。

## 上机观察项

烧录后用现有调试命令读取 `0xBD` 和 `0xBB`。

- `0xBD` 的 `dt_ms` 应接近触摸板一轮周期。
- `timeouts` 只应在真实 UART 间断时增加。
- `0xBB` 中同一区域的 raw 与 baseline 应随热漂缓慢同向变化。
- 断开触摸板数据后，状态不应因为主循环空转而继续改变。

## 第二轮全工程审查补丁

第二轮审查又确认并修复了以下问题。

- 配置保存原来用 128 字节缓冲区执行 256 字节 Flash 编程，改为 256 字节页缓冲区。
- `0xB5` 配置复位原来只清 RAM，改为同时擦除配置扇区。
- AIR 增加 10ms 轮询节流，避免 I2C 阻塞饿死 USB 和触摸 UART。
- AIR 所有传感器同时失败时允许自愈重试，成功出数后重置该路重试计数。
- AIR 所有传感器超时后清除旧的 AIR 输出，避免 AIR 粘档。
- CDC 的 B2/B6 半包增加 500ms 超时和断开复位，避免协议状态永久错位。
- 触摸评估过程屏蔽 UART IRQ，避免评估中途形成混合帧。
- 触摸每路增加样本时间戳，单通道丢包超过 80ms 后按无信号处理。
- Lamp GET_REPORT 不再从未初始化的输出缓冲区读取灯号。
- 构建脚本改为遇到 CMake 配置或编译失败立即停止，并保留完整诊断输出。

第二轮固件已经重新构建成功。

- `build_fix/nyanithm_v3.elf` 934124 字节
- `build_fix/nyanithm_v3.bin` 48384 字节
- `dist/nyanithm_v3_community_review.uf2` 96768 字节

第二轮最终构建已通过修复后的 `build.ps1`。

- `dist/nyanithm_v3_community_beta_202612240218.uf2` 96768 字节
- SHA256 `15D7D69F26F393673B36DF8E605A2CD29C6783B5BC41727814350FBFE095926D`
- `tools/c_sanity.py` 检查结果为 0 项失败、0 项警告

## 尚未上机的审查项

仓库里 `src/air_filter.c` 是一套带中值和迟滞的独立 AIR 算法，但当前固件实际编译的是 `src/air.c` 的原版高度带算法，`air_filter.c` 没有进入 CMake 目标。现阶段把它视为测试辅助实现，AIR 的真实行为必须以上机 `0xBA` 和 `0xB1` 观察为准。

同理，`tools/touch_model.py` 与当前 C 触摸核心存在中值、帧锁和校准流程差异，现有 `docs/sim_report.txt` 不能作为当前固件的逐行证明，后续应同步模型或改成直接调用主机端 C 核心。

AIR 默认参数已调整为低点 55mm、高点 255mm。新上电且没有有效配置时使用这组值，已有 Flash 配置仍优先保留，发送 `0xB5` 擦除配置后重启即可回到新默认值。

当前: nyanithm_v3_optimized / 结果: AIR 默认值已改为 55/255 并生成 `dist/nyanithm_v3_community_beta_202612240223.uf2` / 下一步: 烧录后验证 AIR 高度带与现有配置迁移
