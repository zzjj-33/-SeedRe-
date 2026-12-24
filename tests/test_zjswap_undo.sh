#!/bin/sh
# PIT-249 回归：zjswap-undo.sh 必须能收场「正向交换 zjswap.sh 做到一半断电」。
#
# 现场特征：~new 是待换入的新树（有 .zj-done、没有 .zj-undo-phase），根上已没有
# Windows（被 zjswap 搬进了 ~old）。旧实现会 exit 3（把它当成"暂存后重启"），
# 于是救援层三选一里唯一能救回旧系统的 [1] 回滚选项实际不可用。
#
# 做法：不碰真实块设备 —— 用测试 stub 提供 say/mnt_ntfs，在临时目录造盘面。
# 断言：
#   A 正常「返回旧系统」→ rc 0，根上是旧系统，~new/~old 清空；
#   B 正向交换中断（根无 Windows）→ rc 0，~old 回到根，~new 删除；
#   C 根仍有 Windows（只是暂存了新树）→ rc 3，**一个文件都不动**（绝不误删现系统）；
#   D 反向交换续做（phase=2）仍然可用 → rc 0。
set -u

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
SCRIPT=$ROOT/bootfiles/zjswap-undo.sh
mkdir -p "$ROOT/temp/scratch"
WORK=$(mktemp -d "$ROOT/temp/scratch/zjundo-XXXXXX")
trap 'rm -rf "$WORK"' EXIT

STUB="$WORK/zjlog-stub.sh"
{
    echo 'say(){ printf "%s\n" "$*" >> "$ZJ_TEST_OUT"; }'
    echo 'logonly(){ :; }'
    echo 'zj_ascii(){ printf "%s" "$1"; }'
    echo 'mnt_ntfs(){ return 0; }'
    echo 'mv(){ case "${ZJ_FAIL_MOVE:-}:$1" in old-users:*/~old/Users|root-users:*/disk/Users|phase:*/.zj-undo-phase.tmp) return 1;; esac; command mv "$@"; }'
} > "$STUB"

FAILED=0
fail(){ echo "FAIL: $*"; FAILED=1; }

# 造一个"根上系统 + ~old 旧系统"的最小盘面；$1=case 名，$2=root-has-windows(1/0)
mkcase(){
    _t="$WORK/$1"
    _m="$_t/disk"
    mkdir -p "$_m/Windows/System32"
    : > "$_m/Windows/System32/new-system.txt"
    mkdir -p "$_m/~old/Windows/System32"
    : > "$_m/~old/Windows/System32/old-system.txt"
    if [ "$2" = "0" ]; then
        # 正向交换已经把根上的 Windows 搬走
        rm -rf "$_m/Windows"
        mkdir -p "$_m/Users"
        : > "$_m/Users/leftover.txt"
    fi
    echo "$_m"
}

run_undo(){
    _ru_src="${2:-}"
    if [ -n "$_ru_src" ]; then
        ZJ_TEST_OUT="$1/out.log" ZJ_LOG_SH="$STUB" ZJ_UNDO_SOURCE="$_ru_src" \
            sh "$SCRIPT" /dev/null "$1" >"$1/run.log" 2>&1
    else
        ZJ_TEST_OUT="$1/out.log" ZJ_LOG_SH="$STUB" \
            sh "$SCRIPT" /dev/null "$1" >"$1/run.log" 2>&1
    fi
    echo $?
}

# ── A：正常返回旧系统 ──
MA=$(mkcase A 1)
rc=$(run_undo "$MA")
[ "$rc" = "0" ] || fail "A: exit=$rc (want 0)"
[ -f "$MA/Windows/System32/old-system.txt" ] || fail "A: old system not restored at root"
[ -f "$MA/Windows/System32/new-system.txt" ] && fail "A: new system still at root"
[ -e "$MA/~old" ] && fail "A: ~old left behind"
[ -e "$MA/~new" ] && fail "A: ~new left behind"

# ── B：正向交换中途断电（根无 Windows，~new 带 .zj-done）──
MB=$(mkcase B 0)
mkdir -p "$MB/~new/Windows/System32"
: > "$MB/~new/Windows/System32/winload.exe"
printf '12345' > "$MB/~new/.zj-done"
rc=$(run_undo "$MB")
[ "$rc" = "0" ] || fail "B: exit=$rc (want 0; interrupted forward swap must be recoverable)"
[ -f "$MB/Windows/System32/old-system.txt" ] || fail "B: ~old was not restored to root"
[ -e "$MB/~new" ] && fail "B: ~new (staged new tree) was not discarded"
[ -e "$MB/~old" ] && fail "B: ~old left behind"
[ -f "$MB/Users/leftover.txt" ] || fail "B: unrelated root entry was lost"

# ── C：根上系统完好、只是暂存了新树 → 必须 refuse（一个文件都不动）──
MC=$(mkcase C 1)
mkdir -p "$MC/~new/Windows/System32"
: > "$MC/~new/Windows/System32/winload.exe"
printf '12345' > "$MC/~new/.zj-done"
rc=$(run_undo "$MC")
[ "$rc" = "3" ] || fail "C: exit=$rc (want 3; healthy root with staged ~new must be refused)"
[ -f "$MC/Windows/System32/new-system.txt" ] || fail "C: current system was modified"
[ -f "$MC/~old/Windows/System32/old-system.txt" ] || fail "C: ~old was modified"
[ -f "$MC/~new/.zj-done" ] || fail "C: staged ~new was modified"
grep -q "leftover ~new present" "$MC/out.log" || fail "C: refusal reason not logged"

# ── D：反向交换续做（phase=2）→ 仍按 L6/L7 收场 ──
MD=$(mkcase D 0)
mkdir -p "$MD/~new"
printf 'phase=2\n' > "$MD/~new/.zj-undo-phase"
rc=$(run_undo "$MD")
[ "$rc" = "0" ] || fail "D: exit=$rc (want 0; phase=2 resume must finish)"
[ -f "$MD/Windows/System32/old-system.txt" ] || fail "D: phase=2 resume did not restore ~old"
[ -e "$MD/~new" ] && fail "D: ~new left behind after phase=2 resume"

# ── E：盘根保护容器与旧版 Users-only 残留不参与反向交换 ──
ME=$(mkcase E 1)
mkdir -p "$ME/.zj-rollback/old-previous/Users" "$ME/.zj-trash/old-legacy/Users"
printf 'protected' > "$ME/.zj-rollback/old-previous/Users/keep.txt"
printf 'legacy' > "$ME/.zj-trash/old-legacy/Users/keep.txt"
: > "$ME/.zj-trash-boot-cleanup"
: > "$ME/~old/.zj-trash-boot-cleanup"
rc=$(run_undo "$ME")
[ "$rc" = "0" ] || fail "E: return-old failed with protected containers"
[ "$(cat "$ME/.zj-rollback/old-previous/Users/keep.txt")" = "protected" ] || fail "E: protection container was deleted"
[ "$(cat "$ME/.zj-trash/old-legacy/Users/keep.txt")" = "legacy" ] || fail "E: legacy Users-only data was deleted"
[ -e "$ME/.zj-trash-boot-cleanup" ] && fail "E: legacy cleanup guard was restored"

# ── F：旧版搬进 ~old/~new 的保护容器先移出，L7 不得连带删除 ──
MF=$(mkcase F 0)
mkdir -p "$MF/~new/.zj-rollback/old-new/Users" "$MF/~old/.zj-trash/old-old/Users"
printf 'phase=2\n' > "$MF/~new/.zj-undo-phase"
printf 'from-new' > "$MF/~new/.zj-rollback/old-new/Users/new-sentinel.txt"
printf 'from-old' > "$MF/~old/.zj-trash/old-old/Users/old-sentinel.txt"
rc=$(run_undo "$MF")
[ "$rc" = "0" ] || fail "F: return-old failed when preserving nested containers"
[ "$(find "$MF/.zj-rollback" -name new-sentinel.txt | wc -l)" -eq 1 ] || fail "F: nested ~new recovery copy was lost"
[ "$(find "$MF/.zj-rollback" -name old-sentinel.txt | wc -l)" -eq 1 ] || fail "F: nested ~old recovery copy was lost"
[ -e "$MF/~new" ] && fail "F: consumed ~new remained"
[ -e "$MF/~old" ] && fail "F: consumed ~old remained"

# ── G：嵌套保护区迁移失败时，拒绝后续清理，原数据完整 ──
MG=$(mkcase G 1)
mkdir -p "$MG/~old/.zj-rollback/Users"
printf 'keep' > "$MG/~old/.zj-rollback/Users/sentinel.txt"
: > "$MG/.zj-rollback"
rc=$(run_undo "$MG")
[ "$rc" = "1" ] || fail "G: protection failure must stop return-old"
[ -f "$MG/~old/.zj-rollback/Users/sentinel.txt" ] || fail "G: nested recovery data was deleted"
[ -f "$MG/Windows/System32/new-system.txt" ] || fail "G: current root was modified after protection failure"

# H/I: real rename failure stops all destructive cleanup; retry completes.
for fault in old-users root-users; do
    MH=$(mkcase "$fault" 1)
    mkdir -p "$MH/Users" "$MH/~old/Users"
    printf 'old-profile' > "$MH/~old/Users/profile.txt"
    printf 'new-profile' > "$MH/Users/profile.txt"
    export ZJ_FAIL_MOVE="$fault"
    rc=$(run_undo "$MH")
    unset ZJ_FAIL_MOVE
    [ "$rc" != 0 ] || fail "$fault: rename failure reported success"
    [ "$(cat "$MH/~old/Users/profile.txt" 2>/dev/null)" = old-profile ] || fail "$fault: unique old profile lost"
    [ -d "$MH/~new" ] || fail "$fault: staging tree deleted after failed move"
    rc=$(run_undo "$MH")
    [ "$rc" = 0 ] || fail "$fault: retry failed ($rc)"
    [ "$(cat "$MH/Users/profile.txt" 2>/dev/null)" = old-profile ] || fail "$fault: retry did not return old profile"
done

# J: phase 2 interruption AFTER Windows was already returned to the root.
MJ=$(mkcase J 0)
mkdir -p "$MJ/~new" "$MJ/~old/Users"
printf 'phase=2\n' > "$MJ/~new/.zj-undo-phase"
printf 'old-profile' > "$MJ/~old/Users/profile.txt"
mv "$MJ/~old/Windows" "$MJ/Windows"
rc=$(run_undo "$MJ")
[ "$rc" = 0 ] || fail "J: phase2 after Windows move cannot resume"
[ "$(cat "$MJ/Users/profile.txt" 2>/dev/null)" = old-profile ] || fail "J: old Users not restored"

# K: a marker publication failure must happen BEFORE any root moves.
MK=$(mkcase K 1)
export ZJ_FAIL_MOVE=phase
rc=$(run_undo "$MK")
unset ZJ_FAIL_MOVE
[ "$rc" != 0 ] || fail "K: failed phase publication reported success"
[ -f "$MK/Windows/System32/new-system.txt" ] || fail "K: root changed before durable marker"
[ -f "$MK/~old/Windows/System32/old-system.txt" ] || fail "K: old tree changed before durable marker"

# M: 旧任务 keep_existing：当前系统在 ~discard，更早的旧系统在 ~old。
#    “返回安装前系统”必须返回 ~discard，并保留 ~old（旧系统只保留一个）。
MM=$(mkcase M 1)
mkdir -p "$MM/~discard/Windows/System32"
: > "$MM/~discard/Windows/System32/preinstall.txt"
printf 'keep-previous' > "$MM/~old/previous.txt"
rc=$(run_undo "$MM" "~discard")
[ "$rc" = "0" ] || fail "M: exit=$rc (want 0; return ~discard)"
[ -f "$MM/Windows/System32/preinstall.txt" ] || fail "M: pre-install system not restored"
[ -e "$MM/~discard" ] && fail "M: consumed ~discard left behind"
[ -f "$MM/~old/previous.txt" ] || fail "M: previous ~old was not preserved"
[ -e "$MM/~new" ] && fail "M: ~new left behind"

# N: ~discard 来源 + ~old 缺失仍可返回当前系统（旧任务可能已清过更早的 old）。
MN=$(mkcase N 1)
mkdir -p "$MN/~discard/Windows/System32"
: > "$MN/~discard/Windows/System32/preinstall.txt"
rm -rf "$MN/~old"
rc=$(run_undo "$MN" "~discard")
[ "$rc" = "0" ] || fail "N: exit=$rc (want 0; ~discard without ~old)"
[ -f "$MN/Windows/System32/preinstall.txt" ] || fail "N: pre-install system not restored"

# P: 交换把部分新文件搬进根后失败（根仍有 Windows、~new 带 .zj-done）。
#    救援菜单 [4] 明确同意返回时，部分新树进 .zj-trash，来源 ~discard 回根，
#    ~old（更早的旧系统）保留；不能静默删掉部分新树。
MP=$(mkcase P 1)
mkdir -p "$MP/~discard/Windows/System32" "$MP/~new/Windows/System32"
: > "$MP/~discard/Windows/System32/preinstall.txt"
: > "$MP/~new/Windows/System32/staged.txt"
printf 'keep-previous' > "$MP/~old/previous.txt"
printf '12345' > "$MP/~new/.zj-done"
export ZJ_UNDO_PARTIAL=1
rc=$(run_undo "$MP" "~discard")
unset ZJ_UNDO_PARTIAL
[ "$rc" = "0" ] || fail "P: exit=$rc (want 0; partial root + ~discard return)"
[ -f "$MP/Windows/System32/preinstall.txt" ] || fail "P: pre-install system not restored"
[ -e "$MP/~discard" ] && fail "P: consumed ~discard left behind"
[ -e "$MP/~new" ] && fail "P: ~new left behind"
[ -f "$MP/~old/previous.txt" ] || fail "P: previous ~old was not preserved"
[ "$(find "$MP/.zj-trash" -name new-system.txt | wc -l)" -ge 1 ] || fail "P: partial new root was deleted instead of trashed"

# L: rescue/software home at root stays available during retries and afterwards.
ML=$(mkcase L 1)
mkdir -p "$ML/SeedRecover/boot"
printf 'kernel' > "$ML/SeedRecover/boot/vmlinuz-zjrestore"
printf 'tool' > "$ML/SeedRecover/SeedRecoverUI.exe"
rc=$(run_undo "$ML")
[ "$rc" = 0 ] || fail "L: return failed"
[ -f "$ML/SeedRecover/boot/vmlinuz-zjrestore" ] || fail "L: live rescue kernel removed"
[ -f "$ML/SeedRecover/SeedRecoverUI.exe" ] || fail "L: retained software home removed"

if [ "$FAILED" -ne 0 ]; then
    echo "test_zjswap_undo: FAIL"
    exit 1
fi
echo "test_zjswap_undo: PASS (12 cases; failures, resume and protected data)"
