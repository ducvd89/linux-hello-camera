#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <string>

namespace lhc {

// What one fingerprint check came to (DESIGN.md "Fingerprint").
enum class FingerResult {
  kMatch,        // an enrolled finger matched
  kNoMatch,      // a finger was read and did not match (after the allowed retries)
  kTimeout,      // nobody touched the sensor before the deadline
  kCancelled,    // stopped from outside: the face matched first
  kNotEnrolled,  // the user has no enrolled fingers
  kNoDevice,     // no reader, or fprintd is not installed
  kBusy,         // another program has the reader claimed
  kError,        // fprintd or the reader failed
};

// The "fingerprint" strings of auth/test replies.
const char* fingerResultName(FingerResult result);

// Whether the result says anything about who is at the computer. The others (not enrolled, no
// reader, busy, error) mean the fingerprint simply isn't available, like a missing camera.
inline bool fingerAttempted(FingerResult result) {
  return result == FingerResult::kMatch || result == FingerResult::kNoMatch ||
         result == FingerResult::kTimeout || result == FingerResult::kCancelled;
}

// Told after a finger didn't match when the reader waits for another touch, with how many reads
// are left (DESIGN.md "Fingerprint"). Runs on the checking thread.
using FingerRetry = std::function<void(int tries_left)>;

// Told once, when the reader is waiting for a finger (so the user can be asked to touch it).
using FingerReady = std::function<void()>;

// Checks a user's finger. The daemon runs it on its own thread next to the face check, so it must
// return soon after `stop` turns true, and by `deadline` at the latest.
class FingerprintVerifier {
 public:
  virtual ~FingerprintVerifier() = default;
  virtual FingerResult verify(const std::string& username,
                              std::chrono::steady_clock::time_point deadline,
                              const std::atomic<bool>& stop, std::string& detail,
                              const FingerRetry& on_retry = {},
                              const FingerReady& on_ready = {}) = 0;
};

// The real one: fprintd over the system D-Bus (net.reactivated.Fprint), the same service
// pam_fprintd uses, so fingers enrolled with fprintd-enroll or the desktop's settings work.
class FprintdVerifier : public FingerprintVerifier {
 public:
  FingerResult verify(const std::string& username, std::chrono::steady_clock::time_point deadline,
                      const std::atomic<bool>& stop, std::string& detail,
                      const FingerRetry& on_retry = {}, const FingerReady& on_ready = {}) override;
};

}  // namespace lhc
