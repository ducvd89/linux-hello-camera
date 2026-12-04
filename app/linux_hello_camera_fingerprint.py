"""Fingerprints for Linux Hello Camera: the user's own fingers, kept by fprintd.

The app talks to fprintd (net.reactivated.Fprint) on the system bus as the user, the same way
the desktop's own fingerprint settings do. fprintd asks for the user's password (polkit,
auth_self_keep) before it enrols or removes a finger, so no root helper is involved. Unlocking
with a finger is the engine's job: the daemon asks fprintd at the same time as it looks for the
face (DESIGN.md "Fingerprint").
"""

from gi.repository import Gio, GLib

BUS_NAME = "net.reactivated.Fprint"
MANAGER_PATH = "/net/reactivated/Fprint/Manager"
MANAGER_IFACE = "net.reactivated.Fprint.Manager"
DEVICE_IFACE = "net.reactivated.Fprint.Device"

# fprintd's finger names, most used first, and what the app calls them
FINGERS = [
    ("right-index-finger", "Right index finger"),
    ("left-index-finger", "Left index finger"),
    ("right-thumb", "Right thumb"),
    ("left-thumb", "Left thumb"),
    ("right-middle-finger", "Right middle finger"),
    ("left-middle-finger", "Left middle finger"),
    ("right-ring-finger", "Right ring finger"),
    ("left-ring-finger", "Left ring finger"),
    ("right-little-finger", "Right little finger"),
    ("left-little-finger", "Left little finger"),
]
FINGER_LABELS = dict(FINGERS)

# EnrollStatus results that mean "keep going", with what to tell the user
ENROLL_PROGRESS = {
    "enroll-stage-passed": "Lift your finger, then touch the reader again",
    "enroll-retry-scan": "That didn't read well. Touch the reader again",
    "enroll-swipe-too-short": "Too short. Swipe your finger again, more slowly",
    "enroll-finger-not-centered": "Put your finger in the middle of the reader",
    "enroll-remove-and-retry": "Lift your finger and touch the reader again",
}
# EnrollStatus results that end the enrolment without a fingerprint
ENROLL_FAILURES = {
    "enroll-failed": "The fingerprint couldn't be saved. Try again.",
    "enroll-data-full": "The reader's memory is full. Remove a finger first.",
    "enroll-duplicate": "This finger is already enrolled, perhaps for another account.",
    "enroll-disconnected": "The fingerprint reader was disconnected.",
    "enroll-unknown-error": "The fingerprint reader reported an error.",
}

NO_DEVICE_ERRORS = ("net.reactivated.Fprint.Error.NoSuchDevice",
                    "org.freedesktop.DBus.Error.ServiceUnknown",
                    "org.freedesktop.DBus.Error.NameHasNoOwner")
NO_PRINTS_ERROR = "net.reactivated.Fprint.Error.NoEnrolledPrints"
PERMISSION_ERROR = "net.reactivated.Fprint.Error.PermissionDenied"
IN_USE_ERROR = "net.reactivated.Fprint.Error.AlreadyInUse"

QUICK_MS = 5000          # discovery and listing: fprintd may have to start first
NO_TIMEOUT = GLib.MAXINT  # calls that can wait for a password prompt


def finger_label(finger):
    return FINGER_LABELS.get(finger, finger.replace("-", " ").capitalize())


def sort_fingers(fingers):
    """Enrolled finger names in the order of FINGERS, unknown names last."""
    order = {name: i for i, (name, _label) in enumerate(FINGERS)}
    return sorted(fingers, key=lambda f: (order.get(f, len(order)), f))


def free_fingers(enrolled):
    """[(name, label)] of the fingers that aren't enrolled yet."""
    return [(name, label) for name, label in FINGERS if name not in enrolled]


def remote_error(error):
    """The D-Bus error name of a GLib.Error, or ""."""
    try:
        return Gio.DBusError.get_remote_error(error) or ""
    except (TypeError, AttributeError):
        return ""


def error_text(error):
    """A message for the user about a failed fprintd call."""
    name = remote_error(error)
    if name == PERMISSION_ERROR or "NotAuthorized" in name:
        return "Not allowed. The password wasn't entered."
    if name == IN_USE_ERROR:
        return "The fingerprint reader is in use by another program. Try again in a moment."
    if name in NO_DEVICE_ERRORS:
        return "No fingerprint reader found."
    Gio.DBusError.strip_remote_error(error)  # "GDBus.Error:net...: text" -> "text"
    return error.message


def verify_result_text(result):
    """Words for the engine's "fingerprint" reply field (DESIGN.md)."""
    return {
        "match": "Your fingerprint was recognised.",
        "no_match": "The finger didn't match an enrolled one.",
        "no_finger": "Nobody touched the fingerprint reader in time.",
        "not_enrolled": "No fingers are enrolled for this account.",
        "no_reader": "No fingerprint reader was found.",
        "busy": "The fingerprint reader was in use by another program.",
        "error": "The fingerprint reader reported an error.",
    }.get(result)


def retry_text(tries_left):
    """What to say when a finger didn't match and the reader waits for another touch."""
    tries = "1 try" if tries_left == 1 else f"{tries_left} tries"
    return f"Fingerprint not recognised. Try again ({tries} left)."


def retry_line(line):
    """Tries left from the engine's "RETRY fingerprint N" line, or None for other lines."""
    words = line.split()
    if len(words) == 3 and words[:2] == ["RETRY", "fingerprint"] and words[2].isdigit():
        return int(words[2])
    return None


class Reader:
    """The default fingerprint reader. Use Reader.find(); its methods run on the GTK main loop."""

    def __init__(self, bus, path, name, stages):
        self.bus = bus
        self.path = path
        self.name = name
        self.stages = stages  # touches needed to enrol a finger

    @classmethod
    def find(cls):
        """(Reader, None), or (None, why there is none) when fprintd or a reader is missing."""
        try:
            bus = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
            reply = bus.call_sync(BUS_NAME, MANAGER_PATH, MANAGER_IFACE, "GetDefaultDevice", None,
                                  GLib.VariantType("(o)"), Gio.DBusCallFlags.NONE, QUICK_MS, None)
        except GLib.Error as e:
            if remote_error(e) in ("org.freedesktop.DBus.Error.ServiceUnknown",
                                   "org.freedesktop.DBus.Error.NameHasNoOwner"):
                return None, "fprintd is not installed. Install it to use a fingerprint reader: sudo pacman -S fprintd"
            if remote_error(e) == "net.reactivated.Fprint.Error.NoSuchDevice":
                return None, "No fingerprint reader found."
            return None, f"Couldn't ask fprintd: {e.message}"
        path = reply.unpack()[0]
        name, stages = "Fingerprint reader", 5
        try:
            props = bus.call_sync(BUS_NAME, path, "org.freedesktop.DBus.Properties", "GetAll",
                                  GLib.Variant("(s)", (DEVICE_IFACE,)), GLib.VariantType("(a{sv})"),
                                  Gio.DBusCallFlags.NONE, QUICK_MS, None).unpack()[0]
            name = props.get("name") or name
            stages = props.get("num-enroll-stages") or stages
        except GLib.Error:
            pass
        return cls(bus, path, name, stages), None

    def list_fingers(self, username):
        """The user's enrolled finger names, sorted. Raises GLib.Error if fprintd fails."""
        try:
            reply = self.bus.call_sync(BUS_NAME, self.path, DEVICE_IFACE, "ListEnrolledFingers",
                                       GLib.Variant("(s)", (username,)), GLib.VariantType("(as)"),
                                       Gio.DBusCallFlags.NONE, QUICK_MS, None)
        except GLib.Error as e:
            if remote_error(e) == NO_PRINTS_ERROR:
                return []
            raise
        return sort_fingers(reply.unpack()[0])

    def _call(self, method, args, done):
        """Call METHOD on the reader; DONE(error or None) on the main loop."""
        def finished(bus, res):
            try:
                bus.call_finish(res)
            except GLib.Error as e:
                done(e)
                return
            done(None)
        self.bus.call(BUS_NAME, self.path, DEVICE_IFACE, method, args, None,
                      Gio.DBusCallFlags.ALLOW_INTERACTIVE_AUTHORIZATION, NO_TIMEOUT, None, finished)

    def remove(self, finger, done):
        """Remove one of the caller's fingers; DONE(error message or None)."""
        def released(_error):
            done(self._failure)

        def deleted(error):
            self._failure = error_text(error) if error else None
            self._call("Release", None, released)

        def claimed(error):
            if error:
                done(error_text(error))
                return
            self._call("DeleteEnrolledFinger", GLib.Variant("(s)", (finger,)), deleted)

        self._failure = None
        self._call("Claim", GLib.Variant("(s)", ("",)), claimed)

    def enroll(self, finger, on_status, on_done):
        """Enrol FINGER for the caller. ON_STATUS(touches done, message) after each touch,
        ON_DONE(error message or None) once at the end. Returns an Enrollment (to cancel it)."""
        enrollment = Enrollment(self, finger, on_status, on_done)
        enrollment.start()
        return enrollment


class Enrollment:
    """One enrolment: Claim, EnrollStart, EnrollStatus signals, EnrollStop, Release."""

    def __init__(self, reader, finger, on_status, on_done):
        self.reader = reader
        self.finger = finger
        self.on_status = on_status
        self.on_done = on_done
        self.touches = 0
        self.claimed = False
        self.enrolling = False
        self.finished = False
        self.pending = False  # a Claim or EnrollStart is on its way; its answer cleans up
        self.subscription = None

    def start(self):
        # fprintd sends EnrollStatus to the claiming connection only; subscribe before starting
        self.subscription = self.reader.bus.signal_subscribe(
            None, DEVICE_IFACE, "EnrollStatus", self.reader.path, None,
            Gio.DBusSignalFlags.NONE, self._on_signal)
        self.pending = True
        self.reader._call("Claim", GLib.Variant("(s)", ("",)), self._claimed)

    def cancel(self):
        self._finish(None, cancelled=True)

    def _claimed(self, error):
        self.pending = False
        if error:
            self._finish(error_text(error))
            return
        self.claimed = True
        if self.finished:  # cancelled while the password prompt was up
            self._cleanup()
            return
        self.pending = True
        self.reader._call("EnrollStart", GLib.Variant("(s)", (self.finger,)), self._started)

    def _started(self, error):
        self.pending = False
        if error:
            self._finish(error_text(error))
            return
        self.enrolling = True
        if self.finished:
            self._cleanup()

    def _on_signal(self, _bus, _sender, _path, _iface, _signal, params):
        if self.finished:
            return
        result, done = params.unpack()
        if result == "enroll-completed":
            self.touches = self.reader.stages
            self._finish(None)
        elif result in ENROLL_FAILURES:
            self._finish(ENROLL_FAILURES[result])
        elif done:
            self._finish(f"Enrolment stopped ({result}).")
        else:
            if result == "enroll-stage-passed":
                self.touches += 1
            self.on_status(self.touches, ENROLL_PROGRESS.get(result, "Touch the reader again"))

    def _finish(self, error, cancelled=False):
        if self.finished:
            return
        self.finished = True
        self._cleanup()
        if not cancelled:
            self.on_done(error)

    def _cleanup(self):
        if self.subscription is not None:
            self.reader.bus.signal_unsubscribe(self.subscription)
            self.subscription = None
        if self.pending:
            return  # _claimed or _started finishes the cleanup when fprintd answers
        if self.enrolling:
            self.enrolling = False
            self.reader._call("EnrollStop", None, lambda _e: self._release())
        else:
            self._release()

    def _release(self):
        if self.claimed:
            self.claimed = False
            self.reader._call("Release", None, lambda _e: None)
