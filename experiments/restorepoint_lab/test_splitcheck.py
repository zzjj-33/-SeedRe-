"""Negative controls for the disposable fixed-extent experiment."""

import io
import unittest
from unittest.mock import patch

from splitcheck import CLUSTER, POOL, SIZE, SplitView, verified_offset


class FixedExtentTests(unittest.TestCase):
    def setUp(self):
        self.marker = b"pool" * (POOL // 4)
        self.disk = bytearray(SIZE)
        self.disk[3:11] = b"NTFS    "
        self.disk[11:14] = b"\0\x02\x08"
        self.offset = 10 * CLUSTER
        self.disk[self.offset:self.offset + POOL] = self.marker
        self.mapping = "RP_NTFS_MAP_BEGIN\n  VCN LCN Length\n0 10 16\nRP_NTFS_MAP_END\n"

    def test_requires_file_map_and_unique_preallocated_bytes(self):
        self.assertEqual(verified_offset(self.disk, self.marker, self.mapping), self.offset)
        for mapping in (self.mapping.replace("0 10 16", "0 11 16"),
                        self.mapping.replace("0 10 16", "0 10 8\n8 22 8"), ""):
            with self.subTest(mapping=mapping), self.assertRaises(RuntimeError):
                verified_offset(self.disk, self.marker, mapping)
        self.disk[-POOL:] = self.marker
        with self.assertRaises(RuntimeError):
            verified_offset(self.disk, self.marker, self.mapping)

    def test_rebinding_even_identical_pool_at_new_extent_is_refused(self):
        other = 30 * CLUSTER
        moved = self.mapping.replace("0 10 16", "0 30 16")
        self.disk[self.offset:self.offset + POOL] = bytes(POOL)
        self.disk[other:other + POOL] = self.marker
        self.assertEqual(verified_offset(self.disk, self.marker, moved), other)
        with self.assertRaisesRegex(RuntimeError, "moved from the sealed"):
            verified_offset(self.disk, self.marker, moved, sealed_offset=self.offset)

    def test_write_and_read_cross_both_boundaries_without_leak(self):
        base, work = io.BytesIO(b"00000000"), io.BytesIO(b"wwwwwwww")
        view = SplitView(base, work, size=8, start=3, length=2)
        self.assertEqual(view.read(1, 6), b"ww00ww")
        with patch("splitcheck._sync"):
            view.write(1, b"123456")
        self.assertEqual(base.getvalue(), b"00034000")
        self.assertEqual(work.getvalue(), b"w12ww56w")
        self.assertEqual(view.read(1, 6), b"123456")

    def test_out_of_bounds_is_rejected_before_either_image_changes(self):
        base, work = io.BytesIO(b"00000000"), io.BytesIO(b"wwwwwwww")
        view = SplitView(base, work, size=8, start=3, length=2)
        with self.assertRaises(OSError):
            view.write(6, b"abc")
        self.assertEqual(base.getvalue(), b"00000000")
        self.assertEqual(work.getvalue(), b"wwwwwwww")


if __name__ == "__main__":
    unittest.main()
