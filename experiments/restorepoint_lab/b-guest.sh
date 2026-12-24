#!/bin/sh
# Disposable single-disk B-mode switch laboratory. Never run on a host disk.
# The guest owns the whole protocol: boot record, point store, intent, redo,
# completion and the boot gate. The host only cuts power at named checkpoints.
[ "$$" = 1 ] || exit 2
B=/bin/busybox
echo B_INIT
fail() { echo "B_FAIL:$*"; "$B" poweroff -f; exit 1; }
stop() { echo "B_STOP:$*"; "$B" sync; "$B" poweroff -f; exit 0; }
cut_then_wait() { "$B" sync || fail cut-sync; echo "B_CUT:$1"; "$B" sleep 120; "$B" poweroff -f; exit 0; }

"$B" mount -t devtmpfs none /dev || fail devtmpfs
"$B" mount -t proc none /proc || fail proc
"$B" mount -t sysfs none /sys || fail sysfs
for module in /lab/*.ko; do
    "$B" insmod "$module" || fail "module $module"
done

action=auto
target=0
cut=
hostcut=0
for arg in $("$B" cat /proc/cmdline); do
    case "$arg" in
        b_action=*) action=${arg#b_action=} ;;
        b_target=*) target=${arg#b_target=} ;;
        b_cut=*) cut=${arg#b_cut=} ;;
        b_hostcut=*) hostcut=${arg#b_hostcut=} ;;
    esac
done
case "$action" in
    auto|prepare|switch|verify|forge-torn|torn-gen|drop-intent|corrupt-point|corrupt-control) ;;
    *) fail "action $action" ;;
esac
case "$target" in
    ''|*[!0-9]*) fail "target $target" ;;
esac

disk=/dev/sda
i=0
while [ $i -lt 20 ]; do
    [ -b "${disk}2" ] && [ -f /sys/block/sda/sda2/start ] && break
    "$B" sleep 1
    i=$((i + 1))
done
[ -b "${disk}2" ] || fail missing-device
disk_layout() {
    [ "$("$B" cat /sys/block/sda/size)" = 524288 ] &&
        [ "$("$B" cat /sys/block/sda/sda2/start)" = 133120 ] &&
        [ "$("$B" cat /sys/block/sda/sda2/size)" = 391168 ] &&
        [ "$("$B" cat /sys/block/sda/queue/logical_block_size)" = 512 ] || return 1
    for dev in /sys/block/*; do
        [ "$dev" = /sys/block/sda ] && continue
        other_size=$("$B" cat "$dev/size") || return 1
        [ "$other_size" != 524288 ] || return 1
    done
}
disk_signature() {
    rawsig=$("$B" od -An -tx1 -j 440 -N 4 "$disk") || return 1
    printf '%s' "$rawsig" | "$B" tr -d ' \n'
}
bound_disk() {
    disk_layout && [ "$(disk_signature)" = "$expected_sig" ]
}
disk_layout || stop fixture-layout
disk_sig=$(disk_signature) || stop identity-mismatch
expected_sig=$("$B" cat /lab/disksig) || stop fixture-binding
blank_sha=$("$B" cat /lab/blanksha) || stop fixture-binding
case "$expected_sig" in 00000000|*[!0-9a-f]*) stop fixture-binding ;; esac
[ ${#expected_sig} -eq 8 ] && [ ${#blank_sha} -eq 64 ] || stop fixture-binding

"$B" mkdir -p /tmp || fail tmp
mnt=/mnt
pool=$mnt/SeedRecover.pool
manifest=$pool/manifest
system=$mnt/system/data.bin
release=$mnt/system/release.txt
outside=$mnt/outside.txt
"$B" mkdir -p "$mnt" || fail mount-point

device_access() {
    case "$1" in ro) bit=1 ;; rw) bit=0 ;; *) return 1 ;; esac
    "$B" blockdev "--set$1" "${disk}2" && [ "$("$B" blockdev --getro "${disk}2")" = "$bit" ]
}
mount_ro() {
    device_access ro && "$B" mount -t ntfs3 -o ro "${disk}2" "$mnt"
}
dirty_refusal_only() {
    # Only fresh diagnostics of this mount of the single, bound fixture.
    # A missing/wrapped log, unrelated error, or unfamiliar kernel stops us.
    saw_dirty=0
    while IFS= read -r msg; do
        msg=${msg#*'] '}
        case "$msg" in
            'ntfs3(sda2): volume is dirty and "force" flag is not set!'|'ntfs3: Volume is dirty and "force" flag is not set!') saw_dirty=1 ;;
            ''|'ntfs3(sda2): It is recommended to use chkdsk.'|'ntfs3(sda2): It is recommened to use chkdsk.') ;;
            *) return 1 ;;
        esac
    done <<END_MOUNT_MESSAGES
$1
END_MOUNT_MESSAGES
    [ "$saw_dirty" = 1 ]
}
mount_rw() {
    bound_disk || stop identity-mismatch
    device_access rw || fail block-access-rw
    mount_log=
    case "$1:$BEST_STATE" in
        recover:switching|recover:done)
            if [ "$M_VALID" = 1 ] && [ -n "$BEST_TASK" ] && [ "$BEST_TASK" != - ]; then
                mount_log=$("$B" dmesg) || mount_log=
            fi ;;
    esac
    echo "B_MOUNT:try-rw"
    "$B" mount -t ntfs3 -o rw "${disk}2" "$mnt" && return 0
    [ -n "$mount_log" ] || return 1
    after_log=$("$B" dmesg) || return 1
    case "$after_log" in "$mount_log"*) ;; *) return 1 ;; esac
    new_log=${after_log#"$mount_log"}
    printf 'B_MOUNT:rw-refused%s\n' "$new_log"
    dirty_refusal_only "$new_log" || return 1
    bound_disk || stop identity-mismatch
    "$B" mount -t ntfs3 -o rw,force "${disk}2" "$mnt" || return 1
    echo "B_MOUNT:force-rw"
    return 0
}
unmount() { "$B" umount "$mnt" || fail umount; }
is_ntfs() { [ "$("$B" dd if="${disk}2" bs=1 skip=3 count=4 2>/dev/null)" = "NTFS" ]; }
point_path() { echo "$pool/point.$1.bin"; }
point_sha() { "$B" sha256sum "$pool/point.$1.bin" | "$B" cut -d' ' -f1; }
system_sha() { "$B" sha256sum "$system" | "$B" cut -d' ' -f1; }

manifest_sha() {
    case "$1" in
        1) echo "$M_POINT_1" ;;
        2) echo "$M_POINT_2" ;;
        3) echo "$M_POINT_3" ;;
        4) echo "$M_POINT_4" ;;
        5) echo "$M_POINT_5" ;;
        *) echo "" ;;
    esac
}

parse_manifest() {
    M_VALID=0
    M_POINT_1=; M_POINT_2=; M_POINT_3=; M_POINT_4=; M_POINT_5=
    [ -f "$manifest" ] && [ ! -L "$manifest" ] || return 0
    [ "$("$B" head -n 1 "$manifest")" = "magic=SRB1" ] || return 0
    [ "$("$B" sed -n 's/^version=//p' "$manifest" | "$B" head -n 1)" = 1 ] || return 0
    [ "$("$B" sed -n 's/^points=//p' "$manifest" | "$B" head -n 1)" = 5 ] || return 0
    file_sha=$("$B" sed -n 's/^sha=//p' "$manifest" | "$B" head -n 1)
    calc=$("$B" sed '/^sha=/d' "$manifest" | "$B" sha256sum | "$B" cut -d' ' -f1)
    [ -n "$file_sha" ] && [ "$file_sha" = "$calc" ] || return 0
    M_POINT_1=$("$B" sed -n 's/^point\.1=//p' "$manifest" | "$B" head -n 1)
    M_POINT_2=$("$B" sed -n 's/^point\.2=//p' "$manifest" | "$B" head -n 1)
    M_POINT_3=$("$B" sed -n 's/^point\.3=//p' "$manifest" | "$B" head -n 1)
    M_POINT_4=$("$B" sed -n 's/^point\.4=//p' "$manifest" | "$B" head -n 1)
    M_POINT_5=$("$B" sed -n 's/^point\.5=//p' "$manifest" | "$B" head -n 1)
    for value in "$M_POINT_1" "$M_POINT_2" "$M_POINT_3" "$M_POINT_4" "$M_POINT_5"; do
        case "$value" in ''|*[!0-9a-f]*) return 0 ;; esac
        [ ${#value} -eq 64 ] || return 0
    done
    M_VALID=1
}

write_manifest() {
    tmp="$pool/manifest.tmp"
    {
        printf 'magic=SRB1\n'
        printf 'version=1\n'
        printf 'points=5\n'
        i=1
        while [ $i -le 5 ]; do
            printf 'point.%s=%s\n' "$i" "$(point_sha "$i")"
            i=$((i + 1))
        done
    } > "$tmp" || fail manifest-write
    sum=$("$B" sha256sum "$tmp" | "$B" cut -d' ' -f1)
    printf 'sha=%s\n' "$sum" >> "$tmp" || fail manifest-sha
    "$B" sync || fail manifest-sync
    "$B" mv "$tmp" "$manifest" || fail manifest-rename
    "$B" sync || fail manifest-sync2
}

write_record() { # slot gen state active target task point_sha
    tmp="$pool/control.tmp"
    {
        printf 'magic=SRB1\n'
        printf 'gen=%s\n' "$2"
        printf 'state=%s\n' "$3"
        printf 'active=%s\n' "$4"
        printf 'target=%s\n' "$5"
        printf 'task=%s\n' "$6"
        printf 'point_sha=%s\n' "$7"
    } > "$tmp" || fail record-write
    sum=$("$B" sha256sum "$tmp" | "$B" cut -d' ' -f1)
    printf 'sha=%s\n' "$sum" >> "$tmp" || fail record-sha
    "$B" sync || fail record-sync
    "$B" mv "$tmp" "$pool/control.$1" || fail record-rename
    "$B" sync || fail record-sync2
}

parse_slot() { # file -> S_* ; a partially written or foreign record is invalid
    S_GEN=-1; S_VALID=0; S_PRESENT=0; S_STATE=; S_ACTIVE=; S_TARGET=; S_TASK=; S_SHA=
    [ -f "$1" ] && [ ! -L "$1" ] || return 0
    S_PRESENT=1
    [ "$("$B" head -n 1 "$1")" = "magic=SRB1" ] || return 0
    S_GEN=$("$B" sed -n 's/^gen=//p' "$1" | "$B" head -n 1)
    case "$S_GEN" in ''|*[!0-9]*) S_GEN=-1; return 0 ;; esac
    S_STATE=$("$B" sed -n 's/^state=//p' "$1" | "$B" head -n 1)
    S_ACTIVE=$("$B" sed -n 's/^active=//p' "$1" | "$B" head -n 1)
    S_TARGET=$("$B" sed -n 's/^target=//p' "$1" | "$B" head -n 1)
    S_TASK=$("$B" sed -n 's/^task=//p' "$1" | "$B" head -n 1)
    S_SHA=$("$B" sed -n 's/^point_sha=//p' "$1" | "$B" head -n 1)
    file_sha=$("$B" sed -n 's/^sha=//p' "$1" | "$B" head -n 1)
    calc=$("$B" sed '/^sha=/d' "$1" | "$B" sha256sum | "$B" cut -d' ' -f1)
    [ -n "$file_sha" ] && [ "$file_sha" = "$calc" ] || return 0
    case "$S_STATE" in idle|switching|done) ;; *) return 0 ;; esac
    case "$S_ACTIVE" in ''|*[!0-9]*) return 0 ;; esac
    case "$S_TARGET" in ''|*[!0-9]*) return 0 ;; esac
    case "$S_SHA" in *[!0-9a-f]*) return 0 ;; esac
    [ ${#S_SHA} -eq 64 ] || return 0
    S_VALID=1
}

read_best() {
    parse_slot "$pool/control.a"
    A_GEN=$S_GEN; A_VALID=$S_VALID; A_PRESENT=$S_PRESENT; A_STATE=$S_STATE
    A_ACTIVE=$S_ACTIVE; A_TARGET=$S_TARGET; A_TASK=$S_TASK; A_SHA=$S_SHA
    parse_slot "$pool/control.b"
    B_GEN=$S_GEN; B_VALID=$S_VALID; B_PRESENT=$S_PRESENT; B_STATE=$S_STATE
    B_ACTIVE=$S_ACTIVE; B_TARGET=$S_TARGET; B_TASK=$S_TASK; B_SHA=$S_SHA
    # Initial preparation always creates both slots. A missing newer intent
    # is indistinguishable from a never-started switch if we use its peer.
    [ "$A_PRESENT" = 1 ] && [ "$B_PRESENT" = 1 ] || stop record-missing
    BEST_SLOT=; BEST_GEN=-1; BEST_STATE=; BEST_ACTIVE=; BEST_TARGET=; BEST_TASK=; BEST_SHA=
    if [ "$A_VALID" = 1 ] && [ "$A_GEN" -gt "$BEST_GEN" ]; then
        BEST_SLOT=a; BEST_GEN=$A_GEN; BEST_STATE=$A_STATE; BEST_ACTIVE=$A_ACTIVE
        BEST_TARGET=$A_TARGET; BEST_TASK=$A_TASK; BEST_SHA=$A_SHA
    fi
    if [ "$B_VALID" = 1 ] && [ "$B_GEN" -gt "$BEST_GEN" ]; then
        BEST_SLOT=b; BEST_GEN=$B_GEN; BEST_STATE=$B_STATE; BEST_ACTIVE=$B_ACTIVE
        BEST_TARGET=$B_TARGET; BEST_TASK=$B_TASK; BEST_SHA=$B_SHA
    fi
    if [ "$A_VALID" = 1 ] && [ "$B_VALID" = 1 ] && [ "$A_GEN" -eq "$B_GEN" ]; then
        stop record-ambiguous
    fi
    if [ "$BEST_GEN" -ge 0 ]; then
        # A newer record whose generation is unreadable must not be ignored in
        # favour of an older done marker. Any present-but-invalid slot is torn.
        if [ "$A_PRESENT" = 1 ] && [ "$A_VALID" = 0 ]; then
            stop record-torn
        fi
        if [ "$B_PRESENT" = 1 ] && [ "$B_VALID" = 0 ]; then
            stop record-torn
        fi
    fi
    [ -n "$BEST_SLOT" ] || stop record-unreadable
}

next_slot() { if [ "$1" = a ]; then echo b; else echo a; fi; }
new_task() { "$B" od -An -N8 -tx1 /dev/urandom | "$B" tr -d ' \n'; }

check_point() { # point expected_sha
    p=$(point_path "$1")
    [ -f "$p" ] && [ ! -L "$p" ] || return 1
    expected=$(manifest_sha "$1")
    [ -n "$expected" ] || return 1
    [ "$2" = "$expected" ] || return 1
    [ "$(point_sha "$1")" = "$expected" ] || return 1
    return 0
}

check_system() { # point
    [ -f "$system" ] && [ ! -L "$system" ] || return 1
    [ -f "$release" ] && [ ! -L "$release" ] || return 1
    [ "$(system_sha)" = "$(manifest_sha "$1")" ] || return 1
    [ "$("$B" cat "$release")" = "POINT$1" ] || return 1
    return 0
}

prepare() {
    [ "$action" = prepare ] || stop not-prepared
    device_access rw || fail block-access-rw
    echo B_PREPARE:FORMAT
    /usr/sbin/mkntfs -Q -F -s 512 -c 4096 -L SR_B_LAB "${disk}2" || fail mkntfs
    mount_rw || fail mount-rw
    "$B" mkdir -p "$pool" "$mnt/system" || fail mkdir-pool
    i=1
    while [ $i -le 5 ]; do
        "$B" cp "/lab/point$i" "$pool/point.$i.bin" || fail "point $i"
        i=$((i + 1))
    done
    "$B" cp /lab/point5 "$system" || fail system-copy
    printf 'POINT5\n' > "$release" || fail release
    printf 'OUTSIDE-CONTROL\n' > "$outside" || fail outside
    write_manifest
    {
        printf 'magic=SRB1\n'
        printf 'version=1\n'
        printf 'disk_sig=%s\n' "$disk_sig"
        printf 'disk_size=%s\n' "$("$B" cat /sys/block/sda/size)"
        printf 'part_start=%s\n' "$("$B" cat /sys/block/sda/sda2/start)"
        printf 'part_size=%s\n' "$("$B" cat /sys/block/sda/sda2/size)"
        printf 'points=5\n'
        printf 'pool=SeedRecover.pool\n'
    } > "$pool/format" || fail format
    p5=$(point_sha 5)
    write_record b 1 idle 5 0 - "$p5"
    write_record a 2 idle 5 0 - "$p5"
    "$B" sync || fail sync
    unmount
    echo "B_PREPARE:OK points=5 active=5"
    "$B" poweroff -f
    exit 0
}

verify_all() {
    parse_manifest
    if [ "$M_VALID" = 1 ]; then
        echo "B_VERIFY:manifest:valid=1"
        echo "B_VERIFY:manifest:points=5"
        i=1
        while [ $i -le 5 ]; do
            echo "B_VERIFY:manifest:point:$i=$(manifest_sha "$i")"
            i=$((i + 1))
        done
    else
        echo "B_VERIFY:manifest:valid=0"
    fi
    if [ -f "$pool/format" ] && [ ! -L "$pool/format" ]; then
        for key in magic version disk_sig disk_size part_start part_size points pool; do
            value=$("$B" sed -n "s/^${key}=//p" "$pool/format" | "$B" head -n 1)
            echo "B_VERIFY:format:$key=$value"
        done
    else
        echo "B_VERIFY:format=missing"
    fi
    i=1
    while [ $i -le 5 ]; do
        p=$(point_path "$i")
        if [ -f "$p" ] && [ ! -L "$p" ]; then
            echo "B_VERIFY:point:$i:$(point_sha "$i")"
        else
            echo "B_VERIFY:point:$i:MISSING"
        fi
        i=$((i + 1))
    done
    if [ -f "$system" ] && [ ! -L "$system" ]; then
        echo "B_VERIFY:system=$(system_sha)"
    else
        echo "B_VERIFY:system=MISSING"
    fi
    if [ -f "$release" ] && [ ! -L "$release" ]; then
        echo "B_VERIFY:release=$("$B" cat "$release")"
    else
        echo "B_VERIFY:release=MISSING"
    fi
    if [ -f "$outside" ] && [ ! -L "$outside" ]; then
        echo "B_VERIFY:outside=$("$B" sha256sum "$outside" | "$B" cut -d' ' -f1)"
    else
        echo "B_VERIFY:outside=MISSING"
    fi
    parse_slot "$pool/control.a"
    echo "B_VERIFY:slot:a:gen=$S_GEN:valid=$S_VALID:present=$S_PRESENT:state=$S_STATE:active=$S_ACTIVE:target=$S_TARGET:task=$S_TASK:sha=$S_SHA"
    parse_slot "$pool/control.b"
    echo "B_VERIFY:slot:b:gen=$S_GEN:valid=$S_VALID:present=$S_PRESENT:state=$S_STATE:active=$S_ACTIVE:target=$S_TARGET:task=$S_TASK:sha=$S_SHA"
    echo "B_VERIFY:done"
}

# --- main -----------------------------------------------------------------
if [ "$action" = prepare ]; then
    bound_disk || stop identity-mismatch
    if is_ntfs; then
        mount_ro || stop prepare-mount
        if [ -f "$pool/format" ] && [ ! -L "$pool/format" ]; then
            unmount
            stop already-prepared
        fi
        unmount
        stop not-empty
    fi
    # An unreadable OEM signature is not blankness. Hash the entire partition
    # against the known zero extent, not a digest learned from this disk.
    actual_blank=$("$B" sha256sum "${disk}2") || stop prepare-read
    [ "${actual_blank%% *}" = "$blank_sha" ] || stop prepare-not-blank
    bound_disk || stop identity-mismatch
    prepare
fi
[ "$action" = verify ] || bound_disk || stop identity-mismatch
is_ntfs || stop not-formatted
mount_ro || fail mount-ro
[ -f "$pool/format" ] && [ ! -L "$pool/format" ] || stop missing-format

if [ "$action" = verify ]; then
    verify_all
    unmount
    "$B" poweroff -f
    exit 0
fi

fmt_sig=$("$B" sed -n 's/^disk_sig=//p' "$pool/format" | "$B" head -n 1)
[ "$fmt_sig" = "$disk_sig" ] || stop identity-mismatch
[ "$("$B" sed -n 's/^disk_size=//p' "$pool/format" | "$B" head -n 1)" = "$("$B" cat /sys/block/sda/size)" ] || stop identity-mismatch
[ "$("$B" sed -n 's/^part_start=//p' "$pool/format" | "$B" head -n 1)" = "$("$B" cat /sys/block/sda/sda2/start)" ] || stop identity-mismatch
[ "$("$B" sed -n 's/^part_size=//p' "$pool/format" | "$B" head -n 1)" = "$("$B" cat /sys/block/sda/sda2/size)" ] || stop identity-mismatch
[ "$("$B" sed -n 's/^points=//p' "$pool/format" | "$B" head -n 1)" = 5 ] || stop identity-mismatch
parse_manifest
[ "$M_VALID" = 1 ] || stop manifest-invalid

if [ "$action" = corrupt-control ]; then
    unmount
    mount_rw || fail mount-rw
    printf 'BROKEN\n' > "$pool/control.a" || fail corrupt-a
    printf 'BROKEN\n' > "$pool/control.b" || fail corrupt-b
    "$B" sync || fail corrupt-sync
    unmount
    echo B_CUT:control-corrupted
    "$B" poweroff -f
    exit 0
fi

read_best
case "$BEST_STATE" in
    idle)
        [ "$BEST_TARGET" = 0 ] || stop record-target
        [ "$BEST_ACTIVE" -ge 1 ] && [ "$BEST_ACTIVE" -le 5 ] || stop record-active
        [ "$BEST_SHA" = "$(manifest_sha "$BEST_ACTIVE")" ] || stop record-point
        check_point "$BEST_ACTIVE" "$BEST_SHA" || stop point-corrupt
        ;;
    switching)
        [ "$BEST_ACTIVE" -ge 1 ] && [ "$BEST_ACTIVE" -le 5 ] || stop record-active
        [ "$BEST_TARGET" -ge 1 ] && [ "$BEST_TARGET" -le 5 ] || stop record-target
        [ "$BEST_ACTIVE" != "$BEST_TARGET" ] || stop record-same
        [ "$BEST_SHA" = "$(manifest_sha "$BEST_TARGET")" ] || stop record-point
        check_point "$BEST_TARGET" "$BEST_SHA" || stop point-corrupt
        ;;
    done)
        [ "$BEST_ACTIVE" -ge 1 ] && [ "$BEST_ACTIVE" -le 5 ] || stop record-active
        [ "$BEST_TARGET" = "$BEST_ACTIVE" ] || stop record-done
        [ "$BEST_SHA" = "$(manifest_sha "$BEST_TARGET")" ] || stop record-point
        check_point "$BEST_TARGET" "$BEST_SHA" || stop point-corrupt
        ;;
    *) stop record-state ;;
esac
count=0
i=1
while [ $i -le 5 ]; do
    p=$(point_path "$i")
    if [ -f "$p" ] && [ ! -L "$p" ]; then count=$((count + 1)); fi
    i=$((i + 1))
done
[ "$count" = 5 ] || stop point-count

publish_intent() { # entered read-only; validate requested point before ANY writable mount
    src=$1
    tgt=$2
    tsha=$(manifest_sha "$tgt")
    [ -n "$tsha" ] || stop manifest-invalid
    check_point "$tgt" "$tsha" || stop point-corrupt
    unmount
    mount_rw || fail mount-rw
    slot=$(next_slot "$BEST_SLOT")
    gen=$((BEST_GEN + 1))
    task=$(new_task)
    [ -n "$task" ] || fail task-id
    write_record "$slot" "$gen" switching "$src" "$tgt" "$task" "$tsha"
    unmount
    mount_ro || stop remount-ro
    read_best
    [ "$BEST_STATE" = switching ] && [ "$BEST_TARGET" = "$tgt" ] && [ "$BEST_TASK" = "$task" ] || stop intent-readback
    INTENT_SLOT=$BEST_SLOT
    INTENT_GEN=$BEST_GEN
    INTENT_SHA=$BEST_SHA
    INTENT_TASK=$BEST_TASK
    unmount
    mount_rw || fail remount-rw
    echo "B_INTENT:slot=$INTENT_SLOT gen=$INTENT_GEN task=$task source=$src target=$tgt"
}

switch_blocks() { # target mode ; rw mounted
    tgt=$1
    mode=$2
    p=$(point_path "$tgt")
    [ -f "$p" ] && [ ! -L "$p" ] || stop point-missing
    tsha=$(manifest_sha "$tgt")
    [ -n "$tsha" ] || stop manifest-invalid
    [ "$tsha" = "$INTENT_SHA" ] || stop intent-sha
    check_point "$tgt" "$tsha" || stop point-corrupt
    ssize=$("$B" wc -c < "$system")
    psize=$("$B" wc -c < "$p")
    [ "$ssize" = "$psize" ] || stop size-mismatch
    blocks=$((psize / 65536))
    [ $((blocks * 65536)) -eq "$psize" ] || stop block-alignment
    [ "$blocks" -gt 1 ] || stop block-count
    half=$((blocks / 2))
    cut_at=$half
    [ "$mode" = resume-half ] && cut_at=$((half + 2))
    [ "$cut_at" -lt "$blocks" ] || cut_at=$half
    i=0
    wrote=0
    skipped=0
    while [ $i -lt $blocks ]; do
        "$B" dd if="$p" of=/tmp/blk.p bs=65536 skip=$i count=1 2>/dev/null || fail read-point
        "$B" dd if="$system" of=/tmp/blk.s bs=65536 skip=$i count=1 2>/dev/null || fail read-system
        if "$B" cmp -s /tmp/blk.p /tmp/blk.s; then
            skipped=$((skipped + 1))
        else
            "$B" dd if=/tmp/blk.p of="$system" bs=65536 seek=$i count=1 conv=notrunc,fsync 2>/dev/null || fail write-block
            wrote=$((wrote + 1))
        fi
        i=$((i + 1))
        if [ $((i % 4)) -eq 0 ] && [ "$i" -lt "$blocks" ]; then
            echo "B_SWITCH:PROGRESS wrote=$wrote skipped=$skipped blocks=$blocks"
        fi
        if [ "$i" -eq $((half + 4)) ] && [ "$i" -lt "$blocks" ]; then
            if [ -f "$pool/resume-cut" ] && [ ! -L "$pool/resume-cut" ]; then
                "$B" rm -f "$pool/resume-cut" || fail hostcut-disarm
                "$B" sync || fail hostcut-pause
                echo "B_SWITCH:RESUME"
                echo "B_SWITCH:RESUME:wrote=$wrote skipped=$skipped blocks=$blocks"
                # Flush QEMU's serial file chardev so the host can cut here.
                "$B" dd if=/dev/zero bs=8192 count=1 2>/dev/null | "$B" tr '\0' 'P' || fail hostcut-pad
                printf '\n' || fail hostcut-pad
                "$B" sleep 120
            fi
        fi
        case "$mode" in
            half|stale-half|resume-half)
                if [ $i -eq $cut_at ]; then
                    if [ $i -lt $blocks ]; then
                        "$B" dd if="$p" of=/tmp/blk.p bs=65536 skip=$i count=1 2>/dev/null || fail read-torn
                        "$B" dd if=/tmp/blk.p of="$system" bs=4096 seek=$((i * 16)) count=1 conv=notrunc,fsync 2>/dev/null || fail write-torn
                    fi
                    "$B" sync || fail cut-sync
                    if [ "$mode" = half ] && [ "$hostcut" = 1 ]; then
                        printf 'resume-cut\n' > "$pool/resume-cut" || fail hostcut-arm
                        "$B" sync || fail hostcut-sync
                    fi
                    echo "B_SWITCH:PROGRESS wrote=$wrote skipped=$skipped blocks=$blocks"
                    cut_then_wait "$mode"
                fi
                ;;
        esac
    done
    printf 'POINT%d\n' "$tgt" > "$release" || fail release-switch
    "$B" sync || fail switch-sync
    actual=$(system_sha)
    [ "$actual" = "$tsha" ] || stop digest-mismatch
    echo "B_SWITCH:PROGRESS wrote=$wrote skipped=$skipped blocks=$blocks"
    echo "B_SWITCH:VERIFIED sha=$actual"
    if [ "$mode" = flushed ]; then
        cut_then_wait flushed
    fi
}

publish_done() { # target task ; rw mounted
    tgt=$1
    task=$2
    tsha=$(manifest_sha "$tgt")
    [ -n "$tsha" ] || stop manifest-invalid
    check_point "$tgt" "$tsha" || stop point-corrupt
    slot=$(next_slot "$BEST_SLOT")
    gen=$((BEST_GEN + 1))
    write_record "$slot" "$gen" done "$tgt" "$tgt" "$task" "$tsha"
    unmount
    mount_ro || stop remount-ro
    read_best
    [ "$BEST_STATE" = done ] && [ "$BEST_TARGET" = "$tgt" ] && [ "$BEST_ACTIVE" = "$tgt" ] && [ "$BEST_TASK" = "$task" ] || stop done-readback
    check_system "$tgt" || stop done-digest
    echo "B_DONE:published active=$tgt task=$task gen=$BEST_GEN"
    holder=
    if [ "$cut" = unmount-fail ]; then
        ( cd "$mnt" && exec "$B" sleep 120 ) &
        holder=$!
        "$B" sleep 1
    fi
    unmount
    if [ -n "$holder" ]; then
        "$B" kill "$holder" 2>/dev/null
    fi
    if [ "$cut" = done ]; then
        cut_then_wait done
    fi
    "$B" poweroff -f
    exit 0
}

cleanup_done() {
    tgt=$BEST_TARGET
    check_system "$tgt" || stop done-digest
    unmount
    mount_rw recover || fail remount-rw
    slot=$(next_slot "$BEST_SLOT")
    gen=$((BEST_GEN + 1))
    tsha=$(manifest_sha "$tgt")
    [ -n "$tsha" ] || stop manifest-invalid
    write_record "$slot" "$gen" idle "$tgt" 0 - "$tsha"
    unmount
    mount_ro || stop remount-ro
    read_best
    [ "$BEST_STATE" = idle ] && [ "$BEST_ACTIVE" = "$tgt" ] || stop idle-readback
    check_system "$tgt" || stop idle-digest
    unmount
    echo "B_CLEAN:done active=$tgt gen=$BEST_GEN"
    echo "B_BOOT:WINDOWS point=$tgt"
    "$B" poweroff -f
    exit 0
}

boot_idle() {
    check_system "$BEST_ACTIVE" || stop active-digest
    unmount
    echo "B_ACTIVE:point=$BEST_ACTIVE"
    echo "B_BOOT:WINDOWS point=$BEST_ACTIVE"
    "$B" poweroff -f
    exit 0
}

forge_torn() {
    cur=$BEST_ACTIVE
    [ "$BEST_STATE" = done ] && cur=$BEST_TARGET
    check_system "$cur" || stop forge-source
    [ "$target" -ge 1 ] && [ "$target" -le 5 ] || fail forge-target
    [ "$target" != "$cur" ] || fail forge-same
    tsha=$(manifest_sha "$target")
    [ -n "$tsha" ] || stop manifest-invalid
    check_point "$target" "$tsha" || stop point-corrupt
    slot=$(next_slot "$BEST_SLOT")
    gen=$((BEST_GEN + 2))
    unmount
    mount_rw || fail mount-rw
    {
        printf 'magic=SRB1\n'
        printf 'gen=%s\n' "$gen"
        printf 'state=switching\n'
        printf 'active=%s\n' "$cur"
        printf 'target=%s\n' "$target"
        printf 'task=torntask\n'
        printf 'point_sha=%s\n' "$tsha"
        printf 'sha=deadbeef\n'
    } > "$pool/control.$slot" || fail torn-record
    "$B" sync || fail torn-sync
    p=$(point_path "$target")
    blocks=8
    i=0
    while [ $i -lt $blocks ]; do
        "$B" dd if="$p" of="$system" bs=65536 skip=$i seek=$i count=1 conv=notrunc,fsync 2>/dev/null || fail torn-write
        i=$((i + 1))
    done
    if [ "$blocks" -lt 16 ]; then
        "$B" dd if="$p" of=/tmp/blk.p bs=65536 skip=$blocks count=1 2>/dev/null || fail torn-read
        "$B" dd if=/tmp/blk.p of="$system" bs=4096 seek=$((blocks * 16)) count=1 conv=notrunc,fsync 2>/dev/null || fail torn-partial
    fi
    "$B" sync || fail torn-sync2
    echo "B_FORGE:slot=$slot gen=$gen source=$cur target=$target"
    cut_then_wait forge-torn
}

torn_gen() {
    [ "$BEST_STATE" = done ] || stop torn-gen-state
    cur=$BEST_TARGET
    check_system "$cur" || stop torn-gen-source
    [ "$target" -ge 1 ] && [ "$target" -le 5 ] || fail torn-gen-target
    [ "$target" != "$cur" ] || fail torn-gen-same
    tsha=$(manifest_sha "$target")
    [ -n "$tsha" ] || stop manifest-invalid
    check_point "$target" "$tsha" || stop point-corrupt
    slot=$(next_slot "$BEST_SLOT")
    unmount
    mount_rw || fail mount-rw
    write_record "$slot" bad switching "$cur" "$target" torngentask "$tsha"
    echo "B_TORN_GEN:slot=$slot source=$cur target=$target"
    cut_then_wait torn-gen
}

corrupt_point() {
    [ "$BEST_STATE" = idle ] || stop corrupt-point-state
    [ "$target" -ge 1 ] && [ "$target" -le 5 ] || fail corrupt-point-target
    p=$(point_path "$target")
    [ -f "$p" ] && [ ! -L "$p" ] || fail corrupt-point-missing
    before=$(manifest_sha "$target")
    [ -n "$before" ] || stop manifest-invalid
    [ "$(point_sha "$target")" = "$before" ] || stop point-corrupt
    unmount
    mount_rw || fail mount-rw
    printf 'X' | "$B" dd of="$p" bs=1 seek=0 count=1 conv=notrunc,fsync 2>/dev/null || fail corrupt-point-write
    if [ "$(point_sha "$target")" = "$before" ]; then
        printf 'Y' | "$B" dd of="$p" bs=1 seek=0 count=1 conv=notrunc,fsync 2>/dev/null || fail corrupt-point-write2
    fi
    after=$(point_sha "$target")
    [ "$after" != "$before" ] || fail corrupt-point-no-change
    "$B" sync || fail corrupt-point-sync
    unmount
    echo "B_CORRUPT:point=$target sha=$after"
    cut_then_wait corrupt-point
}

case "$action" in
    auto)
        case "$BEST_STATE" in
            idle) boot_idle ;;
            switching)
                INTENT_SHA=$BEST_SHA
                INTENT_TASK=$BEST_TASK
                INTENT_SLOT=$BEST_SLOT
                INTENT_GEN=$BEST_GEN
                unmount
                mount_rw recover || fail mount-rw
                mode=
                [ "$cut" = resume-half ] && mode=resume-half
                switch_blocks "$BEST_TARGET" "$mode"
                publish_done "$BEST_TARGET" "$INTENT_TASK"
                ;;
            done) cleanup_done ;;
            *) stop state ;;
        esac
        ;;
    switch)
        case "$BEST_STATE" in
            idle)
                [ "$target" -ge 1 ] && [ "$target" -le 5 ] || fail switch-target
                if [ "$target" = "$BEST_ACTIVE" ]; then
                    boot_idle
                fi
                check_system "$BEST_ACTIVE" || stop active-digest
                if [ "$cut" = before-intent ]; then
                    cut_then_wait before-intent
                fi
                publish_intent "$BEST_ACTIVE" "$target"
                mode=
                [ "$cut" = half ] && mode=half
                [ "$cut" = flushed ] && mode=flushed
                switch_blocks "$target" "$mode"
                publish_done "$target" "$INTENT_TASK"
                ;;
            switching)
                INTENT_SHA=$BEST_SHA
                INTENT_TASK=$BEST_TASK
                INTENT_SLOT=$BEST_SLOT
                INTENT_GEN=$BEST_GEN
                unmount
                mount_rw recover || fail mount-rw
                mode=
                [ "$cut" = resume-half ] && mode=resume-half
                switch_blocks "$BEST_TARGET" "$mode"
                publish_done "$BEST_TARGET" "$INTENT_TASK"
                ;;
            done)
                [ "$target" -ge 1 ] && [ "$target" -le 5 ] || fail switch-target
                if [ "$target" = "$BEST_TARGET" ]; then
                    cleanup_done
                fi
                check_system "$BEST_TARGET" || stop done-digest
                publish_intent "$BEST_TARGET" "$target"
                mode=
                [ "$cut" = stale-half ] && mode=stale-half
                switch_blocks "$target" "$mode"
                publish_done "$target" "$INTENT_TASK"
                ;;
            *) stop state ;;
        esac
        ;;
    forge-torn)
        forge_torn
        ;;
    torn-gen)
        torn_gen
        ;;
    drop-intent)
        # Fault injection on the disposable fixture, while the DATA still
        # perfectly matches the old done. Only remove the freshly written slot.
        [ "$BEST_STATE" = done ] && [ "$target" != "$BEST_TARGET" ] || stop missing-slot-state
        check_system "$BEST_TARGET" || stop done-digest
        publish_intent "$BEST_TARGET" "$target"
        case "$INTENT_SLOT" in a|b) ;; *) fail missing-slot-index ;; esac
        "$B" rm "$pool/control.$INTENT_SLOT" || fail missing-slot-inject
        "$B" sync || fail missing-slot-sync
        unmount
        cut_then_wait missing-slot
        ;;
    corrupt-point)
        corrupt_point
        ;;
    *)
        fail "unhandled $action"
        ;;
esac

fail unexpected-end
