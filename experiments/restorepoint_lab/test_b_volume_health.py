"""Independent examples for the fixed-layout, read-only NTFS volume-state probe."""
import struct
import unittest

from b_volume_health import classify, inspect_stream, probe, record_offsets, volume_flags


def record(flags):
    r = bytearray(1024)
    r[:4] = b"FILE"
    struct.pack_into("<HH", r, 4, 48, 3)
    struct.pack_into("<HHII", r, 20, 56, 1, 104, 1024)
    struct.pack_into("<I", r, 44, 3)  # $Volume
    r[48:54] = b"USabcd"
    r[510:512] = r[1022:1024] = b"US"
    struct.pack_into("<II", r, 56, 0x70, 40)
    struct.pack_into("<IH", r, 72, 12, 24)
    struct.pack_into("<BBH", r, 88, 3, 1, flags)
    struct.pack_into("<I", r, 96, 0xffffffff)
    return r


def boot_sector():
    boot = bytearray(512)
    boot[3:11], boot[510:] = b"NTFS    ", b"\x55\xaa"
    struct.pack_into("<HB", boot, 11, 512, 8)
    struct.pack_into("<I", boot, 28, 133120)
    struct.pack_into("<QQQb", boot, 40, 391167, 4, 24447, -10)
    return boot


class FourReads:
    """Fixed bytes and absolute offsets, with no write interface or full-disk allocation."""
    def __init__(self):
        mbr = bytearray(512)
        mbr[440:444], mbr[510:] = b"ABCD", b"\x55\xaa"
        mbr[446], mbr[450], mbr[466] = 0x80, 0x0c, 7
        struct.pack_into("<II", mbr, 454, 2048, 131072)
        struct.pack_into("<II", mbr, 470, 133120, 391168)
        self.parts = {0: mbr, 68157440: boot_sector(),
                      68176896: record(1), 168295424: record(0)}

    def seek(self, pos):
        self.pos = pos

    def read(self, count):
        return self.parts[self.pos][:count]


class VolumeHealthTests(unittest.TestCase):
    def test_clean_dirty_and_other_flags_are_not_the_same(self):
        self.assertEqual([volume_flags(record(f)) for f in (0, 1, 4)], [0, 1, 4])
        self.assertEqual(classify(0, 0), "dirty-bit-clear")
        self.assertEqual(classify(1, 1), "dirty-bit-set")
        self.assertEqual(classify(4, 4), "other-volume-flags")
        self.assertEqual(classify(5, 5), "other-volume-flags")
        self.assertEqual(classify(0, 1), "copies-disagree")

    def test_torn_sectors_or_wrong_mft_identity_have_no_verdict(self):
        for pos in (510, 1022, 44):
            bad = record(0)
            bad[pos] ^= 1
            with self.subTest(pos=pos), self.assertRaises(ValueError):
                volume_flags(bad)

    def test_bad_lengths_or_duplicate_attributes_are_not_clean(self):
        for mode in ("short", "value-overrun", "no-end", "duplicate"):
            bad = record(0)
            if mode == "short":
                bad = bad[:-1]
            elif mode == "value-overrun":
                struct.pack_into("<H", bad, 76, 38)
            elif mode == "no-end":
                bad[96:100] = bytes(4)
            else:
                bad[96:136] = bad[56:96]
                struct.pack_into("<I", bad, 136, 0xffffffff)
                struct.pack_into("<I", bad, 24, 144)
            with self.subTest(mode=mode), self.assertRaises(ValueError):
                volume_flags(bad)

    def test_unsupported_records_cannot_lend_a_clean_flag(self):
        for offset, value in ((4, 20), (6, 2), (22, 0), (32, 1), (56, 0x20),
                              (64, 1), (65, 1), (68, 1), (72, 10), (88, 2)):
            bad = record(0)
            bad[offset] = value
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                volume_flags(bad)

    def test_invalid_addresses_cannot_make_both_copies_look_clean(self):
        boot = boot_sector()
        self.assertEqual(record_offsets(boot), (68176896, 168295424))
        for offset, fmt, value in ((48, "Q", 0), (56, "Q", 4), (56, "Q", 48895),
                                   (13, "B", 2), (64, "b", -12), (40, "Q", 524288),
                                   (28, "I", 2048)):
            bad = bytearray(boot)
            struct.pack_into("<" + fmt, bad, offset, value)
            with self.subTest(offset=offset, value=value), self.assertRaises(ValueError):
                record_offsets(bad)

    def test_one_good_copy_cannot_override_a_different_or_unreadable_copy(self):
        src = FourReads()
        out = inspect_stream(src, b"ABCD")
        self.assertEqual((out["state"], out["primary_flags"], out["mirror_flags"]),
                         ("copies-disagree", 1, 0))
        src.parts[68176896][510] ^= 1
        out = inspect_stream(src, b"ABCD")
        self.assertEqual((out["state"], out["primary_flags"], out["mirror_flags"]),
                         ("indeterminate", None, 0))
        self.assertEqual(set(out["errors"]), {"primary"})
        src.parts[168295424] = b""
        self.assertEqual(set(inspect_stream(src, b"ABCD")["errors"]), {"primary", "mirror"})

    def test_identity_and_extra_partitions_refused_before_ntfs_read(self):
        src = FourReads()
        del src.parts[68157440]
        with self.assertRaisesRegex(ValueError, "identity"):
            inspect_stream(src, b"ABCE")
        src.parts[0][482] = 7
        with self.assertRaisesRegex(ValueError, "extra partition"):
            inspect_stream(src, b"ABCD")

    def test_rejects_device_names_and_path_components_before_open(self):
        for run, image in (("../vm-000000000000", "prepared.raw"),
                           ("vm-000000000000", "../prepared.raw"),
                           ("vm-000000000000", r"\\.\PhysicalDrive0")):
            with self.subTest(run=run, image=image), self.assertRaises(ValueError):
                probe(run, image, "aabbccdd")
