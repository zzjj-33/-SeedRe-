#!/bin/bash
# PIT-272: exercise the actual sysfs/VPD serial reader with fixture files only.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$ROOT/temp/scratch"
WORK=$(mktemp -d "$ROOT/temp/scratch/test-serial-XXXXXX")
trap 'rm -rf "$WORK"' EXIT
GPT_ERR="$WORK/probe.err"
. "$ROOT/bootfiles/zjtarget.sh"
fail(){ echo "FAIL: $*" >&2; exit 1; }
bad(){ if disk_serial_from_dir "$WORK" > "$WORK/result"; then fail "$1 accepted"; fi; [ ! -s "$WORK/result" ] || fail "$1 produced identity"; }
printf '  NVMe Serial_0123 \n' > "$WORK/serial"
[ "$(disk_serial_from_dir "$WORK")" = nvmeserial_0123 ] || fail 'direct serial normalization'
rm "$WORK/serial"
printf '\000\200\000\024QEMU-DECOY-0002     ' > "$WORK/vpd_pg80"
[ "$(disk_serial_from_dir "$WORK")" = qemu-decoy-0002 ] || fail 'VPD 0x80 serial'
printf '\000\203\000\003ABC' > "$WORK/vpd_pg80"; bad 'wrong page'
printf '\000\200\000\004ABC' > "$WORK/vpd_pg80"; bad 'short page'
printf '\000\200\000\002ABC' > "$WORK/vpd_pg80"; bad 'extra bytes'
printf '\000\200\000\003A\000B' > "$WORK/vpd_pg80"; bad 'embedded NUL'
printf '\000\200\000\003A\377B' > "$WORK/vpd_pg80"; bad 'non-ASCII'
printf '\000\200\000\003   ' > "$WORK/vpd_pg80"; bad 'empty serial'
rm "$WORK/vpd_pg80"; bad 'missing sysfs identity'
grep -Fq '_have_serial=$(disk_serial_from_dir' "$ROOT/bootfiles/alpine/init" || fail 'init not wired'
grep -Fq 'disk_serial_from_dir "/sys/class/block/$_trs_disk/device"' "$ROOT/bootfiles/zjtarget.sh" || fail 'lite not wired'
echo 'test_disk_serial: PASS (9 fixture cases; shared init/lite reader)'
