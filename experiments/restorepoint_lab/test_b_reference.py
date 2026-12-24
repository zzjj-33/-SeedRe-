"""Developer cases for the B0 ownership and offline difference planner (no VM)."""
import hashlib
import unittest

from b_reference_ntfs import FileMap, Pool, allocation_edge, decode_runs, plan


def owner(number=29, sequence=1, runs=((1, 1),)):
    return Pool("0123456789abcdef", FileMap(number, sequence, 4096, runs))


class ReferenceTests(unittest.TestCase):
    def test_same_bytes_and_allocated_old_range_do_not_authorize_a_new_owner(self):
        disk = bytes(4 * 4096)
        for replacement in (owner(30, runs=((2, 1),)), owner(sequence=2),
                            owner(runs=((2, 1),)), Pool("fedcba9876543210", owner().file)):
            with self.subTest(replacement=replacement), self.assertRaisesRegex(ValueError, "binding"):
                plan(disk, disk, owner(), replacement)

    def test_plan_is_sector_exact_even_around_the_pool_and_has_no_partial_success(self):
        src = bytes(4 * 4096)
        dst = bytearray(src)
        dst[1] = dst[511] = dst[512] = dst[4095] = dst[8192] = 1
        spans = plan(src, dst, owner(), owner())
        self.assertEqual([(e["offset"], e["length"]) for e in spans],
                         [(0, 1024), (3584, 512), (8192, 512)])
        rebuilt = bytearray(src)
        for item in spans:
            i, n = item["offset"], item["length"]
            self.assertEqual(item["target_sha256"], hashlib.sha256(dst[i:i+n]).hexdigest())
            rebuilt[i:i+n] = dst[i:i+n]
        self.assertEqual(rebuilt, dst)
        dst[8191] = 2
        with self.assertRaisesRegex(ValueError, "pool bytes"):
            plan(src, dst, owner(), owner())

    def test_runlist_accepts_a_backward_delta_but_not_aliases_holes_or_truncation(self):
        self.assertEqual(decode_runs(bytes.fromhex("11 02 14 11 01 fb 00"), 3, 64),
                         ((20, 2), (15, 1)))
        for raw in ("11 02 14 11 01 01 00", "01 03 00", "11 03 3f 00", "11 03 14"):
            with self.subTest(raw=raw), self.assertRaises(ValueError):
                decode_runs(bytes.fromhex(raw), 3, 64)

    def test_a_removed_name_with_still_allocated_data_is_not_a_deletion_witness(self):
        lesson = FileMap(30, 1, 8192, ((2, 2),))
        allocation_edge(lesson, None, bytes([0b1110]), bytes([0b0010]), "delete")
        with self.assertRaisesRegex(ValueError, "freed"):
            allocation_edge(lesson, None, bytes([0b1110]), bytes([0b0110]), "delete")
