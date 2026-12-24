# SeedRecover - MinGW 构建（无 CMake）
# 工具链：x64 = D:\Prog\ProgIDE\mingw64 (GCC 14.2.0, x86_64-w64-mingw32, UCRT)
#         x86 = D:\Prog\ProgIDE\mingw32 (GCC 14.2.0, i686-w64-mingw32,  UCRT)
# 用法（PowerShell）：
#   $env:Path = "D:\Prog\ProgIDE\mingw64\bin;" + $env:Path
#   mingw32-make -f Makefile package        # ★ 发布包：32 位通用启动器（根）+ x64/ + x86 兼容入口 + 共享资源
#   mingw32-make -f Makefile portable       # ★ 单文件包，输出到 dist 和 RELEASE_DIR
#   mingw32-make -f Makefile release        # ★ 上游版本递增流程，复编本向导版请用 build-wizard.ps1
#   mingw32-make -f Makefile all            # 仅 x64 真程序 → dist/x64
#   mingw32-make -f Makefile ARCH=x86 all   # 仅 x86 兼容程序 → dist/*_x86.exe
#   mingw32-make -f Makefile check          # 单元测试（纯逻辑，零依赖）
#   mingw32-make -f Makefile clean          # 清理（当前 ARCH）
#
# 架构设计（PIT-199 定稿）：根目录的 SeedRecover*.exe 是**32 位通用启动器**
# （launchers 目标，固定用 mingw32 编译）：64 位系统转发到 x64\ 下的真程序，
# 32 位系统转发到同目录 *_x86.exe。无 WOW64 的纯 x64 PE 须直接运行完整展开包
# 的 x64\ 主程序，不能先运行 x86 入口。**Linux 救援层固定 x86_64**
# （与宿主位数无关）。见 docs/08 §0。

ARCH ?= x64
MINGW32 ?= D:/Prog/ProgIDE/mingw32
MINGW64 ?= D:/Prog/ProgIDE/mingw64
ifeq ($(ARCH),x86)
  MINGW    = $(MINGW32)
  CXX      = $(MINGW)/bin/i686-w64-mingw32-g++
  CC       = $(MINGW)/bin/i686-w64-mingw32-gcc
  AR       = $(MINGW)/bin/ar.exe
  WINDRES  = $(MINGW64)/bin/windres.exe -F pe-i386
  OBJDIR   = build-x86
  # x86 是**32 位兼容入口**：产物带 _x86 后缀（根目录总入口是 32 位启动器，
  # 但启动器只转发，真正的兼容程序仍在这里）
  DISTDIR  = dist
  CLI_NAME = SeedRecover_x86.exe
  GUI_NAME = SeedRecoverUI_x86.exe
  CHECK_NAME = SeedRecoverCheck_x86.exe
  WIMLIB   = third_party/wimlib/x86
  UCRT     = third_party/ucrt/x86
else
  MINGW    = $(MINGW64)
  CXX      = $(MINGW)/bin/x86_64-w64-mingw32-g++
  CC       = $(MINGW)/bin/x86_64-w64-mingw32-gcc
  AR       = $(MINGW)/bin/ar.exe
  WINDRES  = $(MINGW)/bin/windres.exe
  OBJDIR   = build
  # x64 真程序放在 x64/；根目录 SeedRecover*.exe 是 32 位通用启动器（见 launchers）
  DISTDIR  = dist/x64
  CLI_NAME = SeedRecover.exe
  GUI_NAME = SeedRecoverUI.exe
  CHECK_NAME = SeedRecoverCheck.exe
  WIMLIB   = third_party/wimlib
  UCRT     = third_party/ucrt/x64
endif

# 32 位工具链的 libwinpthread-1.dll 只在 mingw32\bin 下。PATH 若把 mingw64\bin
# 放前面，32 位 cc1/cc1plus 会先加载到 x64 同名 DLL 然后**静默退出**（无错误
# 文本，仅 rc=1）；i686 windres 的 `gcc -E` 也会因此 preprocessing failed。
# 固定调用某一架构工具的配方先把该架构 bin 放到 PATH 最前，不依赖外部 PATH 顺序。
X86_PATH = set "PATH=$(subst /,\,$(MINGW32))\bin;%PATH%" &&
X64_PATH = set "PATH=$(subst /,\,$(MINGW64))\bin;%PATH%" &&

# 构建脚本用的 Python（PATH 上的 python 可能是 Microsoft Store 占位符，不可用）
PYTHON   ?= python
# 版本号唯一来源 = src/common/version.h（每批产品改动出包前 --bump；纯文档/纯测试不出包）
VERSION  := $(shell $(PYTHON) tools/version.py)
UPDATE_REPO ?= zzjj-33/-SeedRe-
RELEASE_DIR ?= temp/evidence/release

# ---- Windows 版本资源（VERSIONINFO）----------------------------------------
# 用户规格（2026-11-06）：右键 exe → 属性 → 详细信息 必须能读到
# 产品名（九转还原）/ 版本 / 公司（DreamGrain）/ 版权。
# 唯一来源仍是 src/common/version.h：tools/gen-versioninfo.py 从它读出版本串与
# SEEDRECOVER_PRODUCT/COMPANY/COPYRIGHT 生成 .rc（不在 .rc 里手写数字，避免漂移）；
# 再按架构用自己的 windres 编译，x64 / x86 的 .o 绝不混用。
# x86 资源固定用 x64 windres -F pe-i386：本工具链的 i686 windres 预处理失败。
# 单文件是「自建 stub + 追加载荷」（src/app/ops_selfpack.cpp）：先把 stub 字节原样
# 拷过去、再在末尾追加压缩载荷 —— stub 的 .rsrc 完好，顺序天然是"先加资源、后追载荷"。
VI_GEN      = $(PYTHON) tools/gen-versioninfo.py
VI_ARCH_DIR = $(OBJDIR)/versioninfo
VI_X86_DIR  = build/versioninfo
VI_X86_RES  = $(MINGW64)/bin/windres.exe -F pe-i386

VI_RC_GUI   = $(VI_ARCH_DIR)/SeedRecoverUI.rc
VI_RC_CLI   = $(VI_ARCH_DIR)/SeedRecover.rc
VI_RC_CHECK = $(VI_ARCH_DIR)/SeedRecoverCheck.rc
VI_RC_LUI     = $(VI_X86_DIR)/SeedRecoverLauncherUI.rc
VI_RC_LCLI    = $(VI_X86_DIR)/SeedRecoverLauncherCLI.rc
VI_RC_LCHECK  = $(VI_X86_DIR)/SeedRecoverLauncherCheck.rc
VI_RC_EA      = $(VI_X86_DIR)/zj-ea-apply.rc
VI_RC_BOOT    = $(VI_X86_DIR)/zj-restore-boot.rc
VI_RC_PSTUB     = $(VI_X86_DIR)/portable-stub.rc
VI_RC_PSTUB_GUI = $(VI_X86_DIR)/portable-stub-gui.rc

# 三个真程序按当前 ARCH 生成（OriginalFilename 随架构变：SeedRecoverUI_x86.exe 等）
$(VI_RC_GUI): src/common/version.h tools/gen-versioninfo.py
	$(VI_GEN) --out $@ --profile gui --original $(GUI_NAME)
$(VI_RC_CLI): src/common/version.h tools/gen-versioninfo.py
	$(VI_GEN) --out $@ --profile cli --original $(CLI_NAME)
$(VI_RC_CHECK): src/common/version.h tools/gen-versioninfo.py
	$(VI_GEN) --out $@ --profile check --original $(CHECK_NAME)

# 固定 x86 的辅助 exe（启动器 / EA 补写器 / 启动项清理 / 单文件 stub）
$(VI_RC_LUI): src/common/version.h tools/gen-versioninfo.py
	$(VI_GEN) --out $@ --profile launcher-ui --original SeedRecoverUI.exe
$(VI_RC_LCLI): src/common/version.h tools/gen-versioninfo.py
	$(VI_GEN) --out $@ --profile launcher-cli --original SeedRecover.exe
$(VI_RC_LCHECK): src/common/version.h tools/gen-versioninfo.py
	$(VI_GEN) --out $@ --profile launcher-check --original SeedRecoverCheck.exe
$(VI_RC_EA): src/common/version.h tools/gen-versioninfo.py
	$(VI_GEN) --out $@ --profile ea --original zj-ea-apply.exe
$(VI_RC_BOOT): src/common/version.h tools/gen-versioninfo.py
	$(VI_GEN) --out $@ --profile boot --original zj-restore-boot.exe
$(VI_RC_PSTUB): src/common/version.h tools/gen-versioninfo.py
	$(VI_GEN) --out $@ --profile pstub --original portable-stub.exe
$(VI_RC_PSTUB_GUI): src/common/version.h tools/gen-versioninfo.py
	$(VI_GEN) --out $@ --profile pstub-gui --original portable-stub-gui.exe

$(OBJDIR)/vi_gui.o: $(VI_RC_GUI)
	$(X64_PATH) $(WINDRES) -I . $< -o $@
$(OBJDIR)/vi_cli.o: $(VI_RC_CLI)
	$(X64_PATH) $(WINDRES) -I . $< -o $@
$(OBJDIR)/vi_check.o: $(VI_RC_CHECK)
	$(X64_PATH) $(WINDRES) -I . $< -o $@

$(VI_X86_DIR)/launcher_ui.o: $(VI_RC_LUI)
	$(X64_PATH) $(VI_X86_RES) -I . $< -o $@
$(VI_X86_DIR)/launcher_cli.o: $(VI_RC_LCLI)
	$(X64_PATH) $(VI_X86_RES) -I . $< -o $@
$(VI_X86_DIR)/launcher_check.o: $(VI_RC_LCHECK)
	$(X64_PATH) $(VI_X86_RES) -I . $< -o $@
$(VI_X86_DIR)/ea_apply.o: $(VI_RC_EA)
	$(X64_PATH) $(VI_X86_RES) -I . $< -o $@
$(VI_X86_DIR)/restore_boot.o: $(VI_RC_BOOT)
	$(X64_PATH) $(VI_X86_RES) -I . $< -o $@
$(VI_X86_DIR)/portable_stub.o: $(VI_RC_PSTUB)
	$(X64_PATH) $(VI_X86_RES) -I . $< -o $@
$(VI_X86_DIR)/portable_stub_gui.o: $(VI_RC_PSTUB_GUI)
	$(X64_PATH) $(VI_X86_RES) -I . $< -o $@

# ---- 告警策略 ---------------------------------------------------------------
# 自研代码一律 -Wall -Wextra 且 **-Werror**：告警即构建失败。禁止用 (void) 之类
# 强制消音；确实需要放宽的单条诊断用 -Wno-xxx 并在使用处写明原因。
# third_party 是 vendored 上游源码（不改），编译期用 -w、头文件用 -isystem 隔离，
# 免得第三方噪音（duilib 自身就有几百条）掩盖我们自己的告警。
WARN_FLAGS = -Wall -Wextra -Werror
CXXFLAGS = -O2 -std=c++17 $(WARN_FLAGS) -D_WIN32_WINNT=0x0601 -DUNICODE -D_UNICODE
INCLUDES = -isystem third_party/wimlib -Isrc
# -s = 链接时剥符号表：发布体积显著下降（实测 x64 CLI -838KB / GUI -1.1MB /
# EA 补写器 -495KB）；崩溃处理只用"模块+偏移"（PIT-084），不依赖符号表。
LDFLAGS  = -static -mconsole -s
LDLIBS   = -L$(WIMLIB) -l:libwim-15.dll -ladvapi32 -lole32 -loleaut32 -lwbemuuid -lshell32 -luuid -lgdi32 -lntdll -lversion -lbcrypt -lwinhttp

# ---- 应用模块静态库（CLI 与 GUI 共用，避免双份编译 ODR 问题） ----
APP_SRC = src/disk/disk.cpp src/disk/partinit.cpp src/disk/partinit_identity.cpp src/disk/partscript.cpp src/disk/mbrcode.cpp src/disk/iso9660.cpp src/disk/udf.cpp src/wim/wim.cpp src/wim/exclude.cpp \
      src/common/process.cpp src/common/logger.cpp src/common/progress.cpp \
      src/common/singleton.cpp src/common/sysinfo.cpp src/common/zip.cpp \
      src/common/selfarch.cpp src/common/crash.cpp src/common/vss.cpp src/common/vss_diag.cpp src/common/vss_wmi.cpp src/common/wait.cpp src/common/i18n.cpp src/common/crypt.cpp src/common/portable_cache.cpp src/common/update.cpp src/common/lzma_codec.cpp \
      src/common/relocate.cpp src/common/pathutil.cpp src/common/compname.cpp src/common/cpucap.cpp src/common/ea.cpp src/common/refscan.cpp src/common/bioskey.cpp src/boot/bcd.cpp src/boot/grub.cpp \
      src/boot/uefi.cpp src/boot/esp_identity.cpp src/boot/rescue_guard.cpp src/boot/bcd_parse.cpp src/boot/bootpath.cpp src/boot/bootself.cpp src/boot/task.cpp src/boot/bootfix.cpp \
      src/app/safety.cpp src/app/advice.cpp \
      src/app/shortcut.cpp src/app/ops_util.cpp src/app/ops_format.cpp src/app/ops_preserve.cpp src/app/ops_boot.cpp src/app/ops_selfpack.cpp src/app/ops_space.cpp src/app/ops_inplace.cpp src/app/ops_backup.cpp src/app/ops_returnold.cpp src/app/ops_staged.cpp src/app/ops_staged_menu.cpp src/app/imgsrc.cpp src/app/selfdiag.cpp src/app/selfdiag_cleanup.cpp src/app/universal.cpp src/app/request_precheck.cpp \
      src/app/swapleft.cpp src/app/old_system.cpp src/app/pending_task.cpp src/app/staged_identity.cpp src/app/menu_remove.cpp src/app/ui_text.cpp \
      src/app/ops_iso.cpp src/app/ops_iso_probe.cpp
APP_OBJS = $(patsubst src/%.cpp,$(OBJDIR)/app/%.o,$(APP_SRC))
APP_LIB  = $(OBJDIR)/libapp.a

# Public-domain SDK compiled as C, unmodified; wrappers retain project Werror.
LZMA_NAMES = LzmaEnc LzmaDec LzFind CpuArch
LZMA_OBJS = $(addprefix $(OBJDIR)/lzma/,$(addsuffix .o,$(LZMA_NAMES)))
LZMA32_OBJS = $(addprefix build-x86/lzma/,$(addsuffix .o,$(LZMA_NAMES)))
LZMA_FLAGS = -O2 -std=c11 -Wall -Wextra -D_WIN32_WINNT=0x0601 -DZ7_ST -DZ7_LZMA_SIZE_OPT
build/lzma/%.o: third_party/lzma-sdk/C/%.c
	@if not exist build\lzma mkdir build\lzma
	$(MINGW64)/bin/x86_64-w64-mingw32-gcc $(LZMA_FLAGS) -MMD -MP -c $< -o $@
build-x86/lzma/%.o: third_party/lzma-sdk/C/%.c
	@if not exist build-x86\lzma mkdir build-x86\lzma
	$(X86_PATH) $(MINGW32)/bin/i686-w64-mingw32-gcc $(LZMA_FLAGS) -MMD -MP -c $< -o $@
-include $(LZMA_OBJS:.o=.d) $(LZMA32_OBJS:.o=.d)

# ---- CLI（console） ----
CLI_MAIN = src/cli/main.cpp
CLI_OUT = $(DISTDIR)/$(CLI_NAME)
# CLI 的清单是 **asInvoker + 运行期按需提权**（PIT-200；与 GUI 的
# requireAdministrator 不同，别再写成提权清单）。
CLI_RC     = src/cli/SeedRecover.rc
CLI_RC_OBJ = $(OBJDIR)/SeedRecover_rc.o

# ---- 独立镜像检查程序（需求 2，2026-10-27）----
# 只读检查（快检 + 列子镜像 + 可选全量校验），**不需要管理员** → 不嵌提权清单，
# 也不装崩溃处理器/不自举位数（根目录 SeedRecoverCheck.exe 是 x64 启动器）。
CHECK_MAIN = src/tools/wimcheck_main.cpp
CHECK_OUT  = $(DISTDIR)/$(CHECK_NAME)

# Single-file update helper. x86 so it also runs on 32-bit Win7 and can be
# launched by RunOnce without depending on the extracted app's DLLs.
UPDATER_SRC = src/tools/updater_main.cpp
UPDATER_OUT = dist/SeedRecoverUpdater.exe
updater: $(UPDATER_OUT)
$(UPDATER_OUT): $(UPDATER_SRC) src/common/version.h | $(DISTDIR)
	$(X86_PATH) $(MINGW32)/bin/i686-w64-mingw32-g++ -O2 -std=c++17 $(WARN_FLAGS) -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0601 $< -o $@ -static -mwindows -municode -s -lbcrypt -ladvapi32 -lshell32

# ---- Duilib 静态库（经典 Duilib，MIT；见 AGENTS.md PIT-012；源清单 build/duilib.mk 自动生成） ----
DUI_ROOT  = third_party/duilib-master/DuiLib
# 第三方（vendored，MIT）：**不加 -Wall/-Wextra/-Werror**，并且显式 -w 关掉告警 ——
# 上游源码我们一个字节都不改，它自带几百条历史告警，留着只会淹没自研代码的问题。
DUI_FLAGS = -std=c++17 -O1 -fpermissive -w -DUNICODE -D_UNICODE -DWIN32 -D_WIN32_WINNT=0x0601 -D_stdcall=__stdcall -DUILIB_STATIC -isystem $(DUI_ROOT) -isystem $(DUI_ROOT)/Control -isystem $(DUI_ROOT)/Core -isystem $(DUI_ROOT)/Layout -isystem $(DUI_ROOT)/Utils
CXX_DUI = $(CXX) $(DUI_FLAGS)
CC_DUI  = $(CC) -O1 -w -DUNICODE -D_UNICODE -DWIN32 -D_WIN32_WINNT=0x0601 -D_stdcall=__stdcall -DUILIB_STATIC -isystem $(DUI_ROOT)
DUI_LIB = $(OBJDIR)/libduilib.a
# Keep the manifest in the source tree. The upstream source zip excludes build/.
include tools/duilib.mk

# ---- GUI（windows，经典 Duilib） ----
GUI_SRC = src/gui/main_win.cpp src/gui/main_form.cpp src/gui/main_form_notice.cpp src/gui/main_form_bootmenu.cpp src/gui/main_form_tools.cpp src/gui/main_form_image.cpp src/gui/main_form_restore.cpp src/gui/main_form_backup.cpp src/gui/main_form_ui.cpp src/gui/main_form_update.cpp src/gui/ui_skin.cpp src/gui/wizard_paint.cpp src/gui/wizard_view.cpp src/gui/ui_foreground.cpp src/gui/instance_dlg.cpp src/gui/confirm_dlg.cpp src/gui/passwd_dlg.cpp src/gui/imgsearch.cpp src/gui/initdisk_dlg.cpp src/gui/iso_progress_dlg.cpp
GUI_OUT = $(DISTDIR)/$(GUI_NAME)
GUI_INCLUDES = -Isrc -isystem $(DUI_ROOT) -isystem $(DUI_ROOT)/Control -isystem $(DUI_ROOT)/Core -isystem $(DUI_ROOT)/Layout -isystem $(DUI_ROOT)/Utils
# duilib 头文件对 ISO 一致性要求宽松，故保留 -fpermissive（仅作用于 include 链里的
# 第三方头；它不抑制任何告警，自研 GUI 代码仍走 -Wall -Wextra -Werror，告警即失败）。
GUI_FLAGS = -std=c++17 -O1 -fpermissive $(WARN_FLAGS) -DUNICODE -D_UNICODE -DWIN32 -D_WIN32_WINNT=0x0601 -D_stdcall=__stdcall -DUILIB_STATIC
GUI_LDLIBS = -lgdi32 -lcomctl32 -limm32 -lole32 -loleaut32 -lwbemuuid -luuid -lmsimg32 -lshlwapi -luxtheme -ldwmapi -lwinmm -lgdiplus -ladvapi32 -lshell32 -lntdll -lversion -lversion -lbcrypt -lwinhttp

# ---- 提权清单（requireAdministrator）：windres 编成 .o 再链入 ----
# 备份/还原核心功能（枚举分区、写 BCD/引导、wimlib 挂载）全需管理员权限，
# 故让 exe 启动即请求提权：双击时由加载器弹一次 UAC，无需「右键→以管理员身份运行」。
# manifest 方式不改变工作目录（不像 ShellExecute runas 重启进程会把 CWD 变成
# System32），因此 skin\ 与 libwim-15.dll 的相对定位不受影响。
# 注意：32 位程序在 64 位系统上会**自举成 x64\同名**（selfarch.cpp）—— 父进程已提权，
# CreateProcess 子进程（也是 requireAdministrator）不会再弹第二次 UAC（PIT-082）。
GUI_RC     = src/gui/SeedRecoverUI.rc
# 输出到 $(OBJDIR) 根（该目录必然已存在——build/duilib.mk 就在里面并被 include），
# 这样规则里不需要 mkdir，也就不依赖 shell 是 cmd 还是 sh（既有规则里的
# "if not exist ..." 是 cmd 语法，在 sh 下会语法错误，别再仿写）。
GUI_RC_OBJ = $(OBJDIR)/SeedRecoverUI_rc.o

# 词库：AppDir() 从 <root>\lang\ 读取；all 也暂存，保证 make all + smoke-cli 在干净检出上可跑
all: cli gui wimcheck
	@copy /Y $(subst /,\,$(WIMLIB))\libwim-15.dll $(subst /,\,$(DISTDIR))\ >nul
	@if exist $(subst /,\,$(UCRT))\*.dll copy /Y $(subst /,\,$(UCRT))\*.dll $(subst /,\,$(DISTDIR))\ >nul
	@if not exist dist\lang mkdir dist\lang
	@copy /Y lang\*.lang dist\lang\ >nul
	@if not exist $(subst /,\,$(DISTDIR))\lang mkdir $(subst /,\,$(DISTDIR))\lang
	@copy /Y lang\*.lang $(subst /,\,$(DISTDIR))\lang\ >nul
cli: $(CLI_OUT)
wimcheck: $(CHECK_OUT)

# 独立输出目录（cmd 的 mkdir 会自动建中间目录，故 dist\x64 可直接建）
$(OBJDIR):
	@if not exist $(subst /,\,$(OBJDIR)) mkdir $(subst /,\,$(OBJDIR))

$(DISTDIR):
	@if not exist $(subst /,\,$(DISTDIR)) mkdir $(subst /,\,$(DISTDIR))

$(OBJDIR)/app/%.o: src/%.cpp
	@if not exist $(subst /,\,$(OBJDIR))\app\$(subst /,\,$(dir $*)) mkdir $(subst /,\,$(OBJDIR))\app\$(subst /,\,$(dir $*))
	$(CXX) $(CXXFLAGS) $(INCLUDES) -MMD -MP -c $< -o $@

# 头文件依赖（-MMD 生成的 .d）：改了 src/common/version.h 等头文件后能自动重编
# 受影响的对象，否则「改了版本号、编译出来还是旧号」（版本号规则的隐形坑）。
-include $(APP_OBJS:.o=.d)

# 阶段 2 拆分修复：`ar rcs` 只会「添加/替换」成员，**不会删除**已从源清单移除的
# 旧目标文件（如拆除 ops.cpp 后残留的 ops.o）。残留成员会把旧符号带进链接，
# 轻则掩盖重复定义、重则引用已删除的函数导致 undefined reference。
# 因此每次建库前先删掉归档，保证 libapp.a 与当前源清单严格一致。
$(APP_LIB): $(APP_OBJS) $(LZMA_OBJS)
	@if exist $(subst /,\,$@) del /Q $(subst /,\,$@)
	$(AR) rcs $@ $(APP_OBJS) $(LZMA_OBJS)

$(CLI_RC_OBJ): $(CLI_RC) src/cli/SeedRecover.manifest resources/SeedRecover.ico | $(OBJDIR)
	$(WINDRES) -I src/cli -I resources $< -o $@

$(CLI_OUT): $(CLI_MAIN) $(CLI_RC_OBJ) $(OBJDIR)/vi_cli.o $(APP_LIB) $(WIMLIB)/libwim-15.dll src/common/version.h | $(DISTDIR)
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(CLI_MAIN) $(CLI_RC_OBJ) $(OBJDIR)/vi_cli.o $(APP_LIB) -o $(CLI_OUT) $(LDFLAGS) $(LDLIBS)

# 镜像检查程序：console、无提权清单（不要求管理员）、-lcomdlg32（多选打开框）。
# 带 VERSIONINFO（右键属性要能看到版本号）。
$(CHECK_OUT): $(CHECK_MAIN) $(OBJDIR)/vi_check.o $(APP_LIB) $(WIMLIB)/libwim-15.dll src/common/version.h | $(DISTDIR)
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(CHECK_MAIN) $(OBJDIR)/vi_check.o $(APP_LIB) -o $(CHECK_OUT) $(LDFLAGS) $(LDLIBS) -lcomdlg32

$(OBJDIR)/duilib:
	@if not exist $(subst /,\,$(OBJDIR))\duilib mkdir $(subst /,\,$(OBJDIR))\duilib

$(DUI_OBJS): | $(OBJDIR)/duilib

$(DUI_LIB): $(DUI_OBJS)
	$(AR) rcs $@ $(DUI_OBJS)

gui: $(DUI_LIB) $(APP_LIB) $(GUI_OUT) dist-skin

# GUI 从 AppDir()\skin 读皮肤；dist\x64\SeedRecoverUI.exe 的 AppDir 是 dist，
# 所以构建 GUI 后必须把 skin 同步到 dist\skin，否则源码改了皮肤、实际运行的
# 还是上一次 package 留下的旧 XML（2026-12-02 用户现场踩到）。
dist-skin:
	@if not exist dist\skin mkdir dist\skin
	@copy /Y skin\main.xml dist\skin\ >nul
	@copy /Y skin\main-chrome.png dist\skin\ >nul
	@copy /Y skin\title-logo.png dist\skin\ >nul
	@copy /Y skin\top-100.png dist\skin\ >nul
	@copy /Y skin\top-200.png dist\skin\ >nul
	@copy /Y skin\top-fixed-100.png dist\skin\ >nul
	@copy /Y skin\top-fixed-200.png dist\skin\ >nul
	@copy /Y skin\top-band.png dist\skin\ >nul
	@copy /Y skin\bottom-band.png dist\skin\ >nul
	@copy /Y skin\instance.xml dist\skin\ >nul
	@copy /Y skin\confirm.xml dist\skin\ >nul
	@copy /Y skin\passwd.xml dist\skin\ >nul

$(GUI_RC_OBJ): $(GUI_RC) src/gui/SeedRecoverUI.manifest resources/SeedRecover.ico | $(OBJDIR)
	$(WINDRES) -I src/gui -I resources $(if $(filter x86,$(ARCH)),-DZJ_GUI_NO_ICON) $< -o $@

GUI_OBJS = $(patsubst src/gui/%.cpp,$(OBJDIR)/gui/%.o,$(GUI_SRC))
$(OBJDIR)/gui: | $(OBJDIR)
	@if not exist "$(subst /,\,$@)" mkdir "$(subst /,\,$@)"
$(OBJDIR)/gui/%.o: src/gui/%.cpp | $(OBJDIR)/gui
	$(CXX) $(GUI_FLAGS) $(GUI_INCLUDES) -MMD -MP -c $< -o $@
-include $(GUI_OBJS:.o=.d)
$(GUI_OUT): $(GUI_OBJS) $(GUI_RC_OBJ) $(OBJDIR)/vi_gui.o $(DUI_LIB) $(APP_LIB) src/common/version.h | $(DISTDIR)
	$(CXX) $(GUI_FLAGS) $(GUI_INCLUDES) $(GUI_OBJS) $(GUI_RC_OBJ) $(OBJDIR)/vi_gui.o $(APP_LIB) $(DUI_LIB) -o $(GUI_OUT) -static -mwindows -s $(GUI_LDLIBS) -L$(WIMLIB) -l:libwim-15.dll

# ---- x86 通用入口（自动选择 x64\ 或根目录 *_x86 真程序）----
# 纯 x64 PE 无 WOW64 时直接用 x64\ 主程序，不能先运行这个 x86 入口。
# 32 位兼容程序是 dist\SeedRecoverUI_x86.exe / SeedRecover_x86.exe（由 ARCH=x86 构建）。
# PIT-199：根启动器必须是 **32 位** 的通用入口 —— 64 位系统上它转发到 x64\，
# 32 位系统上转发到同目录的 *_x86.exe；用 x64 工具链编译会让 32 位 Windows
# 直接报"不是有效的 Win32 应用程序"（网友反馈"命令行用不了了"）。
LAUNCHER_CXX = $(MINGW32)/bin/i686-w64-mingw32-g++
LAUNCHER_UI  = dist/SeedRecoverUI.exe
LAUNCHER_CLI = dist/SeedRecover.exe
LAUNCHER_CHECK = dist/SeedRecoverCheck.exe
LAUNCHER_UI_RC  = build/SeedRecoverLauncherUI_rc.o
LAUNCHER_CLI_RC = build/SeedRecoverLauncherCLI_rc.o

launchers: $(LAUNCHER_UI) $(LAUNCHER_CLI) $(LAUNCHER_CHECK)

$(LAUNCHER_UI_RC): src/launcher/SeedRecoverLauncherUI.rc src/gui/SeedRecoverUI.manifest resources/SeedRecover.ico
	@if not exist build mkdir build
	$(X64_PATH) $(MINGW64)/bin/windres.exe -F pe-i386 -I resources -I src/gui $< -o $@

$(LAUNCHER_CLI_RC): src/launcher/SeedRecoverLauncherCLI.rc src/cli/SeedRecover.manifest
	@if not exist build mkdir build
	$(X64_PATH) $(MINGW64)/bin/windres.exe -F pe-i386 -I src/cli $< -o $@

$(LAUNCHER_UI): src/launcher/launcher.cpp $(LAUNCHER_UI_RC) $(VI_X86_DIR)/launcher_ui.o
	@if not exist dist mkdir dist
	$(X86_PATH) $(LAUNCHER_CXX) -O2 -std=c++17 $(WARN_FLAGS) -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0601 -DZJ_LAUNCH_GUI $< $(LAUNCHER_UI_RC) $(VI_X86_DIR)/launcher_ui.o -o $@ -static -mwindows -s -luser32

$(LAUNCHER_CLI): src/launcher/launcher.cpp $(LAUNCHER_CLI_RC) $(VI_X86_DIR)/launcher_cli.o
	@if not exist dist mkdir dist
	$(X86_PATH) $(LAUNCHER_CXX) -O2 -std=c++17 $(WARN_FLAGS) -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0601 $< $(LAUNCHER_CLI_RC) $(VI_X86_DIR)/launcher_cli.o -o $@ -static -mconsole -s -luser32

# 镜像检查入口：console + 等待子进程并透传退出码（脚本/拖放都能拿到结果）。
# **不带提权清单** —— 检查镜像只需读权限；但带 VERSIONINFO。
$(LAUNCHER_CHECK): src/launcher/launcher.cpp $(VI_X86_DIR)/launcher_check.o
	@if not exist dist mkdir dist
	$(X86_PATH) $(LAUNCHER_CXX) -O2 -std=c++17 $(WARN_FLAGS) -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0601 -DZJ_LAUNCH_CHECK $< $(VI_X86_DIR)/launcher_check.o -o $@ -static -mconsole -s -luser32

clean:
	-del /Q $(subst /,\,$(CLI_OUT)) $(subst /,\,$(GUI_OUT)) $(subst /,\,$(CHECK_OUT)) $(subst /,\,$(UPDATER_OUT)) 2>nul
# 2026-11-08 事故：原先 `del /S /Q build` 递归删目录，把**已入库**且被本文件
# include 的 build/duilib.mk 一起删了，下一轮构建报 `No rule to make target`。
# clean 只清产物：目录根下的 *.mk（入库清单）必须保留，所以交给脚本按规则删。
	-$(PYTHON) tools/clean-build.py $(OBJDIR) build-x86

# ---- 首启 EA 补写器（PIT-122/123）----
# 独立极小 exe（不链 wimlib/i18n）：救援层把它投放到目标系统后，由本地组策略
# 「启动脚本」在**登录前以 SYSTEM** 拉起（QEMU 全链实测），把 eapack.dat 里的
# EA 用 NtSetEaFile 写回，随后自清理。固定用 **x86 工具链**：x86/x64 目标
# Windows 都能跑（还原目标位数未知；32 位系统也要能用）。
EA_APPLY_SRC = src/tools/ea_apply_main.cpp src/common/ea.cpp src/common/wait.cpp src/common/refscan.cpp
EA_APPLY_X86 = $(MINGW32)/bin/i686-w64-mingw32-g++
EA_APPLY_OUT = bootfiles/zj-ea-apply.exe
ea-apply: $(EA_APPLY_OUT)
$(EA_APPLY_OUT): $(EA_APPLY_SRC) src/common/version.h $(VI_X86_DIR)/ea_apply.o
	$(X86_PATH) $(EA_APPLY_X86) $(CXXFLAGS) $(INCLUDES) $(EA_APPLY_SRC) $(VI_X86_DIR)/ea_apply.o -o $(EA_APPLY_OUT) -static -mconsole -municode -s -lntdll -ladvapi32

# ---- “恢复引导菜单”首启清理器（日常还原临时项；PIT-170）----
# 注意：**故意不嵌 requireAdministrator 清单**。启动文件夹先以普通权限启动它，
# 它先弹提示框，再由自己 ShellExecute(runas) 请求 UAC；若清单要求提权，
# UAC 会抢在提示框之前。
BOOT_CLEANUP_SRC = src/tools/restore_boot_main.cpp
BOOT_CLEANUP_X86 = $(MINGW32)/bin/i686-w64-mingw32-g++
BOOT_CLEANUP_OUT = bootfiles/zj-restore-boot.exe
boot-cleanup: $(BOOT_CLEANUP_OUT)
$(BOOT_CLEANUP_OUT): $(BOOT_CLEANUP_SRC) src/boot/bcd.h src/boot/bootnames.h src/boot/cleanup_marker.h $(VI_X86_DIR)/restore_boot.o | $(OBJDIR)
	$(X86_PATH) $(BOOT_CLEANUP_X86) $(CXXFLAGS) $(INCLUDES) $(BOOT_CLEANUP_SRC) $(VI_X86_DIR)/restore_boot.o -o $(BOOT_CLEANUP_OUT) -static -mconsole -municode -s -ladvapi32 -lshell32
# ---- 单元测试（0.7 线重做：2026-10-11 自 graveyard/tests 迁回；旧 45 用例对 0.7
#      源码复验全绿后原样恢复，另补 0.7 新纯逻辑 DecideSwapLeftover 决策表用例）----
TEST_SRC   = tests/tiny_test.cpp tests/unit_tests.cpp tests/main.cpp $(wildcard tests/test_*.cpp)
TEST_UNITS = src/common/sysinfo.cpp src/wim/exclude.cpp src/boot/task.cpp src/common/zip.cpp src/app/advice.cpp \
      src/common/i18n.cpp src/common/crypt.cpp src/common/selfarch.cpp src/common/relocate.cpp src/common/pathutil.cpp src/boot/bcd_parse.cpp src/boot/bootpath.cpp \
      src/common/ea.cpp src/common/refscan.cpp src/app/swapleft.cpp src/app/old_system.cpp src/common/logger.cpp src/common/bioskey.cpp \
      src/disk/partscript.cpp src/disk/partinit_identity.cpp src/boot/bootself.cpp src/common/process.cpp \
      src/app/ops_util.cpp src/app/ops_format.cpp src/app/ops_preserve.cpp src/boot/grub.cpp src/disk/disk.cpp \
      src/boot/bcd.cpp src/boot/uefi.cpp src/boot/esp_identity.cpp src/boot/rescue_guard.cpp src/app/request_precheck.cpp src/app/pending_task.cpp src/app/staged_identity.cpp src/app/menu_remove.cpp src/common/portable_cache.cpp src/common/update.cpp src/common/singleton.cpp src/common/lzma_codec.cpp src/app/ui_text.cpp \
      src/disk/iso9660.cpp src/disk/udf.cpp src/app/ops_iso.cpp src/common/vss.cpp src/common/vss_diag.cpp src/common/wait.cpp
TEST_BIN   = $(OBJDIR)/tests.exe
# 测试与产品一样记录完整传递头依赖：只改 inline 决策/公共头也必须重编，
# 不能靠 version.h 恰好发生变化才让测试程序更新。
TEST_OBJS  = $(patsubst %.cpp,$(OBJDIR)/tests/%.o,$(TEST_SRC) $(TEST_UNITS))
$(OBJDIR)/tests/%.o: %.cpp
	@if not exist $(subst /,\,$(dir $@)) mkdir $(subst /,\,$(dir $@))
	$(CXX) $(CXXFLAGS) $(INCLUDES) -MMD -MP -c $< -o $@

-include $(TEST_OBJS:.o=.d)

$(TEST_BIN): $(TEST_OBJS) $(LZMA_OBJS) Makefile | $(OBJDIR)
	$(CXX) $(CXXFLAGS) $(TEST_OBJS) $(LZMA_OBJS) -o $(TEST_BIN) -static -mconsole -ladvapi32 -lole32 -luuid -lntdll -lbcrypt -lversion -lshell32 -lwinhttp

# 崩溃探针（不进 make check —— 它会真的崩）。产物在 tests\crash-out\（gitignore）。
CRASH_PROBE = $(OBJDIR)/crash_probe.exe
$(CRASH_PROBE): tests/crash_probe.cpp src/common/crash.cpp src/common/version.h | $(OBJDIR)
	$(CXX) $(CXXFLAGS) $(INCLUDES) tests/crash_probe.cpp src/common/crash.cpp -o $(CRASH_PROBE) -static -mconsole
crash-test: $(CRASH_PROBE)
	-$(CRASH_PROBE) tests\crash-out
	@if exist tests\crash-out\logs\crash\crash-*.dmp (echo CRASH DUMP: OK) else (echo CRASH DUMP: MISSING && exit 1)

# ---- 一致性门禁（check = 单元测试 + 版本脚本自检 + 文档/i18n/宽度/shell 门禁）----
# 冒烟（QEMU）仍封存（tools/vmtest 在 graveyard），单独 make smoke 不可用；见 docs/20。
# 版本资源断言（用户 2026-11-06）：用 PowerShell 真读三个 exe 的 VersionInfo，
# 与 version.h 比对；缺资源/不一致即失败 —— 以后换构建方式也别想悄悄丢掉。
# ---- 救援载荷（initramfs）构建链与"过期即失败"硬门禁（N18，2026-11-07）----
# 事故背景（N15/N10）：`package` 只 copy bootfiles/initramfs，从不重建；脚本改了
# 而包没重打，dist 装出去就是旧码。现在把 initramfs 变成**真正的 Make 产物**：
#   · 任何源文件（脚本 / alpine/init / 引导块 / version.h）更新 → 自动重建；
#   · 重建前无人值守拉取 Alpine 用户态包（tools/fetch-rescue-apks.py）；
#   · 打包前再跑 C5/C6/C7（字节一致 / 新鲜度 / 版本戳），不过就拒绝打包。
RESCUE_CPIO = bootfiles/initramfs-zjrestore.cpio.gz
RESCUE_VMLINUZ = bootfiles/vmlinuz-zjrestore
RESCUE_SRC = src/common/version.h $(wildcard bootfiles/alpine/*) \
             bootfiles/zjrestore-lite.sh bootfiles/zjswap.sh \
             bootfiles/zjswap-undo.sh bootfiles/setup-swap.sh \
             bootfiles/zjlog.sh bootfiles/zjtarget.sh bootfiles/ntfs-boot-code.bin \
             bootfiles/ntfs-boot-cont.bin bootfiles/zj-restore-boot.exe \
             bootfiles/zjfont.psf bootfiles/zjzhmap.sed

rescue-payload: $(RESCUE_CPIO)

$(RESCUE_CPIO): $(RESCUE_SRC)
ifeq ($(REUSE_RESCUE),1)
	$(PYTHON) tools/repack-rescue.py
else
	@echo === rescue payload: rebuild initramfs + vmlinuz ===
	$(PYTHON) tools/fetch-rescue-apks.py
	$(PYTHON) tools/build-debian-rescue.py
endif

# package / portable 的前置闸门：先确保已重建，再做载荷自检。
payload-gate: rescue-payload
	$(PYTHON) tools/check-shell.py --payload-only

$(OBJDIR)/wim_append_probe.exe: tests/wim_append_probe.cpp $(APP_LIB) | $(OBJDIR)
	$(CXX) $(CXXFLAGS) $(INCLUDES) $< $(APP_LIB) -o $@ $(LDFLAGS) -municode $(LDLIBS)

$(OBJDIR)/wim_extract_probe.exe: tests/wim_extract_probe.cpp $(APP_LIB) | $(OBJDIR)
	$(CXX) $(CXXFLAGS) $(INCLUDES) $< $(APP_LIB) -o $@ $(LDFLAGS) -municode $(LDLIBS)

check: all $(TEST_BIN) $(CLI_OUT) $(GUI_OUT) $(CHECK_OUT) $(OBJDIR)/wim_append_probe.exe $(OBJDIR)/wim_extract_probe.exe build/portable_stub.exe build/portable_stub_gui.exe
	$(TEST_BIN)
	$(PYTHON) tools/test-wim-append.py "$(OBJDIR)/wim_append_probe.exe" "$(DISTDIR)"
	$(PYTHON) tools/test-wim-extract.py "$(OBJDIR)/wim_extract_probe.exe" "$(DISTDIR)"
	$(PYTHON) tests/test_version.py
	$(PYTHON) tests/test_portable_publish.py
	$(PYTHON) tests/test_portable_cli_handles.py
	powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests/test_workspace_snapshot.ps1
	$(PYTHON) tools/check-portable-imports.py --objdump "$(MINGW32)/bin/objdump.exe" build/portable_stub.exe build/portable_stub_gui.exe
# 图标集合（docs/ui-design §19）：portable 还没打，这里只核对已存在的 exe
	powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools/check-icons.ps1 -Path dist
	$(PYTHON) tools/check-docs.py
	$(PYTHON) tests/test_doc_navigation.py
	$(PYTHON) tools/check-i18n.py
	$(PYTHON) tools/check-widths.py
	$(PYTHON) tests/test_main_skin.py
	$(PYTHON) tests/test_wizard_flow.py
	$(SELF) -f Makefile ARCH=$(ARCH) wizard-test
# Check toolbox command mapping and task-specific options.
	$(PYTHON) tests/test_menu_text.py
# 用户 2026-12-01：备份完成弹窗只保留「确定 / 打开镜像位置」
	$(PYTHON) tests/test_backup_completed_dialog.py
# 冷备份救援脚本：--config 而不是 --exclude；同名目标需显式同意
	$(PYTHON) tests/test_cold_backup_script.py
# 复审补丁守卫：自删除范围、冷备取消、WMI 强杀标记、磁盘枚举代次
	$(PYTHON) tests/test_recovery_guards.py
	$(PYTHON) tools/check-shell.py
# 启动项品牌名统一（PIT-246）：UEFI 项名 / BCD 描述 / GRUB title 必须同源
	$(PYTHON) tools/check-brand.py
# 救援层字模：覆盖/列宽（C8 之外的独立口径；不写文件，不需要 freetype）
	$(PYTHON) tools/gen-rescue-font.py --check
	$(PYTHON) tools/check-config.py
	$(PYTHON) tools/check-layers.py
	$(PYTHON) tools/check-foreground.py
	$(PYTHON) tools/check-secrets.py
	$(PYTHON) tools/check-versioninfo.py $(DISTDIR)/$(GUI_NAME) $(DISTDIR)/$(CLI_NAME) $(DISTDIR)/$(CHECK_NAME)
	@bash tests/test_zjswap.sh
	@bash tests/test_zjswap_undo.sh
	@bash tests/test_boot_region.sh
	@bash tests/test_rescue_triage.sh
	@bash tests/test_conf_credible.sh
	@bash tests/test_fallback_identity.sh
	@bash tests/test_gpt_guid.sh "$(PYTHON)"
	@bash tests/test_disk_serial.sh
	@bash tests/test_target_identity.sh "$(PYTHON)"
	@bash tests/test_success_receipt.sh
	@bash tests/test_log_home_rule.sh
	@bash tests/test_boot_stash.sh
	@bash tests/test_say_wrap.sh
	@bash tests/test_dev_path.sh
	@bash tests/test_dual_receipt.sh
	@bash tests/test_pack_hygiene.sh "$(PYTHON)"

# ---- ★ 发布包：根目录 = x64 总入口 + x86 兼容入口；x64/ = x64 真程序；共享资源放根目录 ----
# 需要**两套工具链**：x64 走 PATH 上的 g++（请先把 mingw64\bin 加到 PATH），x86 走绝对路径。
# 递归调用 make 时**必须把 $(MAKE) 的正斜杠换成反斜杠**：mingw32-make 把 $(MAKE) 展开成
# `D:/Prog/.../mingw32-make.exe`，而 shell 是 cmd，正斜杠路径会被判为"系统找不到指定的路径"。
SELF = $(subst /,\,$(MAKE))
package: ea-apply boot-cleanup launchers updater build/portable_stub.exe build/portable_stub_gui.exe payload-gate
	@echo === [1/3] 构建 x64 -^> dist/x64 ===
	$(X64_PATH) $(SELF) -f Makefile ARCH=x64 all
	@echo === [2/3] 构建 x86 -^> dist（根，入口）===
	$(X86_PATH) $(SELF) -f Makefile ARCH=x86 all
	@echo === [3/3] 组装共享资源到 dist/ ===
	@if not exist dist\bootfiles mkdir dist\bootfiles
	@if not exist dist\bootfiles\bcd mkdir dist\bootfiles\bcd
# 自足引导资产（2026-10-27，用户反馈 2：极简 PE 无 bootsect/bcdboot/bcdedit）：
#   mbr-boot-code.bin  磁盘 MBR 引导代码（440B，分区向导用）
#   ntfs-boot-code.bin / ntfs-boot-cont.bin  微软 NTFS PBR（426B + 4096B）
#   bcd\bios.bcd / bcd\uefi.bcd  BCD 模板（BIOS 静态；UEFI 运行时替换两处 GUID）
	@copy /Y bootfiles\mbr-boot-code.bin dist\bootfiles\ >nul
	@copy /Y bootfiles\ntfs-boot-code.bin dist\bootfiles\ >nul
	@copy /Y bootfiles\ntfs-boot-cont.bin dist\bootfiles\ >nul
	@copy /Y bootfiles\bcd\bios.bcd dist\bootfiles\bcd\ >nul
	@copy /Y bootfiles\bcd\uefi.bcd dist\bootfiles\bcd\ >nul
	@copy /Y bootfiles\grldr dist\bootfiles\ >nul
	@copy /Y bootfiles\grldr.mbr dist\bootfiles\ >nul
	@copy /Y bootfiles\vmlinuz-zjrestore dist\bootfiles\ >nul
	@copy /Y bootfiles\initramfs-zjrestore.cpio.gz dist\bootfiles\ >nul
# 载荷自报版本（N18）：必须与 version.json / initramfs 里的 zjrescue-version 同源。
# dist-check 会断言三者一致，防止"版本号换了、救援层还是旧 build"。
	@echo $(VERSION)> dist\bootfiles\rescue-build.txt
	@copy /Y bootfiles\zjrestore-lite.sh dist\bootfiles\ >nul
	@copy /Y bootfiles\zjlog.sh dist\bootfiles\ >nul
	@copy /Y bootfiles\zjtarget.sh dist\bootfiles\ >nul
	@copy /Y bootfiles\zj-ea-apply.exe dist\bootfiles\ >nul
	@copy /Y bootfiles\zj-restore-boot.exe dist\bootfiles\ >nul
# 单文件封装 stub（PIT-207）：GUI「更多功能>> 打包成单文件」与 `pack-self` 都用它
	@copy /Y build\portable_stub.exe dist\bootfiles\portable-stub.exe >nul
	@copy /Y build\portable_stub_gui.exe dist\bootfiles\portable-stub-gui.exe >nul
# 异机还原：随包放一个 Drivers\ 说明（用户把启动驱动放这里；无 .inf 时仅内置）
	@if not exist dist\Drivers mkdir dist\Drivers
	@copy /Y bootfiles\Drivers-README.txt dist\Drivers\README.txt >nul
# 交付目录不留运行期垃圾（beta.9，测试台第三）：从 dist 直接运行过 exe 时会在
# dist\logs / dist\x64\logs 落日志，契约副件 restore-task.conf 也可能留在 dist 根。
# 打包前统一按 tools/check-pack-hygiene.py 的同一套规则清掉；打包端还会再扫一遍，
# 残留就直接拒绝出包（不再靠"记得手工删"）。
	@$(PYTHON) tools/check-pack-hygiene.py --clean dist
	@if not exist dist\bootfiles\sb mkdir dist\bootfiles\sb
# package 只增不删 → 换链时旧资产会残留（grub-ubuntu.efi 曾与 grubx64.efi 并存）。
# 注意：这里必须用 make 的 `#` 注释；命令行注释 `::` 在「单独一条 cmd /c」下不是合法命令。
	@if exist dist\bootfiles\sb\grub-ubuntu.efi del /Q dist\bootfiles\sb\grub-ubuntu.efi >nul
	@copy /Y bootfiles\sb\shimx64.efi dist\bootfiles\sb\ >nul
	@copy /Y bootfiles\sb\grubx64.efi dist\bootfiles\sb\ >nul
	@copy /Y bootfiles\sb\grub.cfg dist\bootfiles\sb\ >nul
	@copy /Y THIRD_PARTY_LICENSES.txt dist\ >nul
	@copy /Y LICENSE dist\ >nul
# 随包使用说明（面向用户；文件名用 ASCII 以免 cmd 在中文代码页下解析出错，内容中文）
	@copy /Y resources\README.txt dist\README.txt >nul
	@if not exist dist\resources\themes\default\main mkdir dist\resources\themes\default\main
	@copy /Y resources\themes\default\global.xml dist\resources\themes\default\ >nul
	@copy /Y resources\themes\default\main\main.xml dist\resources\themes\default\main\ >nul
# 品牌图标随包放一份（2026-11-16 用户裁定）：只有根目录 GUI 入口 SeedRecoverUI.exe
# 内嵌图标；x64\SeedRecoverUI.exe 与 SeedRecoverUI_x86.exe 的窗口/任务栏图标
# 由 main_win.cpp 运行时读这个文件，删掉它窗口图标会退回系统默认。
	@copy /Y resources\SeedRecover.ico dist\resources\SeedRecover.ico >nul
	@if not exist dist\skin mkdir dist\skin
	@copy /Y skin\main.xml dist\skin\ >nul
	@copy /Y skin\main-chrome.png dist\skin\ >nul
	@copy /Y skin\title-logo.png dist\skin\ >nul
	@copy /Y skin\top-100.png dist\skin\ >nul
	@copy /Y skin\top-200.png dist\skin\ >nul
	@copy /Y skin\top-fixed-100.png dist\skin\ >nul
	@copy /Y skin\top-fixed-200.png dist\skin\ >nul
	@copy /Y skin\top-band.png dist\skin\ >nul
	@copy /Y skin\bottom-band.png dist\skin\ >nul
	@copy /Y skin\instance.xml dist\skin\ >nul
	@copy /Y skin\confirm.xml dist\skin\ >nul
	@copy /Y skin\passwd.xml dist\skin\ >nul
# 词典（i18n）：AppDir() 定位 <root>\lang\ —— x64\ 会自动上移到 dist\，两套 exe 共用
	@if not exist dist\lang mkdir dist\lang
	@copy /Y lang\*.lang dist\lang\ >nul
	@echo {"name":"SeedRecover","version":"$(VERSION)","arch":"x86+x64"} > dist\version.json
	@dir dist\SeedRecover.exe dist\SeedRecoverUI.exe dist\SeedRecoverCheck.exe dist\SeedRecover_x86.exe dist\SeedRecoverUI_x86.exe dist\SeedRecoverCheck_x86.exe dist\x64\SeedRecover.exe dist\x64\SeedRecoverUI.exe dist\x64\SeedRecoverCheck.exe
# 打完包再严格核一次"指针"（version.json ↔ version.h 等）—— 防止"改了源码没打包"
	@$(PYTHON) tools/check-docs.py --strict-dist

# ---- 发布校验：生成 dist/SHA256SUMS.txt（零依赖；发布闸门要求）----
sha256:
	$(PYTHON) tools/write-sha256.py dist

# ---- 单文件（便携）版：CRT-free x86 入口 + ZJF4/LZMA（兼读旧 ZJF1/2/3）----
# 交付形态：dist\SeedRecover-Portable.exe（GUI）/ SeedRecover-Portable-CLI.exe（命令行）。
# 解压到 **固定目录** %LOCALAPPDATA%\SeedRecover\app（不是随机 %TEMP%）：
#   · 日志/语言包/皮肤/救援载荷的位置在多次运行之间保持稳定；
#   · 单文件找不到镜像的问题已在 imgsearch 修掉（TEMP 运行兜底扫非系统盘）。
# 7-Zip 只是**构建期工具**（与 Python/QEMU 同类），不随产品分发。
SEVENZIP ?= C:\Program Files\7-Zip\7z.exe
PORTABLE_GUI = dist\SeedRecover-Portable.exe
PORTABLE_CLI = dist\SeedRecover-Portable-CLI.exe

PORTABLE_STUB = build/portable_stub.exe
PORTABLE_STUB_GUI = build/portable_stub_gui.exe
PORTABLE_RC = build/portable_rc.o
PORTABLE_OUT = dist/SeedRecover-Portable.exe
PORTABLE_WORKER = build/portable_worker.exe
PORTABLE_WORKER_GUI = build/portable_worker_gui.exe

# 2026-11-16 用户定稿（两次澄清后）：
#   · **文件夹里**带图标的可执行文件只有根目录 SeedRecoverUI.exe 与 x64\SeedRecoverUI.exe
#     —— 所以 x86 真程序、CLI、Check 不内嵌图标；
#   · **单文件成品**是唯一交付物，必须有图标 —— 图标在 stub 里，所以 GUI stub 与
#     GUI worker 都链 $(PORTABLE_RC)；**CLI 单文件**保持 CLI 语义不带图标。
#   用户若要把 CLI 单文件也带上图标，给下面 CLI 的两条链接命令加回 $(PORTABLE_RC)。
$(PORTABLE_RC): src/tools/portable.rc resources/SeedRecover.ico
	@if not exist build mkdir build
	$(X64_PATH) $(MINGW64)/bin/windres.exe -F pe-i386 -I . -I resources $< -o $@

$(PORTABLE_WORKER): src/tools/portable_main.cpp src/common/portable_cache.cpp src/common/portable_cache.h src/common/xpress.h src/common/lzma_codec.cpp src/common/lzma_codec.h src/common/wait.cpp src/common/wait.h $(LZMA32_OBJS) src/common/i18n.cpp src/common/selfarch.cpp $(VI_X86_DIR)/portable_stub.o
	@if not exist build mkdir build
	$(X86_PATH) $(MINGW32)/bin/i686-w64-mingw32-g++ -O2 -std=c++17 $(WARN_FLAGS) -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0601 $< src/common/portable_cache.cpp src/common/wait.cpp src/common/lzma_codec.cpp $(LZMA32_OBJS) src/common/i18n.cpp src/common/selfarch.cpp $(VI_X86_DIR)/portable_stub.o -o $@ -static -municode -mconsole -s -lshell32 -luser32 -lbcrypt

# PIT-215（用户 2026-11-03）：**GUI 子系统版 stub** —— 双击时 Windows 根本不会
# 创建控制台（控制台子系统的进程在进门之前就已经有一个黑框了，只能"藏"不能"没有"）。
# 代价：cmd/PowerShell 不会等 GUI 程序，**退出码拿不到** → 所以另出一个 CLI 版。
$(PORTABLE_WORKER_GUI): src/tools/portable_main.cpp src/common/portable_cache.cpp src/common/portable_cache.h src/common/xpress.h src/common/lzma_codec.cpp src/common/lzma_codec.h src/common/wait.cpp src/common/wait.h $(LZMA32_OBJS) src/common/i18n.cpp src/common/selfarch.cpp $(PORTABLE_RC) $(VI_X86_DIR)/portable_stub_gui.o
	@if not exist build mkdir build
	$(X86_PATH) $(MINGW32)/bin/i686-w64-mingw32-g++ -O2 -std=c++17 $(WARN_FLAGS) -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0601 $< src/common/portable_cache.cpp src/common/wait.cpp src/common/lzma_codec.cpp $(LZMA32_OBJS) src/common/i18n.cpp src/common/selfarch.cpp $(PORTABLE_RC) $(VI_X86_DIR)/portable_stub_gui.o -o $@ -static -municode -mwindows -s -lshell32 -luser32 -lbcrypt

build/bootstrap_cli.rc: $(PORTABLE_WORKER) tools/gen-bootstrap-resources.py src/tools/portable_runtime_files.inc $(wildcard third_party/ucrt/x86/*.dll)
	$(PYTHON) tools/gen-bootstrap-resources.py "$(PORTABLE_WORKER)" "$@"
build/bootstrap_gui.rc: $(PORTABLE_WORKER_GUI) tools/gen-bootstrap-resources.py src/tools/portable_runtime_files.inc $(wildcard third_party/ucrt/x86/*.dll)
	$(PYTHON) tools/gen-bootstrap-resources.py "$(PORTABLE_WORKER_GUI)" "$@"
build/bootstrap_%.o: build/bootstrap_%.rc
	$(X64_PATH) $(MINGW64)/bin/windres.exe -F pe-i386 $< -o $@

# The first process must start on clean Win7 BEFORE any UCRT DLL is available.
# It only uses Win7 system APIs, then launches the existing cache engine locally.
$(PORTABLE_STUB): src/tools/portable_bootstrap.c src/tools/portable_runtime_files.inc build/bootstrap_cli.o $(VI_X86_DIR)/portable_stub.o
	$(X86_PATH) $(MINGW32)/bin/i686-w64-mingw32-gcc -Os -std=c11 $(WARN_FLAGS) -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0601 -ffreestanding -fno-builtin -fno-stack-protector -nostdlib $< build/bootstrap_cli.o $(VI_X86_DIR)/portable_stub.o -o $@ -mconsole -s -Wl,-e,_PortableEntry@0 -lkernel32 -lshell32 -luser32 -lgcc
$(PORTABLE_STUB_GUI): src/tools/portable_bootstrap.c src/tools/portable_runtime_files.inc build/bootstrap_gui.o $(PORTABLE_RC) $(VI_X86_DIR)/portable_stub_gui.o
	$(X86_PATH) $(MINGW32)/bin/i686-w64-mingw32-gcc -Os -std=c11 $(WARN_FLAGS) -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0601 -ffreestanding -fno-builtin -fno-stack-protector -nostdlib $< build/bootstrap_gui.o $(PORTABLE_RC) $(VI_X86_DIR)/portable_stub_gui.o -o $@ -mwindows -s -Wl,-e,_PortableEntry@0 -lkernel32 -lshell32 -luser32 -lgcc


# Keep local wizard artifacts in RELEASE_DIR. No publication or remote upload.
portable: package $(PORTABLE_STUB) $(PORTABLE_STUB_GUI)
	$(PYTHON) tools/check-portable-imports.py --objdump "$(MINGW32)/bin/objdump.exe" "$(PORTABLE_STUB)" "$(PORTABLE_STUB_GUI)"
	@echo === portable: single-file pack (GUI=no console flash) ===
# Clean up any runtime artifacts before each portable build.
# 每次打包前用同一套规则清一次，打包端还会再扫；CLI 段结束后再清一次交给 dist-check。
	@$(PYTHON) tools/check-pack-hygiene.py --clean dist
	@if not exist "$(subst /,\,$(RELEASE_DIR))" mkdir "$(subst /,\,$(RELEASE_DIR))"
	$(PYTHON) tools/portable-pack.py "$(PORTABLE_STUB_GUI)" "$(PORTABLE_OUT)" dist "$(RELEASE_DIR)"
	@echo === portable: single-file pack (CLI=exit codes) ===
	@$(PYTHON) tools/check-pack-hygiene.py --clean dist
	$(PYTHON) tools/portable-pack.py "$(PORTABLE_STUB)" "$(PORTABLE_CLI)" dist
	@$(PYTHON) tools/check-pack-hygiene.py --clean dist
	$(PYTHON) tools/write-sha256.py dist
	$(PYTHON) tools/check-dist.py dist
	powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools/check-icons.ps1 -Path dist -RequirePortable
	$(PYTHON) tools/package-source.py --out-dir "$(RELEASE_DIR)" --repo $(UPDATE_REPO) --version $(VERSION)

# ---- 制品/CLI 冒烟（需先 package/all；不碰磁盘）----
dist-check:
	$(PYTHON) tools/check-dist.py dist
# 图标集合（docs/ui-design §19）：单文件也在时用 -RequirePortable（portable 之后跑）。
icons:
	powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools/check-icons.ps1 -Path dist -RequirePortable
smoke-cli:
	$(PYTHON) tools/smoke-cli.py $(subst /,\,$(DISTDIR))\SeedRecover.exe $(subst /,\,$(DISTDIR))\$(CHECK_NAME)

# ---- B 引擎端到端演练（docs/24 P2-4；QEMU + 断言，数分钟；演练盘不入库）----
# 先重建演练盘（陈旧 drill.raw 会报 Cannot find GRLDR），再跑 run-drill 断言。
drill:
	$(PYTHON) tools/vmtest/mk-drill.py
	powershell -ExecutionPolicy Bypass -File tools/vmtest/run-drill.ps1 -Secs 240

# ---- 一步出包（用户 2026-11-07 定稿，见 docs/37-版本命名规范.md）----
# 递增 beta 号 → 双架构构建 → 打包 → 出 SHA256；避免手工改号忘记递增。
# 递增写在 src/common/version.h 里（可提交），随后整条链都读同一个号。
# 用法：mingw32-make -f Makefile release
release:
	$(PYTHON) tools/version.py --bump
	$(SELF) -f Makefile package portable
	$(PYTHON) tools/write-sha256.py dist
	@$(PYTHON) tools/version.py --check

update-manifest:
	$(PYTHON) tools/update-manifest.py --dist dist --repo $(UPDATE_REPO) --version $(VERSION)

source-package:
	$(PYTHON) tools/package-source.py --out-dir "$(RELEASE_DIR)" --repo $(UPDATE_REPO) --version $(VERSION)

.PHONY: all cli gui wimcheck clean package check crash-test smoke drill sha256 dist-check smoke-cli release dist-skin updater update-manifest source-package

# Isolated GUI demo. No app/boot/disk objects or elevation manifest.
.PHONY: wizard-demo
wizard-demo: $(OBJDIR)/SeedRe-Demo.exe
$(OBJDIR)/gui/preview_rc.o: tests/wizard_preview.rc tests/wizard_preview.manifest src/common/version.h resources/SeedRecover.ico skin/main.xml lang/en.lang | $(OBJDIR)/gui
	$(WINDRES) -I tests -I skin -I lang -I resources $< -o $@
WIZARD_DEMO_SRC = tests/wizard_preview.cpp src/common/i18n.cpp $(OBJDIR)/gui/ui_skin.o $(OBJDIR)/gui/wizard_view.o $(OBJDIR)/gui/wizard_paint.o $(OBJDIR)/gui/preview_rc.o $(DUI_LIB)
.PHONY: wizard-capture
wizard-capture: $(OBJDIR)/wizard_capture.exe
$(OBJDIR)/wizard_capture.exe: $(WIZARD_DEMO_SRC)
	$(CXX) $(GUI_FLAGS) $(GUI_INCLUDES) -DWIZARD_CAPTURE $^ -o $@ -static -mwindows -municode -s $(GUI_LDLIBS)
$(OBJDIR)/SeedRe-Demo.exe: $(WIZARD_DEMO_SRC)
	$(CXX) $(GUI_FLAGS) $(GUI_INCLUDES) $^ -o $@ -static -mwindows -municode -s $(GUI_LDLIBS)

# Isolated real window tests use a mock startup and a disposable two-index WIM.
.PHONY: wizard-test
wizard-test: $(OBJDIR)/wizard_live.exe $(GUI_OUT) all
	$(PYTHON) tools/test-wizard-live.py $(OBJDIR)/wizard_live.exe $(DISTDIR)
$(OBJDIR)/tests/wizard_native.o: tests/wizard_native.cpp src/gui/initdisk_dlg.cpp src/gui/iso_progress_dlg.cpp src/gui/native_style.h
	@if not exist $(subst /,\,$(dir $@)) mkdir $(subst /,\,$(dir $@))
	$(CXX) $(GUI_FLAGS) $(GUI_INCLUDES) -MMD -MP -c $< -o $@
-include $(OBJDIR)/tests/wizard_native.d
$(OBJDIR)/wizard_live.exe: tests/wizard_live.cpp $(OBJDIR)/tests/wizard_native.o $(filter-out $(OBJDIR)/gui/main_win.o $(OBJDIR)/gui/initdisk_dlg.o $(OBJDIR)/gui/iso_progress_dlg.o,$(GUI_OBJS)) $(APP_LIB) $(DUI_LIB)
	$(CXX) $(GUI_FLAGS) $(GUI_INCLUDES) $^ -o $@ -static -mconsole -municode $(GUI_LDLIBS) -L$(WIMLIB) -l:libwim-15.dll
