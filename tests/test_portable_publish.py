"""Isolated fixed-filename publication. No real release file is touched."""
import importlib.util
import os
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('portable_pack', ROOT / 'tools/portable-pack.py')
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)


def fake_version(path):
    return tuple(int(x) for x in Path(path).read_bytes().split(b'\n')[0].split(b'.'))


class PublishTests(unittest.TestCase):
    def setUp(self):
        self.work = tempfile.TemporaryDirectory(prefix='test-publish-', dir=mod._scratch())
        self.src = Path(self.work.name) / 'new.exe'
        self.dst = Path(self.work.name) / 'fixed-rc4.exe'
        self.src.write_bytes(b'1.0.0.26\nnew')
        self.dst.write_bytes(b'1.0.0.25\nold')

    def tearDown(self):
        self.work.cleanup()

    def test_newer_replaces_name_not_historical_hardlink(self):
        old = self.dst.with_name('historical.exe')
        os.link(self.dst, old)
        mod.publish(self.src, self.dst, '1.0.0.26', fake_version)
        self.assertEqual(self.dst.read_bytes(), self.src.read_bytes())
        self.assertEqual(old.read_bytes(), b'1.0.0.25\nold')

    def test_identical_rerun_is_idempotent(self):
        self.dst.write_bytes(self.src.read_bytes())
        mod.publish(self.src, self.dst, '1.0.0.26', fake_version)
        self.assertEqual(self.dst.read_bytes(), self.src.read_bytes())

    def test_official_size_boundary_is_decimal_and_keeps_destination(self):
        with self.src.open('r+b') as f:
            f.truncate(49_999_999)
        mod.check_size(self.src)
        with self.src.open('r+b') as f:
            f.truncate(50_000_000)
        with self.assertRaises(ValueError):
            mod.check_size(self.src)
        self.assertEqual(self.dst.read_bytes(), b'1.0.0.25\nold')

    def test_same_version_different_bytes_and_downgrade_are_rejected(self):
        for version in (b'1.0.0.26', b'1.0.0.27'):
            old = version + b'\ndifferent'
            self.dst.write_bytes(old)
            with self.assertRaises(ValueError):
                mod.publish(self.src, self.dst, '1.0.0.26', fake_version)
            self.assertEqual(self.dst.read_bytes(), old)

    def test_version_mismatch_and_unreadable_destination_keep_old(self):
        for expected, old in [('1.0.0.27', b'1.0.0.25\nold'), ('1.0.0.26', b'not-a-version')]:
            self.dst.write_bytes(old)
            with self.assertRaises(ValueError):
                mod.publish(self.src, self.dst, expected, fake_version)
            self.assertEqual(self.dst.read_bytes(), old)

    def test_locked_destination_failure_keeps_old(self):
        import ctypes
        api = ctypes.WinDLL('kernel32', use_last_error=True)
        api.CreateFileW.argtypes = [ctypes.c_wchar_p, ctypes.c_ulong, ctypes.c_ulong, ctypes.c_void_p,
                                   ctypes.c_ulong, ctypes.c_ulong, ctypes.c_void_p]
        api.CreateFileW.restype = ctypes.c_void_p
        api.CloseHandle.argtypes = [ctypes.c_void_p]
        h = api.CreateFileW(str(self.dst), 0x80000000, 1, None, 3, 0, None)
        self.assertNotEqual(h, ctypes.c_void_p(-1).value)
        try:
            with self.assertRaises(OSError):
                mod.publish(self.src, self.dst, '1.0.0.26', fake_version)
        finally:
            api.CloseHandle(h)
        self.assertEqual(self.dst.read_bytes(), b'1.0.0.25\nold')


if __name__ == '__main__':
    unittest.main()
