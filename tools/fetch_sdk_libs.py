#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""pico-sdk 的 5 个 submodule 用 tarball 直接铺进去

为什么不用 `git submodule update`: 沙箱里不能开命名管道, git 调 sh 会直接
`fatal error - couldn't create signal pipe, Win32 error 5`. 所以改成
按 .gitmodules 的 URL + gitlink 的 commit, 直接下 codeload 的 tar.gz 再解压.
"""
import io
import os
import sys
import tarfile
import time
import urllib.request

TC = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), "toolchain")
SDK = os.path.join(TC, "pico-sdk")
UA = {"User-Agent": "Mozilla/5.0 (dsh-build)"}

# path -> (repo, commit)  —— commit 取自 `git ls-tree HEAD lib/`
LIBS = {
    "lib/tinyusb":     ("hathach/tinyusb", "86ad6e56c1700e85f1c5678607a762cfe3aa2f47"),
    "lib/cyw43-driver": ("georgerobotics/cyw43-driver", "dd7568229f3bf7a37737b9e1ef250c26efe75b23"),
    "lib/lwip":        ("lwip-tcpip/lwip", "77dcd25a72509eb83f72b033d219b1d40cd8eb95"),
    "lib/mbedtls":     ("Mbed-TLS/mbedtls", "107ea89daaefb9867ea9121002fbbdf926780e98"),
    "lib/btstack":     ("bluekitchen/btstack", "501e6d2b86e6c92bfb9c390bcf55709938e25ac1"),
}


def log(m):
    print(f"[{time.strftime('%H:%M:%S')}] {m}", flush=True)


def fill(path, repo, sha):
    dst = os.path.join(SDK, path)
    if os.path.isdir(dst) and os.listdir(dst):
        log(f"跳过 {path}(已有内容)")
        return
    url = f"https://codeload.github.com/{repo}/tar.gz/{sha}"
    log(f"下载 {repo}@{sha[:8]}")
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=180) as r:
        blob = r.read()
    log(f"  {len(blob)/1048576:.1f} MB, 解压 -> {path}")
    os.makedirs(dst, exist_ok=True)
    ok = skip = 0
    with tarfile.open(fileobj=io.BytesIO(blob), mode="r:gz") as tf:
        for m in tf.getmembers():
            parts = m.name.split("/", 1)
            if len(parts) < 2 or not parts[1]:
                continue
            m.name = parts[1]
            # 沙箱不允许写点开头的路径(.github/.circleci/...), 这些对编译毫无用处, 直接跳过
            if any(seg.startswith(".") for seg in m.name.split("/")):
                skip += 1
                continue
            try:
                tf.extract(m, dst, filter="data")
                ok += 1
            except Exception:                      # noqa: BLE001
                skip += 1
    log(f"  解压 {ok} 项, 跳过 {skip} 项")


def main():
    for path, (repo, sha) in LIBS.items():
        try:
            fill(path, repo, sha)
        except Exception as e:                     # noqa: BLE001
            log(f"失败 {path}: {e}")
    log("submodule 材料准备完毕")


if __name__ == "__main__":
    main()
