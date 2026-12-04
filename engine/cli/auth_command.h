#pragma once

#include <string>

#include "cli/daemon_client.h"

namespace lhc {

// Exit codes of `auth`, as the PAM module maps them.
inline constexpr int kExitMatch = 0;
inline constexpr int kExitNoMatch = 1;
inline constexpr int kExitIgnore = 2;

// What PAM runs. Does the checks that need the caller's context (config switches, remote session,
// lid), asks the daemon for the face check, then runs the confirm hook. Never writes to stdout or
// stderr (the caller must have redirected them); logs to syslog. `remote` is set by the PAM module
// when PAM_RHOST is non-empty. Returns kExitMatch, kExitNoMatch or kExitIgnore; a daemon that
// cannot be reached or is busy is "ignore".
//
// A finger that didn't match is reported while the check goes on: as a line on `report_fd` (the
// PAM module's pipe, -1 for none): "finger_ready" (or "finger_ready face" when the face is looked
// for too) once the reader waits for a touch, "finger_retry N" when the reader waits for another touch with
// N reads left, "finger_failed" when the last one missed; and as "retry N" to confirm-broker's
// dialog, if one is open (DESIGN.md "Fingerprint").
//
// `lock_screen` (the Plasma lock screen's kde-fingerprint service): listen for a finger all the
// time and scan the face after each key press or click (input-gate), until one matches or the
// lock screen is unlocked another way.
int runAuthCommand(const ClientContext& context, const std::string& username,
                   const std::string& service, bool remote, int report_fd = -1,
                   bool lock_screen = false);

// True while a `pkexec <settings_helper> ...` process waits under `proc_root`: the app is asking
// for admin rights. Face unlock then steps aside so changing face unlock itself always takes the
// password; a face that could be faked must not be able to add another face. (Once authorised,
// pkexec runs the helper in its place, so only a pending request matches.)
bool appAdminRequestPending(const std::string& proc_root, const std::string& settings_helper);

}  // namespace lhc
