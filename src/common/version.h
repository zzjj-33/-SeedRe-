#pragma once
// SeedRecover 版本号 —— **唯一来源**（改这一个文件，下面各处自动跟随）：
//   • CLI `version` / `diag` 输出
//   • `_seedre*.log` 的 software_version 字段（src/boot/task.cpp）
//   • GUI 标题栏副标题（CTitleLabelUI 用 SEEDRECOVER_DISPLAY_W 初始化）
//   • dist/version.json（Makefile 调 tools/version.py 生成）
//   • 发布包文件名（tools/portable-pack.py 按渠道与发布号派生）
//   • 救援载荷自报版本 `<ESP>\EFI\SeedRecover\rescue-build.txt` / initramfs 内戳
//
// 规则（2026-11-18 用户改定，详见 docs/37-版本命名规范.md）：
//   1.0 线采用"内部构建号"：前三段为 1.0.<批次>，第四段 BUILD 每次出包 +1；
//   RC 期间对外显示 `1.0 RCn`（RC 号按批次，不随每次出包变），
//   文件名始终用内部四段（如 `芥子还原1.0.1.0.exe`），保证每次字节唯一；
//   正式版（RC=0）对外显示内部四段（当前 1.0.1.72），文件名仍带 BUILD
//   便于现场追溯。2026-12-09 用户定稿：界面正式版直接显示当前版本号。
//   RC 号与内部构建号各自独立：日志/救援戳/属性页用内部四段，界面用显示串。
//
// 衔接关系：0.9.x 历史不改；`1.0 beta.N` / `1.0 RC1–4` 与 `1.0.0.x` 是历史号，
// 不重打、不追认。版本判定按文件名与渠道字段，不靠数字大小猜。
#define SEEDRECOVER_MAJOR 1
#define SEEDRECOVER_MINOR 0
#define SEEDRECOVER_PATCH 1  // 批次：较大功能/修复批次递增；常规出包不动
// 第四位：构建号。**用户 2026-11-18 定稿：每次出包 +1**；RC 显示号不跟着变，
// 这样日志/属性页/文件名能区分"同一个 RC 里的第几个构建"。
#define SEEDRECOVER_BUILD 82
#define SEEDRECOVER_RC 0      // RC 显示号（0 = 正式显示）；对外 1.0.1.72

// 内部四段串（日志 / version.json / 救援载荷构建戳 / 文件名）
#define SEEDRECOVER_VERSION "1.0.1.82"
// 界面显示串（不带文件名；文件名见上）
#define SEEDRECOVER_DISPLAY "1.0.1.82"

// 宽串形态：把窄串字面量加上 L 前缀（两级宏，避免 ## 阻止展开）。
#define SEEDRECOVER_WIDEN2(x) L##x
#define SEEDRECOVER_WIDEN(x) SEEDRECOVER_WIDEN2(x)
#define SEEDRECOVER_VERSION_W SEEDRECOVER_WIDEN(SEEDRECOVER_VERSION)
#define SEEDRECOVER_DISPLAY_W SEEDRECOVER_WIDEN(SEEDRECOVER_DISPLAY)
#define SEEDRECOVER_CONTRACT_VERSION 1
// CLI 自检输出里的程序内名（ASCII，不含渠道/版本）。
#define SEEDRECOVER_NAME "SeedRecover"
// ── VERSIONINFO（exe 属性「详细信息」）用的品牌字段 ────────────────
// 只在这里写一份：tools/gen-versioninfo.py 生成 .rc 时从这里读，
// 公司名/版权沿用仓库 LICENSE（作者 DreamGrain，MIT），不要另编。
#define SEEDRECOVER_PRODUCT   "芥子还原"
// 标题旁朱红印章内的固定单字（品牌印记，不随界面语言翻译）
#define SEEDRECOVER_SEAL      L"归"
#define SEEDRECOVER_COMPANY   "DreamGrain"
#define SEEDRECOVER_COPYRIGHT "Copyright (c) 2026 DreamGrain. MIT License"
