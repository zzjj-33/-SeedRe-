"""Pure checks for the single-disk B switch fixture and its evidence parser."""

import unittest

from bcheck import (OUTSIDE, assert_points, assert_state, assert_system,
                    best_slot, chs, expect, forbid, has, menu_text,
                    parse_verify, progress, sha)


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

    def test_best_slot_ignores_invalid_and_rejects_no_records(self):
        info = parse_verify(verify_transcript(
            slot_line("a", 9, 0, "switching", 5, 2),
            slot_line("b", 4, 1, "idle", 5, 0),
            "B_VERIFY:done"))
        self.assertEqual(best_slot(info)[:2], (4, "b"))
        with self.assertRaisesRegex(RuntimeError, "no valid control"):
            best_slot(parse_verify(verify_transcript(
                slot_line("a", 9, 0, "switching", 5, 2), "B_VERIFY:done")))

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
        expect(result, "B_BOOT:WINDOWS point=2")
        with self.assertRaisesRegex(RuntimeError, "missing B_CLEAN"):
            expect(result, "B_CLEAN")
        with self.assertRaisesRegex(RuntimeError, "unexpected B_BOOT"):
            forbid(result, "B_BOOT")


class StateAssertionTests(unittest.TestCase):
    def setUp(self):
        self.info = parse_verify(verify_transcript(
            "B_VERIFY:point:2:" + "2" * 64,
            "B_VERIFY:system=" + "2" * 64,
            "B_VERIFY:release=POINT2",
            "B_VERIFY:outside:" + "3" * 64,
            slot_line("b", 3, 1, "done", 2, 2),
            "B_VERIFY:done"))
        self.shas = {2: "2" * 64}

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


if __name__ == "__main__":
    unittest.main()
