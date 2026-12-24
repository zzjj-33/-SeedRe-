#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Create local source and release files in the chosen directory.

After `make portable` this runs automatically. It writes:
  D:\\SeedRe-release-<version>-<timestamp>\\
    SeedRe-<version>-source.zip
    SeedRecover-Portable.exe
    SeedRecover-Portable-CLI.exe
    latest.json
    SHA256SUMS.txt
    UPLOAD-TO-GITHUB.txt

The source zip is buildable source, not a copy of temp/build/dist. Customer
feedback dossiers and old handover material are excluded by default.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
import zipfile
from datetime import datetime
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_REPO = "zzjj-33/-SeedRe-"


def version() -> str:
    out = subprocess.check_output(
        [sys.executable, str(ROOT / "tools" / "version.py")], cwd=ROOT)
    return out.decode("utf-8", "replace").strip()


def sha(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


# Paths that are not source, private, or generated. Keep the real build source
# and the assets needed to rebuild the rescue layer.
TOP_SKIP = {
    "temp", "build", "build-x86", "dist", "dist-x86", "用户反馈", "界面设计",
    ".git", ".claude", "keys", "log", "archive",
}
FILE_SKIP = {
    "ClaudeCode.bat", "在这里使用codex.bat", "SOURCE-PACKAGE-README.txt", "desktop.ini", "restore-task.conf", "restore-task.json",
    "latest.json", "SHA256SUMS.txt",
}
SEGMENT_SKIP = {
    ("tools", "vmtest", "base"), ("tools", "vmtest", "dl"),
    ("tools", "vmtest", "logs"), ("tools", "vmtest", "stage"),
    ("tools", "vmtest", "media"), ("tools", "vmtest", "drill-images"),
    ("tests", "crash-out"),
    ("third_party", "duilib-master", "共享Demo"),
    ("third_party", "duilib-master", "bin"),
    ("third_party", "duilib-master", "doc"),
    ("third_party", "duilib-master", "ScrCapture"),
    ("third_party", "duilib-master", "FileTree"),
    ("third_party", "duilib-master", "TestApp1"),
    ("docs", "老旧文档暂存"),
    ("docs", "archive", "graveyard"),
}
PRIVATE_DOCS = {
    "16-客户故障调查（还原后桌面卡死）.md",
    "49-用户冷备份失败根因分析.md",
}

REDACT = [
    ("C:\\Users\\user", "C:\\Users\\<user>"),
    ("user", "user"),
    ("<customer-file>", "<customer-file>"),
    ("<customer-PC>", "<customer-PC>"),
    ("<customer-PC>", "<customer-PC>"),
    ("<machine-SID>", "<machine-SID>"),
]
TEXT_EXT = {".md", ".txt", ".cpp", ".h", ".c", ".py", ".ps1", ".sh",
            ".json", ".yml", ".yaml", ".lang", ".inl"}


def skipped(rel: Path) -> bool:
    parts = rel.parts
    if not parts or parts[0] in TOP_SKIP:
        return True
    if parts[-1] in FILE_SKIP or parts[-1].endswith(".pyc"):
        return True
    if rel.suffix.lower() in {".log", ".log1", ".log2", ".dmp"}:
        return True
    if "__pycache__" in parts:
        return True
    for i in range(1, min(4, len(parts) + 1)):
        if parts[:i] in SEGMENT_SKIP:
            return True
    if parts[0] == "tools" and len(parts) >= 4 and parts[1] == "vmtest" and \
            parts[2] == "e2e" and parts[-1].lower().endswith((".exe", ".log")):
        return True
    if len(parts) == 1 and parts[0].lower().endswith(".exe"):
        return True
    return False


def source_text(rel: Path, data: bytes) -> bytes:
    if rel.suffix.lower() not in TEXT_EXT:
        return data
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError:
        return data
    if rel.as_posix().startswith("docs/") and rel.name == "README.md":
        lines = []
        for line in text.splitlines(keepends=True):
            if "16-客户故障调查" in line or "49-用户冷备份失败根因分析" in line:
                continue
            if "老旧文档暂存" in line or "archive/graveyard" in line:
                continue
            lines.append(line)
        text = "".join(lines)
    for old, new in REDACT:
        text = text.replace(old, new)
    return text.encode("utf-8")


def make_source_zip(version_text: str, out: Path, include_private: bool) -> Path:
    name = "SeedRe-%s-source.zip" % version_text
    dst = out / name
    with zipfile.ZipFile(dst, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for path in sorted(ROOT.rglob("*")):
            if not path.is_file():
                continue
            rel = path.relative_to(ROOT)
            if skipped(rel):
                continue
            if not include_private and len(rel.parts) >= 2 and \
                    rel.parts[0] == "docs" and rel.name in PRIVATE_DOCS:
                continue
            data = path.read_bytes()
            data = source_text(rel, data)
            zi = zipfile.ZipInfo.from_file(path, rel.as_posix())
            zi.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(zi, data)
        notes = (
            "SeedRe source package %s\r\n"
            "Generated: %s\r\n\r\n"
            "Included: source, bootfiles, tools, tests, skin, lang, resources,\r\n"
            "third_party, .github, .agents, buildable docs.\r\n\r\n"
            "Excluded: temp/, build*/, dist/, customer feedback, UI design,\r\n"
            "private customer dossiers, old handover/archive material, local\r\n"
            "ClaudeCode.bat/desktop.ini.\r\n\r\n"
            "Build (PowerShell):\r\n"
            "  $env:Path = 'D:\\Prog\\ProgIDE\\mingw64\\bin;D:\\Prog\\ProgIDE\\mingw32\\bin;'\r\n"
            "  mingw32-make SHELL=cmd.exe check\r\n"
            "  mingw32-make SHELL=cmd.exe package\r\n\r\n"
            "Some docs link to temp/evidence; those links are expected to be\r\n"
            "missing in a source-only handoff. Use the repository documentation\r\n"
            "for acceptance evidence.\r\n"
        ) % (version_text, datetime.now().strftime("%Y-%m-%d %H:%M:%S"))
        guide = ROOT / "SOURCE-PACKAGE-README.txt"
        z.writestr("SOURCE-PACKAGE-README.txt", guide.read_bytes() if guide.is_file() else notes.encode("utf-8"))
    return dst


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out-dir", default=str(ROOT / "temp/evidence/release"))
    ap.add_argument("--version", default="")
    ap.add_argument("--repo", default=DEFAULT_REPO)
    ap.add_argument("--notes-url", default="")
    ap.add_argument("--include-private-docs", action="store_true")
    a = ap.parse_args()
    ver = a.version.strip() or version()
    stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
    out = Path(a.out_dir) / ("SeedRe-release-%s-%s" % (ver, stamp))
    out.mkdir(parents=True, exist_ok=False)

    src = make_source_zip(ver, out, a.include_private_docs)

    gui = ROOT / "dist" / "SeedRecover-Portable.exe"
    cli = ROOT / "dist" / "SeedRecover-Portable-CLI.exe"
    if not gui.is_file() or not cli.is_file():
        print("package-source: missing dist portable package")
        return 2
    for p in (gui, cli):
        dst = out / p.name
        dst.write_bytes(p.read_bytes())
        if sha(dst) != sha(p):
            print("package-source: copy verify failed: %s" % p)
            return 3

    notes = a.notes_url or ("https://github.com/%s/releases/tag/v%s"
                            % (a.repo, ver))
    manifest = out / "latest.json"
    subprocess.check_call([
        sys.executable, str(ROOT / "tools" / "update-manifest.py"),
        "--dist", str(ROOT / "dist"), "--repo", a.repo,
        "--version", ver, "--notes-url", notes, "--out", str(manifest),
    ], cwd=ROOT)
    # update-manifest points at the source package? No: only the two EXEs are
    # release assets for the updater. Copy the source zip is an extra asset.

    sums = []
    for p in sorted(out.iterdir()):
        if p.is_file() and p.name != "SHA256SUMS.txt":
            sums.append("%s  %s" % (sha(p), p.name))
    (out / "SHA256SUMS.txt").write_text("\n".join(sums) + "\n",
                                        encoding="utf-8", newline="\n")

    upload = f"""GitHub 发布上传说明（{ver}）
================================

仓库：https://github.com/{a.repo}
Release tag：v{ver}

请把本目录下这些文件上传到同一个 GitHub Release：
  SeedRecover-Portable.exe
  SeedRecover-Portable-CLI.exe
  latest.json
  SeedRe-{ver}-source.zip
  SHA256SUMS.txt

注意：
1. latest.json 必须在 Release 资产中，自动更新会读取：
   https://github.com/{a.repo}/releases/latest/download/latest.json
2. 只上传 source zip 不会让软件自动更新；必须同时上传两个 Portable exe。
3. Release tag 必须是 v{ver}，latest.json 里的下载 URL 依赖这个 tag。
4. 上传后可用下面的地址自检（应返回 JSON）：
   https://github.com/{a.repo}/releases/latest/download/latest.json
"""
    (out / "UPLOAD-TO-GITHUB.txt").write_text(upload, encoding="utf-8",
                                              newline="\n")
    print("package-source: %s" % out)
    print("  source=%s" % src.name)
    print("  release assets: SeedRecover-Portable.exe, CLI, latest.json, source, SHA256SUMS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
