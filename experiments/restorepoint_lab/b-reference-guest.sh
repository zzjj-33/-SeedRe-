#!/bin/sh
# B0 reference builder only. No boot installation, recovery or host device entry point.
[ "$$" = 1 ] || exit 2
B=/bin/busybox
fail() { echo "B0_FAIL:$*"; "$B" poweroff -f; exit 1; }
"$B" mount -t devtmpfs none /dev && "$B" mount -t proc none /proc &&
    "$B" mount -t sysfs none /sys || fail init
for module in /lab/*.ko; do "$B" insmod "$module" || fail modules; done
phase= expected=
for arg in $("$B" cat /proc/cmdline); do
    case "$arg" in
        b0_step=*) [ -z "$phase" ] || fail duplicate-phase; phase=${arg#*=} ;;
        b0_parent=*) [ -z "$expected" ] || fail duplicate-parent; expected=${arg#*=} ;;
    esac
done
case "$phase" in v1|v2|v3|v4|v5|rebind) ;; *) fail phase ;; esac
disk=/dev/vda
serial=$("$B" cat /lab/serial) || fail serial-input
case "$serial" in B0-????????????) ;; *) fail serial-input ;; esac
for i in 1 2 3 4 5; do [ -b "$disk" ] && break; "$B" sleep 1; done
set -- /sys/block/vd*
[ "$#" = 1 ] && [ "$1" = /sys/block/vda ] && [ -b "$disk" ] &&
    [ "$("$B" cat /sys/block/vda/serial)" = "$serial" ] &&
    [ "$("$B" cat /sys/block/vda/size)" = 131072 ] &&
    [ "$("$B" cat /sys/block/vda/queue/logical_block_size)" = 512 ] &&
    [ "$("$B" cat /sys/block/vda/ro)" = 0 ] || fail binding
digest=$("$B" sha256sum "$disk") || fail parent-read
digest=${digest%% *}
[ "$digest" = "$expected" ] || fail wrong-parent
echo "B0_PARENT:$digest"
if [ "$phase" = v1 ]; then
    [ "$digest" = "$("$B" cat /lab/blank)" ] || fail not-zero
    /usr/sbin/mkntfs -Q -F -s 512 -c 4096 -L SR_B0_ONLY "$disk" || fail mkntfs
fi
"$B" mkdir -p /mnt && "$B" mount -t ntfs3 -o rw "$disk" /mnt || fail normal-mount
pool=/mnt/VisiblePoints.bin
lesson=/mnt/Lesson.bin
same() { [ -f "$1" ] && [ ! -L "$1" ] && "$B" cmp -s "$1" "$2"; }
absent() { [ ! -e "$1" ] && [ ! -L "$1" ]; }
if [ "$phase" != v1 ]; then
    same "$pool" /lab/pool && same /mnt/Outside.bin /lab/outside &&
        absent /mnt/FormerPool.bin || fail base-files
fi
case "$phase" in
    v1) absent "$pool" && absent /mnt/Outside.bin && absent "$lesson" &&
            "$B" cp /lab/pool "$pool" && "$B" cp /lab/outside /mnt/Outside.bin || fail seed ;;
    v2) absent "$lesson" && "$B" cp /lab/start "$lesson" || fail create ;;
    v3) same "$lesson" /lab/start && "$B" cat /lab/tail >> "$lesson" || fail extend ;;
    v4) same "$lesson" /lab/extended && "$B" rm "$lesson" || fail delete ;;
    v5) same "$lesson" /lab/start &&
            "$B" dd if=/lab/branch of="$lesson" bs=4096 conv=notrunc,fsync 2>/dev/null || fail branch ;;
    rebind) same "$lesson" /lab/start && "$B" mv "$pool" /mnt/FormerPool.bin &&
            "$B" cp /lab/pool "$pool" && same /mnt/FormerPool.bin /lab/pool || fail replacement ;;
esac
same "$pool" /lab/pool && same /mnt/Outside.bin /lab/outside || fail control
case "$phase" in
    v1|v4) absent "$lesson" || fail lesson-present ;;
    v2|rebind) same "$lesson" /lab/start || fail lesson-create ;;
    v3) same "$lesson" /lab/extended || fail lesson-extend ;;
    v5) same "$lesson" /lab/branch || fail lesson-branch ;;
esac
"$B" sync && "$B" umount /mnt || fail unmount
echo RP_NTFS_MAP_BEGIN
/usr/bin/ntfscluster -F /VisiblePoints.bin "$disk" || fail offline-map
echo RP_NTFS_MAP_END
echo "B0_OK:$phase"
"$B" reboot -f
exit 1
