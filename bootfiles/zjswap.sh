#!/bin/sh
# zjswap.sh — A 引擎交换引擎：把 <目标>:\~new 换入原位，旧树移入 ~old。
#
# 用法: zjswap.sh <目标分区设备> <挂载点>
# 前置（Windows 侧保证）：~new 已由 `SysRecover.exe extract --all` 完整解压，
#   并在成功后写入完成标记 `~new/.zj-done`（内容：内容量字节 + 时间）。
#
# 失败安全（用户 2026-10-09 定案，docs/23 L1/D2；1.0 整改 H1）：
#   · 任何检查不过 → **报错退出、绝不碰旧树**（旧系统原样可启动）；
#   · 解压失败/中断（含断电）→ 标记缺失 → 拒绝交换；孤儿 ~new 由下次
#     Windows 启动检测并清理（提示用户换镜像重试）；**不做断点续解**（首版）。
#   · 交换自身中断 → 半新半旧（P0 记录、P1 事务化；见 docs/23 L3）。
#   · 目标上已有 ~old → 中断/用户保留的旧树只改名进 .zj-rollback；普通残留
#     改名让位（不在救援层删除）。保护容器永不作为垃圾自动清理。
#
# H1 fail-closed（1.0）：
#   · 旧项 move 失败 → 把已搬进 ~old 的项**回滚搬回根**，保留 ~new，exit 4；
#   · 新项 move 失败 → **不删 ~new**（保留现场给下一次启动诊断），exit 4；
#   · 删除根上冲突项之前，必须先确认同名旧项已在 ~old（或属于可丢弃的特殊项）；
#   · 交换完成后校验 Windows\System32\winload（.exe/.efi 至少一个存在），
#     不过则 exit 5，且不删 ~new；
#   · **只有全部成功**才删除 ~new 并 exit 0。
#
# H4.5 回退保障（1.0）：keep_old=0 也**不再当场删除 ~old** —— 旧系统保留到新系统
#   首次成功开机（Windows 侧 RunOnce 的 zj-swap-cleanup.cmd 检测到 ~new 不存在后
#   才删）。这样"换进去起不来"时旧系统仍在，可走「返回旧系统」。
#
# PIT-292（2026-11-15）：救援层**不递归删除任何旧系统树**。ntfs3 删含联接点的
#   旧树会漏删并把 $Extend\$Reparse 索引项留成孤儿；新系统首启 setupcl 枚举重解析
#   点时撞上孤儿就 c000000d 放弃 specialize 阶段，OOBE 永远报“Windows 无法完成
#   系统配置”。因此旧树只改名让位（~old / ~discard / ~delete-*），删除交给新系统
#   首启的 Windows 清理（zj-swap-cleanup.cmd：rd /s + 夺权 + 开机任务重试）。
#
# 特殊顶层项（docs/23 L2/D3）：回收站/系统卷信息/页文件是**卷级**项，不属于任一
#   套系统树，原样留在根上（Windows 自行接管/重建），不再递归删除。
set -u

T="${1:?target dev}"; M="${2:?mount point}"
# 测试钩子（H1 回归，仅测试用；生产不设置）：ZJ_SWAP_TEST_ROOT 跳过真实挂载，
# 直接在给定目录上演练交换逻辑；ZJ_SWAP_FAIL_OLD 注入「某个旧项 move 必失败」。
ZJ_TROOT="${ZJ_SWAP_TEST_ROOT:-}"
if [ -n "$ZJ_TROOT" ]; then
    M="$ZJ_TROOT"
fi
# 用户 2026-11-14：目标已有 ~OLD 时的两种处置。
#   keep_existing = 保留以前的 ~old；当前根系统进 ~discard，首启时由 Windows 删除
#   replace       = 以前的 ~old 先改名到 ~delete-PID，当前根系统进 ~old；首启删 ~delete
OLD_DISP="${ZJ_OLD_DISPOSITION:-}"
case "$OLD_DISP" in keep_existing|replace) ;; *) OLD_DISP="" ;; esac
_DELETE_OLD=""
# say/mnt_ntfs 单源（P0-B/PIT-145）：SWAP: 前缀是断言契约；挂载带 timeout 60
# （PIT-112 挂死纪律），错误落 /tmp/zjmnt.err 不再被 2>/dev/null 静默吞掉。
ZJPREFIX=SWAP
. "${ZJ_LOG_SH:-/zjlog.sh}"

mkdir -p "$M"
if [ -z "$ZJ_TROOT" ]; then
    mnt_ntfs "$T" "$M" || {
        say "mount FAILED ($T): $(head -1 /tmp/zjmnt.err 2>/dev/null)"
        exit 1
    }
fi

# 统一卸载（测试模式下不卸载目录）。
zj_umount() {
    [ -z "$ZJ_TROOT" ] && umount "$M" 2>/dev/null
    return 0
}

# 统一的失败退出：保留 ~new/现场，卸载后以非零码退出。
abort_swap() {
    _code="$1"; shift
    say "ERROR: $*"
    say "swap ABORTED (rc=$_code); ~new kept if present, old data recoverable"
    sync
    zj_umount
    exit "$_code"
}

# ── L1：先验完成标记，再动任何东西（fail-closed）──
if [ ! -f "$M/~new/.zj-done" ]; then
    say "ERROR: ~new missing or incomplete (.zj-done absent) -> refuse; old system untouched"
    zj_umount
    exit 2
fi
say "marker ok: $(head -n 1 "$M/~new/.zj-done" 2>/dev/null | tr -d '\r\n')"

# 异机还原失败标记（2026-10-30）：~new 是完整的，但驱动没注入成功 → 绝不能交换
# （换进去可能因为认不到硬盘而起不来）。失败标记由 Windows 侧重试成功后删除。
if [ -f "$M/~new/.zj-universal-failed" ]; then
    say "ERROR: universal restore preparation failed; refuse swap (old system untouched)"
    say "reason: $(cat "$M/~new/.zj-universal-failed" 2>/dev/null | tr -d '\r\n' | head -c 300)"
    zj_umount
    exit 4
fi

# PIT-253：旧的整容器开机任务可能无差别删除 legacy old-*。在换入任何
# Windows 前先废掉它的守卫；新版本只逐项清理安全垃圾。
if [ -e "$M/.zj-trash-boot-cleanup" ] || [ -L "$M/.zj-trash-boot-cleanup" ]; then
    rm -f "$M/.zj-trash-boot-cleanup" 2>>/tmp/zjmnt.err ||
        abort_swap 4 "cannot retire legacy whole-trash cleanup guard"
fi

# ── L1：已有 ~old 必须让位，但中断/明确保留的系统绝不进垃圾容器 ──
if [ "$OLD_DISP" = "replace" ] && [ -d "$M/~old" ]; then
    _DELETE_OLD="$M/~delete-$$"
    [ -e "$_DELETE_OLD" ] && abort_swap 4 "previous ~delete leftover blocks replace"
    mv "$M/~old" "$_DELETE_OLD" 2>>/tmp/zjmnt.err ||
        abort_swap 4 "cannot move previous ~old aside for replace"
    say "replace: previous ~old moved to ~delete (deleted by Windows first boot)"
fi
if [ -d "$M/~old" ] && [ "$OLD_DISP" != "keep_existing" ] && [ "$OLD_DISP" != "replace" ]; then
    # .zj-rollback 永不自动删除；保留旧系统的决定不因另一个 Windows/PE
    # 启动了本程序而失效。旧树里若嵌有历史保护容器，也必须整体留下。
    _keep_stale=0
    [ -d "$M/Windows" ] || _keep_stale=1
    [ -f "$M/~old/.zj-keepold" ] && _keep_stale=1
    if [ -f "$M/~old/SeedRecover.txt" ]; then
        _residue_choice=$(sed -n 's/^state=//p' "$M/~old/SeedRecover.txt" | tr -d '\r')
        case "$_residue_choice" in delete|delete-and-self-delete) ;; *) _keep_stale=1;; esac
    fi
    # PIT-282: never destroy a legacy/unclassified Windows tree on a later restore.
    if [ -d "$M/~old/Windows" ]; then
        _choice=$(sed -n 's/^state=//p' "$M/~old/Windows/SeedRecover.txt" 2>>/tmp/zjmnt.err | tr -d '\r')
        case "$_choice" in delete|delete-and-self-delete) ;; *) _keep_stale=1;; esac
    fi
    [ -e "$M/~old/.zj-rollback" ] && _keep_stale=1
    [ -e "$M/~old/.zj-trash" ] && _keep_stale=1
    if [ "$_keep_stale" -eq 1 ]; then
        _why="previous swap interrupted or recovery data present"
        [ -f "$M/~old/.zj-keepold" ] && _why="user asked to keep the old system"
        say "stale ~old is the only/last kept system ($_why) -> rename to .zj-rollback, never delete"
        [ -L "$M/.zj-rollback" ] &&
            abort_swap 4 ".zj-rollback is a link; refusing to move recovery data"
        mkdir -p "$M/.zj-rollback" 2>>/tmp/zjmnt.err ||
            abort_swap 4 "cannot create .zj-rollback to hold stale ~old"
        _protected="$M/.zj-rollback/old-$(date +%Y%m%d-%H%M%S)-$$"
        _protected_base="$_protected"; _protected_n=0
        while [ -e "$_protected" ] || [ -L "$_protected" ]; do
            _protected_n=$((_protected_n + 1))
            _protected="${_protected_base}-${_protected_n}"
        done
        mv "$M/~old" "$_protected" 2>>/tmp/zjmnt.err ||
            abort_swap 4 "cannot rename stale ~old (refusing to delete the only system)"
        say "stale ~old protected at $_protected; automatic cleanup will not delete it"
    else
    # PIT-292（2026-11-15）：ntfs3 递归删除旧系统树会漏删部分文件，并把
    # $Extend\$Reparse 的索引项留成孤儿。新系统首启 setupcl 枚举重解析点时
    # 撞上孤儿就 c000000d 整步放弃 → 弹“Windows 无法完成系统配置”，永远进不了
    # OOBE（换镜像、改机器名、RunOnce 都无关）。所以救援层**不再递归删旧树**：
    # 只改名让位，交给新系统首启的 Windows 清理（rd /s /q + 夺权 + 开机任务重试，
    # Windows 自己删不会破坏卷元数据）。
    say "stale ~old present: defer deletion to Windows first boot"
    _stale="$M/~delete-$(date +%Y%m%d-%H%M%S)-$$"
    _mv_fail=0
    if [ "${ZJ_SWAP_FAIL_MV_OLD:-0}" = "1" ]; then
        _mv_fail=1   # 测试钩子：模拟改名失败（生产不设置）
    else
        mv "$M/~old" "$_stale" 2>>/tmp/zjmnt.err || _mv_fail=1
    fi
    if [ "$_mv_fail" -ne 0 ]; then
        # 连改名都失败（目录项被 NTFS 元数据锁死）：本环境已无法完成交换，
        # 但**不允许把用户关在门外** —— 在目标根留下清理请求标记，回 Windows
        # 后由程序自动删除 ~old（DeleteSwapLeftover 会登记开机 SYSTEM 任务，
        # 每次开机重试直到删净），随后用户可直接重做还原/安装。
        : > "$M/.zj-old-del-request" 2>>/tmp/zjmnt.err
        if [ -f "$M/.zj-old-del-request" ]; then
            say "WARN: stale ~old cannot be renamed -> cleanup request recorded; Windows boot will delete it with retries"
        else
            say "ERROR: stale ~old cannot be renamed and cleanup request NOT recorded"
        fi
        abort_swap 4 "stale ~old blocks swap (rename failed)"
    fi
    say "stale ~old renamed to $(basename "$_stale")"
    say "deletion deferred to Windows first boot"
    fi   # end of: stale ~old is a plain previous generation -> deferred deletion
fi

# ── 旧顶层项 → ~old（特殊项删旧）──
# keep_existing：当前根系统进 ~discard（不动以前的 ~old）；replace/旧流程进 ~old。
_old_target="$M/~old"
if [ "$OLD_DISP" = "keep_existing" ]; then
    _old_target="$M/~discard"
    [ -e "$_old_target" ] &&
        abort_swap 4 "previous ~discard leftover blocks keep-existing swap"
fi
mkdir -p "$_old_target" || abort_swap 4 "mkdir old target FAILED"
_old_fail=0
for d in "$M"/* "$M"/.[!.]*; do
    [ -e "$d" ] || continue
    b=$(basename "$d")
    # 两种容器都不属于本轮系统树；保护容器更不能被后续旧树清理带走。
    case "$b" in ~new|~old|~discard|~delete-*|.zj-trash|.zj-rollback|.|..) continue;; esac
    case "$b" in
        '$RECYCLE.BIN'|'System Volume Information'|pagefile.sys|swapfile.sys|hiberfil.sys)
            # 卷级项不属于任一套系统树，递归删除同样是 PIT-292 的风险源。
            # 留在根上对两套系统都无害（Windows 会自行接管/重建）。
            say "keep volume-level item at root: $b"
            continue;;
    esac
    if [ -n "${ZJ_SWAP_FAIL_OLD:-}" ] && [ "${ZJ_SWAP_FAIL_OLD}" = "$b" ]; then
        say "TEST: injected failure moving old $b"
        _old_fail=1
        continue
    fi
    mv "$d" "$_old_target/" 2>/dev/null || {
        say "ERROR: move old $b -> old target failed"
        _old_fail=1
    }
done
if [ "$_old_fail" -ne 0 ]; then
    # 回滚：把已搬进 ~old/~discard 的项搬回根，尽量恢复旧系统原状（特殊项已按契约丢弃）。
    say "rollback: moving items back from old target to root"
    for d in "$_old_target"/* "$_old_target"/.[!.]*; do
        [ -e "$d" ] || continue
        b=$(basename "$d")
        mv "$d" "$M/$b" 2>/dev/null || say "ERROR: rollback $b failed (manual recovery needed)"
    done
    rmdir "$_old_target" 2>/dev/null
    [ -n "$_DELETE_OLD" ] && mv "$_DELETE_OLD" "$M/~old" 2>>/tmp/zjmnt.err
    # 上一代残留/保护树已各归其位，失败回滚不能顺手清掉任一容器。
    abort_swap 4 "old tree partially moved; rollback attempted, ~new untouched"
fi

# PIT-282: write a fresh record after the old Windows moved, before swapping in new files.
# A captured record from an older restore is never reused as this generation's choice.
if [ "$_old_target" = "$M/~old" ] && [ -d "$M/~old/Windows" ] && [ ! -L "$M/~old/Windows" ]; then
    _record="$M/~old/Windows/SeedRecover.txt"
    _tmp_record="$_record.$$.tmp"
    _ver=${ZJ_OLD_VERSION:-unknown}
    if [ -z "${ZJ_TROOT}" ] && [ -f /zjrescue-version ]; then
        _ver=$(tr -d '\r\n' < /zjrescue-version)
    fi
    _state=pending
    [ "${ZJ_KEEP_OLD:-1}" = "0" ] && _state=delete
    # Empty or state=pending both mean first use. Version requires a non-empty new record.
    if [ -d "$_record" ] ||
       ! (set -C; cat > "$_tmp_record" <<EOF
record_version=1
state=$_state
software_version=$_ver
created_version=$_ver
# 中文：pending 为首次待处理；delete 为还原前已选择不保留旧系统
# English: pending asks on first use; delete was approved before restore
EOF
       ) ||
       ! mv -f "$_tmp_record" "$_record"; then
        # Restore the original tree if its record cannot be committed.
        for d in "$M/~old"/* "$M/~old"/.[!.]*; do
            [ -e "$d" ] || continue
            b=$(basename "$d")
            mv "$d" "$M/$b" || say "ERROR: record-failure rollback $b failed"
        done
        rmdir "$M/~old" || say "WARN: record-failure rollback left ~old"
        abort_swap 4 "cannot record old system choice; new tree not swapped"
    fi
fi

# ── ~new 顶层项 → 原位 ──
_new_fail=0
for d in "$M/~new"/* "$M/~new"/.[!.]*; do
    [ -e "$d" ] || continue
    b=$(basename "$d")
    case "$b" in .zj-done|.zj-universal-failed) continue;; esac
    # 旧镜像可能捕获过管理容器，不能覆盖目标盘当前保留的回退树。
    # 这些副本仍在源镜像中；新备份已默认排除两种容器。
    case "$b" in .zj-trash|.zj-rollback)
        say "skip managed recovery container from image: $b"
        continue;;
    esac
    # 跳过契约文件（Windows 侧写的 _seedre*.log / restore-task.conf）
    # 这些文件不应该被移到根目录，swap 后应删除
    case "$b" in
        _seedre*.log|restore-task.conf|restore-task.json|.zj-trash-boot-cleanup)
            rm -f "$d" 2>/dev/null
            continue;;
    esac
    if [ -e "$M/$b" ]; then
        # H1：删冲突项前必须确认「旧项已安全落到 ~old」。此阶段根上非特殊项
        # 要么已搬进 ~old、要么是特殊项（删不掉会在上一阶段就中止）。
        case "$b" in
            '$RECYCLE.BIN'|'System Volume Information'|pagefile.sys|swapfile.sys|hiberfil.sys)
                # 卷级项保留现有（PIT-292：不用镜像副本覆盖，更不能递归删）。
                say "skip volume-level conflict: $b"
                continue;;
            *)
                if [ ! -e "$_old_target/$b" ]; then
                    say "ERROR: conflict $b at root but old copy is NOT in old target; refuse to delete"
                    _new_fail=1
                    continue
                fi;;
        esac
        # 到这里只可能是非特殊项（正常路径下根上已清空）。不用递归删除，
        # 以免再次踩到 PIT-292 的卷元数据风险：空目录 rmdir，单文件 rm -f。
        if [ -d "${M:?}/$b" ]; then
            rmdir "${M:?}/$b" 2>/dev/null || {
                say "ERROR: conflict $b at root is a non-empty directory; refuse to delete"
                _new_fail=1
                continue
            }
        else
            rm -f "${M:?}/$b" 2>/dev/null || {
                say "ERROR: clear conflict $b failed"
                _new_fail=1
                continue
            }
        fi
    fi
    mv "$d" "$M/$b" 2>/dev/null || {
        say "ERROR: move new $b -> root failed"
        _new_fail=1
    }
done
if [ "$_new_fail" -ne 0 ]; then
    abort_swap 4 "new tree swap incomplete; ~new kept for diagnosis (do NOT boot new system)"
fi

# ── 交换后校验（H1）：关键系统文件必须真的落到根上 ──
if [ ! -f "$M/Windows/System32/winload.exe" ] && \
   [ ! -f "$M/Windows/System32/winload.efi" ]; then
    abort_swap 5 "post-swap verify failed: Windows\\System32\\winload.exe/.efi missing"
fi
say "post-swap verify ok (Windows\\System32\\winload present)"

# ── 删 ~new（用户 2026-11-09 定案：一定要达成删除目标，但不得因此误报还原失败）──
# 四段降级：
#   ① 单文件删 .zj-done 后 rmdir（交换成功后 ~new 必然是空目录）；
#   ② 删不掉 → 改名进盘根隐藏容器 .zj-trash/new-<ts>（Windows 启动时清空）；
#   ③ 改名也失败 → 先删 .zj-done（废掉"合格证"，避免被当成完整 ~new 复用），
#      再在盘根落 .zj-new-del-request（Windows 进程序即删，删不净登记开机任务重试）；
#   ④ 以上都失败 → 只记 ERROR 日志（交换本身已成功，不能报"还原失败"，也不能
#      说"目标盘未改动"）。
_nnew_gone=0
if [ "${ZJ_SWAP_FAIL_RM_NEW:-0}" = "1" ]; then
    _nnew_gone=0   # 测试钩子：模拟删除 ~new 失败（生产不设置）
else
    # 交换完成后 ~new 只剩 .zj-done/.zj-universal-failed：只做单文件删除 + rmdir，
    # 不用 rm -rf 递归（PIT-292：递归删除才是卷元数据损坏的风险源）。
    rm -f "$M/~new/.zj-done" "$M/~new/.zj-universal-failed" 2>/dev/null
    rmdir "$M/~new" 2>>/tmp/zjmnt.err && _nnew_gone=1
fi
[ -e "$M/~new" ] || _nnew_gone=1
if [ "$_nnew_gone" -eq 0 ]; then
    _nts="$M/.zj-trash/new-$(date +%Y%m%d-%H%M%S)"
    say "WARN: remove ~new failed -> move into .zj-trash; Windows startup will delete it"
    if [ "${ZJ_SWAP_FAIL_MV_NEW:-0}" != "1" ] && \
       mkdir -p "$M/.zj-trash" 2>>/tmp/zjmnt.err && \
       mv "$M/~new" "$_nts" 2>>/tmp/zjmnt.err; then
        _nnew_gone=1
        say "~new moved into .zj-trash (cleanup deferred to Windows startup)"
    fi
fi
if [ "$_nnew_gone" -eq 0 ]; then
    rm -f "$M/~new/.zj-done" "$M/~new/.zj-universal-failed" 2>/dev/null
    : > "$M/.zj-new-del-request" 2>>/tmp/zjmnt.err
    if [ -f "$M/.zj-new-del-request" ]; then
        say "WARN: ~new not removable -> cleanup request recorded; new system is in place, remaining cleanup will finish on Windows startup"
    else
        say "ERROR: ~new not removable and cleanup request NOT recorded (manual cleanup needed)"
    fi
fi
sync

# PIT-292：救援层不递归删除任何旧系统树（~discard / ~delete-*）。
# ntfs3 会漏删并留下 $Extend\$Reparse 孤儿索引项，新系统首启 setupcl 撞上就
# c000000d 放弃整个 specialize 阶段，OOBE 永远失败。改名让位即可，删除由新系统
# 首启的 Windows 清理完成（见 ops_staged.cpp 生成的 zj-swap-cleanup.cmd）。
if [ "$OLD_DISP" = "keep_existing" ]; then
    say "keep_existing: current system kept at ~discard"
    say "deletion deferred to Windows first boot"
elif [ -n "$_DELETE_OLD" ]; then
    say "replace: previous ~old kept at $(basename "$_DELETE_OLD")"
    say "deletion deferred to Windows first boot"
fi
sync

# H4.5：keep_old=0 不再当场删 ~old。旧系统保留到新系统首次成功开机，由
# zj-swap-cleanup.cmd（RunOnce，见 ops_staged.cpp）确认 ~new 不存在后才删；
# 起不来时可「返回旧系统」。keep_old=1 由 Windows 侧菜单向用户确认删除。
if [ "${ZJ_KEEP_OLD:-1}" = "0" ]; then
    say "keep_old=0 -> ~old retained until new system first successful boot (RunOnce cleanup)"
else
    say "keep_old=1 -> ~old retained for 'return to old system'"
fi
say "swap done (old tree kept at ~old)"
umount "$M" 2>/dev/null
exit 0
