"""Pure checks for the single-disk B switch fixture and its evidence parser."""

import json
import os
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import bcheck

from bcheck import (OUTSIDE, assert_manifest, assert_points, assert_state,
                    assert_system, best_slot, chs, expect, forbid,
                    guest_failures, has, menu_text, operation_ok, parse_verify,
                    progress, sha)


def verify_transcript(*lines):
    return "\n".join(lines) + "\n"


def slot_line(name, gen, valid, state, active, target, task="-", digest="a" * 64):
    return "B_VERIFY:slot:%s:gen=%d:valid=%d:state=%s:active=%d:target=%d:task=%s:sha=%s" % (
        name, gen, valid, state, active, target, task, digest)


class GeometryTests(unittest.TestCase):
    def test_chs_encodes_and_clamps_large_lba(self):
        self.assertEqual(chs(0), b"\x00\x01\x00")
        self.assertEqual(chs(2048), b"\x20\x21\x00")
        self.assertEqual(chs(1024 * 255 * 63), b"\xfe\xff\xff")

    def test_menu_passes_action_target_and_cut_to_the_guest(self):
        menu = menu_text("switch", 2, "resume-half")
        self.assertIn("kernel /vmlinuz-zjrestore", menu)
        self.assertIn("b_action=switch b_target=2 b_cut=resume-half", menu)
        self.assertIn("initrd /b-initrd.cpio.gz", menu)

    def test_menu_can_arm_host_cut_at_resume(self):
        menu = menu_text("switch", 2, "half", hostcut=True)
        self.assertIn("b_action=switch b_target=2 b_cut=half b_hostcut=1", menu)


class EvidenceParserTests(unittest.TestCase):
    def test_parse_verify_reads_format_points_slots_and_extra(self):
        output = verify_transcript(
            "B_VERIFY:format:magic=SRB1",
            "B_VERIFY:format:disk_sig=5b1d15c0",
            "B_VERIFY:point:1:" + "1" * 64,
            "B_VERIFY:point:2:" + "2" * 64,
            "B_VERIFY:system=" + "2" * 64,
            "B_VERIFY:release=POINT2",
            "B_VERIFY:outside:" + "3" * 64,
            slot_line("a", 2, 1, "idle", 5, 0),
            slot_line("b", 3, 1, "switching", 5, 2, task="t1"),
            "B_VERIFY:done",
        )
        info = parse_verify(output)
        self.assertEqual(info["format"]["disk_sig"], "5b1d15c0")
        self.assertEqual(info["points"], {1: "1" * 64, 2: "2" * 64})
        self.assertEqual(info["extra"]["release"], "POINT2")
        self.assertEqual(info["slots"]["b"]["task"], "t1")
        self.assertEqual(info["slots"]["a"]["target"], "0")

    def test_parse_verify_requires_the_finished_marker(self):
        with self.assertRaisesRegex(RuntimeError, "incomplete verify"):
            parse_verify(verify_transcript("B_VERIFY:point:1:" + "1" * 64))

    def test_best_slot_uses_highest_valid_generation(self):
        info = parse_verify(verify_transcript(
            slot_line("a", 2, 1, "idle", 5, 0),
            slot_line("b", 3, 1, "done", 2, 2),
            "B_VERIFY:done"))
        gen, name, slot = best_slot(info)
        self.assertEqual((gen, name, slot["state"]), (3, "b", "done"))

    def test_best_slot_never_authorizes_lone_torn_or_tied_generations(self):
        old = slot_line("b", 4, 1, "done", 2, 2)
        for other in ((), (slot_line("a", 9, 0, "switching", 2, 4),),
                      (slot_line("a", 4, 1, "idle", 5, 0),)):
            info = parse_verify(verify_transcript(old, *other, "B_VERIFY:done"))
            self.assertEqual(info["slots"]["b"]["state"], "done")  # inspectable
            with self.assertRaises(RuntimeError):
                best_slot(info)  # not admissible

    def test_progress_uses_the_last_complete_line(self):
        markers = ["B_INIT",
                   "B_SWITCH:PROGRESS wrote=8 skipped=0 blocks=16",
                   "B_SWITCH:PROGRESS wrote=2 skipped=8 blocks=16"]
        self.assertEqual(progress({"markers": markers}),
                         {"wrote": 2, "skipped": 8, "blocks": 16})
        with self.assertRaisesRegex(RuntimeError, "missing switch progress"):
            progress({"markers": ["B_INIT"]})

    def test_marker_helpers_accept_exact_and_prefixed_lines(self):
        result = {"markers": ["B_BOOT:WINDOWS point=2"], "phase": "p"}
        self.assertTrue(has(result, "B_BOOT:WINDOWS"))
        self.assertFalse(has({"markers": ["B_BOOT:WINDOWS point=20"]}, "B_BOOT:WINDOWS point=2"))
        expect(result, "B_BOOT:WINDOWS point=2")
        with self.assertRaisesRegex(RuntimeError, "missing B_CLEAN"):
            expect(result, "B_CLEAN")
        with self.assertRaisesRegex(RuntimeError, "unexpected B_BOOT"):
            forbid(result, "B_BOOT")


class VerdictTests(unittest.TestCase):
    def test_late_unmount_failure_overrides_success_marker(self):
        result = {"markers": ["B_DONE:published active=2 task=t",
                              "B_FAIL:umount"], "phase": "p"}
        self.assertTrue(guest_failures(result))
        self.assertFalse(operation_ok(result))

    def test_clean_success_is_ok(self):
        result = {"markers": ["B_DONE:published active=2 task=t"], "phase": "p"}
        self.assertEqual(guest_failures(result), [])
        self.assertTrue(operation_ok(result))


class StateAssertionTests(unittest.TestCase):
    def setUp(self):
        self.info = parse_verify(verify_transcript(
            "B_VERIFY:point:2:" + "2" * 64,
            "B_VERIFY:system=" + "2" * 64,
            "B_VERIFY:release=POINT2",
            "B_VERIFY:outside:" + "3" * 64,
            slot_line("a", 2, 1, "switching", 5, 2),
            slot_line("b", 3, 1, "done", 2, 2),
            "B_VERIFY:done"))
        self.shas = {2: "2" * 64}
        self.info["manifest"] = {"valid": "1", "points": "5", "point:2": "2" * 64}

    def test_assert_state_checks_state_active_and_target(self):
        assert_state(self.info, "done", 2, 2)
        for expected in (("idle", 2, 2), ("done", 3, 2), ("done", 2, 1)):
            with self.subTest(expected=expected), self.assertRaisesRegex(RuntimeError, "expected"):
                assert_state(self.info, *expected)

    def test_assert_points_checks_each_payload_and_outside_control(self):
        self.info["extra"]["outside"] = sha(OUTSIDE)
        assert_points(self.info, self.shas)
        self.info["points"][2] = "f" * 64
        with self.assertRaisesRegex(RuntimeError, "point 2 payload changed"):
            assert_points(self.info, self.shas)

    def test_assert_system_checks_content_and_release_together(self):
        assert_system(self.info, self.shas, 2)
        self.info["extra"]["release"] = "POINT5"
        with self.assertRaisesRegex(RuntimeError, "release marker"):
            assert_system(self.info, self.shas, 2)

    def test_assert_manifest_checks_creation_time_digests(self):
        info = parse_verify(verify_transcript(
            "B_VERIFY:manifest:valid=1",
            "B_VERIFY:manifest:points=5",
            "B_VERIFY:manifest:point:1=" + "1" * 64,
            "B_VERIFY:manifest:point:2=" + "2" * 64,
            "B_VERIFY:done"))
        assert_manifest(info, {1: "1" * 64, 2: "2" * 64})
        info["manifest"]["point:2"] = "f" * 64
        with self.assertRaisesRegex(RuntimeError, "point 2 manifest"):
            assert_manifest(info, {1: "1" * 64, 2: "2" * 64})

    def test_missing_manifest_cannot_verify_intact_points(self):
        self.info["extra"]["outside"] = sha(OUTSIDE)
        self.info["manifest"].clear()
        with self.assertRaisesRegex(RuntimeError, "manifest"):
            assert_points(self.info, self.shas)


class HostEvidenceTests(unittest.TestCase):
    def setUp(self):
        scratch = bcheck.PROJECT / "temp" / "scratch"
        scratch.mkdir(parents=True, exist_ok=True)
        tmp = tempfile.TemporaryDirectory(dir=scratch, prefix="b-evidence-")
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.disk = self.work / "original.raw"
        self.original = b"original boot menu and volume"
        self.disk.write_bytes(self.original)
        self.enterContext(patch.object(bcheck, "SIZE", len(self.original)))

    def test_matrix_failure_is_not_a_partial_pass_or_a_missing_report(self):
        def run(state):
            state["completed"].append("one")
            state["phase"] = "two"
            raise RuntimeError("silent boot")
        with self.assertRaisesRegex(RuntimeError, "silent boot"):
            bcheck.run_recorded(self.work, ["one", "two", "three"], run)
        report = json.loads((self.work / "result.json").read_text())
        self.assertEqual(report["verdict"], "FAIL")
        self.assertEqual(report["scenarios"], {"one": "passed", "two": "failed",
                                              "three": "not-run"})

    def test_fixture_mbr_binding_and_blank_digest_are_independent_of_disk_data(self):
        signature = b"\x03\x29\xa0\xfe"
        bcheck.write_mbr(self.disk, signature)
        self.assertEqual(self.disk.read_bytes()[440:444], signature)
        self.assertEqual(bcheck.blank_sha(bcheck.MB + 7), sha(bytes(bcheck.MB + 7)))

    def test_space_shortage_refuses_before_creating_or_formatting_a_vm_disk(self):
        only = ["no-host-double-cut"]
        before = set(self.work.iterdir())
        with patch.object(bcheck.shutil, "disk_usage", return_value=SimpleNamespace(free=0)), \
             patch.object(bcheck.os, "urandom", side_effect=AssertionError("already preparing fixtures")), \
             self.assertRaisesRegex(RuntimeError, "space"):
            bcheck.run_recorded(self.work, only, lambda s: bcheck.run_lab(
                self.work, SimpleNamespace(timeout=120), only, s))
        self.assertEqual(set(self.work.iterdir()) - before, {self.work / "result.json"})
        j = json.loads((self.work / "result.json").read_text())
        self.assertEqual((j["failed_phase"], j["scenarios"][only[0]]), ("space-preflight", "not-run"))

    def test_verification_never_installs_its_menu_on_the_evidence_disk(self):
        for failure in (False, True):
            def guest(work, disk, boot, **options):
                disk.write_bytes(b"inspection menu and volume")
                if failure:
                    raise RuntimeError("inspection failed")
                return dict(output="B_VERIFY:done\n", phase="inspect", before={}, after={})
            with self.subTest(failure=failure), patch.object(bcheck, "boot_disk", guest):
                if failure:
                    with self.assertRaisesRegex(RuntimeError, "inspection failed"):
                        bcheck.verify_disk(self.work, self.disk, None, 90)
                else:
                    bcheck.verify_disk(self.work, self.disk, None, 90)
                self.assertEqual(self.disk.read_bytes(), self.original)

    def test_failed_operation_and_empty_serial_timeout_are_distinguishable(self):
        for timed_out, transcript, expected in (
                (False, "B_INIT\nB_DONE:published active=2\nB_FAIL:umount\n", "guest-failed"),
                (True, "", "timeout")):
            def guest(work, phase, args, timeout, **opts):
                (work / (phase + "-serial.log")).write_text(transcript)
                (work / (phase + "-firmware.log")).write_text("SeaBIOS test")
                return dict(checkpoint_cut=False, timed_out=timed_out, returncode=int(timed_out))
            with self.subTest(expected=expected), patch.object(bcheck, "run_qmp", guest):
                before = set(self.work.glob("*.json"))
                with self.assertRaises(RuntimeError):
                    bcheck.boot_disk(self.work, self.disk, None, action="switch", refresh=False)
                report, = set(self.work.glob("*.json")) - before
                j = json.loads(report.read_text())
                self.assertEqual(j.get("operation_status"), expected)
                self.assertEqual(j["transition_ok"], not timed_out)
                self.assertNotIn("accepted", j)
                self.assertEqual(j["boot_observation"]["stage"],
                                 "firmware-output" if timed_out else "guest-init")


class SealedImageTests(unittest.TestCase):
    def test_compact_plan_reserves_live_images_observer_and_host_margin(self):
        compact = bcheck.space_required(bcheck.SCENARIOS, compact=True)
        self.assertLess(compact, bcheck.space_required(bcheck.SCENARIOS))
        self.assertGreaterEqual(compact, 5 * bcheck.SIZE + 16 * (64 * bcheck.MB)
                                + bcheck.BOOT_SECTORS * bcheck.SEC + bcheck.HOST_RESERVE)
        self.assertEqual(bcheck.space_required(["half"], compact=True),
                         bcheck.space_required(["half"]))

    @unittest.skipUnless(os.name == "nt", "Windows NTFS evidence mode")
    def test_new_finished_image_stays_self_contained_and_unsealable_image_is_retained(self):
        scratch = bcheck.PROJECT / "temp" / "scratch"
        scratch.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=scratch) as name:
            work = Path(name)
            data = b"BOOT" + bytes(2 * bcheck.MB - 8) + b"LAST"
            image = work / "done.raw"
            image.write_bytes(data)
            with patch.object(bcheck, "SIZE", len(data)):
                info = bcheck.seal_image(work, "done", image, limit=1024**2)
                self.assertEqual(info["sha256"], sha(data))
                self.assertLessEqual(info["stored_bytes"], 1024**2)
                self.assertEqual(image.read_bytes(), data)
                with self.assertRaisesRegex(RuntimeError, "eligible"):
                    bcheck.seal_image(work, "half", image)
                noise = os.urandom(len(data))
                full = work / "flushed.raw"
                full.write_bytes(noise)
                with self.assertRaisesRegex(RuntimeError, "cap"):
                    bcheck.seal_image(work, "flushed", full, limit=4096)
                self.assertEqual(full.read_bytes(), noise)


if __name__ == "__main__":
    unittest.main()
