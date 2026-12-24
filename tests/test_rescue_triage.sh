#!/bin/bash
# 2026-11-14 用户第 8-10 条：Linux 首屏改为**全自动**，不再让人三选一、不空等。
# 做法：从 bootfiles/alpine/init 抽出 triage_previous() 本体，在隔离的 stub
# 环境里喂 EOF / 半截输入，断言：
#   ① 已暂存 action=returnold → 直接放行，沿既定动作继续；
#   ② 有可续做任务 → 直接继续（不打印选择、不重启、不等待）；
#   ③ 无任务、无中断证据（~old 只是保留的一代）→ 继续正常流程，不写盘；
#   ④ 无任务但 ~new/.zj-done 完整（交换中断）→ 报错并自动回滚，只重启一次；
#   ⑤ 自动回滚被拒（rc!=0）→ 只报错返回，不循环菜单、不重试写盘。
# 只跑 bash，不碰任何真实块设备。
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
INIT="$ROOT/bootfiles/alpine/init"
WORK=$(mktemp -d 2>/dev/null || mktemp -d -t zjtriage)
OUT="$WORK/out"
: > "$OUT"
trap 'rm -rf "$WORK"' EXIT

# ---- 被 triage_previous 依赖的最小 stub（磁盘一律不碰）----
say() { printf '%s\n' "$*" >> "$OUT"; }
say2() { printf '%s\n' "$1" >> "$OUT"; }
find_old_part() { echo /dev/fake; }
has_old_tree() { return 0; }
show_support() { :; }
clear_stale_task() { :; }
mark_pending_task() { :; }
sync() { :; }
sleep() { :; }
REBOOTS=0
reboot_now() { REBOOTS=$((REBOOTS + 1)); say "STUB reboot_now"; }
# 自动回滚路径：stub `sh`（脚本用 `sh <zjswap-undo.sh> ...`），由 SH_RC 控制结果。
# 生产代码先 `command -v zjswap-undo.sh`，所以这里放一个假的到 PATH 即可命中。
SH_RC=0
sh() { return "${SH_RC:-0}"; }
mkdir -p "$WORK/bin"
: > "$WORK/bin/zjswap-undo.sh"
PATH="$WORK/bin:$PATH"
poweroff() { :; }
halt() { :; }

eval "$(sed -n '/^triage_previous(){/,/^}/p' "$INIT")" || {
    echo "FAIL: cannot extract triage_previous() from $INIT" >&2
    exit 1
}
type triage_previous >/dev/null 2>&1 || {
    echo "FAIL: triage_previous() not defined after extraction" >&2
    exit 1
}

# ---- PIT-249：抽 has_new_tree()，用 stub mount 造 /tmp/zj_new_chk 现场 ----
eval "$(sed -n '/^has_new_tree(){/,/^}/p' "$INIT")" || {
    echo "FAIL: cannot extract has_new_tree() from $INIT" >&2
    exit 1
}
type has_new_tree >/dev/null 2>&1 || {
    echo "FAIL: has_new_tree() not defined after extraction" >&2
    exit 1
}
# ---- 审查用例：~old 无 Windows（早期中断）不得被当成"上次任务未确认" ----
eval "$(sed -n '/^has_old_tree(){/,/^}/p' "$INIT")" || {
    echo "FAIL: cannot extract has_old_tree() from $INIT" >&2
    exit 1
}
type has_old_tree >/dev/null 2>&1 || {
    echo "FAIL: has_old_tree() not defined after extraction" >&2
    exit 1
}
# ---- PIT-282：读 ~old/SeedRecover.txt 的处理状态 ----
eval "$(sed -n '/^old_tree_state(){/,/^}/p' "$INIT")" || {
    echo "FAIL: cannot extract old_tree_state() from $INIT" >&2
    exit 1
}
type old_tree_state >/dev/null 2>&1 || {
    echo "FAIL: old_tree_state() not defined after extraction" >&2
    exit 1
}
MOUNT_NEW=0          # 1 = 挂载后造出 ~new/.zj-done
MOUNT_OLD=1          # 1 = ~old/Windows 在；2 = ~old 在但没有 Windows（早期中断）
MOUNT_STATE=""       # 非空 = ~old/Windows/SeedRecover.txt 写入该 state
mount() {
    case "$4" in
        /tmp/zj_new_chk)
            mkdir -p /tmp/zj_new_chk
            if [ "$MOUNT_NEW" = "1" ]; then
                mkdir -p /tmp/zj_new_chk/~new
                : > /tmp/zj_new_chk/~new/.zj-done
            fi
            return 0
            ;;
        /tmp/zj_old_chk)
            mkdir -p /tmp/zj_old_chk
            case "$MOUNT_OLD" in
                1) mkdir -p /tmp/zj_old_chk/~old/Windows ;;
                2) mkdir -p /tmp/zj_old_chk/~old ;;
            esac
            return 0
            ;;
        /tmp/zj_old_state)
            mkdir -p /tmp/zj_old_state/~old/Windows
            if [ -n "$MOUNT_STATE" ]; then
                printf 'record_version=1\nstate=%s\n' "$MOUNT_STATE" \
                    > /tmp/zj_old_state/~old/Windows/SeedRecover.txt
            fi
            return 0
            ;;
    esac
    return 0
}
ntfs-3g() { return 1; }
umount() { :; }
timeout() { shift; "$@"; }

fail() { echo "FAIL: $*" >&2; exit 1; }
reset_case() { : > "$OUT"; REBOOTS=0; MOUNT_NEW=0; MOUNT_OLD=1; MOUNT_STATE=""; SH_RC=0; rm -rf /tmp/zj_new_chk /tmp/zj_old_chk /tmp/zj_old_state; }

# ① 已暂存 returnold：放行，不打印三选一
reset_case
triage_previous /dev/fake 1 returnold >/dev/null 2>&1
[ "$?" -eq 0 ] || fail "case1: triage_previous did not return 0 for staged returnold"
grep -q "skip 'unconfirmed task' guard" "$OUT" || fail "case1: skip message missing"
grep -q "上次任务未确认" "$OUT" && fail "case1: guard menu was shown for returnold"
[ "$REBOOTS" -eq 0 ] || fail "case1: unexpected reboot"

# ② 有可续做任务 → 直接继续（不打印选择、不等待、不重启）
reset_case
triage_previous /dev/fake 1 "" </dev/null >/dev/null 2>&1
[ "$?" -eq 0 ] || fail "case2: did not return 0"
[ "$REBOOTS" -eq 0 ] || fail "case2: unattended path rebooted instead of continuing"
grep -q "continue automatically" "$OUT" || fail "case2: auto-continue message missing"
grep -q "上次任务未确认" "$OUT" && fail "case2: interactive menu was still printed"

# ③ 无任务、无中断证据 → 继续正常流程（不等待/不重启/不写盘）
reset_case
triage_previous /dev/fake 0 "" </dev/null >/dev/null 2>&1
[ "$?" -eq 0 ] || fail "case3: did not return 0"
[ "$REBOOTS" -eq 0 ] || fail "case3: unexpected reboot"
grep -q "continue (no disk writes)" "$OUT" || fail "case3: continue message missing"
grep -q "上次任务未确认" "$OUT" && fail "case3: interactive menu was still printed"

# ④ 无任务 + ~new/.zj-done 完整（交换中断）→ 报错并自动回滚，只重启一次
reset_case
MOUNT_NEW=1
SH_RC=0
triage_previous /dev/fake 0 "" </dev/null >/dev/null 2>&1
[ "$REBOOTS" -eq 1 ] || fail "case4: expected exactly 1 reboot, got $REBOOTS"
grep -q "interrupted swap detected" "$OUT" || fail "case4: interrupted swap not reported"
grep -q "automatic rollback to the old system" "$OUT" || fail "case4: rollback not announced"
grep -q "rollback OK" "$OUT" || fail "case4: rollback success message missing"

# ⑤ 自动回滚被拒（~old 不完整 rc=2）→ 只报错返回，不循环/不重启
reset_case
MOUNT_NEW=1
SH_RC=2
triage_previous /dev/fake 0 "" </dev/null >/dev/null 2>&1
[ "$?" -eq 0 ] || fail "case5: did not return 0 after refused rollback"
[ "$REBOOTS" -eq 0 ] || fail "case5: unexpected reboot after refused rollback"
grep -q "rollback not run" "$OUT" || fail "case5: refusal not reported"
n=$(grep -c "interrupted swap detected" "$OUT")
[ "$n" -eq 1 ] || fail "case5: triage retried $n times"

# ⑤ ~new/.zj-done 存在 → has_new_tree 判为"交换中断现场"
rm -rf /tmp/zj_new_chk; MOUNT_NEW=1
has_new_tree /dev/fake >/dev/null 2>&1 || fail "case5: ~new/.zj-done was not detected"
# ⑥ ~new 在但没有 .zj-done（未完成暂存）→ 不算中断现场
rm -rf /tmp/zj_new_chk; MOUNT_NEW=0
mkdir -p /tmp/zj_new_chk/~new
has_new_tree /dev/fake >/dev/null 2>&1 && fail "case6: ~new without .zj-done must not count"
# ⑦ ~old/Windows 存在 → has_old_tree 判为真（上次中断现场）
rm -rf /tmp/zj_old_chk; MOUNT_OLD=1
has_old_tree /dev/fake >/dev/null 2>&1 || fail "case7: ~old/Windows was not detected"
# ⑧ ~old 在但没有 Windows（早期中断，备份还没成形）→ 假：
#    不弹三选一；lite 重跑由 zjswap.sh L1 以 exit 3 拒绝（见 test_zjswap.sh E）
rm -rf /tmp/zj_old_chk; MOUNT_OLD=2
has_old_tree /dev/fake >/dev/null 2>&1 && fail "case8: ~old without Windows must not count"
# ⑨ 审查用例 4（假阳性回归）：~new 在但 .zj-done 已删 → has_new_tree 假 → _zb_hit=0
#    已有 ⑥ 覆盖同一现场；这里再钉住 _zb_hit 的接线（必须是"~old 命中且 ~new 完整"）
rm -rf /tmp/zj_new_chk /tmp/zj_old_chk; MOUNT_NEW=0; MOUNT_OLD=1
mkdir -p /tmp/zj_new_chk/~new
has_new_tree /dev/fake >/dev/null 2>&1 && fail "case9: ~new without .zj-done must not count"
grep -Fq 'if [ -n "$_zb_dev" ] && has_new_tree "$_zb_dev"; then _zb_hit=1; fi' "$INIT" \
    || fail "case9: _zb_hit is not gated by has_new_tree (false positive can come back)"
# ⑪ 有合法处理记录（keep-no-prompt）→ 不把用户保留的 ~old 当“上次任务未确认”
reset_case
MOUNT_STATE=keep-no-prompt
triage_previous /dev/fake 1 "" </dev/null >/dev/null 2>&1
[ "$?" -eq 0 ] || fail "case11: did not return 0 for recorded kept old"
grep -q "上次任务未确认" "$OUT" && fail "case11: menu shown for a recorded kept old system"
grep -q "recorded generation" "$OUT" || fail "case11: skip reason missing"
[ "$REBOOTS" -eq 0 ] || fail "case11: unexpected reboot"

# ⑫ 无处理记录 + 无任务 + 无 ~new → 不弹选择，继续正常流程
reset_case
triage_previous /dev/fake 1 "" </dev/null >/dev/null 2>&1
grep -q "上次任务未确认" "$OUT" && fail "case12: no-record ~old must not prompt"
grep -q "continue automatically" "$OUT" || fail "case12: auto-continue missing"

# ⑩ 挂载失败（两种驱动都失败）→ 保守判定为否，不得误报中断
rm -rf /tmp/zj_new_chk; MOUNT_NEW=0
mount() { return 1; }
has_new_tree /dev/fake >/dev/null 2>&1 && fail "case10: mount failure must be treated as no-new-tree"

echo "test_rescue_triage: PASS (12 cases)"
