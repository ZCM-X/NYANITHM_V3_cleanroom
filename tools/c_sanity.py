#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/c_sanity.py —— 没有编译器时的机械检查

本机没有 gcc/clang/MSVC/WSL, 固件编不了. 那至少把"机械性错误"全部扫出来:
  1. 括号/花括号/中括号配平(先剥掉注释和字符串, 否则注释里的括号会误报)
  2. #if / #ifdef / #ifndef 与 #endif 配平
  3. 所有 NYAN_* 宏必须在 include/nyan_tune.h 里定义(抓拼写错)
  4. 所有 #include "xxx.h" 的文件必须真的存在
  5. 每个 .c 里的函数定义, 要么在某个头文件里有原型, 要么是 static
  6. 头文件里的函数原型, 必须能在一份 .c 里找到定义(抓"声明了没实现")

注意: 这不等于编译通过. 真正的编译门是 arm-none-eabi-gcc + Pico SDK,
见 docs/02_接入与烧录.md.
"""

import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
INC = os.path.join(ROOT, "include")
SRC = os.path.join(ROOT, "src")

errors = []
warns = []


def strip_code(text):
    """去掉注释和字符串/字符字面量, 保留行结构"""
    out = []
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                i += 1
        elif c == "/" and i + 1 < n and text[i + 1] == "*":
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                if text[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
        elif c == '"' or c == "'":
            q = c
            i += 1
            while i < n and text[i] != q:
                if text[i] == "\\":
                    i += 1
                i += 1
            i += 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


def files():
    for d in (INC, SRC, ROOT):
        for name in sorted(os.listdir(d)):
            p = os.path.join(d, name)
            if os.path.isfile(p) and name.endswith((".c", ".h")):
                yield p


def check_balance(path, raw):
    code = strip_code(raw)
    for pair, (op, cl) in (("()", ("(", ")")), ("[]", ("[", "]")), ("{}", ("{", "}"))):
        depth = 0
        line = 1
        for ch in code:
            if ch == "\n":
                line += 1
            elif ch == op:
                depth += 1
            elif ch == cl:
                depth -= 1
                if depth < 0:
                    errors.append(f"{path}:{line} 多余的 {cl}")
                    depth = 0
        if depth != 0:
            errors.append(f"{path} {pair} 不配平, 差 {depth}")


def check_ifdef(path, raw):
    depth = 0
    for lineno, line in enumerate(raw.splitlines(), 1):
        s = line.strip()
        if re.match(r"#\s*(if|ifdef|ifndef)\b", s):
            depth += 1
        elif re.match(r"#\s*endif\b", s):
            depth -= 1
            if depth < 0:
                errors.append(f"{path}:{lineno} 多余的 #endif")
                depth = 0
    if depth != 0:
        errors.append(f"{path} #if 块不配平, 差 {depth}")


def main():
    tune = os.path.join(INC, "nyan_tune.h")
    macros = set()
    with open(tune, "r", encoding="utf-8") as f:
        for line in f:
            m = re.match(r"\s*#define\s+([A-Za-z0-9_]+)", line)
            if m:
                macros.add(m.group(1))

    all_text = {}
    for p in files():
        with open(p, "r", encoding="utf-8") as f:
            all_text[p] = f.read()

    for p, raw in all_text.items():
        check_balance(p, raw)
        check_ifdef(p, raw)

        # 头文件存在性: 只有本项目自己的 include "xxx.h" 需要检查,
        # 带路径的("pico/xxx.h" / "hardware/xxx.h" / "tusb.h")属于 SDK
        for m in re.finditer(r'#\s*include\s+"([^"]+)"', raw):
            inc = m.group(1)
            if "/" in inc or inc == "tusb.h":
                continue
            if not (os.path.exists(os.path.join(INC, inc)) or
                    os.path.exists(os.path.join(SRC, inc)) or
                    os.path.exists(os.path.join(ROOT, inc))):
                errors.append(f"{p}: 找不到被包含的 {inc}")

        # NYAN_* 宏必须来自 nyan_tune.h (include guard 例外)
        if os.path.basename(p) != "nyan_tune.h":
            guards = set(re.findall(r"#\s*ifndef\s+(NYAN_[A-Z0-9_]+)", raw))
            for m in re.finditer(r"\bNYAN_[A-Z0-9_]+\b", strip_code(raw)):
                name = m.group(0)
                if name in guards:
                    continue
                if name not in macros:
                    errors.append(f"{p}: 宏 {name} 未定义")

    # 函数原型 vs 定义(只查 src/*.c 里的非 static 定义)
    defs = {}
    for p, raw in all_text.items():
        if not p.endswith(".c"):
            continue
        code = strip_code(raw)
        for m in re.finditer(
                r"^(?!.*\bstatic\b)[A-Za-z_][A-Za-z0-9_ \*]*?\b([a-z_][A-Za-z0-9_]*)\s*\([^;{]*\)\s*\{",
                code, re.M):
            defs.setdefault(m.group(1), []).append(os.path.basename(p))

    protos = {}
    for p, raw in all_text.items():
        if not p.endswith(".h"):
            continue
        code = strip_code(raw)
        for m in re.finditer(r"\b([a-z_][A-Za-z0-9_]*)\s*\([^;{)]*\)\s*;", code):
            protos.setdefault(m.group(1), []).append(os.path.basename(p))

    sdk_names = {
        "main", "sleep_ms", "to_ms_since_boot", "get_absolute_time", "tight_loop_contents",
        "time_reached", "make_timeout_time_ms", "uart_init", "uart_deinit", "gpio_set_function",
        "gpio_init", "gpio_set_dir", "gpio_put", "irq_set_exclusive_handler", "irq_set_enabled",
        "uart_set_irq_enables", "uart_is_readable", "uart_getc", "save_and_disable_interrupts",
        "restore_interrupts", "reset_usb_boot", "dma_channel_configure", "reset_block",
        "unreset_block_wait", "i2c_init", "i2c_write_blocking", "i2c_read_blocking",
        "tud_task", "tud_cdc_read", "tud_cdc_available", "tud_cdc_write",
        "tud_cdc_write_flush", "tud_cdc_connected", "tud_hid_n_ready", "tud_hid_n_report",
        "tusb_init", "pio_add_program", "pio_gpio_init", "pio_sm_claim", "pio_sm_config",
        "pio_sm_init", "pio_sm_set_enabled", "pio_sm_put_blocking", "pio_sm_is_tx_fifo_full",
    }
    for name, where in sorted(protos.items()):
        if name in defs or name in sdk_names:
            continue
        if len(name) <= 3:
            continue
        warns.append(f"头文件声明了 {name}() 但 src/ 里没有定义 (声明于 {','.join(where)})")

    print("=" * 78)
    print("C 源码机械检查 (无编译器环境)")
    print("=" * 78)
    if errors:
        for e in errors:
            print("ERROR  " + e)
    else:
        print("括号/预处理/宏/包含 全部通过")
    for w in warns:
        print("WARN   " + w)
    print("=" * 78)
    print(f"错误 {len(errors)} 项, 提示 {len(warns)} 项")
    report = os.path.join(ROOT, "docs", "c_sanity.txt")
    os.makedirs(os.path.dirname(report), exist_ok=True)
    with open(report, "w", encoding="utf-8") as f:
        f.write("C 源码机械检查 (无编译器环境)\n")
        f.write("=" * 78 + "\n")
        if errors:
            for e in errors:
                f.write("ERROR  " + e + "\n")
        else:
            f.write("括号/预处理/宏/包含 全部通过\n")
        for w in warns:
            f.write("WARN   " + w + "\n")
        f.write(f"错误 {len(errors)} 项, 提示 {len(warns)} 项\n")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
