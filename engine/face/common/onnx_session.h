#pragma once

#include <onnxruntime_cxx_api.h>

#include <memory>
#include <string>
#include <vector>

namespace lhc {

// Finds ONNX Runtime's API in the library loaded at run time and hands it to the C++ wrapper.
// Done once; throws std::runtime_error when there is no usable ONNX Runtime.
void initOnnxRuntime();

// Owns the ONNX Runtime session plumbing (env, session, allocator, I/O name
// tables) shared by every inference engine in this module (detection,
// recognition, anti-spoofing). Engines compose this and only implement their
// own pre/postprocessing.
class OnnxSession {
 public:
  OnnxSession(const std::string& model_path, const char* log_name);

  std::vector<Ort::Value> run(std::vector<float>& input, const std::vector<int64_t>& shape);

 private:
  bool api_ready_;  // before env_: the API must be set up before anything uses it
  Ort::Env env_;
  std::unique_ptr<Ort::Session> session_;
  Ort::AllocatorWithDefaultOptions allocator_;
  std::vector<std::string> input_names_str_;
  std::vector<std::string> output_names_str_;
  std::vector<const char*> input_names_cstr_;
  std::vector<const char*> output_names_cstr_;
};

}  // namespace lhc
