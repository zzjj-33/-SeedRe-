#!/bin/sh
# Used only as PID 1 in the disposable, networkless QEMU test.
[ "$$" = 1 ] || exit 2
B=/bin/busybox
fail() {
    echo "RP_LAB:FAIL $*"
    "$B" poweroff -f
    exit 1
}
"$B" mount -t devtmpfs none /dev || fail devtmpfs
"$B" mount -t proc none /proc || fail proc
"$B" mount -t sysfs none /sys || fail sysfs
for module in /lab/*.ko; do
    "$B" insmod "$module" || fail modules
done
# Do not access an unexpected device, even inside the guest.
waited=0
while [ ! -b /dev/vda ] && [ "$waited" -lt 5 ]; do
    "$B" sleep 1
    waited=$((waited + 1))
done
[ -b /dev/vda ] || fail missing-device
[ "$("$B" cat /sys/block/vda/serial)" = SR-LAB-ONLY ] || fail wrong-serial
[ "$("$B" cat /sys/block/vda/size)" = 8192 ] || fail wrong-size
mark() {
    "$B" dd if=/dev/vda bs=512 skip=8 count=1 2>/dev/null | "$B" head -c 4
}
echo "RP_LAB:READ=$(mark)"
case " $("$B" cat /proc/cmdline) " in
    *" rp_lab=write "*|*" rp_lab=cut "*)
        [ "$(mark)" = BASE ] || fail wrong-base
        printf WORK | "$B" dd of=/dev/vda bs=1 seek=4096 conv=notrunc,fsync 2>/dev/null || fail write-fsync
        "$B" sync || fail sync
        [ "$(mark)" = WORK ] || fail wrong-write
        case " $("$B" cat /proc/cmdline) " in
            *" rp_lab=cut "*)
                echo "RP_LAB:READY_CUT"
                "$B" sleep 45
                fail expected-host-cut
                ;;
        esac
        echo "RP_LAB:REBOOT_REQUESTED"
        "$B" reboot -f
        ;;
    *" rp_lab=observe "*)
        echo "RP_LAB:OBSERVED"
        "$B" poweroff -f
        ;;
    *) fail wrong-experiment ;;
esac
fail shutdown-returned
