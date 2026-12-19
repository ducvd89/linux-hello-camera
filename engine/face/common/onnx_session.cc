#include "face/common/onnx_session.h"

#include <dlfcn.h>

#include <algorithm>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

namespace lhc {

namespace {

// Per-frame latency decides how many strobe frames the camera driver drops while we compute, so
// use a few cores; more than this stops paying off for these small models.
constexpr unsigned kMaxIntraOpThreads = 4;

// The only symbol needed from the library. Linked directly, it would carry the version of the
// ONNX Runtime it was built against (OrtGetApiBase@VERS_1.29.0) and stop loading after an update.
using GetApiBaseFn = const OrtApiBase* (*)();

GetApiBaseFn findGetApiBase(std::string& error) {
  if (void* sym = dlsym(RTLD_DEFAULT, "OrtGetApiBase")) {
    return reinterpret_cast<GetApiBaseFn>(sym);
  }
  // Not loaded yet (the linker drops a library nothing refers to): the bundled copy next to the
  // binary is found through its RUNPATH, the system's through the usual search.
  void* lib = dlopen("libonnxruntime.so.1", RTLD_NOW | RTLD_GLOBAL);
  if (lib == nullptr) {
    lib = dlopen("libonnxruntime.so", RTLD_NOW | RTLD_GLOBAL);
  }
  if (lib == nullptr) {
    const char* why = dlerror();
    error = std::string("ONNX Runtime not found: ") + (why ? why : "libonnxruntime.so.1");
    return nullptr;
  }
  void* sym = dlsym(lib, "OrtGetApiBase");
  if (sym == nullptr) {
    error = "ONNX Runtime has no OrtGetApiBase";
    return nullptr;
  }
  return reinterpret_cast<GetApiBaseFn>(sym);
}

bool readyApi() {
  initOnnxRuntime();
  return true;
}

}  // namespace

void initOnnxRuntime() {
  static std::once_flag once;
  static std::string error;
  std::call_once(once, [] {
    GetApiBaseFn get_api_base = findGetApiBase(error);
    if (get_api_base == nullptr) {
      return;
    }
    const OrtApiBase* base = get_api_base();
    // A newer ONNX Runtime still serves the older API version these headers ask for.
    const OrtApi* api = base ? base->GetApi(ORT_API_VERSION) : nullptr;
    if (api == nullptr) {
      error = std::string("ONNX Runtime ") + (base ? base->GetVersionString() : "?") +
              " is older than the one this was built with (API " + std::to_string(ORT_API_VERSION) +
              "). Update it or rebuild Linux Hello Camera";
      return;
    }
    Ort::InitApi(api);
  });
  if (!error.empty()) {
    throw std::runtime_error(error);
  }
}

OnnxSession::OnnxSession(const std::string& model_path, const char* log_name)
    : api_ready_(readyApi()), env_(ORT_LOGGING_LEVEL_WARNING, log_name) {
  Ort::SessionOptions opts;
  opts.SetIntraOpNumThreads(
      std::clamp(std::thread::hardware_concurrency(), 1u, kMaxIntraOpThreads));
  opts.AddConfigEntry("session.intra_op.allow_spinning", "0");
  opts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);

  session_ = std::make_unique<Ort::Session>(env_, model_path.c_str(), opts);

  for (size_t i = 0; i < session_->GetInputCount(); i++) {
    auto name = session_->GetInputNameAllocated(i, allocator_);
    input_names_str_.push_back(name.get());
  }
  for (size_t i = 0; i < session_->GetOutputCount(); i++) {
    auto name = session_->GetOutputNameAllocated(i, allocator_);
    output_names_str_.push_back(name.get());
  }
  for (auto& s : input_names_str_) input_names_cstr_.push_back(s.c_str());
  for (auto& s : output_names_str_) output_names_cstr_.push_back(s.c_str());
}

std::vector<Ort::Value> OnnxSession::run(std::vector<float>& input,
                                         const std::vector<int64_t>& shape) {
  auto memory_info = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
  Ort::Value input_tensor = Ort::Value::CreateTensor<float>(memory_info, input.data(), input.size(),
                                                            shape.data(), shape.size());

  return session_->Run(Ort::RunOptions{nullptr}, input_names_cstr_.data(), &input_tensor, 1,
                       output_names_cstr_.data(), output_names_cstr_.size());
}

}  // namespace lhc
