#!/usr/bin/env python3
"""version.py 的单元测试（零依赖）。跑法：python tests/test_version.py

命名规范（2026-11-18 用户改定，docs/37）：
  1.0 线内部四段 = 主.次.批次.构建号
  RC 期间显示 1.0 RCN；文件名始终用内部四段（如 芥子还原1.0.1.0.exe）
  正式显示内部四段（当前 1.0.1.68）；构建号每次出包 +1，RC 号按批次由人指定
"""
import importlib.util
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
_spec = importlib.util.spec_from_file_location("zjversion", ROOT / "tools" / "version.py")
v = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(v)

_checks = 0
_fails = 0


def check(cond, msg):
    global _checks, _fails
    _checks += 1
    if not cond:
        _fails += 1
        print("  [FAIL] " + msg)


def eq(a, b, msg):
    check(a == b, "%s -> %r != %r" % (msg, a, b))


def macros(major, minor, patch, build, rc=0):
    return {
        "SEEDRECOVER_MAJOR": major,
        "SEEDRECOVER_MINOR": minor,
        "SEEDRECOVER_PATCH": patch,
        "SEEDRECOVER_BUILD": build,
        "SEEDRECOVER_RC": rc,
        "SEEDRECOVER_VERSION": "%d.%d.%d.%d" % (major, minor, patch, build),
        "SEEDRECOVER_DISPLAY": "",
    }


# ---- 派生规则 ----
# 当前交付：1.0.1.0 / 1.0 RC5 / 芥子还原1.0.1.0.exe
d = v.derive(macros(1, 0, 1, 0, rc=5))
eq(d["internal"], "1.0.1.0", "RC5 internal")
eq(d["display"], "1.0 RC5", "RC5 display")
eq(d["filename"], "芥子还原1.0.1.0.exe", "RC5 filename")

# 同一 RC 里每出一次包：构建号 +1，显示号不变，文件名唯一
d = v.derive(macros(1, 0, 1, 1, rc=5))
eq(d["internal"], "1.0.1.1", "next build internal")
eq(d["display"], "1.0 RC5", "next build keeps RC5")
eq(d["filename"], "芥子还原1.0.1.1.exe", "next build filename")

# 正式显示：RC=0 → 内部四段，文件名仍带构建号（现场可追溯）
d = v.derive(macros(1, 0, 1, 0, rc=0))
eq(d["internal"], "1.0.1.0", "release internal")
eq(d["display"], "1.0.1.0", "release display")
eq(d["filename"], "芥子还原1.0.1.0.exe", "release filename")

# 新批次：PATCH 递增、构建号归零
d = v.derive(macros(1, 0, 2, 0, rc=0))
eq(d["internal"], "1.0.2.0", "next batch internal")
eq(d["display"], "1.0.2.0", "next batch display")
eq(d["filename"], "芥子还原1.0.2.0.exe", "next batch filename")

# 构建号不改变显示（RC 号只按批次变）
eq(v.derive(macros(1, 0, 1, 9, rc=5))["display"], "1.0 RC5",
   "build must not bump RC")
eq(v.derive(macros(1, 0, 1, 9, rc=0))["display"], "1.0.1.9",
   "build is part of release display")

# ---- 一致性校验 ----
good = macros(1, 0, 1, 0, rc=5)
good["SEEDRECOVER_VERSION"] = "1.0.1.0"
good["SEEDRECOVER_DISPLAY"] = "1.0 RC5"
eq(v.check(good), [], "current version passes check")

bad = dict(good)
bad["SEEDRECOVER_DISPLAY"] = "1.0 RC4"
check(len(v.check(bad)) > 0, "display mismatch must fail")

bad = dict(good)
bad["SEEDRECOVER_BUILD"] = 10000
bad["SEEDRECOVER_VERSION"] = "1.0.1.10000"
check(len(v.check(bad)) > 0, "build > 9999 must fail")

bad = dict(good)
bad["SEEDRECOVER_RC"] = 100
check(len(v.check(bad)) > 0, "rc > 99 must fail")

# ---- 读写往返（临时文件）----
with tempfile.TemporaryDirectory() as td:
    p = Path(td) / "version.h"
    p.write_text(
        "#pragma once\n"
        "#define SEEDRECOVER_MAJOR 1\n"
        "#define SEEDRECOVER_MINOR 0\n"
        "#define SEEDRECOVER_PATCH 1\n"
        "#define SEEDRECOVER_BUILD 0\n"
        "#define SEEDRECOVER_RC 5\n"
        '#define SEEDRECOVER_VERSION "1.0.1.0"\n'
        '#define SEEDRECOVER_DISPLAY "1.0 RC5"\n',
        encoding="utf-8", newline="\n")
    m = v.read_macros(p)
    eq(m["SEEDRECOVER_BUILD"], 0, "read_macros build")
    m["SEEDRECOVER_BUILD"] = 1
    v.write_macros(m, p)
    m2 = v.read_macros(p)
    eq(m2["SEEDRECOVER_BUILD"], 1, "write_macros round-trip build")
    eq(m2["SEEDRECOVER_VERSION"], "1.0.1.1", "write_macros syncs internal")
    eq(m2["SEEDRECOVER_DISPLAY"], "1.0 RC5", "write_macros keeps RC display")
    raw = p.read_bytes()
    check(b"\r\n" not in raw, "version.h must not be written as CRLF")

print("%d checks, %d failures" % (_checks, _fails))
sys.exit(1 if _fails else 0)
