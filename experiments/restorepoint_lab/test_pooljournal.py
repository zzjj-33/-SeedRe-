"""Regression tests for the fixed-size, experimental visible point pool."""

import unittest

from pooljournal import PoolError, empty_pool, plan_save, read_points


def apply(pool, writes):
    for write in writes:
        pool[write.offset:write.offset + len(write.data)] = write.data


def populated():
    pool = bytearray(empty_pool())
    for number in range(1, 8):
        apply(pool, plan_save(pool, f"lesson-{number}".encode(), parent=3 if number == 7 else None))
    return pool


class PoolJournalTests(unittest.TestCase):
    def test_rotates_only_the_last_five_and_old_point_can_be_parent(self):
        pool = populated()
        points = {point.ident: point for point in read_points(pool)}
        self.assertEqual(sorted(points), [3, 4, 5, 6, 7])
        self.assertEqual(points[7].parent, 3)
        self.assertEqual([points[i].payload for i in (7, 3, 6, 4, 5)],
                         [b"lesson-7", b"lesson-3", b"lesson-6", b"lesson-4", b"lesson-5"])

    def test_interrupt_at_data_and_torn_publication_then_retry(self):
        pool = populated()
        body, root = plan_save(pool, b"lesson-8", parent=4)
        apply(pool, (body,))
        self.assertEqual([p.ident for p in read_points(pool)], [3, 4, 5, 6, 7])
        pool[root.offset:root.offset + 16] = root.data[:16]
        self.assertEqual([p.ident for p in read_points(pool)], [3, 4, 5, 6, 7])
        apply(pool, plan_save(pool, b"lesson-8-retry", parent=4))
        points = read_points(pool)
        self.assertEqual([p.ident for p in points], [4, 5, 6, 7, 8])
        self.assertEqual((points[-1].parent, points[-1].payload), (4, b"lesson-8-retry"))

    def test_falls_back_when_newest_points_to_bad_payload(self):
        pool = populated()
        body, root = plan_save(pool, b"lesson-8")
        apply(pool, (body, root))
        pool[body.offset + 90] ^= 1
        self.assertEqual([p.ident for p in read_points(pool)], [3, 4, 5, 6, 7])

    def test_preparing_identical_retry_cannot_revive_an_incomplete_catalog(self):
        pool = populated()
        body, root = plan_save(pool, b"lesson-8", parent=4)
        apply(pool, (body, root))
        pool[body.offset + 90] ^= 1
        self.assertEqual([p.ident for p in read_points(pool)], [3, 4, 5, 6, 7])
        retry_body, retry_root = plan_save(pool, b"lesson-8", parent=4)
        apply(pool, (retry_body,))
        self.assertEqual([p.ident for p in read_points(pool)], [3, 4, 5, 6, 7])
        apply(pool, (retry_root,))
        self.assertEqual([p.ident for p in read_points(pool)], [4, 5, 6, 7, 8])

    def test_bad_request_or_no_valid_root_does_not_reset_the_pool(self):
        pool = populated()
        before = bytes(pool)
        for sample, parent in ((b"x" * 8192, None), (b"sample", 1)):
            with self.assertRaises(PoolError):
                plan_save(pool, sample, parent=parent)
            self.assertEqual(pool, before)
        pool[0] ^= 1
        pool[4096] ^= 1
        with self.assertRaises(PoolError):
            read_points(pool)
        with self.assertRaises(PoolError):
            plan_save(pool, b"no silent initialize")


if __name__ == "__main__":
    unittest.main()
