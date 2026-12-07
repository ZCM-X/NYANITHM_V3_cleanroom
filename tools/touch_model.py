#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/touch_model.py —— 触摸判定的行为模型(旧 vs 新)

为什么要有这个文件:
    这台机器上没有 C 编译器(没有 gcc/clang/MSVC/WSL), 固件本身没法在本机编一遍.
    但"掉滑 / 隔空触发"是判定逻辑的时序问题, 跟编译器无关 ——
    把两套算法逐行镜像成 Python, 用可控的物理模型喂数据, 就能量出
    旧逻辑到底断几次、新逻辑断几次.

诚实说明:
    这是判定逻辑的镜像, 不是固件二进制. 常数直接从 include/nyan_tune.h 解析
    (旧逻辑的常数写在本文里, 取自原版 src/touch.c). 真机验证仍需烧板子.
    背板手掌抑制在旧逻辑里也做了镜像(原版有这段).

输出同时写 docs/sim_report.txt。
"""

import math
import os
import random
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
TUNE = os.path.join(ROOT, "include", "nyan_tune.h")
REPORT = os.path.join(ROOT, "docs", "sim_report.txt")

CH = 32
COL = 16
LINES = []


def say(s=""):
    LINES.append(s)
    try:
        print(s)
    except Exception:
        pass


# ---------------------------------------------------------------- 调参解析
def parse_tune(path=TUNE):
    raw = {}
    with open(path, "r", encoding="utf-8") as f:
        for line in f:
            m = re.match(r"\s*#define\s+(NYAN_[A-Z0-9_]+)\s+([0-9]+)[uUlL]*\s*(?:/.*)?$", line)
            if m:
                raw[m.group(1)] = int(m.group(2))
                continue
            m = re.match(r"\s*#define\s+(NYAN_[A-Z0-9_]+)\s+(NYAN_[A-Z0-9_]+)\s*(?:/.*)?$", line)
            if m:
                raw[m.group(1)] = m.group(2)

    def resolve(k, depth=0):
        v = raw[k]
        if isinstance(v, str):
            if depth > 4:
                raise RuntimeError("宏循环: " + k)
            return resolve(v, depth + 1)
        return v

    return {k: resolve(k) for k in raw}


T = parse_tune()

POL_UP = 0
POL_DOWN = 1
POL_AUTO = 255


# ---------------------------------------------------------------- 物理面板
class Panel:
    """触摸板物理模型 + 逐字节上报时序.

    测量口径来自原版 README 的抓数记录: 正常手指在最近那一路上给出
    value 67~121, 也就是 2100~3900 计数; 整掌压正面到 252(饱和).
    """

    BYTE_MS = 4 * 10.0 / 115.2      # 4 字节 @115200 8N1

    def __init__(self, seed=7):
        rnd = random.Random(seed)
        self.idle = [12000 + rnd.randint(0, 400) for _ in range(CH)]
        self.sigma = 6.0
        self.rnd = random.Random(seed + 1)
        self.t = 0.0
        self.ch = 0                     # 帧内游标: 必须跨调用保持, 否则永远只发 0、1 两路

    def field(self, fingers):
        """fingers: [(列浮点, 幅度, 上下比)] -> 32 路增量.
        幅度口径 = "最近那一列上, 单路电极看到的计数增量"(和 README 抓数同一口径:
        正常手指 2100~3900). 上下两排电极在同一列都会被覆盖, 上排略弱一点.
        第三个元素(上下比)保留但不再使用 —— 早期版本按它把幅度再对半分,
        等于把量级压低一半, 导致所有阈值都不成立."""
        delta = [0.0] * CH
        for col, amp, _bias in fingers:
            for c in range(COL):
                w = 1.0 - abs(c - col) / 1.5
                if w <= 0.0:
                    continue
                delta[30 - 2 * c] += amp * w
                delta[31 - 2 * c] += amp * w * 0.92
        return delta

    def advance(self, ms, fingers, out):
        t_end = self.t + ms
        delta = self.field(fingers)
        while self.t < t_end:
            ch = self.ch
            v = self.idle[ch] + delta[ch] + self.rnd.gauss(0, self.sigma)
            out.append((self.t, ch, max(0, min(65535, int(round(v))))))
            self.t += self.BYTE_MS
            self.ch = (self.ch + 1) % CH


# ---------------------------------------------------------------- 旧逻辑
class OldLogic:
    """镜像原版 src/touch.c 的关键路径(常数照抄):
       - 主循环每次迭代都重算一遍(根因之一)
       - |raw-baseline| 取绝对值 -> 两个方向都算按下(隔空触发)
       - 共模补偿把基线整体搬走, 而且也会搬到正在按的通道上(混合帧时炸)
       - 没有迟滞/没有保持: 掉到门限以下当场松
       - 若信号长按 4 秒 -> 直接重定基线(长条断)
       - 背板手掌抑制: 区域内所有 value<=170 的通道直接隐藏
    """

    CAL_MS = 400
    JUMP_MIN = 96
    AGREE_BAND = 512
    AGREE_MIN = 20
    MASS_ACTIVE_COUNT = 24
    MASS_ACTIVE_MS = 250
    MASS_RISE_COUNT = 12
    MASS_RISE_MS = 30
    LATCH_WEAK_MS = 4000
    LATCH_WEAK_LEVEL = 80
    STUCK_HARD_MS = 60000
    FAST_TH = 40
    NOISE_CAP = 32
    FILTER_TH = 50
    BP_WEAK_MAX = 170
    BP_ENTER_CH = 6
    BP_ENTER_COLS = 3
    BP_ENTER_MS = 100
    BP_KEEP_CH = 4

    def __init__(self):
        self.raw = [0] * CH
        self.base = [0] * CH
        self.noise = [16] * CH
        self.filtered = [0] * CH
        self.value = [0] * CH
        self.ready = False
        self.cal_start = None
        self.cal_sum = [0] * CH
        self.cal_n = 0
        self.cal_min = [0xFFFF] * CH
        self.cal_max = [0] * CH
        self.active_since = [None] * CH
        self.hold_peak = [0] * CH
        self.on_prev = [False] * CH
        self.rise_mask = set()
        self.rise_win = None
        self.mass_start = None
        self.hide = [0] * CH
        self.bp_on = False
        self.bp_since = None
        self.bp_lo = 0
        self.bp_hi = 0
        self.bp_region = False
        self.scope = 0xFFFFFFFF

    @staticmethod
    def med(v):
        s = sorted(v)
        n = len(s)
        return (s[n // 2 - 1] + s[n // 2]) / 2

    def _instant(self, ch):
        if not self.ready:
            return False
        d = abs(self.raw[ch] - self.base[ch])
        nz = min(self.noise[ch], self.NOISE_CAP)
        if d <= nz:
            return False
        return ((d - nz) >> 5) > self.FAST_TH

    def active(self, ch):
        if self.hide[ch]:
            return False
        return self.value[ch] > self.FILTER_TH or self._instant(ch)

    def step(self, now):
        if not self.ready:
            if self.cal_start is None:
                self.cal_start = now
            for i in range(CH):
                v = self.raw[i]
                self.cal_min[i] = min(self.cal_min[i], v)
                self.cal_max[i] = max(self.cal_max[i], v)
                self.cal_sum[i] += v
            self.cal_n += 1
            if now - self.cal_start < self.CAL_MS:
                return
            for i in range(CH):
                self.base[i] = self.cal_sum[i] // max(1, self.cal_n)
                self.noise[i] = (self.cal_max[i] - self.cal_min[i]) * 2 + 16
                self.filtered[i] = 0
                self.value[i] = 0
            self.ready = True
            return

        ds = [self.raw[i] - self.base[i] for i in range(CH)]
        common = self.med(ds)
        if abs(common) >= self.JUMP_MIN:
            agree = sum(1 for i in range(CH)
                        if abs(ds[i] - common) <= self.noise[i] + self.AGREE_BAND)
            if agree >= self.AGREE_MIN:
                for i in range(CH):
                    if abs(ds[i] - common) > self.noise[i] + self.AGREE_BAND:
                        continue
                    self.base[i] = max(0, min(0xFFFF, self.base[i] + int(common)))
                    self.filtered[i] = 0
                    self.hold_peak[i] = 0
                    self.active_since[i] = None
                self.mass_start = None

        for i in range(CH):
            d = self.raw[i] - self.base[i]
            ad = abs(d)
            out = min(255, (ad - self.noise[i]) >> 5) if ad > self.noise[i] else 0
            self.filtered[i] = (self.filtered[i] * 3 + out) // 4
            self.value[i] = self.filtered[i]
            if ad < self.noise[i]:
                self.base[i] = max(0, self.base[i] + (self.raw[i] - self.base[i]) // 64)

        active_count = 0
        rose = []
        for i in range(CH):
            on = self.value[i] > self.FILTER_TH or self._instant(i)
            if on and not self.on_prev[i]:
                rose.append(i)
            self.on_prev[i] = on
            if on:
                if self.active_since[i] is None:
                    self.active_since[i] = now
                    self.hold_peak[i] = 0
                self.hold_peak[i] = max(self.hold_peak[i], self.value[i])
                held = now - self.active_since[i]
                if held >= self.LATCH_WEAK_MS and self.hold_peak[i] <= self.LATCH_WEAK_LEVEL:
                    self.base[i] = self.raw[i]
                    self.filtered[i] = 0
                    self.value[i] = 0
                    self.active_since[i] = None
                    self.hold_peak[i] = 0
                    continue
                if held >= self.STUCK_HARD_MS:
                    self.base[i] = self.raw[i]
                    self.filtered[i] = 0
                    self.value[i] = 0
                    self.active_since[i] = None
                    continue
                active_count += 1
            else:
                self.active_since[i] = None
                self.hold_peak[i] = 0

        if self.rise_win is None or (now - self.rise_win) >= self.MASS_RISE_MS:
            self.rise_win = now
            self.rise_mask = set()
        for i in rose:
            self.rise_mask.add(i)
        if len(self.rise_mask) >= self.MASS_RISE_COUNT:
            rest = [self.raw[i] - self.base[i] for i in range(CH) if i not in self.rise_mask]
            ok = len(rest) >= 4 and abs(self.med(rest)) >= self.JUMP_MIN and \
                (max(rest) - min(rest)) <= 256
            if ok:
                for i in list(self.rise_mask):
                    self.base[i] = self.raw[i]
                    self.filtered[i] = 0
                    self.value[i] = 0
                    self.active_since[i] = None
                    self.hold_peak[i] = 0
            self.rise_mask = set()
            self.rise_win = now

        if active_count >= self.MASS_ACTIVE_COUNT:
            if self.mass_start is None:
                self.mass_start = now
            elif (now - self.mass_start) >= self.MASS_ACTIVE_MS:
                rest = [self.raw[i] - self.base[i] for i in range(CH) if not self.on_prev[i]]
                ok = len(rest) >= 4 and abs(self.med(rest)) >= self.JUMP_MIN and \
                    (max(rest) - min(rest)) <= 256
                if ok:
                    for i in range(CH):
                        self.base[i] = self.raw[i]
                        self.filtered[i] = 0
                        self.value[i] = 0
                        self.active_since[i] = None
                        self.hold_peak[i] = 0
                    self.mass_start = None
        else:
            self.mass_start = None

        self._backpalm(now)

    def _backpalm(self, now):
        weak = [0] * CH
        col_any = [0] * COL
        col_full = [0] * COL
        wc = 0
        for i in range(CH):
            act = self.value[i] > self.FILTER_TH or self._instant(i)
            weak[i] = 1 if (act and self.value[i] <= self.BP_WEAK_MAX) else 0
            if weak[i]:
                wc += 1
                col_any[(CH - 1 - i) // 2] = 1
        for c in range(COL):
            if weak[CH - 2 - 2 * c] and weak[CH - 1 - 2 * c]:
                col_full[c] = 1
        best_run = best_end = run = 0
        for c in range(COL):
            if col_full[c]:
                run += 1
                if run > best_run:
                    best_run, best_end = run, c
            else:
                run = 0
        if not self.bp_on:
            if wc >= self.BP_ENTER_CH and best_run >= self.BP_ENTER_COLS:
                if self.bp_since is None:
                    self.bp_since = now
                elif (now - self.bp_since) >= self.BP_ENTER_MS:
                    self.bp_on = True
            else:
                self.bp_since = None
        elif wc < self.BP_KEEP_CH:
            self.bp_on = False
            self.bp_since = None

        self.hide = [0] * CH
        if not self.bp_on:
            self.bp_region = False
            return
        lo = hi = 0
        if best_run > 0:
            lo, hi = best_end + 1 - best_run, best_end
        else:
            any_run = any_end = run = 0
            for c in range(COL):
                if col_any[c]:
                    run += 1
                    if run > any_run:
                        any_run, any_end = run, c
                else:
                    run = 0
            if any_run == 0:
                return
            lo, hi = any_end + 1 - any_run, any_end
        while lo > 0 and col_any[lo - 1]:
            lo -= 1
        while hi + 1 < COL and col_any[hi + 1]:
            hi += 1
        if not self.bp_region:
            self.bp_lo, self.bp_hi, self.bp_region = lo, hi, True
        else:
            self.bp_lo = min(self.bp_lo, lo)
            self.bp_hi = max(self.bp_hi, hi)
        for i in range(CH):
            if not weak[i] or not (self.scope >> i) & 1:
                continue
            col = (CH - 1 - i) // 2
            if self.bp_lo <= col <= self.bp_hi:
                self.hide[i] = 1


# ---------------------------------------------------------------- 新逻辑
class NewLogic:
    """镜像 src/touch_logic.c, 步骤顺序与 C 完全一致."""

    def __init__(self):
        self.raw = [0] * CH
        self.filt = [0] * CH
        self.hist = [[0, 0, 0] for _ in range(CH)]
        self.hn = [0] * CH
        self.hp = [0] * CH
        self.fresh = 0
        self.cal_start = None
        self.cal_sum = [0] * CH
        self.cal_min = [0xFFFF] * CH
        self.cal_max = [0] * CH
        self.cal_n = 0
        self.ready = False
        self.base = [0] * CH
        self.noise = [16] * CH
        self.vmin = [0] * CH
        self.vmax = [0] * CH
        self.low_cnt = [0] * CH
        self.idle_frames = [0] * CH
        self.value = [0] * CH
        self.strength = [0] * CH
        self.on = [False] * CH
        self.arm_cnt = [0] * CH
        self.rel_cnt = [0] * CH
        self.freeze = [0] * CH
        self.last_strong = [-10 ** 9] * CH
        self.on_ms = [0] * CH
        self.mass_start = None
        self.rise_win = None
        self.rise_mask = 0
        self.rise_cnt = 0
        self.neg_since = [None] * CH
        self.on_prev = [False] * CH
        self.bp_suppress = False
        self.bp_since = None
        self.bp_scope = 0xFFFFFFFF
        self.hide = [0] * CH
        self.bp_lo = 0
        self.bp_hi = 0
        self.bp_region = False
        self.polarity = T["NYAN_TOUCH_POLARITY"] if T["NYAN_TOUCH_POLARITY"] != POL_AUTO else POL_UP
        self.pol_locked = T["NYAN_TOUCH_POLARITY"] != POL_AUTO
        self.pol_up = 0
        self.pol_down = 0
        self.frames = 0
        self.dt = 15.0
        self.last_eval = None
        self.timeouts = 0

    def note(self, ch, v):
        self.raw[ch] = v
        self.fresh |= (1 << ch)

    def frame_due(self, now):
        if self.fresh == 0xFFFFFFFF:
            self.fresh = 0
            return True
        if self.last_eval is not None and (now - self.last_eval) >= T["NYAN_FRAME_STALE_MS"]:
            self.timeouts += 1
            self.fresh = 0
            return True
        return False

    def span(self, ch):
        return max(T["NYAN_SPAN_MIN"], min(T["NYAN_SPAN_MAX"], self.vmax[ch] - self.vmin[ch]))

    def sd(self, ch, raw):
        d = raw - self.base[ch]
        return -d if self.polarity == POL_DOWN else d

    @staticmethod
    def median3(a):
        return sorted(a)[len(a) // 2]

    def evaluate(self, now):
        if not self.ready:
            if self.cal_start is None:
                self.cal_start = now
            for i in range(CH):
                v = self.raw[i]
                self.cal_min[i] = min(self.cal_min[i], v)
                self.cal_max[i] = max(self.cal_max[i], v)
                self.cal_sum[i] += v
            self.cal_n += 1
            if now - self.cal_start < T["NYAN_CAL_MS"]:
                return
            for i in range(CH):
                mean = self.cal_sum[i] // max(1, self.cal_n)
                floor_v = mean if self.cal_min[i] == 0xFFFF else self.cal_min[i]
                p2p = max(0, self.cal_max[i] - self.cal_min[i])
                nz = max(T["NYAN_NOISE_MIN"], min(T["NYAN_NOISE_MAX"], p2p * 2 + 16))
                self.base[i] = floor_v
                self.noise[i] = nz
                self.vmin[i] = floor_v
                self.vmax[i] = min(0xFFFF, floor_v + T["NYAN_SPAN_DEFAULT"])
            self.rise_win = now
            self.ready = True
            return

        dt = 15.0 if self.last_eval is None else max(
            1.0, min(T["NYAN_FRAME_MAX_DT_MS"], now - self.last_eval))
        self.last_eval = now
        self.dt = dt
        self.frames += 1
        arm_frames = max(1, min(T["NYAN_ARM_MAX_FRAMES"], math.ceil(T["NYAN_ARM_MS"] / dt)))
        rel_frames = max(1, min(T["NYAN_RELEASE_MAX_FRAMES"], math.ceil(T["NYAN_RELEASE_MS"] / dt)))

        for i in range(CH):
            self.hist[i][self.hp[i]] = self.raw[i]
            self.hp[i] = (self.hp[i] + 1) % 3
            self.hn[i] = min(3, self.hn[i] + 1)
            self.filt[i] = self.median3(self.hist[i][:self.hn[i]])
            if self.filt[i] < self.vmin[i]:
                self.low_cnt[i] += 1
                if self.low_cnt[i] >= 3:
                    self.vmin[i] = self.filt[i]
                    self.low_cnt[i] = 0
            else:
                self.low_cnt[i] = 0
            if self.filt[i] > self.vmax[i] + 100:
                self.vmax[i] = self.filt[i]

        if not self.pol_locked:
            up = dn = quiet = 0
            for i in range(CH):
                dev = self.filt[i] - self.vmin[i]
                if dev >= T["NYAN_POLARITY_EVIDENCE_COUNTS"]:
                    up += 1
                elif dev <= -T["NYAN_POLARITY_EVIDENCE_COUNTS"]:
                    dn += 1
                else:
                    quiet += 1
            moved = up + dn
            if 1 <= moved <= T["NYAN_POLARITY_MAX_CHANS"] and quiet >= CH - 8:
                if up and not dn:
                    self.pol_up += 1
                elif dn and not up:
                    self.pol_down += 1
            if self.pol_up >= T["NYAN_POLARITY_VOTES"] and self.pol_down == 0:
                self.polarity, self.pol_locked = POL_UP, True
            elif self.pol_down >= T["NYAN_POLARITY_VOTES"] and self.pol_up == 0:
                self.polarity, self.pol_locked = POL_DOWN, True

        d = [self.sd(i, self.filt[i]) for i in range(CH)]
        env_frame = False
        common = sorted(d)[CH // 2]
        if abs(common) >= T["NYAN_COMMON_JUMP_COUNTS"]:
            agree = tight = quiet = 0
            for i in range(CH):
                dev = abs(d[i] - common)
                if dev <= self.noise[i] + T["NYAN_COMMON_AGREE_BAND"]:
                    agree += 1
                if dev <= self.noise[i] + 64:
                    tight += 1
                if abs(d[i]) <= self.noise[i] + 64:
                    quiet += 1
            straddle = (tight >= 8 and quiet >= 8)
            if straddle:
                env_frame = True
            elif agree >= T["NYAN_COMMON_AGREE_MIN"]:
                for i in range(CH):
                    if self.on[i] or self.freeze[i]:
                        continue
                    if abs(d[i] - common) > self.noise[i] + T["NYAN_COMMON_AGREE_BAND"]:
                        continue
                    self.base[i] = max(0, min(0xFFFF, self.base[i] + int(common)))
                    self.value[i] = 0
                    self.arm_cnt[i] = 0
                    self.rel_cnt[i] = 0
                self.mass_start = None
                d = [self.sd(i, self.filt[i]) for i in range(CH)]
                env_frame = True

        for i in range(CH):
            if d[i] <= -T["NYAN_NEG_HANG_COUNTS"]:
                if self.neg_since[i] is None:
                    self.neg_since[i] = now
                elif (now - self.neg_since[i]) >= T["NYAN_NEG_HANG_MS"]:
                    self.base[i] = self.filt[i]
                    self.value[i] = 0
                    self.arm_cnt[i] = 0
                    self.rel_cnt[i] = 0
                    self.neg_since[i] = None
                    d[i] = 0
            else:
                self.neg_since[i] = None

        for i in range(CH):
            counts = max(0, d[i] - self.noise[i])
            v = counts * 765 // self.span(i) if T["NYAN_ADAPTIVE_GAIN"] else counts >> 5
            v = min(254, v)
            if counts < T["NYAN_ABS_MIN_COUNTS"]:
                v = 0
            self.value[i] = v
            if v >= T["NYAN_BACKPALM_WEAK_MAX"]:
                self.last_strong[i] = now
            if v >= self.strength[i]:
                self.strength[i] = v
            else:
                self.strength[i] -= max(1, self.strength[i] // T["NYAN_STRENGTH_FALL_DIV"])

        if not env_frame:
            for i in range(CH):
                v = self.value[i]
                if not self.on[i]:
                    nb_best = 0
                    for nb in (i ^ 1, i - 2, i + 2):
                        if 0 <= nb < CH and self.on[nb] and self.value[nb] > nb_best:
                            nb_best = self.value[nb]
                    pth = T["NYAN_PRESS_VALUE"]
                    assist = False
                    if nb_best and v >= T["NYAN_SLIDE_ASSIST_VALUE"] and \
                            v * T["NYAN_SLIDE_ASSIST_RATIO"] >= nb_best * (T["NYAN_SLIDE_ASSIST_RATIO"] - 1):
                        pth = T["NYAN_SLIDE_ASSIST_VALUE"]
                        assist = True
                    if v >= T["NYAN_FAST_VALUE"] or assist:
                        self.on[i], self.arm_cnt[i], self.rel_cnt[i] = True, 0, 0
                        self.on_ms[i] = now
                    elif v >= pth:
                        self.arm_cnt[i] += 1
                        if self.arm_cnt[i] >= arm_frames:
                            self.on[i], self.arm_cnt[i], self.rel_cnt[i] = True, 0, 0
                            self.on_ms[i] = now
                    else:
                        self.arm_cnt[i] = 0
                else:
                    neigh = any(0 <= nb < CH and self.value[nb] >= T["NYAN_PRESS_VALUE"]
                                for nb in (i ^ 1, i - 2, i + 2))
                    rth = T["NYAN_BRIDGE_VALUE"] if neigh else T["NYAN_RELEASE_VALUE"]
                    if v >= rth:
                        self.rel_cnt[i] = 0
                    else:
                        self.rel_cnt[i] += 1
                        if self.rel_cnt[i] >= rel_frames:
                            self.on[i], self.arm_cnt[i], self.rel_cnt[i] = False, 0, 0

        for i in range(CH):
            fz = 1 if self.on[i] else 0
            if not fz and T["NYAN_FREEZE_NEIGHBOURS"]:
                if self.on[i ^ 1] or (i >= 2 and self.on[i - 2]) or (i + 2 < CH and self.on[i + 2]):
                    fz = 1
            self.freeze[i] = fz

        active = sum(1 for i in range(CH) if self.on[i])
        rose = [i for i in range(CH) if self.on[i] and not self.on_prev[i]]
        if self.rise_win is None or (now - self.rise_win) >= T["NYAN_MASS_RISE_MS"]:
            self.rise_win, self.rise_mask, self.rise_cnt = now, 0, 0
        if rose:
            for i in rose:
                if not (self.rise_mask >> i) & 1:
                    self.rise_mask |= 1 << i
                    self.rise_cnt += 1
            if self.rise_cnt >= T["NYAN_MASS_RISE_COUNT"]:
                rest = [d[i] for i in range(CH) if not (self.rise_mask >> i) & 1]
                if self._env(rest):
                    for i in range(CH):
                        if not (self.rise_mask >> i) & 1:
                            continue
                        if self.value[i] >= T["NYAN_STRONG_VALUE"]:
                            continue
                        self.base[i] = self.filt[i]
                        self.value[i] = 0
                        self.on[i] = False
                        self.arm_cnt[i] = self.rel_cnt[i] = 0
                self.rise_mask, self.rise_cnt, self.rise_win = 0, 0, now

        if active >= T["NYAN_MASS_ACTIVE_COUNT"]:
            if self.mass_start is None:
                self.mass_start = now
            elif (now - self.mass_start) >= T["NYAN_MASS_ACTIVE_MS"]:
                rest = [d[i] for i in range(CH) if not self.on[i]]
                if self._env(rest):
                    for i in range(CH):
                        if self.value[i] >= T["NYAN_STRONG_VALUE"]:
                            continue
                        self.base[i] = self.filt[i]
                        self.value[i] = 0
                        self.on[i] = False
                        self.arm_cnt[i] = self.rel_cnt[i] = 0
                    self.mass_start = None
        else:
            self.mass_start = None

        for i in range(CH):
            if not self.on[i]:
                self.idle_frames[i] = 0
                continue
            held = now - self.on_ms[i]
            if T["NYAN_LATCH_WEAK_MS"] > 0 and self.value[i] <= T["NYAN_LATCH_WEAK_VALUE"] \
                    and held >= T["NYAN_LATCH_WEAK_MS"]:
                self.base[i] = self.filt[i]
                self.value[i] = 0
                self.on[i] = False
            elif held >= T["NYAN_STUCK_HARD_MS"]:
                self.base[i] = self.filt[i]
                self.value[i] = 0
                self.on[i] = False

        for i in range(CH):
            raw_d = self.filt[i] - self.base[i]
            ad = abs(raw_d)
            if not self.on[i] and not self.freeze[i] and ad <= self.noise[i]:
                self.base[i] = max(0, min(0xFFFF,
                                          self.base[i] + int(raw_d / (1 << T["NYAN_BASE_SLEW_SHIFT"]))))
            if self.on[i]:
                self.idle_frames[i] = 0
            elif self.value[i] == 0:
                self.idle_frames[i] += 1
            lim = self.vmin[i] + self.span(i) * T["NYAN_BASE_LIMIT_PCT"] // 100
            if self.base[i] > lim:
                self.base[i] -= (self.base[i] - lim + 3) // 4
            if self.base[i] < self.vmin[i]:
                self.base[i] = self.vmin[i]
            if self.idle_frames[i] > 300 and self.filt[i] > self.vmin[i]:
                self.vmin[i] += 1

        self._backpalm(now)
        for i in range(CH):
            self.on_prev[i] = self.on[i]

    @staticmethod
    def _env(rest):
        if len(rest) < 4:
            return False
        if abs(sorted(rest)[len(rest) // 2]) < T["NYAN_COMMON_JUMP_COUNTS"]:
            return False
        return (max(rest) - min(rest)) <= 256

    def _backpalm(self, now):
        self.hide = [0] * CH
        if not T["NYAN_BACKPALM_ENABLE"]:
            return
        weak = [0] * CH
        col_any = [0] * COL
        col_full = [0] * COL
        wc = 0
        any_on = False
        any_strong = False
        for i in range(CH):
            v = self.value[i]
            act = v > T["NYAN_PRESS_VALUE"] or self.on[i]
            weak[i] = 1 if (act and v <= T["NYAN_BACKPALM_WEAK_MAX"]) else 0
            if self.on[i]:
                any_on = True
            if v >= T["NYAN_STRONG_VALUE"] or (now - self.last_strong[i]) < T["NYAN_BACKPALM_VETO_MS"]:
                any_strong = True
            if weak[i]:
                wc += 1
                col_any[(CH - 1 - i) // 2] = 1
        for c in range(COL):
            if weak[CH - 2 - 2 * c] and weak[CH - 1 - 2 * c]:
                col_full[c] = 1
        best_run = best_end = run = 0
        for c in range(COL):
            if col_full[c]:
                run += 1
                if run > best_run:
                    best_run, best_end = run, c
            else:
                run = 0

        if not self.bp_suppress:
            enter = (wc >= T["NYAN_BACKPALM_ENTER_CH"] and
                     best_run >= T["NYAN_BACKPALM_ENTER_COLS"] and
                     not any_on and not any_strong)
            if enter:
                if self.bp_since is None:
                    self.bp_since = now
                elif (now - self.bp_since) >= T["NYAN_BACKPALM_ENTER_MS"]:
                    self.bp_suppress = True
            else:
                self.bp_since = None
        elif wc < T["NYAN_BACKPALM_KEEP_CH"] or any_on or any_strong:
            self.bp_suppress = False
            self.bp_since = None
            self.bp_region = False
        if not self.bp_suppress:
            self.bp_region = False
            return

        lo = hi = 0
        has = False
        if best_run > 0:
            lo, hi, has = best_end + 1 - best_run, best_end, True
        else:
            any_run = any_end = run = 0
            for c in range(COL):
                if col_any[c]:
                    run += 1
                    if run > any_run:
                        any_run, any_end = run, c
                else:
                    run = 0
            if any_run > 0:
                lo, hi, has = any_end + 1 - any_run, any_end, True
        if has:
            while lo > 0 and col_any[lo - 1]:
                lo -= 1
            while hi + 1 < COL and col_any[hi + 1]:
                hi += 1
            if not self.bp_region:
                self.bp_lo, self.bp_hi, self.bp_region = lo, hi, True
            else:
                self.bp_lo = min(self.bp_lo, lo)
                self.bp_hi = max(self.bp_hi, hi)
        if not self.bp_region:
            return
        for i in range(CH):
            if not weak[i] or not (self.bp_scope >> i) & 1:
                continue
            if (now - self.last_strong[i]) < T["NYAN_BACKPALM_VETO_MS"]:
                continue
            col = (CH - 1 - i) // 2
            if self.bp_lo <= col <= self.bp_hi:
                self.hide[i] = 1

    def emit(self, ch):
        return self.on[ch] and not self.hide[ch]


# ---------------------------------------------------------------- 场景驱动
def simulate(script, dur_ms, use_old, loop_ms=0.5):
    """面板时钟是主时钟: 采样时刻必须和脚本时间轴同一套, 否则场景时长会缩水."""
    panel = Panel()
    samples = []
    while panel.t < dur_ms:
        now = panel.t
        fingers = []
        for (a, b, f) in script:
            if a <= now < b:
                fingers = f
                break
        panel.advance(0.5, fingers, samples)

    evals = []
    idx = 0
    if use_old:
        logic = OldLogic()
        # 从一帧之后开始: 否则第一帧之前 raw 还全是 0, 会被算进校准窗口,
        # 噪声底直接变成量程级(实测 24470), 之后所有门限都不成立.
        nxt = 12.0
        while nxt <= dur_ms:
            while idx < len(samples) and samples[idx][0] <= nxt:
                _, ch, v = samples[idx]
                logic.raw[ch] = v
                idx += 1
            logic.step(nxt)
            evals.append((nxt, [logic.active(i) for i in range(CH)]))
            nxt += loop_ms
    else:
        logic = NewLogic()
        nxt = 0.0
        while nxt <= dur_ms:
            while idx < len(samples) and samples[idx][0] <= nxt:
                _, ch, v = samples[idx]
                logic.note(ch, v)
                idx += 1
            if logic.frame_due(nxt):
                logic.evaluate(nxt)
                if logic.ready:
                    evals.append((nxt, [logic.emit(i) for i in range(CH)]))
            nxt += 0.5
    return evals



# ---------------------------------------------------------------- 度量
def col_channels(col, thr=0.30):
    """以列位号 col 为中心, 覆盖度超过 thr 的通道集合(物理上应该被按到的)"""
    s = set()
    for c in range(COL):
        if 1.0 - abs(c - col) / 1.5 > thr:
            s.add(30 - 2 * c)
            s.add(31 - 2 * c)
    return s


def measure(evals, truth, t0, t1):
    """truth(t) -> (expect, relaxed)

    expect : 物理上应该处于按下状态的通道
    relaxed: 允许处于按下状态的通道(邻带))
    返回 (误触发次数, 该按没按的帧数, 最长连续漏按 ms)
    """
    false_on = 0
    miss = 0
    max_gap = 0.0
    gap = 0.0
    prev = set()
    last_t = None
    for (t, st) in evals:
        cur = {i for i, v in enumerate(st) if v}
        if t < t0 or t > t1:
            prev = cur
            last_t = t
            continue
        expect, relaxed = truth(t)
        extra = cur - relaxed
        if extra and not (extra & prev):
            false_on += 1
        if expect and not (cur & expect):
            miss += 1
            if last_t is not None:
                gap += t - last_t
            max_gap = max(max_gap, gap)
        else:
            gap = 0.0
        prev = cur
        last_t = t
    return false_on, miss, max_gap


def fixed_expect(chans):
    return lambda t: (chans, chans)


def nothing():
    return lambda t: (set(), set())


def finger_truth(script_cols, dur_ms):
    """script_cols: [(a,b,col)] -> truth 函数"""
    def truth(t):
        col = None
        for (a, b, c) in script_cols:
            if a <= t < b:
                col = c
                break
        if col is None:
            return set(), set()
        return col_channels(col), col_channels(col, 0.02)
    return truth


# ---------------------------------------------------------------- 场景
def rows():
    """所有手指动作都排在校准窗口(前 400~412ms)之后.
    开机时手压在板上会把 400ms 校准污染掉, 这是旧固件的另一个坑
    (噪声底被顶到几千计数, 整块板当场失灵, 只能 0xB8 复位), 单独在文档里说明.
    """
    out = []
    W = 600.0          # 热身: 校准结束 + 留一段稳定期

    # ---------- 1. 背面/下方手经过: 负方向耦合(原版取绝对值 -> 当成按下) ----------
    neg = [(0.0, W, []),
           (W, W + 600.0, [(c, -1800, 0.5) for c in (4.0, 5.0, 6.0, 7.0, 8.0)]),
           (W + 600.0, W + 1000.0, [])]
    for tag, old in (("旧", True), ("新", False)):
        ev = simulate(neg, W + 1000.0, old)
        f, m, g = measure(ev, nothing(), W + 30, W + 1000.0)
        out.append(("背面手经过(5 列 -1800 计数, 正面无人触碰)", tag, f"隔空触发 {f} 次"))

    # ---------- 2. 单帧毛刺 ----------
    spike = [(0.0, W, []), (W, W + 12.0, [(6.0, 3200, 0.5)]), (W + 12.0, W + 600.0, [])]
    for tag, old in (("旧", True), ("新", False)):
        ev = simulate(spike, W + 600.0, old)
        f, m, g = measure(ev, nothing(), W, W + 600.0)
        out.append(("单帧 3200 计数毛刺(1 帧, 12ms)", tag, f"误触发 {f} 次"))

    # ---------- 3. 快滑(大滑) ----------
    t0, dur_slide, steps = W, 300.0, 60
    step = dur_slide / steps
    slide, colscript = [], []
    for k in range(steps):
        c = 2.0 + (13.5 - 2.0) * k / (steps - 1)
        slide.append((t0 + k * step, t0 + (k + 1) * step, [(c, 2400, 0.55)]))
        colscript.append((t0 + k * step, t0 + (k + 1) * step, c))
    truth = finger_truth(colscript, dur_slide)
    for tag, old in (("旧", True), ("新", False)):
        ev = simulate(slide, t0 + dur_slide + 400, old)
        f, m, g = measure(ev, truth, t0 + 40, t0 + dur_slide - 40)
        out.append(("快滑 300ms 横扫 11 列", tag,
                    f"误触发 {f} 次 / 该按没按 {m} 帧 / 最长连续断 {g:.0f}ms"))

    # ---------- 4. 滑动交界塌陷 ----------
    slide2 = []
    for k in range(steps):
        c = 2.0 + (13.5 - 2.0) * k / (steps - 1)
        amp = 2400.0
        if k % 8 == 4:
            amp = 1400.0      # 两列平分电荷, 单列只剩 1400 计数(value≈40)
        slide2.append((t0 + k * step, t0 + (k + 1) * step, [(c, amp, 0.55)]))
    for tag, old in (("旧", True), ("新", False)):
        ev = simulate(slide2, t0 + dur_slide + 400, old)
        f, m, g = measure(ev, truth, t0 + 40, t0 + dur_slide - 40)
        out.append(("滑动交界塌陷(每 40ms 单列只剩 1400 计数)", tag,
                    f"误触发 {f} 次 / 该按没按 {m} 帧 / 最长连续断 {g:.0f}ms"))

    # ---------- 5. 整板共模突变 ----------
    cm = [(0.0, W, []),
          (W, W + 300.0, [(c, 1800, 0.5) for c in range(16)]),
          (W + 300.0, W + 700.0, [])]
    for tag, old in (("旧", True), ("新", False)):
        ev = simulate(cm, W + 700.0, old)
        f, m, g = measure(ev, nothing(), W + 20, W + 700.0)
        out.append(("整板 +1800 共模突变(正面无人)", tag, f"隔空触发 {f} 次"))

    # ---------- 6. 长条弱保持 5 秒 ----------
    hold = [(0.0, W, []), (W, W + 5000.0, [(7.0, 2200, 0.55)]), (W + 5000.0, W + 5400.0, [])]
    exp = col_channels(7.0)
    for tag, old in (("旧", True), ("新", False)):
        ev = simulate(hold, W + 5400.0, old)
        f, m, g = measure(ev, fixed_expect(exp), W + 100, W + 4980)
        out.append(("轻按长条 5 秒(2200 计数, value≈66)", tag,
                    f"该按没按 {m} 帧 / 最长连续断 {g:.0f}ms"))

    # ---------- 7. 背面手掌压板 + 手掌范围内正常弹奏 ----------
    bp = [(0.0, W, []),
          (W, W + 1300.0,
           [(c, 1750, 0.5) for c in (1.0, 2.0, 3.0)] + [(4.0, 2400, 0.55)]),
          (W + 1300.0, W + 1700.0, [])]
    exp = col_channels(4.0)
    relaxed = set()
    for c in range(COL):
        if 0.0 <= c <= 5.0:
            relaxed |= {30 - 2 * c, 31 - 2 * c}

    def truth_bp(t):
        if W + 400.0 <= t <= W + 1280.0:
            return exp, relaxed
        return set(), relaxed
    for tag, old in (("旧", True), ("新", False)):
        ev = simulate(bp, W + 1700.0, old)
        f, m, g = measure(ev, truth_bp, W + 400, W + 1280)
        out.append(("背面手掌压 1~3 列 + 第 4 列上正常按击", tag,
                    f"该按没按 {m} 帧 / 最长连续断 {g:.0f}ms"))
    return out

def main():
    say("=" * 104)
    say("Nyanithm 触摸判定 行为对比   (旧 = 原版 src/touch.c ,  新 = src/touch_logic.c)")
    say("=" * 104)
    res = rows()
    w = max(len(r[0]) for r in res) + 2
    for name, tag, val in res:
        say(f"{name:<{w}} [{tag}] {val}")
    say("=" * 104)
    say("口径: 正常手指在最近一路给出 2100~3900 计数(原版 README 抓数 value 67~121).")
    say("      面板 32 路上报一轮 ~11ms, 通道逐个到达.")
    say("      旧逻辑: 主循环每 0.5ms 重算一次(这就是参数失真的根因).")
    say("      新逻辑: 只在 32 路收齐后算一次, 环境突变帧不参与按键判定.")
    say("      常数取自 include/nyan_tune.h; 这是逻辑镜像, 不是固件二进制, 真机仍需烧板验证.")
    os.makedirs(os.path.dirname(REPORT), exist_ok=True)
    with open(REPORT, "w", encoding="utf-8") as f:
        f.write("\n".join(LINES) + "\n")


if __name__ == "__main__":
    main()
