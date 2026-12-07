#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""下载 Windows 版交叉编译工具链(便携解压, 不动系统目录)

为什么不用 winget/安装包: 本会话的文件沙箱只允许写工作区, 而且便携 zip 不污染系统.
为什么不用 curl/Invoke-WebRequest: 沙箱里 schannel 拿不到凭据
(SEC_E_NO_CREDENTIALS), 只有自带 OpenSSL 的 Python / Node 能跑 HTTPS.

抓的是 GitHub Releases(先用 API 查最新资产名, 不硬编版本号).
"""
import json
import os
import sys
import time
import urllib.request

DEST = os.path.dirname(os.path.abspath(__file__))
DEST = os.path.dirname(DEST)              # .../nyanithm_v3_optimized
TC = os.path.join(os.path.dirname(DEST), "toolchain")
os.makedirs(TC, exist_ok=True)

UA = {"User-Agent": "Mozilla/5.0 (dsh-build)"}
LOG = os.path.join(TC, "download.log")


def log(msg):
    line = f"[{time.strftime('%H:%M:%S')}] {msg}"
    print(line, flush=True)
    with open(LOG, "a", encoding="utf-8") as f:
        f.write(line + "\n")


def api(url):
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=60) as r:
        return json.loads(r.read().decode("utf-8"))


def pick_asset(repo, patterns, want_exclude=()):
    rel = api(f"https://api.github.com/repos/{repo}/releases/latest")
    tag = rel.get("tag_name", "?")
    for a in rel.get("assets", []):
        name = a["name"]
        if any(p not in name for p in patterns):
            continue
        if any(x in name for x in want_exclude):
            continue
        return tag, name, a["browser_download_url"], a["size"]
    raise SystemExit(f"{repo}: 找不到匹配的资产, 现有: {[x['name'] for x in rel.get('assets', [])]}")


def download(url, out, size):
    have = 0
    if os.path.exists(out):
        have = os.path.getsize(out)
        if have == size:
            log(f"已存在, 跳过 {os.path.basename(out)}")
            return
    t0 = time.time()
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=120) as r, open(out, "wb") as f:
        total = int(r.headers.get("Content-Length") or size or 0)
        got = 0
        last = 0
        while True:
            chunk = r.read(1 << 20)
            if not chunk:
                break
            f.write(chunk)
            got += len(chunk)
            if got - last > 20 * 1024 * 1024:
                last = got
                sp = got / max(0.001, time.time() - t0) / (1024 * 1024)
                log(f"  {os.path.basename(out)} {got/1048576:.0f}/{total/1048576:.0f} MB  {sp:.1f} MB/s")
    log(f"完成 {os.path.basename(out)} {os.path.getsize(out)/1048576:.1f} MB "
        f"用时 {time.time()-t0:.0f}s")


def main():
    jobs = [
        ("ninja-build/ninja", ["win.zip"], (), "ninja-win.zip"),
        ("Kitware/CMake", ["windows-x86_64.zip"], ("msi",), None),
        ("xpack-dev-tools/arm-none-eabi-gcc-xpack", ["win32-x64.zip"], (), None),
    ]
    for repo, pats, excl, fixed in jobs:
        try:
            tag, name, url, size = pick_asset(repo, pats, excl)
        except SystemExit as e:
            log("ERROR " + str(e))
            continue
        out = os.path.join(TC, fixed or name)
        log(f"{repo} {tag} -> {name} ({size/1048576:.0f} MB)")
        try:
            download(url, out, size)
        except Exception as e:                     # noqa: BLE001
            log(f"下载失败 {name}: {e}")
    log("全部结束")


if __name__ == "__main__":
    main()
