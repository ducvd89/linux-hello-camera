"""The app's fprintd client: finger names, and the enrolment steps against a fake bus."""

import unittest

import gi

gi.require_version("Gio", "2.0")
from gi.repository import GLib  # noqa: E402

import support  # noqa: F401,E402  (puts the app folder on sys.path)
import linux_hello_camera_fingerprint as fp  # noqa: E402


class Fingers(unittest.TestCase):
    def test_every_fprintd_finger_has_a_label(self):
        self.assertEqual(len(fp.FINGERS), 10)
        self.assertEqual(fp.finger_label("left-thumb"), "Left thumb")
        self.assertEqual(fp.finger_label("some-new-finger"), "Some new finger")

    def test_sorted_like_the_list_unknown_last(self):
        self.assertEqual(fp.sort_fingers(["zz", "left-thumb", "right-index-finger"]),
                         ["right-index-finger", "left-thumb", "zz"])

    def test_free_fingers_leaves_out_the_enrolled_ones(self):
        free = fp.free_fingers(["right-index-finger"])
        self.assertEqual(len(free), 9)
        self.assertNotIn("right-index-finger", [name for name, _label in free])

    def test_every_engine_result_has_words(self):
        # The "fingerprint" values of the daemon's replies (engine/fingerprint/fprintd.cc)
        for result in ("match", "no_match", "no_finger", "not_enrolled", "no_reader", "busy", "error"):
            self.assertTrue(fp.verify_result_text(result), result)
        self.assertIsNone(fp.verify_result_text(None))

    def test_retry_line_from_the_engine(self):
        # engine/cli/daemon_commands.cc prints these before the JSON answer of `test`
        self.assertEqual(fp.retry_line("RETRY fingerprint 2"), 2)
        for line in ("PROGRESS 1 5", "RETRY fingerprint", "RETRY fingerprint x", '{"result":"ok"}'):
            self.assertIsNone(fp.retry_line(line), line)

    def test_retry_text_counts_the_tries_left(self):
        self.assertEqual(fp.retry_text(2), "Fingerprint not recognised. Try again (2 tries left).")
        self.assertEqual(fp.retry_text(1), "Fingerprint not recognised. Try again (1 try left).")


class FakeBus:
    def __init__(self):
        self.handler = None
        self.unsubscribed = False

    def signal_subscribe(self, sender, iface, member, path, arg0, flags, handler):
        self.handler = handler
        return 7

    def signal_unsubscribe(self, sid):
        self.unsubscribed = sid == 7

    def emit(self, result, done=False):
        self.handler(self, ":1.5", "/dev/0", fp.DEVICE_IFACE, "EnrollStatus",
                     GLib.Variant("(sb)", (result, done)))


class FakeReader(fp.Reader):
    """Records the calls; the test answers them."""

    def __init__(self):
        super().__init__(FakeBus(), "/dev/0", "Reader", 3)
        self.calls = []

    def _call(self, method, args, done):
        self.calls.append((method, args.unpack() if args is not None else None, done))

    def answer(self, error=None):
        """Answer the oldest unanswered call."""
        for i, call in enumerate(self.calls):
            if call[2] is not None:
                method, args, done = call
                self.calls[i] = (method, args, None)
                done(error)
                return method
        raise AssertionError("no call to answer")

    def methods(self):
        return [m for m, _a, _d in self.calls]


class Enrolment(unittest.TestCase):
    def setUp(self):
        self.reader = FakeReader()
        self.status, self.done = [], []
        self.enrollment = self.reader.enroll("left-thumb", lambda n, m: self.status.append(n),
                                             self.done.append)

    def test_claims_starts_counts_touches_and_cleans_up(self):
        self.assertEqual(self.reader.answer(), "Claim")
        self.assertEqual(self.reader.calls[0][1], ("",))  # the caller's own fingers
        self.assertEqual(self.reader.answer(), "EnrollStart")
        self.assertEqual(self.reader.calls[1][1], ("left-thumb",))
        self.reader.bus.emit("enroll-stage-passed")
        self.reader.bus.emit("enroll-retry-scan")
        self.reader.bus.emit("enroll-stage-passed")
        self.assertEqual(self.status, [1, 1, 2])
        self.reader.bus.emit("enroll-completed", True)
        self.assertEqual(self.done, [None])
        self.assertTrue(self.reader.bus.unsubscribed)
        self.assertEqual(self.reader.answer(), "EnrollStop")
        self.assertEqual(self.reader.methods(), ["Claim", "EnrollStart", "EnrollStop", "Release"])

    def test_a_failure_ends_it_with_the_reason(self):
        self.reader.answer()
        self.reader.answer()
        self.reader.bus.emit("enroll-duplicate", True)
        self.assertEqual(self.done, [fp.ENROLL_FAILURES["enroll-duplicate"]])
        self.reader.bus.emit("enroll-completed", True)  # late signals are ignored
        self.assertEqual(len(self.done), 1)

    def test_cancelled_during_the_password_prompt(self):
        self.enrollment.cancel()
        self.assertEqual(self.reader.methods(), ["Claim"])  # nothing more until fprintd answers
        self.reader.answer()
        self.assertEqual(self.reader.methods(), ["Claim", "Release"])  # no EnrollStart
        self.assertEqual(self.done, [])  # cancelling isn't reported as a result

    def test_claim_refused(self):
        error = GLib.Error.new_literal(GLib.quark_from_string("test"), "refused", 1)
        self.reader.answer(error)
        self.assertEqual(self.done, ["refused"])
        self.assertEqual(self.reader.methods(), ["Claim"])  # nothing to release


if __name__ == "__main__":
    unittest.main()
