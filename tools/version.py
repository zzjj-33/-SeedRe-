#!/usr/bin/env python3
"""SeedRecover 版本号工具 —— `src/common/version.h` 是唯一来源，本脚本负责读写它。

规则（2026-11-18 用户改定，见 docs/37-版本命名规范.md）：
  1.0 线使用“内部构建号”：
    内部四段 = 主.次.批次.构建号（BUILD）
      · 批次（PATCH）由人指定：较大功能/修复批次递增；
      · 构建号（BUILD）每次出包 +1，0..9999；
      · 文件名始终用内部四段 `芥子还原1.0.1.0.exe`，保证字节唯一；
      · RC 显示号（SEEDRECOVER_RC）按批次由人指定，对外 `1.0 RC5`；
        RC 号不随每次出包变，日志/属性页用内部四段区分批次内构建。
      · RC=0 时对外显示内部四段（当前 1.0.1.68），文件名仍带构建号。
  历史号（0.9.x、1.0 beta.N、1.0 RC1–4、1.0.0.x）不改、不重打。

用法：
  python tools/version.py              # 打印内部四段（Makefile 生成 version.json）
  python tools/version.py --display    # 打印界面显示串
  python tools/version.py --filename   # 打印发布文件名（不含目录）
  python tools/version.py --bump       # 构建号 +1（1.0.1.0 → 1.0.1.1）
  python tools/version.py --rc N       # 设置对外 RC 显示号（0 = 正式显示）
  python tools/version.py --patch N    # 开新批次：PATCH=N，BUILD=0，RC=0
  python tools/version.py --release    # 清 RC（显示内部四段，构建号不动）
  python tools/version.py --check      # 只校验一致性
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
VERSION_H = ROOT / "src" / "common" / "version.h"
PRODUCT_ZH = "芥子还原"  # 发布文件名前缀（用户 2026-11 指定，不带空格）

MACROS = {
    "SEEDRECOVER_MAJOR": r"#define\s+SEEDRECOVER_MAJOR\s+(\d+)",
    "SEEDRECOVER_MINOR": r"#define\s+SEEDRECOVER_MINOR\s+(\d+)",
    "SEEDRECOVER_PATCH": r"#define\s+SEEDRECOVER_PATCH\s+(\d+)",
    "SEEDRECOVER_BUILD": r"#define\s+SEEDRECOVER_BUILD\s+(\d+)",
    "SEEDRECOVER_RC": r"#define\s+SEEDRECOVER_RC\s+(\d+)",
    "SEEDRECOVER_VERSION": r'#define\s+SEEDRECOVER_VERSION\s+"([^"]+)"',
    "SEEDRECOVER_DISPLAY": r'#define\s+SEEDRECOVER_DISPLAY\s+"([^"]+)"',
}
NUM_KEYS = ("SEEDRECOVER_MAJOR", "SEEDRECOVER_MINOR", "SEEDRECOVER_PATCH",
            "SEEDRECOVER_BUILD", "SEEDRECOVER_RC")


def read_macros(path: Path = VERSION_H) -> dict:
    text = Path(path).read_text(encoding="utf-8")
    out = {}
    for name, pat in MACROS.items():
        m = re.search(pat, text)
        if not m:
            sys.exit("ERROR: 在 %s 里找不到 %s" % (path, name))
        out[name] = int(m.group(1)) if name in NUM_KEYS else m.group(1)
    return out


def derive(m: dict) -> dict:
    """由五个字段派生 内部四段 / 显示串 / 文件名，并校验一致性。"""
    major = int(m["SEEDRECOVER_MAJOR"])
    minor = int(m["SEEDRECOVER_MINOR"])
    patch = int(m["SEEDRECOVER_PATCH"])
    build = int(m["SEEDRECOVER_BUILD"])
    internal = "%d.%d.%d.%d" % (major, minor, patch, build)
    rc = int(m.get("SEEDRECOVER_RC", 0))
    if rc:
        # RC 只换对外显示；文件名始终用内部四段（每次字节唯一，不覆盖旧包）。
        display = "%d.%d RC%d" % (major, minor, rc)
    else:
        # 2026-12-09 用户定稿：正式版界面直接显示当前内部四段。
        display = internal
    filename = "%s%s.exe" % (PRODUCT_ZH, internal)
    return {"internal": internal, "display": display, "filename": filename,
            "build": build, "rc": rc}


def write_macros(m: dict, path: Path = VERSION_H) -> None:
    path = Path(path)
    text = path.read_text(encoding="utf-8")
    for name in NUM_KEYS:
        text, n = re.subn(MACROS[name],
                          "#define %s %d" % (name, int(m[name])), text, count=1)
        if n != 1:
            sys.exit("ERROR: 写入 %s 失败（%s）" % (path, name))
    d = derive(m)
    for name, val in (("SEEDRECOVER_VERSION", d["internal"]),
                      ("SEEDRECOVER_DISPLAY", d["display"])):
        text, n = re.subn(MACROS[name],
                          '#define %s "%s"' % (name, val), text, count=1)
        if n != 1:
            sys.exit("ERROR: 写入 %s 失败（%s）" % (path, name))
    # 必须用 \n（C++ 源文件；Windows 文本模式会写成 \r\n）
    path.write_text(text, encoding="utf-8", newline="\n")


def check(m: dict) -> list[str]:
    d = derive(m)
    bad = []
    if m["SEEDRECOVER_VERSION"] != d["internal"]:
        bad.append("SEEDRECOVER_VERSION=%r != %r"
                   % (m["SEEDRECOVER_VERSION"], d["internal"]))
    if m["SEEDRECOVER_DISPLAY"] != d["display"]:
        bad.append("SEEDRECOVER_DISPLAY=%r != %r"
                   % (m["SEEDRECOVER_DISPLAY"], d["display"]))
    build = int(m["SEEDRECOVER_BUILD"])
    if build > 9999:
        bad.append("构建号必须在 0..9999（属性页四段与日志可读）")
    rc = int(m.get("SEEDRECOVER_RC", 0))
    if rc > 99:
        bad.append("RC 号必须在 0..99")
    if int(m["SEEDRECOVER_PATCH"]) < 0:
        bad.append("批次号不能为负")
    return bad


def main() -> None:
    ap = argparse.ArgumentParser(description="SeedRecover 版本号工具")
    ap.add_argument("--bump", action="store_true", help="构建号 +1")
    ap.add_argument("--release", action="store_true",
                    help="清 RC（显示内部四段，构建号不动）")
    ap.add_argument("--rc", type=int, metavar="N",
                    help="设置对外 RC 显示号（0 = 正式显示）")
    ap.add_argument("--patch", type=int, metavar="N",
                    help="开新批次：PATCH=N、BUILD=0、RC=0")
    ap.add_argument("--display", action="store_true", help="打印界面显示串")
    ap.add_argument("--filename", action="store_true", help="打印发布文件名")
    ap.add_argument("--check", action="store_true", help="只校验一致性")
    a = ap.parse_args()

    m = read_macros()
    if a.check:
        bad = check(m)
        if bad:
            sys.exit("ERROR: 版本字段不一致:\n  - " + "\n  - ".join(bad))
        print("OK %s (%s)" % (m["SEEDRECOVER_VERSION"], m["SEEDRECOVER_DISPLAY"]))
        return
    if a.display:
        print(derive(m)["display"])
        return
    if a.filename:
        print(derive(m)["filename"])
        return
    if a.patch is not None:
        if a.patch < 0:
            sys.exit("ERROR: 批次号不能为负")
        m["SEEDRECOVER_PATCH"] = a.patch
        m["SEEDRECOVER_BUILD"] = 0
        m["SEEDRECOVER_RC"] = 0
        write_macros(m)
        print(derive(m)["filename"])
        return
    if a.rc is not None:
        if a.rc < 0 or a.rc > 99:
            sys.exit("ERROR: RC 号必须在 0..99")
        m["SEEDRECOVER_RC"] = a.rc
        write_macros(m)
        print(derive(m)["filename"])
        return
    if a.release:
        m["SEEDRECOVER_RC"] = 0
        write_macros(m)
        print(derive(m)["filename"])
        return
    if a.bump:
        m["SEEDRECOVER_BUILD"] = int(m["SEEDRECOVER_BUILD"]) + 1
        write_macros(m)
        print(derive(m)["filename"])
        return

    bad = check(m)
    if bad:
        sys.exit("ERROR: 版本字段不一致:\n  - " + "\n  - ".join(bad))
    print(m["SEEDRECOVER_VERSION"])


if __name__ == "__main__":
    main()
