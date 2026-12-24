import json
import os
from pathlib import Path
import socket
import sqlite3
import struct
import subprocess
import sys
from threading import Event
from time import sleep
import unittest
from unittest.mock import patch
import uuid

from localdisk import LocalDisk, OPT_GO, OPTIONS_MAGIC, READ, REQUEST, REQUEST_MAGIC, _receive
from store import BLOCK_SIZE as B, Lab, LabError, QuotaError
from wincheck import boot_phase


def name():
    return "test-" + uuid.uuid4().hex


class RestorePointTests(unittest.TestCase):
    def lab(self, *, quota=24 * B, size=8 * B):
        lab = Lab.create(name(), size, quota)
        self.addCleanup(lab.close)
        return lab

    def test_every_reboot_discards_only_current_work(self):
        lab = self.lab()
        lab.write(100, b"fresh")
        baseline = lab.save("Classroom", activate=True)
        for attempt in range(3):
            lab.write(100, b"dirty")
            self.assertEqual(lab.read(100, 5), b"dirty")
            self.assertEqual(lab.reboot(f"restore-{attempt}")["active"], baseline)
            self.assertEqual(lab.read(100, 5), b"fresh")
        self.assertEqual([x["kind"] for x in lab.status()["points"]], ["initial", "manual"])

    def test_auto_mode_keeps_last_five_and_all_are_selectable(self):
        lab = self.lab()
        manual = lab.save("Keep me")
        lab.set_mode("save", keep=5)
        issued = []
        for i in range(1, 9):
            lab.write(100, bytes([i]))
            result = lab.reboot(f"auto-{i}")
            self.assertEqual(result["active"], result["created"])
            issued.append(result["created"])
        actual = [p["id"] for p in lab.status()["points"] if p["kind"] == "auto"]
        self.assertEqual(actual, issued[-5:])
        self.assertEqual(lab.read(100, 1, point=manual), b"\0")
        for i in (8, 4, 7, 5, 8, 6):
            lab.checkout(issued[i - 1])
            self.assertEqual(lab.read(100, 1), bytes([i]))
        with self.assertRaises(LabError):
            lab.checkout(issued[0])

    def test_save_branches_without_depends_on_retired_parent(self):
        lab = self.lab()
        lab.set_mode("save", keep=2)
        lab.write(B - 2, b"AAAA")
        a = lab.reboot("a")["created"]
        lab.write(B - 2, b"BBBB")
        b = lab.reboot("b")["created"]
        lab.checkout(a)
        lab.write(B - 2, b"CC\0\0")
        c = lab.save("Branched", activate=True)
        self.assertEqual(lab.read(B - 2, 4, point=a), b"AAAA")
        self.assertEqual(lab.read(B - 2, 4, point=b), b"BBBB")
        self.assertEqual(lab.read(B - 2, 4, point=c), b"CC\0\0")
        lab.reboot("expire-a")
        lab.collect()
        with self.assertRaises(LabError):
            lab.read(B - 2, 4, point=a)
        self.assertEqual(lab.read(B - 2, 4, point=c), b"CC\0\0")
        self.assertEqual(lab.read(B - 2, 4, point=b), b"BBBB")
        self.assertEqual(lab.diff(b, c)["changed_blocks"], 2)
        self.assertTrue(lab.verify()["ok"])

    def test_unprotected_restarts_preserve_work_not_history(self):
        lab = self.lab()
        base = lab.status()["active"]
        lab.set_mode("plain")
        lab.write(11, b"keep")
        lab.reboot("plain-1")
        lab.reboot("plain-2")
        self.assertEqual(lab.read(11, 4), b"keep")
        self.assertEqual(lab.read(11, 4, point=base), b"\0" * 4)
        self.assertEqual(len(lab.status()["points"]), 1)
        with self.assertRaises(LabError):
            lab.checkout(base)
        self.assertEqual(lab.read(11, 4), b"keep")
        point = lab.save("Made without reset", activate=True)
        lab.set_mode("restore")
        lab.write(11, b"temp")
        lab.reboot("restore-after-plain")
        self.assertEqual(lab.status()["active"], point)
        self.assertEqual(lab.read(11, 4), b"keep")

    def test_quota_failure_rolls_back_cross_block_write(self):
        lab = self.lab(quota=2 * B)
        lab.write(4 * B, b"historic")
        old = lab.save("Pinned", activate=True)
        before = lab.status()
        with self.assertRaises(QuotaError):
            lab.write(B - 1, b"XY")
        self.assertEqual(lab.status(), before)
        self.assertEqual(lab.read(B - 1, 2), b"\0\0")
        self.assertEqual(lab.read(4 * B, 8, point=old), b"historic")

    def test_expired_automatic_point_reclaims_space_only_when_needed(self):
        lab = self.lab(quota=2 * B)
        lab.set_mode("save", keep=1)
        lab.write(100, b"A")
        expired = lab.reboot("a")["created"]
        lab.write(100, b"B")
        kept = lab.reboot("b")
        self.assertEqual(kept["expired"], [expired])
        self.assertEqual(lab.status()["reclaimable_payload_bytes"], B)
        lab.write(100, b"C")
        self.assertEqual(lab.read(100, 1, point=kept["created"]), b"B")
        self.assertEqual(lab.read(100, 1), b"C")
        self.assertEqual(lab.status()["payload_bytes"], 2 * B)
        next_point = lab.reboot("c")
        self.assertEqual(next_point["expired"], [kept["created"]])
        self.assertEqual(lab.read(100, 1, point=next_point["created"]), b"C")
        self.assertTrue(lab.verify()["ok"])

    def test_controlled_write_can_replace_work_across_blocks_at_quota(self):
        lab = self.lab(quota=B)
        baseline = lab.status()["active"]
        lab.write(2 * B, b"A")
        lab.write(2 * B - 1, b"B\0")
        self.assertEqual(lab.read(2 * B - 1, 2), b"B\0")
        self.assertEqual(lab.read(2 * B - 1, 2, point=baseline), b"\0\0")
        self.assertEqual(lab.status()["payload_bytes"], B)
        self.assertTrue(lab.verify()["ok"])

    def test_sqlite_full_preserves_database_points_and_work(self):
        lab = self.lab()
        lab.write(0, b"BASE")
        base = lab.save("At disk budget", activate=True)
        lab.write(B, b"WORK")
        before = lab.status()
        pages = lab._db.execute("PRAGMA page_count").fetchone()[0]
        lab._db.execute(f"PRAGMA max_page_count = {pages}")
        with self.assertRaises(sqlite3.OperationalError) as full:
            lab.write(2 * B - 1, b"AB")
        self.assertEqual(full.exception.sqlite_errorcode, sqlite3.SQLITE_FULL)
        self.assertEqual(lab.status(), before)
        self.assertEqual(lab.read(0, 4, point=base), b"BASE")
        self.assertEqual(lab.read(B, 4), b"WORK")
        self.assertTrue(lab.verify()["ok"])

    def test_write_that_reclaims_space_is_atomic_on_process_cut(self):
        lab = self.lab(quota=2 * B)
        lab.set_mode("save", keep=1)
        lab.write(100, b"A")
        lab.reboot("a")
        lab.write(100, b"B")
        kept = lab.reboot("b")["created"]
        before = lab.status()
        lab.close()
        self.stop_worker(lab, "write-before-commit", "write", "C")
        with Lab.open(lab.name) as resumed:
            self.assertEqual(resumed.status(), before)
            self.assertEqual(resumed.read(100, 1, point=kept), b"B")
            self.assertEqual(resumed.read(100, 1), b"B")
            resumed.write(100, b"C")
            self.assertEqual(resumed.read(100, 1), b"C")
            self.assertEqual(resumed.read(100, 1, point=kept), b"B")
            self.assertTrue(resumed.verify()["ok"])

    def test_replaying_same_restart_does_not_add_or_prune_again(self):
        lab = self.lab()
        lab.set_mode("save", keep=1)
        lab.write(15, b"x")
        one = lab.reboot("same-id")
        lab.write(15, b"y")
        first = lab.status()
        replay = lab.reboot("same-id")
        self.assertEqual(replay["created"], one["created"])
        self.assertTrue(replay["replayed"])
        self.assertEqual(lab.status(), first)
        self.assertEqual(lab.read(15, 1), b"y")
        two = lab.reboot("next-id")
        three = lab.reboot("id-without-writes")
        self.assertNotEqual(two["created"], three["created"])
        self.assertEqual(three["expired"], [two["created"]])

    def test_refuses_paths_and_does_not_overwrite_an_existing_lab(self):
        for unsafe in ("../elsewhere", "..", "C:\\Windows", "a:b", "a/b", "a\\b"):
            with self.assertRaises(LabError):
                Lab.create(unsafe, 8 * B, 8 * B)
        lab = self.lab()
        lab.write(0, b"existing")
        with self.assertRaises(LabError):
            Lab.create(lab.name, 8 * B, 8 * B)
        self.assertEqual(lab.read(0, 8), b"existing")

    def test_hard_linked_database_is_not_opened_for_writing(self):
        original = self.lab()
        original.write(0, b"sentinel")
        original.close()
        target = self.lab()
        target.close()
        target_db = target.path / "restore-points.sqlite3"
        linked = target.path / "link-probe"
        try:
            os.link(original.path / target_db.name, linked)
        except OSError as exc:
            self.skipTest(f"hard links unavailable: {exc}")
        target_db.unlink()
        linked.rename(target_db)
        with self.assertRaises(LabError):
            Lab.open(target.name)
        target_db.unlink()
        with Lab.open(original.name) as store:
            self.assertEqual(store.read(0, 8), b"sentinel")

    def stop_worker(self, lab, boundary, operation, argument):
        worker = subprocess.run(
            [sys.executable, "-B", str(Path(__file__).resolve()), "--cut", lab.name, boundary, operation, str(argument)],
            stdin=subprocess.DEVNULL, capture_output=True, timeout=25,
        )
        self.assertEqual(worker.returncode, 73, worker.stderr.decode("utf-8", errors="replace"))

    def test_auto_rollover_process_cut_before_commit_preserves_ring_and_work(self):
        lab = self.lab(quota=200 * B, size=130 * B)
        # Many map rows force small-cache page spill in the worker.
        lab.write(0, b"Z" * (120 * B))
        sealed = lab.save("Keep outside the ring", activate=True)
        lab.set_mode("save", keep=2)
        first = lab.reboot("first")["created"]
        lab.write(0, b"b")
        second = lab.reboot("second")["created"]
        lab.write(0, b"c")
        old = lab.status()
        lab.close()
        self.stop_worker(lab, "reboot-before-commit", "reboot", "interrupted")
        journal = lab.path / "restore-points.sqlite3-journal"
        self.assertGreater(journal.stat().st_size, 512)
        with journal.open("rb") as handle:
            self.assertEqual(handle.read(8), bytes.fromhex("d9 d5 05 f9 20 a1 63 d7"))
        with Lab.open(lab.name) as resumed:
            self.assertEqual(resumed.status(), old)
            self.assertEqual(resumed.read(0, 1, point=first), b"Z")
            self.assertEqual(resumed.read(0, 1, point=second), b"b")
            self.assertEqual(resumed.read(0, 1), b"c")
            done = resumed.reboot("interrupted")
            self.assertEqual(done["expired"], [first])
            self.assertEqual(resumed.read(0, 1, point=done["created"]), b"c")
            self.assertEqual(resumed.read(0, 1, point=sealed), b"Z")
            self.assertTrue(resumed.verify()["ok"])

    def test_auto_rollover_after_commit_replays_receipt_not_write(self):
        lab = self.lab()
        lab.set_mode("save", keep=1)
        old = lab.reboot("first")["created"]
        lab.write(0, b"Q")
        lab.close()
        self.stop_worker(lab, "reboot-after-commit", "reboot", "lost-reply")
        with Lab.open(lab.name) as resumed:
            ready = resumed.status()
            result = resumed.reboot("lost-reply")
            self.assertEqual(resumed.status(), ready)
            self.assertTrue(result["replayed"])
            self.assertEqual(result["expired"], [old])
            self.assertEqual(resumed.read(0, 1, point=result["created"]), b"Q")
            self.assertTrue(resumed.verify()["ok"])

    def test_commit_error_cannot_drop_old_points_or_unsealed_work(self):
        lab = self.lab()
        lab.set_mode("save", keep=1)
        auto = lab.reboot("one")["created"]
        lab.write(0, b"P")
        old = lab.status()
        lab.close()

        def fail(boundary):
            if boundary == "reboot-before-commit":
                raise sqlite3.OperationalError("simulated out-of-space before commit")

        with Lab.open(lab.name, on_stage=fail) as stalled:
            with self.assertRaisesRegex(sqlite3.OperationalError, "out-of-space"):
                stalled.reboot("full")
        with Lab.open(lab.name) as resumed:
            self.assertEqual(resumed.status(), old)
            self.assertEqual(resumed.read(0, 1, point=auto), b"\0")
            self.assertEqual(resumed.read(0, 1), b"P")
            self.assertEqual(resumed.reboot("full")["expired"], [auto])

    def test_checkout_and_collection_process_cut(self):
        lab = self.lab()
        base = lab.status()["active"]
        lab.write(0, b"Y")
        other = lab.save("Other", activate=True)
        lab.write(0, b"X")
        old = lab.status()
        lab.close()
        self.stop_worker(lab, "checkout-before-commit", "checkout", base)
        with Lab.open(lab.name) as resumed:
            self.assertEqual(resumed.status(), old)
            self.assertEqual(resumed.read(0, 1), b"X")
            resumed.checkout(base, discard=True)
            before_gc = resumed.status()
        self.stop_worker(lab, "collect-before-commit", "collect", "-")
        with Lab.open(lab.name) as resumed:
            self.assertEqual(resumed.status(), before_gc)
            self.assertEqual(resumed.collect()["reclaimed_payload_bytes"], B)
            self.assertEqual(resumed.read(0, 1, point=other), b"Y")
            self.assertTrue(resumed.verify()["ok"])

    def test_command_line_can_create_reopen_use_and_verify(self):
        lab_name = name()
        script = str(Path(__file__).with_name("lab.py"))

        def run(*args):
            output = subprocess.run([sys.executable, "-B", script, *args], check=True,
                                    capture_output=True, timeout=15, encoding="utf-8")
            return json.loads(output.stdout)

        run("new", lab_name, "--size-mib", "1", "--quota-mib", "1")
        run("mode", lab_name, "save")
        run("write", lab_name, "393", "class")
        committed = run("reboot", lab_name, "boot-1")["created"]
        self.assertEqual(run("read", lab_name, "393", "5", "--point", str(committed))["hex"], "636c617373")
        status = run("status", lab_name)
        self.assertEqual(status["payload_bytes"], B)
        self.assertGreaterEqual(status["container"]["sqlite_file_bytes"], B)
        self.assertEqual(status["container"]["journal_file_bytes"], 0)
        self.assertTrue(run("verify", lab_name)["ok"])

    def test_raw_export_preserves_the_selected_point_not_live_work(self):
        lab = self.lab(size=2 * B)
        lab.write(B - 2, b"save")
        point = lab.save("Export fixture", activate=True)
        lab.write(B - 2, b"live")
        expected = bytearray(2 * B)
        expected[B - 2:B + 2] = b"save"
        first = lab.export_raw(point)
        second = lab.export_raw(point)
        self.assertNotEqual(first, second)
        self.assertEqual(first.parent, lab.path)
        self.assertEqual(first.read_bytes(), expected)
        self.assertEqual(second.read_bytes(), expected)
        self.assertEqual(lab.read(B - 2, 4), b"live")
        self.assertTrue(lab.verify()["ok"])

    def test_windows_checkpoint_after_timeout_is_not_a_completed_restart(self):
        lab = self.lab()
        marker = "RP_WIN_OK:timeout:before=ABSENT:after=LESSON_A"

        def guest(work, phase, argv, deadline):
            self.assertEqual(deadline, 600)
            with (work / "timeout-serial.log").open("xb") as stream:
                stream.write((marker + "\r\n").encode("ascii"))
            return dict(returncode=1, timed_out=True, guest_reset=False, events=[])

        with patch("wincheck.run_qmp", side_effect=guest), self.assertRaises(subprocess.TimeoutExpired):
            boot_phase(lab.path, "timeout", lab.path / "unused.raw", marker, "tcg", {})
        result = json.loads((lab.path / "timeout-outcome.json").read_text(encoding="utf-8"))
        self.assertTrue(result["guest_checkpoint"])
        self.assertFalse(result["guest_reset"])
        self.assertEqual(result["vm_exit"], "timeout")
        self.assertEqual(lab.status()["boot_count"], 0)

    def test_windows_checkpoint_plus_exit_zero_without_guest_reset_is_not_a_reboot(self):
        lab = self.lab()
        marker = "RP_WIN_OK:poweroff:before=ABSENT:after=LESSON_A"

        def guest(work, phase, argv, deadline):
            with (work / "poweroff-serial.log").open("xb") as stream:
                stream.write((marker + "\r\n").encode("ascii"))
            return dict(returncode=0, timed_out=False, guest_reset=False, events=[
                {"event": "SHUTDOWN", "data": {"guest": True, "reason": "guest-shutdown"}}
            ])

        with patch("wincheck.run_qmp", side_effect=guest):
            with self.assertRaisesRegex(RuntimeError, "guest reset"):
                boot_phase(lab.path, "poweroff", lab.path / "unused.raw", marker, "tcg", {})
        result = json.loads((lab.path / "poweroff-outcome.json").read_text(encoding="utf-8"))
        self.assertTrue(result["guest_checkpoint"])
        self.assertFalse(result["guest_reset"])
        self.assertEqual(lab.status()["boot_count"], 0)

    def test_idle_block_connection_survives_after_negotiation(self):
        lab = self.lab()
        lab.write(0, b"LIVE")
        disk = LocalDisk(lab.name, read_only=True)
        negotiated = Event()
        handshake = disk._negotiate

        def deadline(peer, size):
            selected = handshake(peer, size)
            peer.settimeout(0.08)  # Shorten the real negotiation deadline for the regression.
            negotiated.set()
            return selected

        with patch.object(disk, "_negotiate", side_effect=deadline), disk:
            options = disk.blockdev()
            with socket.create_connection((options["server"]["host"], int(options["server"]["port"])), timeout=3) as peer:
                self.assertEqual(_receive(peer, 18)[:8], b"NBDMAGIC")
                export = options["export"].encode("ascii")
                payload = struct.pack("!I", len(export)) + export + b"\0\0"
                peer.sendall(struct.pack("!IQII", 3, OPTIONS_MAGIC, OPT_GO, len(payload)) + payload)
                for expected in (3, 3, 1):
                    _, _, reply, length = struct.unpack("!QIII", _receive(peer, 20))
                    self.assertEqual(reply, expected)
                    _receive(peer, length)
                self.assertTrue(negotiated.wait(3))
                sleep(0.25)
                peer.sendall(REQUEST.pack(REQUEST_MAGIC, 0, READ, 1, 0, 512))
                _, status, cookie = struct.unpack("!IIQ", _receive(peer, 16))
                self.assertEqual((status, cookie), (0, 1))
                self.assertEqual(_receive(peer, 512)[:4], b"LIVE")
        self.assertEqual(disk.stats["reads"], 1)


def cut_worker(lab_name, boundary, operation, argument):
    def stop(stage):
        if stage == boundary:
            os._exit(73)

    with Lab.open(lab_name, on_stage=stop) as lab:
        lab._db.execute("PRAGMA cache_size = 5")
        lab._db.execute("PRAGMA cache_spill = ON")
        if operation == "reboot":
            lab.reboot(argument)
        elif operation == "checkout":
            lab.checkout(int(argument), discard=True)
        elif operation == "collect":
            lab.collect()
        elif operation == "write":
            lab.write(100, argument.encode("ascii"))


if __name__ == "__main__":
    if len(sys.argv) == 6 and sys.argv[1] == "--cut":
        cut_worker(*sys.argv[2:])
        sys.exit(1)
    unittest.main(verbosity=2)
