# 2026-12-25 单区域自己触发 / 乱跳

## 现象

客户刷 v3 固件后：某一个区域自己乱跳、自己触发；插拔一样；换别的固件也一样。

## 排查到的原因（12-24 那次补丁引入）

12-24 的补丁把极性自动投票的证据基准从 `vmin` 改成了 `base`
（原写法向下变化会被 `vmin` 吃掉，DOWN 投不出来）。副作用是：

- 某一个电极如果出现 **>500 计数的向下毛刺**，连续 3 次判定（3ms 一次，一次 10ms 的
  毛刺就能投满）就会把**整板**极性锁成 `DOWN`。
- 锁成 DOWN 之后：向下掉 = 按下，向上抬（真实触摸）= 不算。
  → 那一个噪声大的区域自己乱触发，其它区域正常触摸反而不响应
  （和客户之前报的"没有触摸"能对上）。

## 修复

1. **极性默认锁 UP**：`NYAN_TOUCH_POLARITY` 由 `AUTO` 改成 `NYAN_POLARITY_UP`。
   触摸方向是前端硬件属性，原版固件就是单方向（raw 变大 = 按下），同批次一致。
   真要接反向批次，把这个宏改成 `NYAN_POLARITY_DOWN`。
2. **噪声底改回逐通道**：重写时把噪声底换成了"全板均值极差/8"一个共用值，
   单个天生噪声大的电极会丢掉自己的噪声底。现在每路用自己的标定峰峰值：
   `noise[i] = clamp(p2p[i] * 2 + 16, NYAN_NOISE_MIN, NYAN_NOISE_MAX)`。

## 产物

```
nyanithm_v3_community_beta_202612251524.uf2   96256 字节
SHA256 BA61CD67BCA4A98431B1F89811A3846772891ECD39B3FE71F5C24976E9D67DD0
0xBE → NYAN-V3 community beta_202612251524
```

## 怎样确认

- 发 `0xBD` 看第 10 字节（polarity）：`0xFF` = 没锁、`0` = UP、`1` = DOWN。
  旧固件如果显示 `1`，就是被锁成 DOWN 了。
- 发 `0xBB` 看那一区 raw 和 baseline：**手不碰时 raw 自己上下跳 >1500 计数** =
  硬件（电极/排线/面板），固件只能把该路噪声底抬高，不能根治。
  跳得很小却还触发 → 判定层的问题，继续按 0xBD/0xBB 数据找。

## 补充：刷回原版固件也这样 → 配置块被我们改过

固件里**唯一**写 flash 的地方是配置块（`0x101FF000` 最后一扇区，16 页轮转）。
刷回原版还乱，说明持久化数据被前一个固件动过。查到的两条：

1. **保留区被清零（本次修复）**：`raw_pack()` 原本先 `memset(raw, 0, 128)` 再写认识的
   字段 → 把 26..126 的保留区全部写成 0。原版固件会读这些位置（例如 cfg[58]）。
   现在改为保留原始 128 字节块，只覆盖我们解释的字段。
2. **`config_save()` 早期版本按 256 字节写入 128 字节缓冲** → 后 128 字节写的是栈上
   垃圾（12-24 已修：改为 256 字节整页缓冲 + 0xFF 填充）。
3. 12-24 起 `0xB5`（擦除配置）真正擦扇区（原来只清 RAM）。

**恢复步骤**：刷最新固件 → 发 `0xB5`（擦掉配置扇区）→ 重启 → 再刷原版固件。

## 产物（含配置保留修复）

```
nyanithm_v3_community_beta_202612251527.uf2   96768 字节
SHA256 583F43BAA64E6476AA0AA07A715D48775300DCF49923E5CAC781D62C606EC262
0xBE → NYAN-V3 community beta_202612251527
```

## 追加：跑马灯 / 空闲彩虹速度起飞（2026-12-27）

12-24 给 AIR 加了 10ms 节流后主循环快了一截，而 rainbow_task() 是按每 5 次主循环推进一格计数的 —— 循环快了彩虹就跟着飞。改为按时间推进（NYAN_RAINBOW_STEP_MS，20ms）。
marquee_task() 的相位从 now/4（4ms 一格，约 1 秒一圈）改为 now/16（16ms 一格，约 4 秒一圈）。

产物：nyanithm_v3_community_beta_202612271633.uf2（97792 字节）
SHA256 CD2211B0603FF08D57F5FE6C95F72E3E64EC3CF819CC1BB97B0BF3E7B6138884

## 追加：控制面板功能位复核 + Windows 动态照明 / 附加延迟（2026-12-27）

对照控制面板（index.html）把功能位逐个核对了一遍：

| 面板项 | 固件里 | 状态 |
|---|---|---|
| 降低缝隙亮度 cfg0 & 0x02 | modes_host_payload() 0xB2 灯帧路径 | 有 |
| Windows 动态照明 cfg0 & 0x04 | LampArray HID + chunithm_leds_task() 显示路径 | 有，但 HID 协议层是坏的（见下） |
| 触摸键盘输入 cfg1 & 0x01 | keyboard_task() | 有 |
| AIR 键盘输入 cfg1 & 0x02 | keyboard_task() F3..F8 | 有 |
| 手台模式 CHUNITHM/4K/6K | modes.c 三种模式 | 有 |
| 附加延迟 latency 0..15ms | 只有 config.c 存/取，commands.c 没用过 | 缺，本次补上 |

### Windows 动态照明（LampArray）修了这些

原 lamp.c 只按报告号处理了 1/2/4/5，而且和 Windows 的 HID LampArray 标准报告号对不上：

- 报告 2（LampAttributesRequestReport）返回了属性应答内容，应返回主机请求过的灯号；
- 报告 3（LampAttributesResponseReport）完全没实现（Windows 实际就用它读每颗灯属性）；
- 报告 4 通道区偏移写成 2 + count*2，正确固定是 18；
- 没有 8 颗上限夹取、没有 intensity 通道、没有报告 6 自动模式，报告 4/5 的 GET_FEATURE 空模板也没有；
- 灯属性应答里灯号写死 0、Level Count/IsProgrammable/InputBinding 全是 0；
- 动态光显示路径没做"降低缝隙亮度"。

现在按 v2 验证过的实现补齐，modes.c 的灯阵显示路径也补上缝隙降亮。

### 附加延迟

按 v2 的做法补了 1ms 一格、16 格延迟线：主循环每 1ms 推一格，0xB1 回包取第 latency 格；latency == 0 走直通。只延迟滑条 32 路，AIR 位保持实时。

产物：nyanithm_v3_community_beta_202612271642.uf2（99328 字节）
SHA256 446C1514C67B2ED6D5317DE8BFB2098D5648E8453F54259DDDEDFF9F1B60DB73

## 追加：4K / 6K 按键映射（图形化修改）（2026-12-27）

配置块保留区新增字段（老配置没有标记就按默认键位走）：

- 26..29：4K 四个键的 HID Keyboard usage（0 = 默认 K J F D）
- 30..35：6K 六个键的 HID Keyboard usage（0 = 默认 A S D J K L）
- 36：`CONFIG_KEYMAP_MAGIC = 0x4B`（有它才认 26..35 是键位，避免把老保留区当键位）

固件：`config.h` 结构加 `key4[4] / key6[6]`，`config.c` 的 raw_unpack / raw_pack 读写，
`modes.c` 的 4K / 6K 键盘输出按配置 usage 走（0 或超出 0x04..0x65 回落默认）。

控制面板（`web/index.html`，同 Downloads 那份）：
- 配置面板新增"按键映射"区块：4K 4 个格子、6K 6 个格子；点格子后按要绑定的键，右键格子恢复默认。
- `ControllerConfig` 增加 key4 / key6 / 原始块保留（toBuffer 不再把 26..126 清零）。
- 改完自动保存（走原有自动保存流程）。

产物：nyanithm_v3_community_beta_202612271837.uf2（99840 字节）
SHA256 2D1A4E7D33719B2C8940D99DB328A90142CC6E4EBDBC99AFD6430841DF07C120

## 追加：按键映射扩充 + 标准布局（2026-12-27）

- 配置保留区布局定稿：26..29 key4，30..35 key6，36 标记 0x4B，37..68 key_chuni[32]，69..74 key_air[6]。
- CHUNITHM 正常模式：32 路逐通道键盘输出可改（默认通道 1 起 A..Z 再 1..6，反转位仍作用于默认值）。
- AIR：6 路键盘输出可改（默认 F3..F8）。
- 面板按键映射改为标准物理布局：4K 左 D F ｜ 右 J K；6K 左 A S D ｜ 右 J K L；
  正常模式 16 列 × 2 行网格（上排左 31 → 右 1，下排左 32 → 右 2，与触摸测试面板一致）；AIR 6 格。
- 点格子按新键绑定、右键清回默认，改动走自动保存。

产物：nyanithm_v3_community_beta_202612271842.uf2（100352 字节）
SHA256 6E89D0415F51F007AFA8EBB5F7204D15BEE2A0DE17F427099F9B28AE8E36AF9E

## 追加：4K / 6K 灯光频闪（2026-12-27）

原因：`leds_4k_task` / `leds_6k_task` 每圈先 `leds_fill(...)` 再逐灯覆盖，fill 会把上一帧
的灯值改掉并置 `dirty`，后面的逐灯写入又改回来 —— 最终帧没变但 `dirty` 一直为真，
主循环每圈都在重发整帧（约 1ms 一帧）。相邻两帧之间没有 WS2812 需要的 >50us 复位低电平，
灯带错位 / 频闪。彩虹和主机灯帧都是"一帧算好只写一次"，所以只有 4K/6K 中招。

修复：
- `modes.c`：4K / 6K 的灯效先算到 `want[31][3]` 再一次写入（leds_set 去重生效）。
- `leds.c`：`leds_flush()` 增加最小 1ms 帧间隔，保证帧间有复位低电平。

产物：nyanithm_v3_community_beta_202612271904.uf2（100864 字节）
SHA256 8A26F761DA0FD1504DF9A6E6D005B51AF4ECB0CB997F1C6ABB777EDF63B1CC71

## 追加：触摸悬停（扣桌）校准（2026-12-27）

判定差值里新增每路的"悬停偏移"：`value = (raw - base - noise - hover_off*8) >> 5`，
按下门限 1472 计数不变（音符判定不受影响），只把触发点往"贴上"方向推。

- 配置保留区 75..106 = hover_off[32]（u8，单位 8 计数，0..254 → 0..2032，0=关）
- `touch_logic`：`tl_t.hover[32]`，`tl_set_hover_off()`；`delta_to_value` 扣掉它
- `touch.c`：`touch_update()` 每圈从 config 同步，面板改完立即生效
- 面板另存一份 `控制面板_校准版.html`：新增「触摸悬停校准（扣桌）」区 —
  「扣桌校准」读 0xBB（32 路 raw + baseline）10 次求平均，H = mean(raw-base) / 8 写进 config 并保存；
  「清除校准」把 32 路清零；下方 32 格显示每路偏移（计数）

产物：nyanithm_v3_community_beta_202612271914.uf2（101376 字节）
SHA256 13740BF745FD3345956BFD23AD71DDDCDC5F13E0F3F6E867182B6B24D24EE73C

## 追加：主线撤掉 0 区（右上角）那几次修改（2026-12-27）

客户 0 区自己触发是那台机器的硬件问题。之前为它加的三条（极性锁 UP、逐通道噪声底、
vmin/vmax 三样本确认 + 空闲回涨）从主线撤掉，触控判定回到 1523 那版的行为：
极性恢复 AUTO、噪声底回到全板共用（均值极差/8）、标定 vmin/vmax 回 mean、判定里无条件更新。

产物：nyanithm_v3_community_beta_202612271929.uf2（99840 字节）
SHA256 DDEE020DBE7D88A3340E76F42397049545CE3FD0CE76E1820226F106DFE02630

## 追加：AIR 延迟修复（2026-12-27）

反馈：AIR 判定全是 late。查到两处 v3 自己加的延迟（v2 原版没有）：

1. `air_update()` 里 12-24 加的 10ms 轮询节流 —— 轮询 ToF 每 10ms 才看一次，
   采样晚最多 10ms。撤掉，回到 v2 的"每圈轮询"。
2. `0xB1` 的"附加延迟"延迟线把第 33 字节（AIR 位图）也一起延迟了；
   v2 里只有 32 路滑条走延迟线，AIR 是实时的。现在改成 32 路延迟、AIR 位实时取 `air_bitmap()`。

产物：nyanithm_v3_community_beta_202612272152.uf2（99328 字节）
SHA256 6810BAB7C20EEEED0C62326905B19BD3EC6EF6D4F6A654EFC1293F11BD09523B

## 追加：基线防护恢复（2026-12-30）

反馈：用久了/大力拍打后会卡键粘键、不自动恢复；有的台右上角区一直触发。
怀疑是基线。查下来就是：上一版把 vmin/vmax 的防护一起撤了。

机制（撤掉防护后）：
- vmin/vmax 每次判定都无条件接受新低/新高，毛刺/大力拍打的低点能把 vmin 拉得很低；
- span = vmax - vmin 变大后，`lim = vmin + 30%*span` 掉到基线以下；
- `base > lim` 的钳制把基线一路往下拽；差值自己涨起来 → 卡键 / 一直触发；
- 硬兜底 15s 只是把 on 清掉并 base = raw，下一两帧 vmin 还很低的钳制又把基线拽下去，
  于是每 15s 又触发一次，看起来就是"不会自动恢复"。

修复：只恢复基线防护（vmin 连续 3 个新样本才确认、vmax +100 死区、空闲 vmin 回涨、
标定 vmin=cal_min / vmax=mean+3000）。逐通道噪声底和极性锁仍保持撤掉（回到 1523 行为），
避免又把"松手延迟"带回来。

产物：nyanithm_v3_community_beta_202612301126.uf2（100864 字节）
SHA256 1CEE093760EB6E49A3D9C12239AD95654E9F0A1444F87390E1429E8C57BC48BA

## 追加：对齐官方 V3 配置 + 拍缝优化（2027-01-01）

对照官方 V3 源码（psoc.cpp / controller_config.cpp / nyanithm_shared.h）：

- **配置布局改成官方的**：
  - 26..57 = threshold[32]，58 = threshold_mg（官方字段）
  - 59..106 放我们的按键映射（59..62 key4、63..68 key6、69..100 key_chuni、101..106 key_air），
    标记 0x4B 在 107；旧的 26..74 + 36 标记配置读时自动迁移
  - cfg1 位补充：bit3 IIR（官方位，暂未实现）、bit4 拍缝优化
- **配置存储也改成官方的**：0x101FC000 起 32 页 × 256（擦 2 个扇区 = 8KB）；
  旧位置 0x101FF000（16 页）在上电时读一次迁移，0xB5 两个位置都擦
- **拍缝优化（官方算法）**：cfg1 bit4 打开；相邻/隔一格强度差 <10 且两路之和 > threshold_mg
  时给本路 value +20（上限 255）。阈值从 value 里减掉（threshold[32]）。
- **动态基线**：本来就是我们的功能（baseline 每 3ms 判定时在 noise+200 带宽内 1/64 跟随，
  加 30% 量程钳制 + vmin/vmax 防护）——官方是开机一次性基线，冬天温度漂了会粘键，
  我们这套不受影响；这次没改。

产物：nyanithm_v3_community_beta_202701011413.uf2（102400 字节）
SHA256 8410D13C64CA7150E4A8380BD4D67F8A0C53D47A39AE9FF20128CE13340DFFA7

## 追加：粘键根治 + 延迟优化（2027-01-01 14:55）

**粘键根治（基线钳制）**
`lim = vmin + 30%·span` 的钳制以前无条件把 `base > lim` 的基线往 lim 拽；
当 vmin/量程是陈旧数据时 lim 会掉到 raw 底下，基线被一路拖低 → 差值自己涨过门限
→ 卡键 / 某个区一直触发。
修复：钳制只在 `lim >= raw` 时生效（目标仍不低于当前 raw），并且去掉
`base < vmin → base = vmin` 的地板线。基线此后只由跟随环（噪声+200 带宽内 1/64）、
校准、硬兜底修改，不会再被钳制拖走。vmin/vmax 的 3 样本确认 / +100 死区 / 空闲回涨保留。

**LATE 修复**
- 原来弱信号起手要"上一个样本也过门限"：PSoC 一路样本周期约 11ms，等于每次轻拍
  都晚 ~11ms。改成单样本起手：`v >= PRESS_VALUE` 立即判（`NYAN_FAST_VALUE` 不再作为
  起手门限，强/弱统一）。
- 判定节流 `NYAN_FRAME_MIN_MS` 从 3ms 降到 1ms（延迟上限 3ms → 1ms）。

产物：nyanithm_v3_community_beta_202701011455.uf2（102400 字节）
SHA256 F281EF15D355A85E4F0C7C28C862F4DCDC9F3FC4856BD932147902B598B90F2A

## 追加：FAST 偏多 / 判定不稳的回调（2027-01-01 16:17）

上一版（1455）全单样本起手 + 1ms 节流后，反馈是"判定不稳、玩一会儿会变、FAST 偏多"。
原因和修法：

- 单样本起手把噪声尖峰/手指刚靠近那一帧也算按下 -> 判定偏快且抖。改成回"强信号即时 +
  弱信号要上一个样本确认"，同时把 NYAN_FAST_VALUE 从 150 降到 90：
  正常用力的拍子（value>=90）立即判，只有擦着 46..90 边界的弱信号吃那一个样本的确认
  （~11ms）。既不是全 LATE 也不是全 FAST。
- 1ms 节流把按「判定次数」算的东西全拉快 3 倍：level 峰值衰减、idle_frames/vmin 回涨。
  改成按 dt（毫秒）折算，判定频率变了手感不变。idle 门槛同时改成 900ms（=原来 300 次×3ms）。

产物：nyanithm_v3_community_beta_202701011617.uf2（102400 字节）
SHA256 9186E6CF5CB604622A4159FA21190C26E6E78EC19070D1A683B90C9220C1405F

## 追加：漂移自检（2027-01-01 16:19）

- 标定完成时把 32 路基线快照进 `base_init[]`。
- 新命令 `0xBF`：返回 32 路 `int16` 小端 = `base[i] - base_init[i]`（当前基线相对标定基线的漂移，counts），共 64 字节。
- `0xBD` 的第 12 字节（原保留位）改为 `drift_max` = 32 路最大 |漂移| / 32，饱和 255。
- 附 `web\漂移检测.html`：Web Serial 连上后点「读漂移」显示 32 路数值 + 最大漂移；「读统计」显示 frames/dt/timeouts/polarity/drift_max。

产物：nyanithm_v3_community_beta_202701011619.uf2（102912 字节）
SHA256 9EC6EECE398F319B19300F9B71956E642CA91E0B089DDA298379765575FC5793