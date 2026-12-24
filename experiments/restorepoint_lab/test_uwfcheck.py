import unittest

from guest_vm import CAP_ID, observed_reset
from uwfcheck import phase_accepted


class GuestEvidenceTests(unittest.TestCase):
    ack = {"return": {}, "id": CAP_ID}
    reset = {"event": "SHUTDOWN", "data": {"guest": True, "reason": "guest-reset"}}

    def test_guest_reset_does_not_accept_an_exit_or_a_poweroff(self):
        self.assertTrue(observed_reset(0, False, [self.ack, self.reset]))
        false_cases = [
            (0, False, []),
            (0, False, [self.reset]),
            (0, True, [self.ack, self.reset]),
            (1, False, [self.ack, self.reset]),
            (0, False, [self.ack, {"event": "SHUTDOWN", "data": {"guest": True, "reason": "guest-shutdown"}}]),
            (0, False, [self.ack, {"event": "SHUTDOWN", "data": {"guest": False, "reason": "host-qmp-quit"}}]),
            (0, False, [self.ack, {"event": "GUEST_PANICKED"}, self.reset]),
            (0, False, [self.ack, self.reset, self.reset]),
        ]
        for code, expired, records in false_cases:
            with self.subTest(code=code, expired=expired, records=records):
                self.assertFalse(observed_reset(code, expired, records))

    def test_copied_point_is_distinct_from_a_point_read_after_reset(self):
        transition = {"guest_reset": True}
        capture = "RP_UWF_CURRENT:WORK\nRP_UWF_POINT_CAPTURED:WORK\nRP_UWF_RESULT:capture:OK\n"
        verify = ("RP_UWF_CURRENT:BASE\nRP_UWF_POINT_SURVIVED:WORK\n"
                  "RP_UWF_REBUILT:WORK\nRP_UWF_RESULT:verify:OK\n")
        self.assertTrue(phase_accepted("capture", capture, transition))
        self.assertTrue(phase_accepted("verify", verify, transition))
        self.assertFalse(phase_accepted("capture", capture, {"guest_reset": False}))
        self.assertFalse(phase_accepted("verify", capture, transition))
        self.assertFalse(phase_accepted("verify", verify.replace("CURRENT:BASE", "CURRENT:WORK"), transition))
        self.assertFalse(phase_accepted("verify", verify.replace("POINT_SURVIVED:WORK", ""), transition))
        self.assertFalse(phase_accepted("verify", verify + "RP_UWF_RESULT:verify:FAILED\n", transition))


if __name__ == "__main__":
    unittest.main(verbosity=2)
