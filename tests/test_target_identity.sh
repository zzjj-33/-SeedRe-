#!/bin/bash
# PIT-269: production selector, fake partition table. Never mounts real devices.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
PY=${1:-${PYTHON:-python}}
mkdir -p "$ROOT/temp/scratch"
WORK=$(mktemp -d "$ROOT/temp/scratch/test-target-XXXXXX")
trap 'rm -rf "$WORK"' EXIT
GPT_ERR="$WORK/gpt.err"
. "$ROOT/bootfiles/zjtarget.sh"
# Independent MBR bytes: signature 12 34 56 78 => numeric identity 78563412.
"$PY" - "$WORK" <<'PY'
from pathlib import Path
import sys
root=Path(sys.argv[1]); b=bytearray(512)
b[440:444]=bytes.fromhex('12345678'); b[450]=7; b[510:512]=b'\x55\xaa'
(root/'mbr.bin').write_bytes(b)
(root/'short.bin').write_bytes(b[:-1])
b[440:444]=bytes(4); (root/'zero.bin').write_bytes(b)
b[440:444]=bytes.fromhex('12345678'); b[450]=0xee; (root/'gpt.bin').write_bytes(b)
b[450]=7; b[510]=0; (root/'bad.bin').write_bytes(b)
PY
[ "$(mbr_disk_identity "$WORK/mbr.bin")" = mbr:78563412 ] || { echo 'FAIL: MBR signature endian/identity'; exit 1; }
for invalid in short zero gpt bad; do
    if mbr_disk_identity "$WORK/$invalid.bin"; then echo "FAIL: invalid MBR $invalid accepted"; exit 1; fi
done
say(){ printf '%s\n' "$*" >> "$WORK/messages"; }
fail(){ echo "FAIL: $*" >&2; exit 1; }
field(){ awk -v dev="$1" -v n="$2" '$1==dev {print $n; exit}' "$WORK/table"; }
list_parts(){ awk '{print $1}' "$WORK/table"; }
target_device_exists(){ [ "$(field "$1" 2)" = "1" ]; }
dev_offset(){ field "$1" 3; }
dev_size(){ field "$1" 4; }
target_read_serial(){ v=$(field "$1" 5); [ "$v" = "-" ] || printf '%s' "$v"; }
target_read_guid(){ v=$(field "$1" 6); [ "$v" = "-" ] || printf '%s' "$v"; }
TARGET_OFFSET=1048576; TARGET_SIZE=2097152
TARGET_SERIAL=targetserial; TARGET_GUID=targetguid

cat > "$WORK/table" <<'EOF'
disk-image 1 1048576 2097152 imageserial imageguid
disk-target 1 1048576 2097152 targetserial targetguid
EOF
target_by_offset || fail "same layout must use identity"
[ "$TARGET_DEV" = disk-target ] || fail "selected first same-layout disk"
# Device enumeration order cannot change selection.
sort -r "$WORK/table" > "$WORK/reversed"
cp "$WORK/reversed" "$WORK/table"
target_by_offset || fail "reversed order"
[ "$TARGET_DEV" = disk-target ] || fail "order changed target"

echo 'disk-image 1 1048576 2097152 imageserial imageguid' > "$WORK/table"
if target_by_offset; then fail "target absent selected image disk"; fi
[ -z "$TARGET_DEV" ] || fail "absent target was not cleared"

cat > "$WORK/table" <<'EOF'
disk-clone 1 1048576 2097152 cloneserial targetguid
disk-target 1 1048576 2097152 targetserial targetguid
EOF
if target_by_offset; then fail "cloned GUID must be ambiguous"; fi
[ -z "$TARGET_DEV" ] && [ "$TARGET_AMBIGUOUS" = 1 ] || fail "ambiguity not reported"

echo 'disk-target 1 1048576 2097152 targetserial -' > "$WORK/table"
target_by_offset || fail "MBR/unknown GUID should permit matching serial"
[ "$TARGET_DEV" = disk-target ] || fail "serial match"
echo 'disk-target 1 1048576 2097152 - -' > "$WORK/table"
if target_by_offset; then fail "no readable identity must fail closed"; fi
TARGET_SERIAL=''; TARGET_GUID=''
if target_by_offset; then fail "contract without identity must fail closed"; fi
# No hardware serial: MBR signature + exact offset/size resolves uniquely.
TARGET_SERIAL=''; TARGET_GUID=mbr:78563412
printf '%s\n' 'disk-image 1 1048576 2097152 - mbr:11223344' 'disk-target 1 1048576 2097152 - mbr:78563412' > "$WORK/table"
target_by_offset || fail "no-serial MBR target rejected"
[ "$TARGET_DEV" = disk-target ] || fail "MBR signature chose decoy"
echo 'disk-clone 1 1048576 2097152 - mbr:78563412' >> "$WORK/table"
if target_by_offset; then fail "duplicate MBR signature accepted"; fi
echo 'disk-target 1 1048576 2097152 - mbr:11223344' > "$WORK/table"
if target_by_offset; then fail "changed MBR signature accepted"; fi
TARGET_SERIAL=targetserial; TARGET_GUID=targetguid
echo 'disk-target 1 1048576 - targetserial targetguid' > "$WORK/table"
if target_by_offset; then fail "missing size must fail closed"; fi
echo 'disk-target 1 1048576 4194304 targetserial targetguid' > "$WORK/table"
if target_by_offset; then fail "wrong size must fail closed"; fi

# Delayed disappearance/replacement AFTER selection cannot silently reselect.
echo 'disk-target 1 1048576 2097152 targetserial targetguid' > "$WORK/table"
target_by_offset || fail "valid target"
echo 'disk-target 0 1048576 2097152 targetserial targetguid' > "$WORK/table"
if ( require_target_identity; echo write > "$WORK/wrote" ); then fail "offline device passed write gate"; fi
[ ! -e "$WORK/wrote" ] || fail "write happened after drop"
echo 'disk-target 1 1048576 2097152 imageserial imageguid' > "$WORK/table"
if ( require_target_identity; echo write > "$WORK/wrote" ); then fail "replaced device passed write gate"; fi
[ ! -e "$WORK/wrote" ] || fail "write happened after replacement"

# The real entry point uses the selector and gates all three destructive paths.
grep -Fq '. /zjtarget.sh' "$ROOT/bootfiles/zjrestore-lite.sh" || fail "helper not sourced"
n=$(grep -c '^ *require_target_identity$' "$ROOT/bootfiles/zjrestore-lite.sh")
[ "$n" -ge 4 ] || fail "missing returnold/swap/wipe/format gates"
echo 'test_target_identity: PASS (MBR bytes + serial/GPT/MBR selector cases; no actual disk IO)'
