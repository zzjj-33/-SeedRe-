#!/bin/sh
# Disposable QEMU init only. Never run against a Windows system or host disk.
[ "$$" = 1 ] || exit 2
B=/bin/busybox
echo RP_NTFS_INIT
fail() {
    echo "RP_NTFS_FAIL:$*"
    "$B" poweroff -f
    exit 1
}
"$B" mount -t devtmpfs none /dev || fail devtmpfs
"$B" mount -t proc none /proc || fail proc
"$B" mount -t sysfs none /sys || fail sysfs
for module in /lab/*.ko; do
    "$B" insmod "$module" || fail modules
done
phase=
for arg in $("$B" cat /proc/cmdline); do
    case "$arg" in rp_ntfs=*) phase=${arg#rp_ntfs=} ;; esac
done
case "$phase" in
    prepare|protect|relocate|journal-write|journal-cut) ro=0 ;;
    verify|journal-read) ro=1 ;;
    runtime-move|runtime-truncate|runtime-delete|runtime-realloc) ro=0 ;;
    runtime-verify) ro=1 ;;
    *) fail wrong-experiment ;;
esac
disk=/dev/vda
for trial in 1 2 3 4 5; do
    [ -b "$disk" ] && break
    "$B" sleep 1
done
[ -b "$disk" ] || fail missing-device
[ "$("$B" cat /sys/block/vda/serial)" = SR-NTFS-LAB-ONLY ] || fail wrong-serial
[ "$("$B" cat /sys/block/vda/size)" = 131072 ] || fail wrong-size
[ "$("$B" cat /sys/block/vda/queue/logical_block_size)" = 512 ] || fail wrong-sector
[ "$("$B" cat /sys/block/vda/ro)" = "$ro" ] || fail wrong-access
"$B" mkdir -p /mnt || fail mount-point
pool=/mnt/VisiblePoints.bin

check() {
    [ "$("$B" cat /mnt/ordinary.txt)" = "$1" ] || fail ordinary
    [ -f "$pool" ] && [ ! -L "$pool" ] && "$B" cmp -s "$pool" "$2" || fail visible-pool
    if [ "$1" = BASE ]; then
        [ "$("$B" cat /mnt/delete-me.txt)" = ORIGINAL ] && [ ! -e /mnt/new.txt ] || fail base-files
    else
        [ "$("$B" cat /mnt/new.txt)" = CREATED ] && [ ! -e /mnt/delete-me.txt ] || fail work-files
    fi
}

work_files() {
    printf 'WORK\n' > /mnt/ordinary.txt || fail write-work
    printf 'CREATED\n' > /mnt/new.txt || fail create
    "$B" rm /mnt/delete-me.txt || fail delete
}

write_journal() {
    count=0
    while IFS=' ' read -r name offset extra; do
        case "$name" in ''|*[!a-z0-9]*) fail journal-fixture-name ;; esac
        case "$offset" in ''|*[!0-9]*) fail journal-offset ;; esac
        [ -z "$extra" ] && [ -f "/lab/$name" ] && [ ! -L "/lab/$name" ] || fail journal-fixture
        length=$("$B" wc -c < "/lab/$name") || fail journal-size
        case "$length" in
            4096|8192) unit=4096 ;;
            16) [ "$phase" = journal-cut ] || fail unexpected-torn-write; unit=16 ;;
            *) fail journal-size ;;
        esac
        [ "$((offset % 4096))" -eq 0 ] && [ "$((offset + length))" -le 65536 ] || fail journal-range
        "$B" dd if="/lab/$name" of="$pool" bs="$unit" seek="$((offset / unit))" conv=notrunc,fsync || fail "journal-write $name at $offset"
        count=$((count + 1))
    done < "/lab/$1"
    [ "$count" -eq "$2" ] || fail journal-count
}

baseline() {
    [ "$("$B" cat /mnt/ordinary.txt)" = BASE ] || fail ordinary
    [ "$("$B" cat /mnt/delete-me.txt)" = ORIGINAL ] || fail base-files
    [ ! -e /mnt/new.txt ] || fail base-extra
}

if [ "$phase" = prepare ]; then
    /usr/sbin/mkntfs -Q -F -s 512 -c 4096 -L SR_NTFS_LAB "$disk" || fail mkntfs
fi
if [ "$ro" = 1 ]; then
    "$B" mount -t ntfs3 -o ro "$disk" /mnt || fail mount-ro
else
    "$B" mount -t ntfs3 -o rw "$disk" /mnt || fail mount-rw
fi
case "$phase" in
    prepare)
        printf 'BASE\n' > /mnt/ordinary.txt || fail write-base
        printf 'ORIGINAL\n' > /mnt/delete-me.txt || fail write-delete-fixture
        "$B" cp /lab/poolbase "$pool" || fail allocate
        check BASE /lab/poolbase
        ;;
    protect)
        check BASE /lab/poolbase
        work_files
        "$B" dd if=/lab/poolwork of="$pool" bs=4096 conv=notrunc,fsync || fail write-fixed-pool
        check WORK /lab/poolwork
        echo "RP_NTFS_DATA:WORK_FILES_WORK_POOL"
        ;;
    verify)
        check BASE /lab/poolwork
        echo "RP_NTFS_DATA:BASE_FILES_WORK_POOL"
        ;;
    relocate)
        check BASE /lab/poolbase
        # The former clusters still belong to a different file and still
        # contain the old canary. Matching bytes alone cannot authorize writes.
        [ ! -e /mnt/FormerPool.bin ] || fail extra-fixture
        "$B" mv "$pool" /mnt/FormerPool.bin || fail rename-pool
        "$B" cp /lab/poolbase "$pool" || fail replace-pool
        "$B" cmp -s /mnt/FormerPool.bin /lab/poolbase || fail old-pool
        check BASE /lab/poolbase
        echo "RP_NTFS_DATA:REPLACED_POOL_SAME_BYTES"
        ;;
    journal-write)
        check BASE /lab/poolbase
        work_files
        write_journal journalwrites 14
        check WORK /lab/poolcommit
        echo RP_NTFS_DATA:JOURNAL_COMMITTED
        ;;
    journal-cut)
        check BASE /lab/poolcommit
        work_files
        write_journal journalfault 2
        check WORK /lab/poolcut
        "$B" sync || fail sync-before-cut
        echo RP_NTFS_CUT:ROOT_INTERRUPTED
        "$B" sleep 120
        fail expected-host-cut
        ;;
    journal-read)
        check BASE /lab/poolcut
        echo RP_NTFS_DATA:JOURNAL_REOPENED
        ;;
    runtime-move)
        baseline
        "$B" mv "$pool" /mnt/FormerPool.bin || fail move-pool
        "$B" dd if=/lab/ordinarymark of=/mnt/FormerPool.bin bs=4096 count=1 conv=notrunc,fsync 2>/dev/null || fail write-old-extent
        "$B" dd if=/mnt/FormerPool.bin of=/mnt/FormerHead.bin bs=4096 count=1 2>/dev/null || fail read-old-extent
        "$B" cmp -s /mnt/FormerHead.bin /lab/ordinarymark || fail old-extent
        "$B" rm /mnt/FormerHead.bin || fail remove-old-head
        "$B" cp /lab/poolwork "$pool" || fail create-new-pool
        "$B" cmp -s "$pool" /lab/poolwork || fail new-pool
        baseline
        echo RP_NTFS_DATA:RUNTIME_MOVE_WRITTEN
        ;;
    runtime-truncate)
        baseline
        : > "$pool" || fail truncate-pool
        "$B" dd if=/lab/filler of=/mnt/Filler.bin bs=4096 conv=fsync 2>/dev/null || fail allocate-filler
        "$B" cmp -s /mnt/Filler.bin /lab/filler || fail filler
        "$B" cp /lab/poolwork "$pool" || fail recreate-pool
        "$B" cmp -s "$pool" /lab/poolwork || fail new-pool
        baseline
        echo RP_NTFS_DATA:RUNTIME_TRUNCATE_WRITTEN
        ;;
    runtime-delete)
        baseline
        "$B" rm "$pool" || fail delete-pool
        "$B" dd if=/lab/filler of=/mnt/Filler.bin bs=4096 conv=fsync 2>/dev/null || fail allocate-filler
        "$B" cmp -s /mnt/Filler.bin /lab/filler || fail filler
        "$B" cp /lab/poolwork "$pool" || fail recreate-pool
        "$B" cmp -s "$pool" /lab/poolwork || fail new-pool
        baseline
        echo RP_NTFS_DATA:RUNTIME_DELETE_WRITTEN
        ;;
    runtime-realloc)
        baseline
        "$B" cp "$pool" /mnt/NewPool.tmp || fail copy-pool
        "$B" rm "$pool" || fail remove-pool
        "$B" mv /mnt/NewPool.tmp "$pool" || fail replace-pool
        "$B" dd if=/lab/filler of=/mnt/Filler.bin bs=4096 conv=fsync 2>/dev/null || fail allocate-filler
        "$B" cmp -s /mnt/Filler.bin /lab/filler || fail filler
        "$B" dd if=/lab/poolwork of="$pool" bs=4096 conv=notrunc,fsync 2>/dev/null || fail write-new-pool
        "$B" cmp -s "$pool" /lab/poolwork || fail new-pool
        baseline
        echo RP_NTFS_DATA:RUNTIME_REALLOC_WRITTEN
        ;;
    runtime-verify)
        baseline
        [ -f "$pool" ] || fail missing-pool
        match=0
        for name in poolbase poolwork filler poolcorrupt; do
            if "$B" cmp -s "$pool" "/lab/$name"; then
                echo "RP_NTFS_POOL_MATCH:$name"
                match=$((match + 1))
            fi
        done
        [ "$match" -ge 1 ] || echo RP_NTFS_POOL_MATCH:none
        if [ -e /mnt/FormerPool.bin ]; then echo RP_NTFS_FORMER:yes; else echo RP_NTFS_FORMER:no; fi
        if [ -e /mnt/Filler.bin ]; then echo RP_NTFS_FILLER:yes; else echo RP_NTFS_FILLER:no; fi
        echo "RP_NTFS_POOL_SIZE:$("$B" wc -c < "$pool")"
        echo RP_NTFS_DATA:RUNTIME_REOPENED
        ;;
esac
"$B" umount /mnt || fail unmount
"$B" sync || fail sync
# Inspect the actual NTFS file while the volume is unmounted.
echo RP_NTFS_MAP_BEGIN
/usr/bin/ntfscluster -F /VisiblePoints.bin "$disk" || fail ntfscluster
echo RP_NTFS_MAP_END
echo "RP_NTFS_RESULT:$phase:OK"
"$B" reboot -f
fail reboot-returned
