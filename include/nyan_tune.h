/* nyan_tune.h —— Nyanithm V3 优化版唯一调参入口
 *
 * 所有跟"手感"有关的常数都在这里, 改这一个文件就够了, 不用翻实现.
 * 每个值后面都写了: 它管什么症状 / 调大调小会怎样 / 出厂值是怎么来的.
 *
 * 三个症状对应的旋钮:
 *   隔空触发(没碰就亮/没抬手就 AIR)  -> NYAN_POLARITY_*, NYAN_ARM_MS,
 *                                       NYAN_FAST_VALUE, NYAN_ABS_MIN_COUNTS,
 *                                       NYAN_AIR_MIN_VALID, NYAN_AIR_MEDIAN_N
 *   掉大滑 / 滑动蓝块掉(按住了断)    -> NYAN_RELEASE_VALUE, NYAN_RELEASE_MS,
 *                                       NYAN_BRIDGE_VALUE, NYAN_HID_MIN_HOLD_MS,
 *                                       NYAN_BASE_LIMIT_PCT, NYAN_FREEZE_NEIGHBOURS,
 *                                       NYAN_BACKPALM_ENABLE
 *
 * 数值口径(和旧固件完全一致, 别改):
 *   touch 原始值 raw 是触摸板自己发的 16bit 计数. 旧固件把
 *       value = (|raw - baseline| - noise) >> 5      (0..255)
 *   阈值 50 就等于"差值 1600 计数". 本文件里所有 *_VALUE 都是这个 0..255 口径,
 *   所有 *_COUNTS 都是原始计数口径, 两者换算: counts = value * 32 + noise.
 */
#ifndef NYAN_TUNE_H
#define NYAN_TUNE_H

/* =====================================================================
 * 1) 触摸: 极性
 * =====================================================================
 * 旧固件用 |raw - baseline| 做判定, 正反两个方向都算"按下".
 * 这是隔空触发最直接的来源之一: 手从面板上方/背面扫过时, 寄生电容会让 raw
 * 朝反方向走几百计数, 取绝对值以后就变成一次"按下".
 *
 * 不同批次的触摸前端芯片计数方向不一定一样, 所以默认自动判定:
 *   开机先按"触摸时 raw 变大"工作(这块板的实测方向),
 *   随后用"哪一侧出现过 >=500 计数的孤立大偏移"投票, 判定成功就锁死.
 * 想人工指定就把 NYAN_TOUCH_POLARITY 改成 POLARITY_UP / POLARITY_DOWN.
 */
#define NYAN_POLARITY_AUTO      255u
#define NYAN_POLARITY_UP        0u    /* 触摸时 raw 变大 */
#define NYAN_POLARITY_DOWN      1u    /* 触摸时 raw 变小 */

#ifndef NYAN_TOUCH_POLARITY
/* 默认直接锁 UP(触摸时 raw 变大) —— 和原版固件的单方向判定一致.
 * 之前默认 AUTO 会自动投票, 12-24 那次把投票基准改成 base 之后 DOWN 也能投出来了:
 * 只要某一个电极有 >500 计数的向下毛刺, 连投 3 次就会把整板极性锁成 DOWN,
 * 表现就是"那一个区域自己乱触发, 别的区域正常触摸反而不响应".
 * 前端方向是硬件属性(同批次一致), 实测这块板是 UP, 所以这里直接锁死.
 * 真要换成方向相反的批次, 把这里改成 NYAN_POLARITY_DOWN 即可. */
#define NYAN_TOUCH_POLARITY     NYAN_POLARITY_UP
#endif

/* 极性投票: 单通道偏移超过这个计数才算"一次触摸证据"(噪声不会到 500) */
#define NYAN_POLARITY_EVIDENCE_COUNTS  500
/* 极性投票: 同时偏移的通道超过这么多路 = 环境事件, 不参与投票 */
#define NYAN_POLARITY_MAX_CHANS        6u
/* 极性投票: 需要这么多帧一致证据才锁定 */
#define NYAN_POLARITY_VOTES            3u

/* =====================================================================
 * 2) 触摸: 帧同步 (这是"掉滑"和"乱触发"的结构性根因, 不要关)
 * =====================================================================
 * 触摸板每 ~11ms 才把 32 路发完一轮, 旧固件却在主循环的每一次迭代
 * (几千 Hz)都用"半新半旧"的数组重算一遍: 中值、共模补偿、异常保护全都拿
 * 这种混合帧做判断, 于是同一个手势会算出互相矛盾的结论.
 * 打开帧锁后, 判定只在"32 路都收到"时跑一次, 所有时间常数才有意义.
 */
#define NYAN_FRAME_LOCK         1
/* 多长时间收不满一帧就强制用现有数据判定(防一个丢字节把触摸焊死) */
#define NYAN_FRAME_STALE_MS     80u
/* 一帧超过这个间隔就认为是断流, 重新同步(不参与 dt 统计) */
#define NYAN_FRAME_MAX_DT_MS    120u
/* 判定节流: 不必等 32 路收齐, 只要有新样本且距上次判定过了这么久就判一次.
 * 这是整条链**唯一**的延迟来源, 越小越跟手:
 *   3ms  -> 判定约 300Hz, 延迟上限 3ms
 *   11ms -> 等于等整帧(旧行为), 延迟上限 ~11ms
 * 调小只多烧一点 CPU(32 路一轮约 10µs), 对 125MHz 不算事. */
#define NYAN_FRAME_MIN_MS       3u

/* 开机校准窗口: 这段时间内取均值为基线, 峰峰值为噪声 */
#define NYAN_CAL_MS             400u
/* 什么时候开始采基线, 不看时间看数据: 逐帧统计 max|raw - 上一帧raw|,
 * 连续 NYAN_CAL_STABLE_FRAMES 帧都 <= NYAN_CAL_STABLE_BW 才算"前端稳了".
 * (上一版这里是"等 300ms", 那个 300 是猜的 —— 前端可能 80ms 就稳, 也可能 500ms.) */
#define NYAN_CAL_STABLE_BW      24u
#define NYAN_CAL_STABLE_FRAMES  10u
#define NYAN_CAL_TIMEOUT_MS     3000u  /* 一直稳不下来就强制开始采 */
/* 窗口里任何一路峰峰值超过这个值 -> 认为窗口被污染(还在跳/有人碰), 重来 */
#define NYAN_CAL_MAX_P2P        3000u
#define NYAN_CAL_RETRIES        3u
/* 校准收尾校验: 刚算完的基线如果立刻让 12 路以上偏出 1600 计数, 说明这窗采歪了,
 * 直接重来. 这是"校准自身的验收", 不是运行时兜底. */
#define NYAN_CAL_VERIFY_COUNT   12u
#define NYAN_CAL_VERIFY_COUNTS  1600

/* 运行时整板异常自愈(全按/全不按 -> 重开一窗校准).
 * 默认关闭: 它是保险不是修复. 基线对了就永远不该触发; 触发只会把症状糊掉.
 * 想在上机时保命可以临时设 1, 但调试期间建议保持 0, 让问题暴露出来. */
#ifndef NYAN_SELF_HEAL
#define NYAN_SELF_HEAL          0
#endif
#define NYAN_ALL_ON_COUNT       28u
#define NYAN_ALL_ON_MS          60u
#define NYAN_ALL_OFF_MED_COUNTS (-3000)
#define NYAN_NOISE_MIN          12u
#define NYAN_NOISE_MAX          96u

/* =====================================================================
 * 3) 触摸: 判定门限 (0..255 口径)
 * =====================================================================
 * 按下: 50 (和旧固件一致 = 1600 计数). 调小 -> 更灵敏, 更容易隔空触发.
 * 松开: 26 (≈830 计数). 必须明显低于按下, 这是迟滞, 是"按住不断"的第一道保险.
 * 桥接: 18 (≈580 计数). 当相邻同排/同列的通道正压着, 松开门限再用这个更低的,
 *       因为滑动经过两列交界时, 电荷会在两列之间平分, 单列必然塌一下.
 * 快打: 150. 达到这个强度第一帧就立刻判按下(硬拍不吃 arm 延迟).
 *       调低 -> 反应更快, 但毛刺也更容易漏进来.
 */
#define NYAN_PRESS_VALUE        46u
#define NYAN_RELEASE_VALUE      26u
#define NYAN_BRIDGE_VALUE       18u
#define NYAN_FAST_VALUE         150u

/* 卡死保护: 通道处于"按着但强度低于起手门限"(26~49 那段迟滞带)超过这么久,
 * 就强制释放并把基线重定到当前值.
 * 为什么需要: 手指离开后残留强度落在迟滞带里时, 值为 40 >= 松手门限 26 -> 永不松手,
 * 而"按着"又让基线冻结跟不动 -> 差值永远不掉 -> 某一路永久 ON 40/254(实测踩过). */
#define NYAN_STUCK_LOW_MS       400u

/* 绝对闸门: 差值低于这个计数一定不算按, 防止 span 估计跑飞时炸开.
 * 必须小于 BRIDGE_VALUE*32(=576), 否则桥接那一档会被闸门吃掉. */
#define NYAN_ABS_MIN_COUNTS     400

/* 按下确认: 单帧毛刺已经被每路 3 帧中值挡掉了, 所以这里默认只要 1 帧,
 * 不给正常按键加延迟; 帧率掉到 40Hz 以下才退化成 2 帧. */
#define NYAN_ARM_MS             8u
#define NYAN_ARM_MAX_FRAMES     2u
#ifndef NYAN_MEDIAN_N
#define NYAN_MEDIAN_N           3u   /* 每路中值窗口: 3=稳(默认) / 1=最跟手(等于不做中值) */
#endif

/* 滑动跟随: 相邻通道已经按着时, 本通道用更低的门限起手.
 * 滑动经过两列交界时, 手指的电荷被两列平分, 两列各拿一半,
 * 值刚好卡在按下门限下方 —— 那一帧游戏看到的是"什么都没按", 滑条就断.
 * 用"候选值 >= 相邻最强已按通道的 2/3"来闸住, 避免一只手在板上飘着
 * 就把整排通道链式刷亮. */
#define NYAN_SLIDE_ASSIST_VALUE 26u   /* 跟随起手门限(≈830 计数) */
#define NYAN_SLIDE_ASSIST_RATIO 3u    /* 候选*RATIO >= 相邻*(RATIO-1) */
#define NYAN_SLIDE_NEIGHBOUR_MIN 30u   /* 佐证通道的强度下限(放低是为了点滑/flick带得动;
                                     * 链式传染由 assisted 标记掐死, 不靠这个门槛) */
/* flick 加强档(-DNYAN_FLICK_BOOST=ON): 真正把"跟手"放松一档.
 * 起手门限 26->20 (v >= 0.5*相邻 时立刻起手, 原来要 2/3).
 * 注意 RATIO 的算法: v * R >= nb * (R-1)  <=>  v >= nb*(R-1)/R
 *   R=2 -> v >= 0.50*nb   (松)
 *   R=3 -> v >= 0.67*nb   (默认)
 *   R=4 -> v >= 0.75*nb   (严)   ← 上一版写成 4, 反而更严, 已修
 * 链式传染由 touch_logic.c 里"佐证必须是真实按下(>=50)"这条约束挡住. */
#ifdef NYAN_FLICK_BOOST
#undef NYAN_SLIDE_ASSIST_VALUE
#undef NYAN_SLIDE_ASSIST_RATIO
#define NYAN_SLIDE_ASSIST_VALUE 20u
#define NYAN_SLIDE_ASSIST_RATIO 2u
#endif
/* 松手确认: 低于松开门限持续这么久才真的松手.
 * 26ms(12.5ms 一帧 → 3 帧)会把间隙 < 33ms 的连打并成一下 —— 物理模型实测:
 * 间隔 50ms 的连打, 3 帧保持只能发出 1 次; 降到 2 帧(22ms)能发出对应次数.
 * 滑动交界并不靠这一条(那里是"值掉到 40 左右但还在桥接门限 18 以上"),
 * 保持只用来吃掉"整帧掉到 0"的偶发空档, 2 帧足够. */
#define NYAN_RELEASE_MS         12u
#define NYAN_RELEASE_MAX_FRAMES 2u

/* =====================================================================
 * 4) 触摸: 基线管理 (掉大滑的主因之一)
 * =====================================================================
 * 旧固件只在 |差值| < 噪声时用 raw 慢慢跟基线, 但共模补偿会整体搬基线,
 * 而且没有上限 —— 手指按住不放时基线会朝 raw 爬, 爬上去以后差值变小,
 * 按住的长条就被判成松手. 解决办法是给基线加物理上限:
 *     baseline_limit = min + (max - min) * 30%
 * 基线永远不许超过这个上限, 所以按住的信号不可能被自己吃掉.
 */
#define NYAN_BASE_LIMIT_PCT     30u   /* 基线最多爬到量程的 30% */
#define NYAN_BASE_SLEW_SHIFT    6u    /* 空闲时基线跟随速度 1/64 */
/* 基线跟随窗口 = 噪声 + 这个带宽. 面板发热后每一路漂移量不一样, 只按噪声带宽跟会
 * 跟不上 -> 打久了差值越积越大 -> 自己触发. 真实按压 >=1600 计数, 不会被吃掉.
 * 调大 = 更能跟漂移, 但接近按压强度的弱信号也可能被慢慢吃掉. */
#define NYAN_BASE_SLEW_BAND     200
/* 邻域冻结: 有通道按下时, 它自己和它上下左右相邻的通道都不许跟基线.
 * 也可以按几何邻域做: 更省内存, 也不怕通道排布变化. */
#define NYAN_FREEZE_NEIGHBOURS  1

/* =====================================================================
 * 5) 触摸: 自适应增益 (按量程归一化)
 * =====================================================================
 * 打开后每路按自己的历史量程 (max-min) 归一化, 弱通道会自动变灵敏.
 * 默认关: 旧固件的绝对门限已经够用, 归一化会放大灵敏度, 容易把隔空触发
 * 带回来. 如果个别通道"轻点不亮", 再打开它试.
 */
#define NYAN_ADAPTIVE_GAIN      0
#define NYAN_SPAN_MIN           900u
#define NYAN_SPAN_MAX           12000u
#define NYAN_SPAN_DEFAULT       3000u

/* 滑块(6K 鼠标)强度平滑: 起手立刻跟, 松手慢慢落, 位置不抖 */
#define NYAN_STRENGTH_FALL_DIV  2u

/* =====================================================================
 * 6) 异常保护 (保留旧固件思路, 但加了"绝不吃真信号"的否决票)
 * =====================================================================
 * 整板事件(共模跳变/多路同时升起)仍然处理, 但:
 *   - 只有未参与通道"整体一致地在漂移"才算环境事件(旧逻辑保留);
 *   - 任何一帧里 value >= NYAN_STRONG_VALUE 的通道永远不清理.
 */
#define NYAN_STRONG_VALUE       120u
#define NYAN_COMMON_JUMP_COUNTS 96
#define NYAN_COMMON_AGREE_BAND  512
#define NYAN_COMMON_AGREE_MIN   20u
#define NYAN_MASS_ACTIVE_COUNT  24u
#define NYAN_MASS_ACTIVE_MS     250u
#define NYAN_MASS_RISE_COUNT    12u
#define NYAN_MASS_RISE_MS       30u
/* 若信号长按复位: 0 = 关闭(推荐).
 * 旧固件用它对付"基线漂上去顶住的假按下", 代价是把真实的弱长按一起切掉 ——
 * 长按超过 4 秒的音符会当场断, 这在长条上就是掉滑.
 * 现在基线有 30% 硬上限 + 极性判定, "漂上去顶住"已经不可能发生,
 * 所以这条保护留着只会误伤, 默认关掉. 想恢复就填 4000. */
#define NYAN_LATCH_WEAK_MS      0u
#define NYAN_LATCH_WEAK_VALUE   80u
/* 粘键硬兜底: 任何通道连续"按着"超过这么久一律强制释放(基线重定到当前值).
 * 游戏里最长的长条也就 10 秒上下, 15 秒足够区分"真长按"和"粘住". */
#define NYAN_STUCK_HARD_MS      15000u
#define NYAN_NEG_HANG_COUNTS    1024
#define NYAN_NEG_HANG_MS        1800u

/* =====================================================================
 * 7) 背面手掌抑制 (默认开, 但加了硬否决)
 * =====================================================================
 * 旧固件只要"6 路弱活动 + 3 个整列"持续 100ms 就整段隐藏通道.
 * 问题是玩家手掌本来就常压在板上, 那一整块的正常按击会被一起藏掉 ——
 * 这正好表现为"那个区域的滑动老掉". 这里加三条否决:
 *   1) 最近 2 秒内出现过大信号(>WEAK_MAX)的通道不许藏;
 *   2) 区内只要有一路处于按下状态, 整体不许进入抑制;
 *   3) 只要有一路是"强信号", 立即解除.
 * 嫌它还碍事就直接置 0.
 */
#define NYAN_BACKPALM_ENABLE    1
#define NYAN_BACKPALM_WEAK_MAX  170u
#define NYAN_BACKPALM_ENTER_CH  6u
#define NYAN_BACKPALM_ENTER_COLS 3u
#define NYAN_BACKPALM_ENTER_MS  100u
#define NYAN_BACKPALM_KEEP_CH   4u
#define NYAN_BACKPALM_VETO_MS   2000u

/* =====================================================================
 * 8) HID / CDC 输出口径
 * =====================================================================
 * 两个坑:
 *   a) 按下+松开如果发生在同一个 USB 轮询间隔里, 只有最后一次状态被发出去,
 *      这一次按击对游戏等于不存在 —— 短滑/快滑就是这样掉的.
 *   b) 游戏对过短的按键有最小判定长度, 1 帧的按击会被吞.
 * 所以发出去的按键至少驻留这么久, 且松手最多延后这么久.
 */
#define NYAN_HID_MIN_HOLD_MS    18u
#define NYAN_HID_KBD_TICK_MS    1u

/* 0xB1 上报口径. 手台进游戏走的是 chuniio 这条 CDC 路, 它读的就是 0xB1 的
 * 32 字节滑条. 旧固件送的是"模拟强度"(0..254), 阈值由游戏侧切 —— 也就是说
 * 固件这边的迟滞/保持/桥接根本没参与游戏判定, 强度一掉到游戏的门限下面就断.
 * 改成送 128/0(与原厂 v2 固件同一口径)以后, 判定完全由固件这套状态机决定.
 * 想回到旧行为(用抓数工具看强度曲线)就把这里设 0 —— 注意那时 0xBB 也能看原始值. */
#ifndef NYAN_CDC_BINARY
#define NYAN_CDC_BINARY         0
#endif
#define NYAN_CDC_PRESS_VALUE    128u  /* 与原厂 v2 的 touchData32 一致 */
/* NYAN_CDC_BINARY = 0 时(模拟量口径)的噪声门: 低于等于此值直接送 0.
 * 这个 39 是游戏模式下的常用噪声门(`<= 39` 直接送 0),
 * 照抄它的口径, 用来和 A 版(0/128)做同一次上机的对比. */
/* 默认口径(上方 NYAN_CDC_BINARY = 0): 送模拟强度, 但**判定为按下时至少给到地板**.
 * 为什么需要地板: 老固件送 0/128, 游戏侧阈值设 60 照样过; 只送模拟强度时,
 * 轻按只有 46~59, 阈值 60 就会"打不上". 有了地板, 游戏侧阈值只要 <= 地板都等价,
 * 手感不再被阈值绑架; 强按仍能报 100~254, 力度信息还在.
 * 没判定按下的通道一律报 0 —— 蹭/靠近不会漏给游戏. */
#ifndef NYAN_CDC_ANALOG_FLOOR
#define NYAN_CDC_ANALOG_FLOOR   96u
#endif
/* 混合口径(-DNYAN_CDC_HYBRID=ON, 推荐): 按下时报"真实强度", 松开报 0.
 *   没按下        -> 0
 *   按下          -> value(真实强度, 70~254, 随力度变化, 不像 128 那样生硬)
 *   保持/桥接期间 -> 至少 NYAN_CDC_FLOOR(96), 免得游戏侧把"值太低"当成松手
 * 这样"数值"是真的(手感自然), 而"有没有按下"仍由固件状态机决定
 * (起手确认/松手保持/桥接/交接 全部仍然生效). */
#ifndef NYAN_CDC_FLOOR
#define NYAN_CDC_FLOOR          96u
#endif
/* 混合口径开关(0=关, 1=开). CMake 里 -DNYAN_CDC_HYBRID=1 打开. */
#ifndef NYAN_CDC_HYBRID
#define NYAN_CDC_HYBRID         0
#endif

/* =====================================================================
 * 9) AIR (隔空触发 / 掉 AIR)
 * =====================================================================
 * 旧固件: 时间中值 AIR_MEDIAN_N=1(等于不过滤), 而且只要 1 路落在判定带里
 * 就成立 —— 一颗传感器被亚克力反光/相邻激光串扰打出一个 100mm 的假读数,
 * 手碰都没碰就直接出一档 AIR. 这就是"隔空触发".
 */
#define NYAN_AIR_MEDIAN_N        3u    /* 每路 3 帧中值: 单帧毛刺进不了判定 */
/* 一个档位要几路互相印证才算成立.
 * 必须保持 1(单路有效): 6 颗 TOF 是沿面板**宽度**分布的, 手在某一路正上方时
 * 其它路根本看不到它 —— 设成 2 会让 AIR 直接失效(这就是"air 还是坏的"的原因).
 * 防毛刺改由时间维度负责: 3 样本中值 + 成立确认 + 死读数识别, 全部与几何无关. */
#define NYAN_AIR_MIN_VALID       1u
/* 单路成立时要连续稳定这么多判定 (air.c 里判定是 10ms 一拍, 3 拍 = 30ms).
 * 这是防毛刺的唯一时间门槛, 所以保留 3; 只影响 30ms 的起手延迟, AIR 手势完全够用. */
#define NYAN_AIR_SINGLE_STABLE   3u
#define NYAN_AIR_CLUSTER_MM      70    /* 簇容差 */
#define NYAN_AIR_GATE_MM         100   /* 高度跳变门限 */
#define NYAN_AIR_BAND_LOW_MM     4     /* 判定带下沿 = air_min - 4 */
#define NYAN_AIR_BAND_HYST_MM    8
#define NYAN_AIR_RELEASE_MS      45u   /* 掉帧保持: 手过光束交界时不掉档 */
#define NYAN_AIR_GAME_HYST       3
#define NYAN_AIR_MAX_STEP        3
#define NYAN_AIR_SAMPLE_STALE_MS 300u

/* ---- AIR 去抖(只加这两条, 不动 v2 原版的"任一路命中"判定) ----
 * 抖的根因: 判定带边界没有迟滞, 手停在边界或读数在边缘上下跳时 bit 一帧真一帧假.
 *   (1) 输出带迟滞: 已经亮着的档位, 出带要多退这么多 mm 才算真的离开
 *   (2) 起手/熄灭确认: 连续成立这么久才翻转, 单帧毛刺翻不动
 * 注意: 这里**不**做"几路互相印证" —— 6 颗 TOF 是沿宽度分布的, 手只在一颗上面,
 * 要求多路会把 AIR 弄死(已经踩过一次). */
/* 死读数识别: 某路连续这么久读数不变(±2mm) -> 当作反光/遮挡物, 不再参与判定;
 * 真手不可能 60 秒保持同一个 mm 值. 读数变化超过 RESET_MM 后恢复. */
#define NYAN_AIR_STUCK_MM        2
#define NYAN_AIR_STUCK_MS        60000u
#define NYAN_AIR_STUCK_RESET_MM  50

/* =====================================================================
 * 10) 循环
 * ===================================================================== */
#define NYAN_LOOP_IDLE_US        0   /* 0 = 不睡, 忙等; 想省电改成 100 */

/* =====================================================================
 * 11) 待机时按住四个角 -> 进 BOOTSEL (刷写模式)
 * =====================================================================
 * v3 硬件没有按键(这颗芯片的固件里没有任何按键输入引脚的配置), 触摸板是唯一输入.
 * "待机" = 2 秒内没有收到游戏发来的 CDC 命令(和灯效那边的 io_connected 同一判据),
 * 所以游戏里按到四个角不会误触发.
 * 之前那版是"开机时判手势", 结果要等触摸板上电(黑几秒)、上电期数据无效(按不到),
 * 所以全部撤掉, 改成待机热键. */
/* 注意: 面板上印的标号是 1 起算, 通道号是 0 起算 (board.h: 上排 col c = 30-2c,
 * 下排 col c = 31-2c, 最左 col0 = 30/31 -> 标号 31/32). 所以四个角是 0/1/30/31,
 * 而且 touch_emit() 只接受 0..31 —— 写成 32 会永远返回 false(上一版就是这么废的). */
#define NYAN_BOOT_HOTKEY_MS    2000u
#define NYAN_BOOT_HOTKEY_CH_0  0u    /* 面板标号 1  (右上) */
#define NYAN_BOOT_HOTKEY_CH_1  1u    /* 面板标号 2  (右下) */
#define NYAN_BOOT_HOTKEY_CH_2  30u   /* 面板标号 31 (左上) */
#define NYAN_BOOT_HOTKEY_CH_3  31u   /* 面板标号 32 (左下) */
/* 同时按下的点数上限: 巴掌/手掌糊上来会亮一大片, 超过这个数就不算热键.
 * 四个角本身 + 最多 2 个搭边通道, 6 够用; 手掌一般 8~20 个点, 直接挡掉. */
#define NYAN_BOOT_HOTKEY_MAX_CH 6u

/* 按住中间这两整列(面板标号 17/18 + 15/16 = 通道 14..17) -> **重启板子**
 * (等于按一下硬件 RESET 键: 重新跑一遍初始化 + 重新校准基线, 配置不动).
 * 用途: 打久了手感跑偏 / 想重新校准, 不用拔线.
 * 四路是相邻通道, 搭边会多亮几格, 所以点数上限给宽一点(10). */
#define NYAN_REBOOT_HOTKEY_MS    2000u
#define NYAN_REBOOT_HOTKEY_CH_0  14u   /* 面板标号 15 */
#define NYAN_REBOOT_HOTKEY_CH_1  15u   /* 面板标号 16 */
#define NYAN_REBOOT_HOTKEY_CH_2  16u   /* 面板标号 17 */
#define NYAN_REBOOT_HOTKEY_CH_3  17u   /* 面板标号 18 */
#define NYAN_REBOOT_HOTKEY_MAX_CH 10u

/* =====================================================================
 * 12) 固件标识(版本/构建号)
 * =====================================================================
 * NYAN_FW_EDITION: 版本来源标识(社区版)。文件名和 0xBE 回包里都会带上,
 *                  用来跟其它来源的固件区分开。
 * NYAN_FW_TAG:     测试号/构建时间(由 build.ps1 自动写成 beta_yyyyMMddHHmm)。
 * 上位机发 0xBE 读回 32 字节 ASCII, 例如 "NYAN-V3 community beta_202612082120"。 */
#define NYAN_FW_EDITION        "community"
#define NYAN_FW_TAG            "beta_202612271837"
#define NYAN_FW_ID             "NYAN-V3 " NYAN_FW_EDITION " " NYAN_FW_TAG

/* =====================================================================
 * 13) 灯效速度(空闲彩虹 / 跑马灯)
 * ===================================================================== */
/* 空闲彩虹流水: 每这么多毫秒推进一格色相.
 * 原来按"每 5 次主循环"计数 —— 主循环速度一变(12-24 给 AIR 加了 10ms 节流,
 * 主循环快了一截), 彩虹速度就跟着起飞. 改成按时间, 与主循环速度无关. */
#define NYAN_RAINBOW_STEP_MS    20u
/* 跑马灯(0xB9): 相位每 NYAN_MARQUEE_DIV 毫秒 +1.
 * 原先是 now/4, 4ms 一格 -> 整条灯约 1 秒跑一圈, 太快. 16ms 一格约 4 秒一圈. */
#define NYAN_MARQUEE_DIV        16u

#endif /* NYAN_TUNE_H */
