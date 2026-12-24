#!/bin/bash
# 2026-11-14（BIOS10SATAx64 现场，build 1.0.0.79）回归：A 引擎交换前把 BIOS 引导载荷
# 收进 RAM 的容量判断。日志原文：
#   MENU: WARN not enough RAM to stash payload (need 44332KB, avail 3699416KB)
# 44MB 载荷 + 3.7GB 可用被判"内存不足" → 每次 BIOS 还原都放弃载荷，还原后
# grldr/menu.lst 丢失。根因是 du -sk 的 KB 又被乘了 1024（当成字节）去和
# /proc/meminfo 的 KB 比较。
# 做法：抽出 zj_boot_stash()，用 stub 固定 du/awk 的输出，核对走向。
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
LITE="$ROOT/bootfiles/zjrestore-lite.sh"
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

fail() { echo "FAIL: $*" >&2; exit 1; }
ok()   { echo "  ok: $*"; }

eval "$(sed -n '/^zj_boot_stash(){/,/^}/p' "$LITE")"
type zj_boot_stash >/dev/null 2>&1 || fail "cannot extract zj_boot_stash()"

mkdir -p "$WORK/target/SeedRecover"
: > "$WORK/target/SeedRecover/fake"

# 子 shell 里跑一遍：$1=need(KB) $2=avail(KB)；打印 MENU_REDEPLOY 与日志
run_case(){
    _need_kb=$1; _avail_kb=$2; _root=$3
    (
        BOOT_STASH="$WORK/stash"
        MENU_REDEPLOY=skip
        say(){ echo "LOG: $*"; }
        du(){ echo "$_need_kb"; }
        # 两处 awk：`du | awk '{print $1}'`（透传）与读 /proc/meminfo 的 MemAvailable。
        awk(){
            case "${1:-}" in
                *MemAvailable*) echo "$_avail_kb" ;;
                *) cat ;;
            esac
        }
        cp(){ :; }
        mkdir(){ :; }
        rm(){ :; }
        zj_boot_stash "$_root"
        echo "RESULT: $MENU_REDEPLOY"
    )
}

# ① 现场参数：44,332KB 载荷 + 3,699,416KB 可用 → 必须真的收载荷
out=$(run_case 44332 3699416 "$WORK/target")
echo "$out" | grep -q 'RESULT: stashed' || fail "case1: 44MB/3.7GB still rejected: $out"
echo "$out" | grep -q 'not enough RAM' && fail "case1: still reports insufficient RAM"
ok "44MB payload with 3.7GB free is stashed"

# ② 可用确实不够（载荷 44,332KB + 64MB 余量 65,536KB = 109,868KB > 100,000KB）→ 拒绝
out=$(run_case 44332 100000 "$WORK/target")
echo "$out" | grep -q 'RESULT: payload-failed' || fail "case2: expected refusal: $out"
echo "$out" | grep -q 'not enough RAM' || fail "case2: missing explanation"
ok "genuine shortage still refused"

# ③ 边界：正好等于 载荷 + 64MB 余量 → 允许
out=$(run_case 44332 109868 "$WORK/target")
echo "$out" | grep -q 'RESULT: stashed' || fail "case3: exact boundary rejected: $out"
ok "boundary need+64MB accepted"

# ④ 目标根没有 SeedRecover → 不动载荷，也不报内存问题
out=$(run_case 44332 3699416 "$WORK/nonexistent")
echo "$out" | grep -q 'RESULT: no-payload' || fail "case4: expected no-payload: $out"
ok "no payload path unchanged"

echo "test_boot_stash: PASS (4 cases)"
