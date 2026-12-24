#!/usr/bin/env python3
"""check-docs.py — 一致性校验（接进 `make check`）。只读不改，不一致即退出码 1。

借自 DreamGrain 的"开工核指针"思路（AGENTS §17）：把**机器可校验**的约定钉死，
避免"改了 A 忘了同步 B"这类静默漂移。检查项：
  1) src/common/version.h 的版本号是合法 SemVer；
  2) SEEDRECOVER_CONTRACT_VERSION 与 AGENTS.md / docs 里写的 contract_version 一致；
     ⚠️ 写文档时**别把举例写成 `contract_version=<数字>`** —— 检查项 2 会把它当成"声明"，
     与该处真实契约号不符即 FAIL。举例请写"把值写成 2"这种不带 `=` 的措辞。
  3) 救援脚本 `get_task <键>` 读的每个键，Windows 侧（src/boot/task.cpp）都有写
     —— 跨层契约（AGENTS §5）的两端字段对齐；
  4) dist/version.json（若存在）与 version.h 一致；
  5) 救援层握手常量 ZJ_CONTRACT（zjrestore-lite.sh）与 SEEDRECOVER_CONTRACT_VERSION 一致
     —— 契约升版只改一头 = 还原被 fail-fast 拦住（PIT-085 P2）。
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
VERSION_H = ROOT / "src" / "common" / "version.h"
TASK_CPP = ROOT / "src" / "boot" / "task.cpp"
RESCUE = [ROOT / "bootfiles" / "zjrestore-lite.sh",
          ROOT / "bootfiles" / "alpine" / "init"]
DOCS_CONTRACT = [ROOT / "AGENTS.md", ROOT / "docs" / "04-跨层契约.md",
                  ROOT / "docs" / "25-PIT坑位册.md"]

fails = []
# dist/version.json 是**构建产物**（`make package` 才刷新）；`make check` 可能跑在打包之前，
# 所以默认只**警告**；`--strict-dist` 时才当失败（`make package` 末尾用严格模式再核一次）。
strict_dist = "--strict-dist" in sys.argv


def read(p):
    return p.read_text(encoding="utf-8", errors="replace")


# 版本串形态（2026-11-07 定稿，见 docs/37-版本命名规范.md）：
#   `1.0.0.N`（beta 渠道，beta 号在第四段）/ `1.0.0.0`（正式）/ `1.0.1.0`（正式之后）
#   ⚠️ 允许第四段：EXE 的 FILEVERSION 是四段；旧式 `1.0.0-beta.1` 已废弃。
def check_version(v):
    if not re.fullmatch(r"\d+\.\d+\.\d+(?:\.\d+)?", v):
        fails.append("version.h 版本号不是 三段/四段十进制: %r" % v)


# 2026-11-18：AGENTS 清理完成（固定命令清单保留，过时/低价值内容已删），
# 恢复分层规则原门禁：目标 25–35KB、硬上限 35,000 字节（见 AGENTS §13.2）。
AGENTS_SIZE_LIMIT = 35000


def check_navigation():
    """Check the maintained index, not archived evidence or actual bootability."""
    errors = []
    index = ROOT / "docs" / "README.md"
    agents = ROOT / "AGENTS.md"
    mapping = ROOT / "docs" / "44-铁律与门禁覆盖.md"
    assets = ROOT / "docs" / "45-外部资产复核记录.md"
    for path in (index, agents, mapping, assets):
        if not path.is_file():
            errors.append("缺分层入口: %s" % path.relative_to(ROOT))
    if errors:
        return errors
    if agents.stat().st_size > AGENTS_SIZE_LIMIT:
        errors.append("AGENTS.md 超过分层规则上限 %d 字节，资料请迁专题"
                      % AGENTS_SIZE_LIMIT)

    link = re.compile(r"\[[^\]\n]+\]\(([^)\n]+)\)")
    row = re.compile(r"^\| \[([^\]]+)\]\(([^)]+)\) \| ([^|]+) \| ([^|]+)\|$", re.M)
    entries = {}
    maintained = [agents, index, mapping, assets]
    categories = {"当前资料", "当前入口", "当前规范", "当前实施", "当前验收",
                  "历史背景", "历史证据", "历史调研", "历史封存", "历史方案", "历史依据",
                  "历史基线", "设计参考", "重定向"}
    for label, target, category, explanation in row.findall(read(index)):
        category = category.strip()
        if category not in categories:
            errors.append("未知文档类别，不能用于跳过当前链接检查: %s" % category)
        path = (index.parent / target.split("#", 1)[0]).resolve()
        if not path.is_relative_to((ROOT / "docs").resolve()) or not path.is_file():
            errors.append("文档索引失联/越界: %s" % target)
            continue
        if label != path.name or path.name in entries:
            errors.append("文档索引文件名或重复登记异常: %s" % label)
        entries[path.name] = category
        if category.startswith("当前") or category == "重定向":
            maintained.append(path)
    top = {p.name for p in (ROOT / "docs").glob("*.md") if p.name != "README.md"}
    for name in sorted(top - entries.keys()):
        errors.append("文档未登记类别/用途: %s" % name)

    for path in dict.fromkeys(maintained):
        # Ignore literal examples in fenced code. Historical documents may refer
        # to deliberately removed artifacts; they are not current instructions.
        prose = re.sub(r"(?ms)^(```|~~~)[^\n]*\n.*?^\1[^\n]*$", "", read(path))
        for target in link.findall(prose):
            target = target.strip().strip("<>")
            if re.match(r"(?:https?://|mailto:|[A-Za-z]:[/\\])", target) or target.startswith("#"):
                continue  # external sources / explicitly named delivered artifacts
            rel = target.split("#", 1)[0]
            destination = (path.parent / rel).resolve()
            if not destination.is_relative_to(ROOT.resolve()) or not destination.exists():
                errors.append("当前文档链接失联/越界: %s -> %s" % (path.relative_to(ROOT), target))

    rules = read(agents).split("### 13.1", 1)
    if len(rules) != 2 or "docs/44" not in rules[1].split("### 13.2", 1)[0]:
        errors.append("AGENTS §13.1 缺少 docs/44 指针")
    # 2026-11-18：活跃 PIT 的唯一清单移到 docs/44，避免 AGENTS 与覆盖表两处重复；
    # 这里校验清单非空/无重复，且每个编号在 PIT 正文里存在。
    mapped = re.findall(r"^\| \[PIT-(\d+)\]", read(mapping), re.M)
    for number, target in re.findall(r"^\| \[PIT-(\d+)\]\(([^)]+)\)", read(mapping), re.M):
        if target != "25-PIT坑位册.md#pit-" + number:
            errors.append("门禁映射PIT锚点不对应: PIT-%s -> %s" % (number, target))
    if not mapped or len(mapped) != len(set(mapped)):
        errors.append("docs/44 活跃PIT表为空或重复")
    pit_text = read(ROOT / "docs" / "25-PIT坑位册.md")
    for number in set(mapped):
        if not re.search(r"^### PIT-%s\b" % number, pit_text, re.M):
            errors.append("活跃PIT正文失联: PIT-%s" % number)
    return errors


def main():
    vh = read(VERSION_H)
    m = re.search(r'SEEDRECOVER_VERSION\s+"([^"]+)"', vh)
    if not m:
        fails.append("version.h 里找不到 SEEDRECOVER_VERSION")
        return report()
    ver = m.group(1)
    check_version(ver)

    m = re.search(r"SEEDRECOVER_CONTRACT_VERSION\s+(\d+)", vh)
    if not m:
        fails.append("version.h 里找不到 SEEDRECOVER_CONTRACT_VERSION")
        return report()
    cver = int(m.group(1))

    # 2) contract_version 指针一致
    for p in DOCS_CONTRACT:
        if not p.exists():
            fails.append("缺文档: %s" % p.relative_to(ROOT))
            continue
        for mm in re.finditer(r"contract_version\s*=\s*(\d+)", read(p), re.I):
            if int(mm.group(1)) != cver:
                fails.append("%s: contract_version=%s 与 version.h 的 %d 不一致"
                             % (p.relative_to(ROOT), mm.group(1), cver))

    # 3) 契约键：救援脚本读的 ⊆ Windows 侧写的
    written = set()
    if TASK_CPP.exists():
        # 提取格式串里的 "key=" 键名（BuildTaskConf / BuildRestoreLogText）
        written = set(re.findall(r'"([a-z_]+)=', read(TASK_CPP)))
    if not written:
        fails.append("没能从 task.cpp 提取到契约键（格式串变了吗？）")
    read_keys = set()
    for p in RESCUE:
        if p.exists():
            read_keys |= set(re.findall(r"get_task\s+([a-z_]+)", read(p)))
    missing = sorted(read_keys - written)
    if missing:
        fails.append("救援脚本读了 Windows 侧没写的键: %s" % ", ".join(missing))

    # 4) dist/version.json 与 version.h 一致（默认只警告，见上；--strict-dist 当失败）
    vj = ROOT / "dist" / "version.json"
    if vj.exists():
        mm = re.search(r'"version"\s*:\s*"([^"]+)"', read(vj))
        if mm and mm.group(1) != ver:
            msg = ("dist/version.json=%s 与 version.h=%s 不一致（未重新 make package？）"
                   % (mm.group(1), ver))
            if strict_dist:
                fails.append(msg)
            else:
                print("  WARN: " + msg)

    print("OK  version=%s contract_version=%d 契约键 %d 个（救援读 %d 个）"
          % (ver, cver, len(written), len(read_keys)))
    # 5) 救援层握手常量与 version.h 一致（PIT-085 P2）
    for p in RESCUE:
        if not p.exists():
            continue
        mm = re.search(r"ZJ_CONTRACT\s*=\s*(\d+)", read(p))
        if mm and int(mm.group(1)) != cver:
            fails.append("%s: ZJ_CONTRACT=%s 与 version.h 的 %d 不一致（只改了一头？）"
                         % (p.relative_to(ROOT), mm.group(1), cver))
    # 6) Layered documentation: keep the old contract checks above intact.
    # Size/index/link/mapping checks are maintenance evidence, not boot tests.
    fails.extend(check_navigation())
    return report()


def report():
    if fails:
        print("check-docs: FAIL")
        for f in fails:
            print("  - " + f)
        return 1
    print("check-docs: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
