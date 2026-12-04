#pragma once

#include <atomic>
#include <functional>
#include <nlohmann/json.hpp>
#include <string>

#include "core/config.h"
#include "daemon/protocol.h"

namespace lhc {

// Where the helper finds the daemon, the system config and the confirmation hook. The defaults are
// the installed locations; tests point them elsewhere.
struct ClientContext {
  std::string socket_path = kSocketPath;
  std::string config_path = kDefaultConfigPath;
  std::string confirm_hook = kConfirmHook;
  std::string settings_helper = kSettingsHelper;
  // Waits for a key press or click on the Plasma lock screen (app/input-gate), next to the helper.
  std::string input_gate = std::string(kSettingsHelper).substr(
                               0, std::string(kSettingsHelper).rfind('/') + 1) + "input-gate";
  std::string proc_root = "/proc";
  // Where confirm-broker listens, one socket per authenticating process (app/confirm-broker).
  std::string confirm_dir = "/run/linux-hello-camera/confirm";
};

enum class CallStatus {
  kOk,           // `reply` holds the daemon's final answer
  kUnreachable,  // could not connect (daemon not installed, socket not active)
  kBroken,       // connected, but no usable answer (timeout, closed early, garbage)
};

struct CallResult {
  CallStatus status = CallStatus::kUnreachable;
  nlohmann::json reply;
  std::string error;
};

// How long to wait for the socket to accept a connection.
inline constexpr int kConnectTimeoutMs = 3000;

// Sends `request` and collects the answer. `{"progress":..}` lines go to `on_progress`; the first
// other line is the reply. `read_timeout_ms` bounds the wait for it (socket activation has to start
// the daemon and load the models first). Once `cancel` turns true the call hangs up (the daemon
// then stops the check) and returns kBroken.
CallResult callDaemon(const ClientContext& context, const Request& request, int read_timeout_ms,
                      const std::function<void(const nlohmann::json&)>& on_progress = nullptr,
                      const std::atomic<bool>* cancel = nullptr);

}  // namespace lhc
