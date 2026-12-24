#!/bin/sh
# PIT-269: shared identity rules for discovery and the last pre-write gate.
# Definitions only; sourcing never mounts, writes disks, or creates files.
GPT_ERR=${GPT_ERR:-/tmp/zj-gpt.err}

guid_norm(){
    printf '%s' "${1:-}" | tr -d '{}' | tr -d '[:space:]-' | tr 'A-Z' 'a-z'
}

gpt_hdr_fields(){  # $1=头 hex 文件 -> "ok 表项LBA 条数 表项尺寸" / "fail 原因"
    od -An -tx1 -v "$1" 2>>"$GPT_ERR" | tr -d ' \n' | awk '
        function hv(c){ return index("0123456789abcdef", c) - 1 }
        function by(o){ return hv(substr($0, o * 2 + 1, 1)) * 16 + hv(substr($0, o * 2 + 2, 1)) }
        function le32(o){ return by(o) + by(o + 1) * 256 + by(o + 2) * 65536 + by(o + 3) * 16777216 }
        function xor32(a, b,   r, m, i, ba, bb){
            r = 0; m = 1
            for (i = 0; i < 32; i++) {
                ba = int(a / m) % 2; bb = int(b / m) % 2
                if ((ba + bb) % 2 == 1) r += m
                m *= 2
            }
            return r
        }
        {
            if (length($0) < 184) { print "fail short-header"; exit }
            if (substr($0, 1, 16) != "4546492050415254") { print "fail no-gpt-signature"; exit }
            if (le32(12) != 92) { print "fail header-size=" le32(12); exit }
            crc = 4294967295
            for (i = 0; i < 92; i++) {
                b = by(i)
                if (i >= 16 && i <= 19) b = 0
                crc = xor32(crc, b)
                for (k = 0; k < 8; k++) {
                    if (crc % 2 == 1) crc = xor32(int(crc / 2), 3988292384)
                    else crc = int(crc / 2)
                }
            }
            crc = xor32(crc, 4294967295)
            wr = le32(16)
            if (crc != wr) { print "fail header-crc-bad(calc=" crc ",stored=" wr ")"; exit }
            if (le32(24) != 1) { print "fail not-primary-header"; exit }
            elba = le32(72)
            if (le32(76) != 0 || elba < 2) { print "fail entry-lba=" elba; exit }
            cnt = le32(80); es = le32(84)
            if (cnt < 1 || cnt > 1024) { print "fail entry-count=" cnt; exit }
            if (es != 128 && es != 256 && es != 512 && es != 1024) { print "fail entry-size=" es; exit }
            print "ok " elba " " cnt " " es
        }'
}

gpt_entry_find(){  # $1=表项 hex 文件 $2=表项尺寸 $3=条数 $4=起始LBA $5=分区字节大小(可空)
    od -An -tx1 -v "$1" 2>>"$GPT_ERR" | tr -d ' \n' | awk -v es="$2" -v cnt="$3" -v want="$4" -v psz="${5:-}" '
        function hv(c){ return index("0123456789abcdef", c) - 1 }
        function by(o){ return hv(substr($0, o * 2 + 1, 1)) * 16 + hv(substr($0, o * 2 + 2, 1)) }
        function le32(o){ return by(o) + by(o + 1) * 256 + by(o + 2) * 65536 + by(o + 3) * 16777216 }
        # 表项里的 Unique Partition GUID 是混合端序（对应规范 8-4-4-4-12 文本）：
        # 第 1 段 4 字节、第 2/3 段各 2 字节是小端，后 2 段原序。原样输出裸串
        # 与 Windows/blkid 的规范文本永远不相等（2026-11-09 VM 实测：want
        # 4401a197… vs have 97a10144… → guid-mismatch，正确目标被拒）。
        # 端序转换只在这里做一次，输出规范文本，由调用方交 guid_norm 归一。
        function canon(h){
            return substr(h,7,2) substr(h,5,2) substr(h,3,2) substr(h,1,2) "-" \
                   substr(h,11,2) substr(h,9,2) "-" \
                   substr(h,15,2) substr(h,13,2) "-" \
                   substr(h,17,4) "-" substr(h,21,12)
        }
        {
            for (i = 0; i < cnt; i++) {
                o = i * es
                if (length($0) < (o + 128) * 2) break
                type = substr($0, o * 2 + 1, 32)
                ug = substr($0, o * 2 + 33, 32)
                first = le32(o + 32); fhi = le32(o + 36); last = le32(o + 40)
                if (type ~ /^0+$/) continue          # 未使用的表项
                if (ug ~ /^0+$/ || ug ~ /^(f)+$/) continue
                if (fhi != 0) continue               # 超 32 位的 LBA 现实不存在
                if (first != want) continue
                if (last < first) { print "fail entry-range"; exit }
                if (psz != "" && (last - first + 1) * 512 != psz) {
                    print "fail size-mismatch(first=" first ",last=" last ")"; exit
                }
                print "ok " canon(ug); exit
            }
            print "fail no-entry-at-offset=" want
        }'
}

gpt_part_guid(){  # $1=整盘设备（/dev/sda 或镜像文件） $2=分区起始字节偏移 $3=分区字节大小(可空)
    _gp_dev=${1:-}; _gp_off=${2:-}; _gp_sz=${3:-}
    [ -n "$_gp_dev" ] || { echo "fail no-disk-dev"; return 1; }
    { [ -n "$_gp_off" ] && [ "$_gp_off" -ge 512 ]; } || { echo "fail no-offset"; return 1; }
    # Rescue defaults to its RAM /tmp; isolated tests inject project scratch.
    _gp_hdr=${GPT_WORK_DIR:-/tmp}/zj-gpt.hdr; _gp_ent=${GPT_WORK_DIR:-/tmp}/zj-gpt.ent
    if ! timeout 30 dd if="$_gp_dev" bs=512 skip=1 count=1 of="$_gp_hdr" 2>>"$GPT_ERR"; then
        echo "fail header-read-fail"; return 1
    fi
    _gp_r=$(gpt_hdr_fields "$_gp_hdr")
    case "$_gp_r" in
        ok\ *) ;;
        *) echo "${_gp_r:-fail header-parse-fail}"; return 1 ;;
    esac
    set -- $_gp_r    # ok 表项LBA 条数 表项尺寸（$1..$3 已存到 _gp_*，下面不再用入参）
    _gp_elba=$2; _gp_cnt=$3; _gp_es=$4
    _gp_sec=$(( (_gp_cnt * _gp_es + 511) / 512 ))
    if ! timeout 30 dd if="$_gp_dev" bs=512 skip="$_gp_elba" count="$_gp_sec" of="$_gp_ent" 2>>"$GPT_ERR"; then
        echo "fail entries-read-fail"; return 1
    fi
    _gp_r=$(gpt_entry_find "$_gp_ent" "$_gp_es" "$_gp_cnt" $(( _gp_off / 512 )) "$_gp_sz")
    case "$_gp_r" in
        ok\ *) printf 'ok %s' "${_gp_r#ok }"; return 0 ;;
        *) echo "${_gp_r:-fail entry-parse-fail}"; return 1 ;;
    esac
}

gpt_disk_name(){  # $1=/dev/sda1 -> sda（取不到输出空）
    basename "$(dirname "$(readlink -f "/sys/class/block/$(zj_devname "$1")" 2>>"$GPT_ERR")" 2>>"$GPT_ERR")" 2>>"$GPT_ERR"
}

# PIT-281: Windows reads DRIVE_LAYOUT_INFORMATION_EX.Mbr.Signature. Read the
# same four little-endian bytes (0x1b8), never substitute model/device/serial.
# Signature + exact partition offset/size is the typed MBR target identity.
mbr_disk_identity(){
    timeout 30 dd if="$1" bs=512 count=1 2>>"$GPT_ERR" | od -An -tx1 -v 2>>"$GPT_ERR" |
        tr -d ' \n' | awk '
        {
            if (length($0)!=1024 || substr($0,1021,4)!="55aa") exit 1
            parts=0
            for (i=0; i<4; i++) {
                type=substr($0,(446+16*i+4)*2+1,2)
                if (type=="ee") exit 1  # protective/hybrid GPT is not MBR identity
                if (type!="00") parts++
            }
            if (!parts) exit 1
            h=substr($0,881,8)
            if (h=="00000000") exit 1
            print "mbr:" substr(h,7,2) substr(h,5,2) substr(h,3,2) substr(h,1,2)
        }'
}

identity_verdict(){
    _iv_ws=$1; _iv_hs=$2; _iv_wg=$3; _iv_hg=$4
    case "$_iv_wg" in
        mbr:*)
            _iv_mbr=${_iv_wg#mbr:}
            case "$_iv_mbr" in ''|*[!0-9a-f]*|00000000) echo reject-guid; return 0 ;; esac
            if [ "${#_iv_mbr}" -ne 8 ] || [ "$_iv_wg" != "$_iv_hg" ]; then
                echo reject-guid; return 0
            fi ;;
    esac
    if [ -n "$_iv_wg" ] && [ -n "$_iv_hg" ]; then
        if [ "$_iv_wg" = "$_iv_hg" ]; then
            if [ -n "$_iv_ws" ] && [ -n "$_iv_hs" ] && [ "$_iv_ws" != "$_iv_hs" ]; then
                echo "ok-guid-serial-diff"
            else
                echo "ok-guid"
            fi
        else
            echo "reject-guid"
        fi
        return 0
    fi
    if [ -n "$_iv_ws" ] && [ -n "$_iv_hs" ]; then
        if [ "$_iv_ws" = "$_iv_hs" ]; then echo "ok-serial"; else echo "reject-serial"; fi
        return 0
    fi
    if [ -n "$_iv_ws" ] || [ -n "$_iv_wg" ]; then
        echo "unverifiable-cand"
    else
        echo "unverifiable"
    fi
}

target_device_exists(){ [ -b "$1" ]; }
# PIT-272: SATA/SCSI often expose VPD page 0x80, not device/serial.
# Read the same kernel-provided serial; never substitute model/WWID/location.
disk_serial_from_dir(){
    _ds_dir=$1
    _ds_text=$(cat "$_ds_dir/serial" 2>>"$GPT_ERR" | tr -d '[:space:]' | tr 'A-Z' 'a-z')
    if [ -n "$_ds_text" ]; then printf '%s' "$_ds_text"; return 0; fi
    od -An -tu1 -v "$_ds_dir/vpd_pg80" 2>>"$GPT_ERR" | awk '
        { for (i=1; i<=NF; i++) b[++n]=$i }
        END {
            if (n<4 || b[2]!=128) exit 1
            len=b[3]*256+b[4]
            if (len<1 || len>256 || n!=len+4) exit 1
            s=""; nul=0
            for (i=5; i<=n; i++) {
                c=b[i]
                if (c==0) { nul=1; continue }
                if (c==9 || c==10 || c==13 || c==32) continue
                if (nul || c<33 || c>126) exit 1
                s=s sprintf("%c",c)
            }
            if (s=="") exit 1
            print tolower(s)
        }'
}
target_read_serial(){
    _trs_disk=$(gpt_disk_name "$1")
    [ -n "$_trs_disk" ] || return 1
    disk_serial_from_dir "/sys/class/block/$_trs_disk/device"
}
target_emit_guid(){
    # Optional source output is used only by discovery diagnostics; identity
    # comparison callers still receive the bare normalized value.
    if [ "${3:-}" = source ]; then printf '%s %s' "$2" "$1"; else printf '%s' "$1"; fi
}
target_read_guid(){
    _trg_dev=$1; _trg_off=$2; _trg_size=$3
    _trg_mode=${4:-}
    _trg_disk=$(gpt_disk_name "$_trg_dev")
    if [ -n "$_trg_disk" ]; then
        _trg_mbr=$(mbr_disk_identity "$(zj_dev "$_trg_disk")")
        if [ -n "$_trg_mbr" ]; then target_emit_guid "$_trg_mbr" mbr-signature "$_trg_mode"; return 0; fi
    fi
    _trg_val=$(timeout 30 blkid -c /dev/null -p -s PART_ENTRY_UUID -o value "$_trg_dev" 2>>"$GPT_ERR")
    if [ -n "$_trg_val" ]; then target_emit_guid "$(guid_norm "$_trg_val")" blkid "$_trg_mode"; return 0; fi
    [ -n "$_trg_disk" ] || return 1
    _trg_val=$(gpt_part_guid "$(zj_dev "$_trg_disk")" "$_trg_off" "$_trg_size")
    case "$_trg_val" in
        ok\ *) target_emit_guid "$(guid_norm "${_trg_val#ok }")" gpt-table "$_trg_mode" ;;
        *) return 1 ;;
    esac
}
target_matches(){
    _tm_dev=$1
    target_device_exists "$_tm_dev" || return 1
    case "${TARGET_OFFSET:-}" in ''|*[!0-9]*) return 1 ;; esac
    case "${TARGET_SIZE:-}" in ''|*[!0-9]*|0) return 1 ;; esac
    _tm_off=$(dev_offset "$_tm_dev")
    _tm_size=$(dev_size "$_tm_dev")
    say "target probe $_tm_dev off=${_tm_off:-n/a(no-offset)} size=${_tm_size:-n/a(no-sysfs-size)}"
    [ -n "$_tm_off" ] && [ -n "$_tm_size" ] &&
        [ "$_tm_off" = "$TARGET_OFFSET" ] && [ "$_tm_size" = "$TARGET_SIZE" ] || return 1
    _tm_serial=$(target_read_serial "$_tm_dev")
    _tm_guid=$(target_read_guid "$_tm_dev" "$_tm_off" "$_tm_size")
    _tm_verdict=$(identity_verdict "${TARGET_SERIAL:-}" "$_tm_serial" "${TARGET_GUID:-}" "$_tm_guid")
    say "target identity $_tm_dev serial=${_tm_serial:-n/a(no-readable-serial)} guid=${_tm_guid:-n/a(no-guid)} verdict=$_tm_verdict"
    case "$_tm_verdict" in
        ok-guid|ok-guid-serial-diff|ok-serial) return 0 ;;
        *) return 1 ;;
    esac
}
# ALL candidates must be checked. The hinted log device cannot bypass uniqueness.
target_by_offset(){
    TARGET_DEV=""; TARGET_AMBIGUOUS=0
    _tb_match=""; _tb_count=0
    for _tb_dev in $(list_parts); do
        case "$_tb_dev" in *sr*|*loop*|*cdrom*|*fd*|*floppy*) continue ;; esac
        if target_matches "$_tb_dev"; then
            _tb_match=$_tb_dev; _tb_count=$((_tb_count + 1))
        fi
    done
    if [ "$_tb_count" -eq 1 ]; then TARGET_DEV=$_tb_match; return 0; fi
    if [ "$_tb_count" -gt 1 ]; then
        TARGET_AMBIGUOUS=1
        say "ERROR: target identity is ambiguous ($_tb_count matching partitions); no target selected"
    else
        say "ERROR: no partition has the complete target identity; no target selected"
    fi
    return 1
}
# No reselection here: a device disappearing/replaced AFTER discovery stops work.
require_target_identity(){
    if ! target_matches "${TARGET_DEV:-}"; then
        RESULT=FAILED; STEP=target-identity-changed
        say "ERROR: target identity changed/unreadable before write; stopped without selecting another disk"
        exit 1
    fi
}
