#include <spdlog/spdlog.h>
#include <systemd/sd-bus.h>

#include <algorithm>
#include <cstring>
#include <string>

#include "fingerprint/fingerprint.h"

namespace lhc {

namespace {

using Clock = std::chrono::steady_clock;

constexpr const char* kService = "net.reactivated.Fprint";
constexpr const char* kManagerPath = "/net/reactivated/Fprint/Manager";
constexpr const char* kManagerInterface = "net.reactivated.Fprint.Manager";
constexpr const char* kDeviceInterface = "net.reactivated.Fprint.Device";

// A finger that doesn't match gets this many reads in one check, like pam_fprintd's max-tries.
constexpr int kMaxTries = 3;

// How often the loop looks at `stop` while waiting for fprintd.
constexpr uint64_t kPollUs = 100 * 1000;

bool errorIs(const sd_bus_error& error, const char* name) {
  return error.name != nullptr && std::strcmp(error.name, name) == 0;
}

std::string describe(const sd_bus_error& error, int r) {
  if (error.message != nullptr) {
    return error.message;
  }
  if (error.name != nullptr) {
    return error.name;
  }
  return std::strerror(-r);
}

// Frees what sd-bus hands out, whichever way the check ends.
struct BusError {
  sd_bus_error e = SD_BUS_ERROR_NULL;
  ~BusError() { sd_bus_error_free(&e); }
};
struct Message {
  sd_bus_message* m = nullptr;
  ~Message() { sd_bus_message_unref(m); }
};

// Filled in by the VerifyStatus signal.
struct Status {
  std::string result;
  bool done = false;
  bool seen = false;
};

int onVerifyStatus(sd_bus_message* m, void* userdata, sd_bus_error*) {
  auto* status = static_cast<Status*>(userdata);
  const char* result = nullptr;
  int done = 0;
  if (sd_bus_message_read(m, "sb", &result, &done) < 0 || result == nullptr) {
    return 0;
  }
  status->result = result;
  status->done = done != 0;
  status->seen = true;
  return 0;
}

class Session {
 public:
  ~Session() {
    if (verifying_) {
      call("VerifyStop");
    }
    if (claimed_) {
      call("Release");
    }
    sd_bus_slot_unref(slot_);
    sd_bus_flush_close_unref(bus_);
  }

  FingerResult run(const std::string& username, Clock::time_point deadline,
                   const std::atomic<bool>& stop, std::string& detail,
                   const FingerRetry& on_retry, const FingerReady& on_ready) {
    int r = sd_bus_open_system(&bus_);
    if (r < 0) {
      detail = std::string("no system bus: ") + std::strerror(-r);
      return FingerResult::kNoDevice;
    }

    // The default reader. No fprintd (ServiceUnknown) or no reader both mean "no fingerprint".
    {
      BusError error;
      Message reply;
      r = sd_bus_call_method(bus_, kService, kManagerPath, kManagerInterface, "GetDefaultDevice",
                             &error.e, &reply.m, "");
      if (r < 0) {
        detail = describe(error.e, r);
        return errorIs(error.e, "net.reactivated.Fprint.Error.NoSuchDevice") ||
                       errorIs(error.e, SD_BUS_ERROR_SERVICE_UNKNOWN) ||
                       errorIs(error.e, SD_BUS_ERROR_NAME_HAS_NO_OWNER)
                   ? FingerResult::kNoDevice
                   : FingerResult::kError;
      }
      const char* path = nullptr;
      if (sd_bus_message_read(reply.m, "o", &path) < 0 || path == nullptr) {
        detail = "bad reply from fprintd";
        return FingerResult::kError;
      }
      path_ = path;
    }

    // Nothing enrolled: don't claim the reader (and don't wait for a finger) at all.
    {
      BusError error;
      Message reply;
      r = sd_bus_call_method(bus_, kService, path_.c_str(), kDeviceInterface, "ListEnrolledFingers",
                             &error.e, &reply.m, "s", username.c_str());
      if (r < 0) {
        detail = describe(error.e, r);
        return errorIs(error.e, "net.reactivated.Fprint.Error.NoEnrolledPrints")
                   ? FingerResult::kNotEnrolled
                   : FingerResult::kError;
      }
      if (sd_bus_message_enter_container(reply.m, 'a', "s") < 0) {
        detail = "bad reply from fprintd";
        return FingerResult::kError;
      }
      const char* finger = nullptr;
      int count = 0;
      while (sd_bus_message_read(reply.m, "s", &finger) > 0) {
        ++count;
      }
      if (count == 0) {
        detail = "no enrolled fingers";
        return FingerResult::kNotEnrolled;
      }
    }

    {
      BusError error;
      r = sd_bus_call_method(bus_, kService, path_.c_str(), kDeviceInterface, "Claim", &error.e,
                             nullptr, "s", username.c_str());
      if (r < 0) {
        detail = describe(error.e, r);
        return errorIs(error.e, "net.reactivated.Fprint.Error.AlreadyInUse") ? FingerResult::kBusy
                                                                             : FingerResult::kError;
      }
      claimed_ = true;
    }

    // fprintd sends VerifyStatus to the claiming connection only; match it before starting.
    r = sd_bus_match_signal(bus_, &slot_, nullptr, path_.c_str(), kDeviceInterface, "VerifyStatus",
                            onVerifyStatus, &status_);
    if (r < 0) {
      detail = std::string("cannot watch fprintd: ") + std::strerror(-r);
      return FingerResult::kError;
    }

    for (int tries = 1;; ++tries) {
      if (!start(detail)) {
        return FingerResult::kError;
      }
      if (tries == 1 && on_ready) {
        on_ready();
      }
      const FingerResult result = wait(deadline, stop, detail);
      if (result != FingerResult::kNoMatch || tries >= kMaxTries || Clock::now() >= deadline) {
        return result;
      }
      // Another read, like pam_fprintd: fprintd wants VerifyStop before the next VerifyStart.
      if (on_retry) {
        on_retry(kMaxTries - tries);
      }
      call("VerifyStop");
      verifying_ = false;
    }
  }

 private:
  bool start(std::string& detail) {
    status_ = Status();
    BusError error;
    const int r = sd_bus_call_method(bus_, kService, path_.c_str(), kDeviceInterface, "VerifyStart",
                                     &error.e, nullptr, "s", "any");
    if (r < 0) {
      detail = describe(error.e, r);
      return false;
    }
    verifying_ = true;
    return true;
  }

  FingerResult wait(Clock::time_point deadline, const std::atomic<bool>& stop,
                    std::string& detail) {
    while (true) {
      // Handle everything that has arrived before deciding anything.
      int r;
      while ((r = sd_bus_process(bus_, nullptr)) > 0) {
      }
      if (r < 0) {
        detail = std::string("lost the system bus: ") + std::strerror(-r);
        return FingerResult::kError;
      }
      if (status_.seen) {
        const std::string& s = status_.result;
        if (s == "verify-match") {
          return FingerResult::kMatch;
        }
        if (s == "verify-no-match") {
          detail = s;
          return FingerResult::kNoMatch;
        }
        if (s == "verify-disconnected" || s == "verify-unknown-error" || status_.done) {
          detail = s;
          return FingerResult::kError;
        }
        // verify-retry-scan, -swipe-too-short, -finger-not-centered, -remove-and-retry: the reader
        // keeps waiting for a better touch.
        status_.seen = false;
      }
      if (stop.load()) {
        return FingerResult::kCancelled;
      }
      const auto left =
          std::chrono::duration_cast<std::chrono::microseconds>(deadline - Clock::now()).count();
      if (left <= 0) {
        return FingerResult::kTimeout;
      }
      r = sd_bus_wait(bus_, std::min<uint64_t>(kPollUs, static_cast<uint64_t>(left)));
      if (r < 0 && r != -EINTR) {
        detail = std::string("lost the system bus: ") + std::strerror(-r);
        return FingerResult::kError;
      }
    }
  }

  // A call whose answer doesn't matter (cleanup).
  void call(const char* method) {
    BusError error;
    const int r = sd_bus_call_method(bus_, kService, path_.c_str(), kDeviceInterface, method,
                                     &error.e, nullptr, "");
    if (r < 0) {
      spdlog::debug("fprintd {}: {}", method, describe(error.e, r));
    }
  }

  sd_bus* bus_ = nullptr;
  sd_bus_slot* slot_ = nullptr;
  std::string path_;
  Status status_;
  bool claimed_ = false;
  bool verifying_ = false;
};

}  // namespace

const char* fingerResultName(FingerResult result) {
  switch (result) {
    case FingerResult::kMatch:
      return "match";
    case FingerResult::kNoMatch:
      return "no_match";
    case FingerResult::kTimeout:
      return "no_finger";
    case FingerResult::kCancelled:
      return "cancelled";
    case FingerResult::kNotEnrolled:
      return "not_enrolled";
    case FingerResult::kNoDevice:
      return "no_reader";
    case FingerResult::kBusy:
      return "busy";
    case FingerResult::kError:
      return "error";
  }
  return "error";
}

FingerResult FprintdVerifier::verify(const std::string& username, Clock::time_point deadline,
                                     const std::atomic<bool>& stop, std::string& detail,
                                     const FingerRetry& on_retry, const FingerReady& on_ready) {
  Session session;
  return session.run(username, deadline, stop, detail, on_retry, on_ready);
}

}  // namespace lhc
