#!/bin/sh
# H1 回归（P0 数据安全）：zjswap.sh 交换失败必须 fail-closed。
#
# 做法：不接触真实磁盘 —— 用 ZJ_SWAP_TEST_ROOT 让脚本在临时目录上演练，
#      用 ZJ_SWAP_FAIL_OLD 注入「某个旧项 move 必失败」（脚本内建的测试钩子）。
#
# 断言（任一不过即非零退出）：
#   A 注入旧项 move 失败 → 退出码 4；~new 保留；已搬走的旧项被回滚回根；无 ~old 残留
#   B 全部成功 → 退出码 0；~new 被删除；~old 保留（H4.5 可回退）
#   C 缺 .zj-done → 退出码 2；旧树一根汗毛都没动
#   D 新树缺 winload → 退出码 5；~new 保留（不删现场）
#   E 根上已有 ~old → 改名成 ~delete-* 让位后照常交换（不再拒绝）
#   F 上一代 ~old 只改名让位（PIT-292：救援层不递归删旧树），交换仍成功
#   G 改名失败 → 留 .zj-old-del-request 交 Windows 开机任务重试
#   H ~new 删不掉 → 搬进 .zj-trash/new-*，交换仍算成功（exit 0）
#   I ~new 删不掉且改名失败 → 删合格证 + 落 .zj-new-del-request（交换仍 exit 0）
#   J 盘根 .zj-trash 不参与搬移（正向交换必须原样跳过）
#   K 根里没有 Windows（交换被打断）→ ~old 是唯一旧系统，只能改名进 .zj-rollback
#   L 用户选了「保留旧系统」（.zj-keepold）→ 同样只改名，不得 rm
set -u

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
SCRIPT=${ZJ_SWAP_SCRIPT:-$ROOT/bootfiles/zjswap.sh}
LOG_SH=$ROOT/bootfiles/zjlog.sh
FAILED=0

fail() {
    echo "FAIL: $*"
    FAILED=1
}

# 造一个最小旧树 + 新树；回显测试根目录
mkcase() {
    _t=$(mktemp -d)
    _m=$_t/disk
    mkdir -p "$_m/Windows/System32" "$_m/Users"
    : > "$_m/Windows/System32/ntoskrnl.exe"
    : > "$_m/Users/a.txt"
    mkdir -p "$_m/~new/Windows/System32"
    : > "$_m/~new/Windows/System32/winload.exe"
    printf '12345' > "$_m/~new/.zj-done"
    echo "$_t"
}

# 跑一次交换；第 1 个参数是测试根，第 2 个是注入失败的旧项名（可空）
run_swap() {
    ZJ_SWAP_TEST_ROOT="$1/disk" \
    ZJ_LOG_SH="$LOG_SH" \
    ZJ_SWAP_FAIL_OLD="${2:-}" \
    ZJ_OLD_DISPOSITION="${3:-}" \
        sh "$SCRIPT" /dev/null "$1/disk" >"$1/out.log" 2>&1
    echo $?
}

# ── A：旧项 move 失败 → 必须非零退出 + 回滚 + 保留 ~new ──
TA=$(mkcase); MA=$TA/disk
rcA=$(run_swap "$TA" Users)
[ "$rcA" = "4" ] || fail "A: exit=$rcA (want 4)"; 
[ -e "$MA/~new/.zj-done" ] || fail "A: ~new was removed (must be kept)"
[ -e "$MA/Windows" ] || fail "A: rollback did not restore Windows to root"
[ -e "$MA/Users" ] || fail "A: Users vanished"
[ -e "$MA/~old" ] && fail "A: ~old left behind after rollback"
[ -e "$MA/Windows/System32/winload.exe" ] && fail "A: new tree leaked into root"

# ── B：正常交换 → 退出 0，~new 删除，~old 保留 ──
TB=$(mkcase); MB=$TB/disk
rcB=$(run_swap "$TB" "")
[ "$rcB" = "0" ] || fail "B: exit=$rcB (want 0)
$(cat "$TB/out.log" 2>/dev/null)"
[ -e "$MB/~new" ] && fail "B: ~new not removed after success"
[ -e "$MB/Windows/System32/winload.exe" ] || fail "B: new winload missing at root"
[ -e "$MB/~old/Windows" ] || fail "B: old system not preserved in ~old (H4.5)"
[ -f "$MB/~old/Windows/SeedRecover.txt" ] || fail "B: first-use record missing"
grep -q '^state=pending$' "$MB/~old/Windows/SeedRecover.txt" 2>>"$TB/out.log" || fail "B: pending choice missing"
grep -q '^software_version=' "$MB/~old/Windows/SeedRecover.txt" 2>>"$TB/out.log" || fail "B: software version missing"

# ── C：缺完成标记 → 退出 2，旧树原样 ──
TC=$(mkcase); MC=$TC/disk
rm -f "$MC/~new/.zj-done"
rcC=$(run_swap "$TC" "")
[ "$rcC" = "2" ] || fail "C: exit=$rcC (want 2)"
[ -e "$MC/Windows/System32/ntoskrnl.exe" ] || fail "C: old tree was touched"

# ── D：交换后校验失败（新树缺 winload）→ 退出 5，~new 保留 ──
TD=$(mkcase); MD=$TD/disk
rm -f "$MD/~new/Windows/System32/winload.exe"
rcD=$(run_swap "$TD" "")
[ "$rcD" = "5" ] || fail "D: exit=$rcD (want 5)
$(cat "$TD/out.log" 2>/dev/null)"
[ -e "$MD/~new" ] || fail "D: ~new removed although verify failed"

# ── E：根上已有 ~old（上次中断/早期退出）→ 删掉后照常交换（不再拒绝）──
# 用户 2026-11-09：软件绝不能因为 ~old 残留就报废；旧的这一代注定被顶替。
TE=$(mkcase); ME=$TE/disk
mkdir -p "$ME/~old"
rcE=$(run_swap "$TE" "")
[ "$rcE" = "0" ] || fail "E: exit=$rcE (want 0)
$(cat "$TE/out.log" 2>/dev/null)"
[ -e "$ME/Windows/System32/winload.exe" ] || fail "E: new tree not swapped in"
[ -e "$ME/~old/Windows" ] || fail "E: old system not preserved in ~old"
[ -e "$ME/~new" ] && fail "E: ~new not removed after success"
_st=$(ls -d "$ME"/~delete-* 2>/dev/null | head -n 1)
[ -n "$_st" ] || fail "E: stale ~old was not renamed to ~delete-* (PIT-292)"

# ── F：上一代 ~old 只改名让位，交换仍成功（PIT-292：救援层不递归删旧树）──
TF=$(mkcase); MF=$TF/disk
mkdir -p "$MF/~old"
: > "$MF/~old/stale-marker.txt"
rcF=$(run_swap "$TF" "")
[ "$rcF" = "0" ] || fail "F: exit=$rcF (want 0)
$(cat "$TF/out.log" 2>/dev/null)"
[ -e "$MF/Windows/System32/winload.exe" ] || fail "F: new tree not swapped in"
_st=$(ls -d "$MF"/~delete-* 2>/dev/null | head -n 1)
[ -n "$_st" ] && [ -e "$_st/stale-marker.txt" ] || \
    fail "F: stale ~old not preserved as ~delete-*"
grep -q 'defer deletion to Windows first boot' "$TF/out.log" || \
    fail "F: deferral reason missing"

# ── G：改名也失败 → 留清理请求，交 Windows 开机任务处理（不躲门外）──
TG=$(mkcase); MG=$TG/disk
mkdir -p "$MG/~old"
: > "$MG/~old/stale-marker.txt"
rcG=$(ZJ_SWAP_FAIL_MV_OLD=1 run_swap "$TG" "")
[ "$rcG" = "4" ] || fail "G: exit=$rcG (want 4)
$(cat "$TG/out.log" 2>/dev/null)"
[ -e "$MG/.zj-old-del-request" ] || fail "G: cleanup request marker missing"
[ -e "$MG/~old/stale-marker.txt" ] || fail "G: stale ~old must stay untouched"
_st=$(ls -d "$MG"/~delete-* 2>/dev/null | head -n 1)
[ -z "$_st" ] || fail "G: unexpected renamed dir in root"
grep -q 'cleanup request' "$TG/out.log" || fail "G: cleanup request reason missing"

# ── H：~new 删不掉 → 搬进 .zj-trash/new-*，交换仍成功（不误报还原失败）──
TH=$(mkcase); MH=$TH/disk
rcH=$(ZJ_SWAP_FAIL_RM_NEW=1 run_swap "$TH" "")
[ "$rcH" = "0" ] || fail "H: exit=$rcH (want 0)
$(cat "$TH/out.log" 2>/dev/null)"
[ -e "$MH/Windows/System32/winload.exe" ] || fail "H: new tree not swapped in"
[ -e "$MH/~new" ] && fail "H: ~new still at root (should be in .zj-trash)"
_st=$(ls -d "$MH/.zj-trash/"new-* 2>/dev/null | head -n 1)
[ -n "$_st" ] && [ -e "$_st/.zj-done" ] || fail "H: ~new not preserved in .zj-trash"
grep -q 'move into .zj-trash' "$TH/out.log" || fail "H: trash reason missing"

# ── I：~new 删不掉且改名也失败 → 删合格证 + 落 .zj-new-del-request，仍 exit 0 ──
TI=$(mkcase); MI=$TI/disk
rcI=$(ZJ_SWAP_FAIL_RM_NEW=1 ZJ_SWAP_FAIL_MV_NEW=1 run_swap "$TI" "")
[ "$rcI" = "0" ] || fail "I: exit=$rcI (want 0 — swap itself succeeded)
$(cat "$TI/out.log" 2>/dev/null)"
[ -e "$MI/.zj-new-del-request" ] || fail "I: delete request marker missing"
[ -e "$MI/~new/.zj-done" ] && fail "I: .zj-done must be removed (invalidate cert)"
[ -e "$MI/Windows/System32/winload.exe" ] || fail "I: new tree not swapped in"

# ── J：盘根 .zj-trash 原样保留（正向交换绝不搬它）──
TJ=$(mkcase); MJ=$TJ/disk
mkdir -p "$MJ/.zj-trash/old-20200101-000000"
: > "$MJ/.zj-trash/old-20200101-000000/keep.txt"
rcJ=$(run_swap "$TJ" "")
[ "$rcJ" = "0" ] || fail "J: exit=$rcJ (want 0)
$(cat "$TJ/out.log" 2>/dev/null)"
[ -e "$MJ/.zj-trash/old-20200101-000000/keep.txt" ] || \
    fail "J: .zj-trash was moved/removed by forward swap"
[ -e "$MJ/~new/.zj-trash" ] && fail "J: .zj-trash leaked into ~new"

# ── K：根里没有 Windows（上一轮交换被打断）→ ~old 是唯一旧系统，只能改名让位 ──
# 评审 R1（2026-11-10）：以前这里 rm -rf 会把用户唯一可启动的系统删掉。
TK=$(mkcase); MK=$TK/disk
mkdir -p "$MK/~old"
mv "$MK/Windows" "$MK/~old/Windows"        # 旧系统只存在于 ~old
mv "$MK/Users" "$MK/~old/Users"
rcK=$(run_swap "$TK" "")
[ "$rcK" = "0" ] || fail "K: exit=$rcK (want 0)
$(cat "$TK/out.log" 2>/dev/null)"
_st=$(ls -d "$MK/.zj-rollback/"old-* 2>/dev/null | head -n 1)
[ -n "$_st" ] || fail "K: interrupted old system was not moved into .zj-rollback (DATA LOSS)"
[ -e "$_st/Windows/System32/ntoskrnl.exe" ] || fail "K: preserved ~old lost its Windows tree"
[ -e "$MK/Windows/System32/winload.exe" ] || fail "K: new tree not swapped in"
[ -e "$MK/.zj-trash" ] && fail "K: protected old system must not enter automatic trash"
grep -q 'never delete' "$TK/out.log" || fail "K: keep-not-delete reason missing in log"

# ── L：用户明确保留（.zj-keepold）→ 同样只能改名让位，不得 rm ──
TL=$(mkcase); ML=$TL/disk
mkdir -p "$ML/~old"
mv "$ML/Windows" "$ML/~old/Windows"
: > "$ML/~old/.zj-keepold"
mkdir -p "$ML/Windows/System32"                # 根仍完整（模拟"中断后已恢复过"）
: > "$ML/Windows/System32/ntoskrnl.exe"
rcL=$(run_swap "$TL" "")
[ "$rcL" = "0" ] || fail "L: exit=$rcL (want 0)
$(cat "$TL/out.log" 2>/dev/null)"
_sl=$(ls -d "$ML/.zj-rollback/"old-* 2>/dev/null | head -n 1)
[ -n "$_sl" ] || fail "L: kept ~old was deleted instead of renamed"
[ -e "$_sl/.zj-keepold" ] || fail "L: kept ~old lost its keep marker"

# ── M：后续交换失败回滚也不能带走已有的独立保护树/legacy 用户数据 ──
TM=$(mkcase); MM=$TM/disk
mkdir -p "$MM/.zj-rollback/old-previous/Users" "$MM/.zj-trash/old-previous/Users"
printf 'protected' > "$MM/.zj-rollback/old-previous/Users/keep.txt"
printf 'legacy' > "$MM/.zj-trash/old-previous/Users/keep.txt"
rcM=$(run_swap "$TM" Users)
[ "$rcM" = "4" ] || fail "M: expected injected move failure"
[ "$(cat "$MM/.zj-rollback/old-previous/Users/keep.txt")" = "protected" ] || fail "M: rollback container was modified"
[ "$(cat "$MM/.zj-trash/old-previous/Users/keep.txt")" = "legacy" ] || fail "M: legacy Users-only tree was modified"
[ -e "$MM/~old/.zj-rollback" ] && fail "M: protection container entered ~old"

# ── N：旧镜像含同名管理容器时，不覆盖目标的独立保护树 ──
TN=$(mkcase); MN=$TN/disk
mkdir -p "$MN/.zj-rollback/old-previous" "$MN/~new/.zj-rollback/old-image"
printf 'target-copy' > "$MN/.zj-rollback/old-previous/keep.txt"
printf 'image-copy' > "$MN/~new/.zj-rollback/old-image/keep.txt"
: > "$MN/.zj-trash-boot-cleanup"
: > "$MN/~new/.zj-trash-boot-cleanup"
printf '\ntarget_guid=test-identity-must-not-be-logged\n' >> "$MN/~new/.zj-done"
rcN=$(run_swap "$TN" "")
[ "$rcN" = "0" ] || fail "N: exit=$rcN (want 0)"
[ "$(cat "$MN/.zj-rollback/old-previous/keep.txt")" = "target-copy" ] || fail "N: image overwrote protected data"
[ -e "$MN/.zj-rollback/old-image" ] && fail "N: managed image container was restored over live state"
[ -e "$MN/.zj-trash-boot-cleanup" ] && fail "N: legacy whole-trash guard was reactivated"
grep -q 'marker ok: 12345$' "$TN/out.log" || fail "N: marker first line not logged"
grep -q 'test-identity-must-not-be-logged' "$TN/out.log" && fail "N: marker identity leaked into headline"

# ── O：保护目录无法创建时，旧系统原样留在 ~old，不退化成删除 ──
TO=$(mkcase); MO=$TO/disk
mkdir -p "$MO/~old"
mv "$MO/Windows" "$MO/~old/Windows"
: > "$MO/.zj-rollback"
rcO=$(run_swap "$TO" "")
[ "$rcO" = "4" ] || fail "O: protection failure must abort with rc=4"
[ -f "$MO/~old/Windows/System32/ntoskrnl.exe" ] || fail "O: only old system was lost"
[ -f "$MO/~new/.zj-done" ] || fail "O: staged new tree must remain"

# P: inability to commit the marker restores the old tree before returning failure.
TP=$(mkcase); MP=$TP/disk
mkdir -p "$MP/Windows/SeedRecover.txt"
rcP=$(run_swap "$TP" "")
[ "$rcP" = "4" ] || fail "P: marker commit failure must abort"
[ -f "$MP/Windows/System32/ntoskrnl.exe" ] || fail "P: old Windows was not rolled back"
[ -f "$MP/~new/.zj-done" ] || fail "P: staged new system was lost"

# Q: a files-only folder kept without reminders survives the next restore.
TQ=$(mkcase); MQ=$TQ/disk
mkdir -p "$MQ/~old/Users"
printf 'user-data' > "$MQ/~old/Users/keep.txt"
printf 'record_version=1\nstate=keep-no-prompt\nsoftware_version=1.0.0.45\n' > "$MQ/~old/SeedRecover.txt"
rcQ=$(run_swap "$TQ" "")
[ "$rcQ" = "0" ] || fail "Q: new swap failed"
_sq=$(ls -d "$MQ/.zj-rollback/"old-* | head -n 1)
[ -n "$_sq" ] && [ "$(cat "$_sq/Users/keep.txt")" = "user-data" ] || fail "Q: kept user data was deleted"

# R: explicitly not keeping the old system still records prior deletion consent.
TR=$(mkcase); MR=$TR/disk
rcR=$(ZJ_KEEP_OLD=0 run_swap "$TR" "")
[ "$rcR" = "0" ] || fail "R: swap failed"
grep -q '^state=delete$' "$MR/~old/Windows/SeedRecover.txt" || fail "R: prior no-keep choice lost"

# S: A = keep existing ~old; current root goes to ~discard and stays for the
#    new system's first boot to delete (PIT-292: never rm on NTFS in rescue).
TS=$(mkcase); MS=$TS/disk
mkdir -p "$MS/~old/Windows/System32"
: > "$MS/~old/old-only.txt"
rcS=$(run_swap "$TS" "" keep_existing)
[ "$rcS" = "0" ] || fail "S: keep_existing swap failed
$(cat "$TS/out.log" 2>/dev/null)"
[ -e "$MS/Windows/System32/winload.exe" ] || fail "S: new tree not at root"
[ -e "$MS/~old/old-only.txt" ] || fail "S: previous ~old was modified"
[ -e "$MS/~discard/Users/a.txt" ] || fail "S: current system not kept at ~discard"
[ -e "$MS/~new" ] && fail "S: ~new not removed"
grep -q 'deletion deferred to Windows first boot' "$TS/out.log" || \
    fail "S: deferral not logged"

# T: B = replace existing ~old; previous ~old goes to ~delete-* and stays for
#    the new system's first boot to delete.
TT=$(mkcase); MT=$TT/disk
mkdir -p "$MT/~old"
: > "$MT/~old/old-only.txt"
rcT=$(run_swap "$TT" "" replace)
[ "$rcT" = "0" ] || fail "T: replace swap failed
$(cat "$TT/out.log" 2>/dev/null)"
[ -e "$MT/Windows/System32/winload.exe" ] || fail "T: new tree not at root"
[ -e "$MT/~old/old-only.txt" ] && fail "T: previous ~old survived replace"
[ -e "$MT/~old/Users/a.txt" ] || fail "T: current system was not kept as ~old"
_del=$(ls -d "$MT"/~delete-* 2>/dev/null | head -n 1)
[ -n "$_del" ] && [ -e "$_del/old-only.txt" ] || \
    fail "T: previous ~old not preserved as ~delete-* for first-boot cleanup"

# U: A failure rolls the current root back and leaves the previous ~old untouched.
TU=$(mkcase); MU=$TU/disk
mkdir -p "$MU/~old/Windows/System32"
: > "$MU/~old/old-only.txt"
rcU=$(run_swap "$TU" Users keep_existing)
[ "$rcU" = "4" ] || fail "U: keep_existing failure must exit 4 (got $rcU)"
[ -e "$MU/~old/old-only.txt" ] || fail "U: previous ~old was lost on failure"
[ -e "$MU/Users/a.txt" ] || fail "U: current root was not rolled back"
[ -e "$MU/~discard" ] && fail "U: ~discard left after rollback"
[ -e "$MU/~new/.zj-done" ] || fail "U: ~new was lost on failure"

# V: B failure restores the previous ~old and the current root.
TV=$(mkcase); MV=$TV/disk
mkdir -p "$MV/~old"
: > "$MV/~old/old-only.txt"
rcV=$(run_swap "$TV" Users replace)
[ "$rcV" = "4" ] || fail "V: replace failure must exit 4 (got $rcV)"
[ -e "$MV/~old/old-only.txt" ] || fail "V: previous ~old was not restored"
[ -e "$MV/Users/a.txt" ] || fail "V: current root was not rolled back"
[ -e "$MV/~new/.zj-done" ] || fail "V: ~new was lost on failure"
_del=$(ls -d "$MV"/~delete-* 2>/dev/null | head -n 1)
[ -z "$_del" ] || fail "V: ~delete left after rollback"

for _t in "$TA" "$TB" "$TC" "$TD" "$TE" "$TF" "$TG" "$TH" "$TI" "$TJ" "$TK" "$TL" "$TM" "$TN" "$TO" "$TP" "$TQ" "$TR" "$TS" "$TT" "$TU" "$TV"; do
    rm -rf "$_t"
done

if [ "$FAILED" -ne 0 ]; then
    echo "test_zjswap: FAIL"
    exit 1
fi
echo "test_zjswap: PASS (22 cases; choice/version record, marker failure rollback, kept files-only folder, prior deletion consent, A/B keep-existing/replace + rollback, PIT-292 deferred deletion)"
exit 0
