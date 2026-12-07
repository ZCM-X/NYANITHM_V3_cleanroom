#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""mkuf2.py —— 把 .bin 打成 .uf2(不依赖 picotool)

为什么自己写: Pico SDK 的 uf2 生成要用 picotool, 而 picotool 必须用**宿主**
编译器(MSVC/MinGW)从源码编 —— 这台机器上只有 arm-none-eabi-gcc(交叉编译器).
UF2 格式是公开且极简的, 自己打完全等价.

用法:
    python tools/mkuf2.py build/nyanithm_v3.bin build/nyanithm_v3.uf2 [rp2040|rp2350-arm|rp2350-riscv]

基址默认 0x10000000(RP2040/RP2350 的 XIP flash 基址).
"""
import os
import struct
import sys

MAGIC0 = 0x0A324655
MAGIC1 = 0x9E5D5157
MAGIC_END = 0x0AB16F30
FLAG_FAMILY = 0x00002000        # 本块带 family id
PAYLOAD = 256                   # 每块 256 字节
FLASH_BASE = 0x10000000

FAMILY = {
    "rp2040": 0xE48BFF56,
    "rp2350-arm": 0xE48BFF59,
    "rp2350-riscv": 0xE48BFF5A,
}


def pack(bin_path, uf2_path, family="rp2040", base=FLASH_BASE):
    data = open(bin_path, "rb").read()
    if not data:
        raise SystemExit("bin 是空的")
    if len(data) % PAYLOAD:
        data += b"\x00" * (PAYLOAD - len(data) % PAYLOAD)
    n = len(data) // PAYLOAD
    fid = FAMILY[family] if isinstance(family, str) else family
    buf = bytearray()
    for i in range(n):
        blk = bytearray(512)
        struct.pack_into("<IIIIIIII", blk, 0,
                         MAGIC0, MAGIC1, FLAG_FAMILY,
                         base + i * PAYLOAD,
                         PAYLOAD, i, n, fid)
        blk[32:32 + PAYLOAD] = data[i * PAYLOAD:(i + 1) * PAYLOAD]
        # 32 字节头 + 476 字节数据区 + 4 字节结尾 = 512, 数据区剩下的是 0
        struct.pack_into("<I", blk, 508, MAGIC_END)
        buf += blk
    with open(uf2_path, "wb") as f:
        f.write(buf)
    return len(data), n


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 1
    src, dst = sys.argv[1], sys.argv[2]
    fam = sys.argv[3] if len(sys.argv) > 3 else "rp2040"
    size, blocks = pack(src, dst, fam)
    print(f"{os.path.basename(dst)}: {size} 字节 镜像 -> {blocks} 块 x 512 = "
          f"{blocks*512} 字节, family={fam}(0x{FAMILY.get(fam, 0):08X})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
