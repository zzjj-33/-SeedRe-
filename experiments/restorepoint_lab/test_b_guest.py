"""Run the actual guest decisions on scratch files, never the PID-1/device entry."""

import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

from bcheck import B_INIT, PROJECT


def guest_functions(src):
    # Definitions only: the top level mounts devices and is never a test entry.
    out = []
    lines = iter(src.splitlines())
    for line in lines:
        if re.match(r"^\w+\(\) \{", line):
            out.append(line)
            if not line.endswith("}"):
                for body in lines:
                    out.append(body)
                    if body == "}":
                        break
                else:
                    raise ValueError("unterminated guest function: " + line)
    return "\n".join(out)


class GuestDecisions(unittest.TestCase):
    def setUp(self):
        scratch = PROJECT / "temp" / "scratch"
        scratch.mkdir(parents=True, exist_ok=True)
        tmp = tempfile.TemporaryDirectory(dir=scratch, prefix="b-guest-")
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.src = B_INIT.read_text(encoding="utf-8")
        self.sh = (r"D:\Prog\ProgIDE\msys64\usr\bin\sh.exe" if os.name == "nt"
                   else shutil.which("sh"))

    def guest(self, script):
        pre = """
export PATH=/usr/bin:/bin
pool=.; mnt=.; disk=./disk; B=bb; action=auto; cut=; hostcut=0
stop() { echo "B_STOP:$*"; exit 20; }
fail() { echo "B_FAIL:$*"; exit 21; }
bb() {
    case "$1" in
        head|sed|sha256sum|cut|cat|wc|od|tr|cmp|rm) command "$@" ;;
        *) echo "unexpected applet: $*" >&2; exit 99 ;;
    esac
}
"""
        return subprocess.run([self.sh, "-s"], cwd=self.work,
                              input=guest_functions(self.src) + "\n" + pre + script,
                              capture_output=True, text=True, timeout=15)

    def test_resume_checkpoint_cannot_precede_durable_disarm(self):
        data = bytes(16 * 65536)
        for name in ("point.2.bin", "system"):
            (self.work / name).write_bytes(data)
        for sync_fails in (False, True):
            with self.subTest(sync_fails=sync_fails):
                (self.work / "resume-cut").write_text("armed")
                (self.work / "stable-arm").write_text("armed")
                p = self.guest("""
system=./system; INTENT_SHA=%s; M_POINT_2=$INTENT_SHA
bb() {
    case "$1" in
        dd) return 0 ;; # Only the disarm barrier is under test.
        cmp) return 1 ;;
        sync) %s; command rm -f stable-arm ;;
        sleep) exit 0 ;;
        rm|wc|sha256sum|cut|tr) command "$@" ;;
        *) exit 99 ;;
    esac
}
echo() {
    if [ "$1" = B_SWITCH:RESUME ] && [ -f stable-arm ]; then
        printf 'HOST_CUT_WITH_STALE_ARM\n'; exit 77
    fi
    printf '%%s\n' "$*"
}
switch_blocks 2 ''
""" % (hashlib.sha256(data).hexdigest(),
       "return 1" if sync_fails else ":"))
                self.assertEqual(p.returncode, 21 if sync_fails else 0, p.stdout + p.stderr)
                self.assertEqual("B_SWITCH:RESUME" in p.stdout, not sync_fails)

    def test_lone_old_done_never_authorizes_boot(self):
        record = ("magic=SRB1\ngen=4\nstate=done\nactive=2\ntarget=2\n"
                  "task=oldtask\npoint_sha=" + "3" * 64 + "\n").encode()
        for live, missing in (("a", "b"), ("b", "a")):
            with self.subTest(missing=missing):
                path = self.work / ("control." + live)
                path.write_bytes(record + b"sha=" + hashlib.sha256(record).hexdigest().encode() + b"\n")
                p = self.guest("read_best\necho RELEASED:$BEST_STATE\n")
                path.unlink()
                self.assertEqual((p.returncode, p.stdout.strip()),
                                 (20, "B_STOP:record-missing"), p.stdout + p.stderr)

    def test_prepare_needs_bound_disk_and_positive_whole_volume_blank_proof(self):
        guard = self.src.split("# --- main ", 1)[1]
        guard = guard[guard.index('if [ "$action" = prepare ]; then'):guard.index("is_ntfs ||")]
        zero = bytes(4096)
        for content, bound, allowed in ((zero, True, True), (zero[:-1] + b"X", True, False),
                                        (None, True, False), (zero, False, False)):
            with self.subTest(last=content and content[-1], bound=bound):
                path = self.work / "fixture2"
                path.unlink(missing_ok=True)
                if content is not None:
                    path.write_bytes(content)
                p = self.guest("""
action=prepare; disk=./fixture; blank_sha=%s
bound_disk() { %s; }
is_ntfs() { return 1; } # foreign, damaged OEM ID or absent
prepare() { echo FORMAT; exit 0; } # no formatter may run on the host
""" % (hashlib.sha256(zero).hexdigest(), "true" if bound else "false") + guard)
                self.assertEqual("FORMAT" in p.stdout, allowed, p.stdout + p.stderr)
                self.assertEqual(p.returncode, 0 if allowed else 20, p.stdout + p.stderr)

    def test_disk_binding_compares_exact_on_disk_signature(self):
        for signature, allowed in ((b"\x03\x29\xa0\xfe", True), (b"\x03\x29", False),
                                   (b"\x03\x29\xa0\x00", False)):
            (self.work / "disk").write_bytes(bytes(440) + signature)
            p = self.guest("expected_sig=0329a0fe; disk_layout() { :; }; bound_disk")
            self.assertEqual(p.returncode == 0, allowed, p.stdout + p.stderr)

    def test_only_fresh_dirty_refusal_on_verified_recovery_can_force(self):
        dirty = 'ntfs3(sda2): volume is dirty and "force" flag is not set!'
        for mode, fresh, force in (("recover", dirty, True), ("", dirty, False),
                                   ("recover", "", False), ("recover", "I/O error on sda2", False),
                                   ("recover", dirty + "\nI/O error on sda2", False)):
            with self.subTest(mode=mode, fresh=fresh):
                (self.work / "attempt").unlink(missing_ok=True)
                p = self.guest("""
BEST_STATE=switching; BEST_TASK=tx; M_VALID=1
bound_disk() { return 0; }
device_access() { return 0; }
bb() {
    case "$1" in
        mount) if [ "$5" = rw,force ]; then echo FORCE; return 0; fi
               : > attempt; return 1 ;;
        dmesg) printf '%%s\n' '%s'
               if [ -e attempt ]; then printf '%%s\n' '%s'; fi; return 0 ;;
        *) return 99 ;;
    esac
}
mount_rw %s
""" % (dirty, fresh, mode))
                self.assertEqual("B_MOUNT:force-rw" in p.stdout, force, p.stdout + p.stderr)
                self.assertEqual(p.returncode == 0, force)

    def test_requested_bad_point_is_rejected_while_still_read_only(self):
        dispatch = self.src[self.src.rindex('case "$action" in'):]
        for state in ("idle", "done"):
            p = self.guest("""
action=switch; BEST_STATE=%s; BEST_ACTIVE=5; BEST_TARGET=5; target=2
M_POINT_2=bad
check_system() { return 0; }
check_point() { return 1; }
unmount() { :; }
mount_rw() { echo OPENED_RW; }
""" % state + dispatch)
            self.assertEqual(p.returncode, 20, p.stdout + p.stderr)
            self.assertNotIn("OPENED_RW", p.stdout, state + ": " + p.stdout)

    def test_ro_mount_waits_for_kernel_block_read_only_readback(self):
        for actual in ("0", "1"):
            p = self.guest("""
bb() {
    case "$1:$2" in
        blockdev:--setro) return 0 ;;
        blockdev:--getro) echo %s; return 0 ;;
        mount:*) echo MOUNT; return 0 ;;
        *) exit 99 ;;
    esac
}
mount_ro
""" % actual)
            self.assertEqual("MOUNT" in p.stdout, actual == "1", p.stdout + p.stderr)
