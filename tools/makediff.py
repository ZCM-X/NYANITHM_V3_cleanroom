# -*- coding: utf-8 -*-
"""生成 patch/*.diff: 优化版 vs 原版(work/nyan/nyanithm_v3_cleanroom)"""
import difflib
import os

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
WS = os.path.dirname(ROOT)
ORIG = os.path.join(WS, "work", "nyan", "nyanithm_v3_cleanroom")
OUT = os.path.join(ROOT, "patch")

PAIRS = [
    ("include/touch.h", "include/touch.h"),
    ("src/touch.c", "src/touch.c"),
    ("src/air.c", "src/air.c"),
    ("src/modes.c", "src/modes.c"),
    ("src/main.c", "src/main.c"),
    ("src/commands.c", "src/commands.c"),
    ("CMakeLists.txt", "CMakeLists.txt"),
    ("README.md", "README.md"),
]

os.makedirs(OUT, exist_ok=True)
total = 0

def read(p):
    with open(p, "r", encoding="utf-8", errors="replace") as f:
        return f.read().splitlines(keepends=True)

for old_rel, new_rel in PAIRS:
    old_p = os.path.join(ORIG, old_rel)
    new_p = os.path.join(ROOT, new_rel)
    name = os.path.basename(new_rel).replace(".", "_")
    outp = os.path.join(OUT, name + ".diff")
    a = read(old_p) if os.path.exists(old_p) else []
    b = read(new_p) if os.path.exists(new_p) else []
    d = list(difflib.unified_diff(a, b, fromfile="a/" + old_rel, tofile="b/" + new_rel, n=3))
    if not d:
        continue
    with open(outp, "w", encoding="utf-8", newline="\n") as f:
        f.write("".join(d))
    total += 1
    print(f"{os.path.basename(outp):<20} {sum(1 for l in d if l.startswith('+') and not l.startswith('+++'))} 增 / "
          f"{sum(1 for l in d if l.startswith('-') and not l.startswith('---'))} 删")

print("diffs:", total)
