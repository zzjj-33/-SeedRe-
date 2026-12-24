#!/bin/sh
# Disposable single-disk B-mode switch laboratory. Never run on a host disk.
# The guest owns the whole protocol: boot record, point store, intent, redo,
# completion and the boot gate. The host only cuts power at named checkpoints.
[ "$$" = 1 ] || exit 2
B=/bin/busybox
echo B_INIT
fail() { echo "B_FAIL:$*"; "$B" poweroff -f; exit 1; }
stop() { echo "B_STOP:$*"; "$B" sync; "$B" poweroff -f; exit 0; }
cut_then_wait() { echo "B_CUT:$1"; "$B" sync; "$B" sleep 120; "$B" poweroff -f; exit 0; }

"$B" mount -t devtmpfs none /dev || fail devtmpfs
"$B" mount -t proc none /proc || fail proc
"$B" mount -t sysfs none /sys || fail sysfs
for module in /lab/*.ko; do
    "$B" insmod "$module" || fail "module $module"
done

action=auto
target=0
cut=
for arg in $("$B" cat /proc/cmdline); do
    case "$arg" in
        b_action=*) action=${arg#b_action=} ;;
        b_target=*) target=${arg#b_target=} ;;
        b_cut=*) cut=${arg#b_cut=} ;;
    esac
done
case "$action" in
    auto|prepare|switch|verify|forge-torn|corrupt-control) ;;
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
[ "$("$B" cat /sys/block/sda/size)" = 524288 ] || fail wrong-disk-size
[ "$("$B" cat /sys/block/sda/sda2/start)" = 133120 ] || fail wrong-part-start
[ "$("$B" cat /sys/block/sda/sda2/size)" = 391168 ] || fail wrong-part-size
[ "$("$B" cat /sys/block/sda/queue/logical_block_size)" = 512 ] || fail wrong-sector
disk_sig=$("$B" dd if="$disk" bs=1 skip=440 count=4 2>/dev/null | "$B" od -An -tx1 | "$B" tr -d ' \n')
[ -n "$disk_sig" ] || fail missing-disk-signature

"$B" mkdir -p /tmp || fail tmp
mnt=/mnt
pool=$mnt/SeedRecover.pool
system=$mnt/system/data.bin
release=$mnt/system/release.txt
outside=$mnt/outside.txt
"$B" mkdir -p "$mnt" || fail mount-point

mount_ro() { "$B" mount -t ntfs3 -o ro "${disk}2" "$mnt" 2>/dev/null; }
mount_rw() { "$B" mount -t ntfs3 -o rw "${disk}2" "$mnt" 2>/dev/null; }
unmount() { "$B" umount "$mnt" || fail umount; }
is_ntfs() { [ "$("$B" dd if="${disk}2" bs=1 skip=3 count=4 2>/dev/null)" = "NTFS" ]; }
point_path() { echo "$pool/point.$1.bin"; }
point_sha() { "$B" sha256sum "$pool/point.$1.bin" | "$B" cut -d' ' -f1; }
system_sha() { "$B" sha256sum "$system" | "$B" cut -d' ' -f1; }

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
    S_GEN=-1; S_VALID=0; S_STATE=; S_ACTIVE=; S_TARGET=; S_TASK=; S_SHA=
    [ -f "$1" ] && [ ! -L "$1" ] || return 0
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
    A_GEN=$S_GEN; A_VALID=$S_VALID; A_STATE=$S_STATE; A_ACTIVE=$S_ACTIVE
    A_TARGET=$S_TARGET; A_TASK=$S_TASK; A_SHA=$S_SHA
    parse_slot "$pool/control.b"
    B_GEN=$S_GEN; B_VALID=$S_VALID; B_STATE=$S_STATE; B_ACTIVE=$S_ACTIVE
    B_TARGET=$S_TARGET; B_TASK=$S_TASK; B_SHA=$S_SHA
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
        if [ "$A_VALID" = 0 ] && [ "$A_GEN" -ge "$BEST_GEN" ] && [ "$A_GEN" -ge 0 ]; then
            stop record-torn
        fi
        if [ "$B_VALID" = 0 ] && [ "$B_GEN" -ge "$BEST_GEN" ] && [ "$B_GEN" -ge 0 ]; then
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
    [ "$(point_sha "$1")" = "$2" ] || return 1
    return 0
}

check_system() { # point
    [ -f "$system" ] && [ ! -L "$system" ] || return 1
    [ -f "$release" ] && [ ! -L "$release" ] || return 1
    [ "$(system_sha)" = "$(point_sha "$1")" ] || return 1
    [ "$("$B" cat "$release")" = "POINT$1" ] || return 1
    return 0
}

prepare() {
    [ "$action" = prepare ] || stop not-prepared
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
    echo "B_VERIFY:slot:a:gen=$S_GEN:valid=$S_VALID:state=$S_STATE:active=$S_ACTIVE:target=$S_TARGET:task=$S_TASK:sha=$S_SHA"
    parse_slot "$pool/control.b"
    echo "B_VERIFY:slot:b:gen=$S_GEN:valid=$S_VALID:state=$S_STATE:active=$S_ACTIVE:target=$S_TARGET:task=$S_TASK:sha=$S_SHA"
    echo "B_VERIFY:done"
}

# --- main -----------------------------------------------------------------
if [ "$action" = prepare ]; then
    prepare
fi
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
        [ "$BEST_SHA" = "$(point_sha "$BEST_ACTIVE")" ] || stop record-point
        ;;
    switching)
        [ "$BEST_ACTIVE" -ge 1 ] && [ "$BEST_ACTIVE" -le 5 ] || stop record-active
        [ "$BEST_TARGET" -ge 1 ] && [ "$BEST_TARGET" -le 5 ] || stop record-target
        [ "$BEST_ACTIVE" != "$BEST_TARGET" ] || stop record-same
        [ "$BEST_SHA" = "$(point_sha "$BEST_TARGET")" ] || stop record-point
        ;;
    done)
        [ "$BEST_ACTIVE" -ge 1 ] && [ "$BEST_ACTIVE" -le 5 ] || stop record-active
        [ "$BEST_TARGET" = "$BEST_ACTIVE" ] || stop record-done
        [ "$BEST_SHA" = "$(point_sha "$BEST_TARGET")" ] || stop record-point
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

publish_intent() { # source target -> mounts/unmounts; leaves INTENT_* and rw mounted
    src=$1
    tgt=$2
    tsha=$(point_sha "$tgt")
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
    tsha=$(point_sha "$tgt")
    [ "$tsha" = "$INTENT_SHA" ] || stop intent-sha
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
        case "$mode" in
            half|stale-half|resume-half)
                if [ $i -eq $cut_at ]; then
                    if [ $i -lt $blocks ]; then
                        "$B" dd if="$p" of=/tmp/blk.p bs=65536 skip=$i count=1 2>/dev/null || fail read-torn
                        "$B" dd if=/tmp/blk.p of="$system" bs=4096 seek=$((i * 16)) count=1 conv=notrunc,fsync 2>/dev/null || fail write-torn
                    fi
                    "$B" sync || fail cut-sync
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
    tsha=$(point_sha "$tgt")
    slot=$(next_slot "$BEST_SLOT")
    gen=$((BEST_GEN + 1))
    write_record "$slot" "$gen" done "$tgt" "$tgt" "$task" "$tsha"
    unmount
    mount_ro || stop remount-ro
    read_best
    [ "$BEST_STATE" = done ] && [ "$BEST_TARGET" = "$tgt" ] && [ "$BEST_ACTIVE" = "$tgt" ] && [ "$BEST_TASK" = "$task" ] || stop done-readback
    check_system "$tgt" || stop done-digest
    echo "B_DONE:published active=$tgt task=$task gen=$BEST_GEN"
    unmount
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
    mount_rw || fail remount-rw
    slot=$(next_slot "$BEST_SLOT")
    gen=$((BEST_GEN + 1))
    tsha=$(point_sha "$tgt")
    write_record "$slot" "$gen" idle "$tgt" 0 - "$tsha"
    unmount
    mount_ro || stop remount-ro
    read_best
    [ "$BEST_STATE" = idle ] && [ "$BEST_ACTIVE" = "$tgt" ] || stop idle-readback
    check_system "$tgt" || stop idle-digest
    echo "B_CLEAN:done active=$tgt gen=$BEST_GEN"
    echo "B_BOOT:WINDOWS point=$tgt"
    unmount
    "$B" poweroff -f
    exit 0
}

boot_idle() {
    check_system "$BEST_ACTIVE" || stop active-digest
    echo "B_ACTIVE:point=$BEST_ACTIVE"
    echo "B_BOOT:WINDOWS point=$BEST_ACTIVE"
    unmount
    "$B" poweroff -f
    exit 0
}

forge_torn() {
    cur=$BEST_ACTIVE
    [ "$BEST_STATE" = done ] && cur=$BEST_TARGET
    check_system "$cur" || stop forge-source
    [ "$target" -ge 1 ] && [ "$target" -le 5 ] || fail forge-target
    [ "$target" != "$cur" ] || fail forge-same
    tsha=$(point_sha "$target")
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
                mount_rw || fail mount-rw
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
                unmount
                mount_rw || fail mount-rw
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
                mount_rw || fail mount-rw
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
                unmount
                mount_rw || fail mount-rw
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
    *)
        fail "unhandled $action"
        ;;
esac

fail unexpected-end
