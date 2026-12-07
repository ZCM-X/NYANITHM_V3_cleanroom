#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""拿一个预编译的 picotool(Windows)。

为什么需要: Pico SDK 的 uf2 生成后处理要用 picotool, 而 SDK 默认会从源码
编一个 —— 编 picotool 需要**宿主**编译器(MSVC/MinGW/Cygwin), 这台机器上
只有 arm-none-eabi-gcc(交叉编译器), 没有宿主编译器. 所以直接下官方预编译版.
"""
import io
import json
import os
import sys
import zipfile
import urllib.request

TC = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), "toolchain")
UA = {"User-Agent": "Mozilla/5.0 (dsh-build)"}


def api(url):
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=60) as r:
        return json.loads(r.read().decode("utf-8"))


def main():
    rel = api("https://api.github.com/repos/raspberrypi/picotool/releases/latest")
    tag = rel.get("tag_name")
    print("latest:", tag)
    cand = [a for a in rel["assets"] if "win" in a["name"].lower() and a["name"].endswith(".zip")]
    if not cand:
        print("资产:", [a["name"] for a in rel["assets"]])
        return 1
    a = cand[0]
    print("下载", a["name"], f"{a['size']/1048576:.1f} MB")
    req = urllib.request.Request(a["browser_download_url"], headers=UA)
    blob = urllib.request.urlopen(req, timeout=300).read()
    dst = os.path.join(TC, "picotool")
    os.makedirs(dst, exist_ok=True)
    with zipfile.ZipFile(io.BytesIO(blob)) as z:
        for n in z.namelist():
            if any(p.startswith(".") for p in n.split("/")):
                continue
            z.extract(n, dst)
    for root, _dirs, files in os.walk(dst):
        for f in files:
            if f.lower() == "picotool.exe":
                print("找到:", os.path.join(root, f))
    return 0


if __name__ == "__main__":
    sys.exit(main())
