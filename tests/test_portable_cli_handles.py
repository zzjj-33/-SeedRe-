"""Win7 GUI-stub CLI handle regression (source guard).

The behavioral reproduction is the Win7 x86 guest scenario
`win7_runtime.cmd`: a GUI-subsystem portable stub started from a batch file
with stdout redirected used to pass NULL/INVALID_HANDLE_VALUE as
STARTF_USESTDHANDLES entries, so CreateProcessW failed before the worker/CLI
child started ("句柄无效", RC=1).

Both layers matter: `portable_bootstrap.c` starts the worker, and
`portable_main.cpp` starts the CLI child.  Each must duplicate a valid handle
or fall back to an inheritable NUL handle; never forward NULL/INVALID.

`make check` runs on the Windows 10 host, where these cases are usually
accepted; the source guard catches a regression of the exact fallback.  The
real Win7 rerun is recorded in temp/bench/win7-e2e/results.md.
"""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]


class PortableCliHandleTests(unittest.TestCase):
    def test_bootstrap_and_worker_have_valid_std_handle_fallbacks(self):
        main = (ROOT / 'src/tools/portable_main.cpp').read_text(encoding='utf-8')
        boot = (ROOT / 'src/tools/portable_bootstrap.c').read_text(encoding='utf-8')
        # Both layers must create a real NUL fallback for missing handles.
        self.assertIn('CreateFileW(L"NUL"', main)
        self.assertIn('CreateFileW(L"NUL"', boot)
        self.assertIn('inherit_std', boot)
        # Worker only sets STARTF_USESTDHANDLES when all three handles are valid.
        self.assertIn('if (hIn && hOut && hErr)', main)
        self.assertIn('first == ERROR_INVALID_HANDLE', main)
        # The old unconditional invalid-handle forwarding must not come back.
        self.assertNotIn('if (h == nullptr || h == INVALID_HANDLE_VALUE) return h;', main)
        self.assertNotIn('if (h == nullptr || h == INVALID_HANDLE_VALUE) return h;', boot)


if __name__ == '__main__':
    unittest.main()
