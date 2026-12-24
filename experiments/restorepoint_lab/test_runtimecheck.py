"""Pure checks for the runtime pool-layout evidence analyser."""

import unittest

from runtimecheck import (classify_outcome, classify_pool, outside_pool_unchanged,
                          unique_marker, verify_facts)
from splitcheck import POOL


class RuntimeEvidenceTests(unittest.TestCase):
    def test_unique_marker_rejects_absent_and_ambiguous(self):
        self.assertEqual(unique_marker(b"..M..", b"M"), 2)
        self.assertIsNone(unique_marker(b".....", b"M"))
        self.assertIsNone(unique_marker(b"M..M.", b"M"))

    def test_pool_classification_uses_exact_bytes(self):
        fixtures = {"poolbase": b"a" * POOL, "poolwork": b"b" * POOL}
        self.assertEqual(classify_pool(b"a" * POOL, fixtures), "poolbase")
        self.assertEqual(classify_pool(b"b" * POOL, fixtures), "poolwork")
        self.assertIsNone(classify_pool(b"ab" * (POOL // 2), fixtures))

    def test_outside_guard_ignores_only_the_sealed_pool(self):
        before = bytearray(64)
        after = bytearray(before)
        after[16:24] = b"changed!"
        self.assertTrue(outside_pool_unchanged(bytes(before), bytes(after), 16, size=64))
        after[0] = 1
        self.assertFalse(outside_pool_unchanged(bytes(before), bytes(after), 16, size=64))

    def test_verify_facts_parses_each_evidence_line(self):
        output = "\n".join((
            "RP_NTFS_POOL_MATCH:poolcorrupt",
            "RP_NTFS_FORMER:no",
            "RP_NTFS_FILLER:no",
            "RP_NTFS_POOL_SIZE:65536",
            "RP_NTFS_RESULT:runtime-verify:OK",
        ))
        self.assertEqual(verify_facts(output), dict(
            pool_matches=["poolcorrupt"], former="no", filler="no", pool_size=65536))

    def test_outcome_separates_pool_corruption_from_lost_update(self):
        record = dict(sealed_after="poolcorrupt", pool_marker_in_clone=1234,
                      pool_marker_in_base=None)
        reset = dict(pool_matches=["poolcorrupt"], former="no", filler="no", pool_size=POOL)
        classify_outcome(record, reset)
        self.assertTrue(record["ordinary_write_entered_pool"])
        self.assertTrue(record["pool_update_lost_on_reset"])
        self.assertEqual(record["runtime_identity_guard"], "absent")

    def test_allocation_filler_in_pool_is_unsafe_but_pool_update_can_survive(self):
        record = dict(sealed_after="filler", pool_marker_in_clone=None,
                      pool_marker_in_base=4096)
        reset = dict(pool_matches=["poolwork"], former="no", filler="no", pool_size=POOL)
        classify_outcome(record, reset)
        self.assertTrue(record["ordinary_write_entered_pool"])
        self.assertFalse(record["pool_update_lost_on_reset"])


if __name__ == "__main__":
    unittest.main()
