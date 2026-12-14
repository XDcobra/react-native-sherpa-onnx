#include "ort/ProviderProbe.h"
#include "ort/QnnRuntime.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "ort/AcceleratorProbe.h"
#include "ort/ApplyOrtProvider.h"
#include "ort/CoreMlConfig.h"
#include "ort/NativeRunGuard.h"
#include "ort/OrtProviderLog.h"
#include "ort/ProviderLadder.h"

namespace sherpa_onnx {
namespace {

// probe-gemm.onnx (431 bytes): y = Relu(Gemm(x, W, B)), x and y float32 (1, 8), W (8, 8) and
// B (8) constant, opset 13 (scripts/make-probe-models.py). Gemm is the operator every
// execution provider takes (XNNPACK, NNAPI from API 27, Core ML, QNN), and Core ML takes the
// whole graph as one partition in both model formats.
const unsigned char kProbeGemmModel[] = {
    0x08, 0x08, 0x12, 0x10, 0x73, 0x68, 0x65, 0x72, 0x70, 0x61, 0x2d, 0x6f, 0x6e, 0x6e, 0x78, 0x2d,
    0x74, 0x65, 0x73, 0x74, 0x3a, 0x92, 0x03, 0x0a, 0x12, 0x0a, 0x01, 0x78, 0x0a, 0x01, 0x57, 0x0a,
    0x01, 0x42, 0x12, 0x01, 0x67, 0x22, 0x04, 0x47, 0x65, 0x6d, 0x6d, 0x0a, 0x0c, 0x0a, 0x01, 0x67,
    0x12, 0x01, 0x79, 0x22, 0x04, 0x52, 0x65, 0x6c, 0x75, 0x12, 0x0a, 0x70, 0x72, 0x6f, 0x62, 0x65,
    0x5f, 0x67, 0x65, 0x6d, 0x6d, 0x2a, 0x8c, 0x02, 0x08, 0x08, 0x08, 0x08, 0x10, 0x01, 0x42, 0x01,
    0x57, 0x4a, 0x80, 0x02, 0x00, 0x00, 0x40, 0xbf, 0x00, 0x00, 0x00, 0x3f, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0xbf, 0x00, 0x00, 0x40, 0x3f, 0x00, 0x00, 0x80, 0x3e, 0x00, 0x00, 0x80, 0xbe,
    0x00, 0x00, 0x40, 0xbf, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xbf, 0x00, 0x00, 0x40, 0x3f,
    0x00, 0x00, 0x80, 0x3e, 0x00, 0x00, 0x80, 0xbe, 0x00, 0x00, 0x40, 0xbf, 0x00, 0x00, 0x00, 0x3f,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x3f, 0x00, 0x00, 0x80, 0x3e, 0x00, 0x00, 0x80, 0xbe,
    0x00, 0x00, 0x40, 0xbf, 0x00, 0x00, 0x00, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xbf,
    0x00, 0x00, 0x40, 0x3f, 0x00, 0x00, 0x80, 0xbe, 0x00, 0x00, 0x40, 0xbf, 0x00, 0x00, 0x00, 0x3f,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xbf, 0x00, 0x00, 0x40, 0x3f, 0x00, 0x00, 0x80, 0x3e,
    0x00, 0x00, 0x80, 0xbe, 0x00, 0x00, 0x00, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xbf,
    0x00, 0x00, 0x40, 0x3f, 0x00, 0x00, 0x80, 0x3e, 0x00, 0x00, 0x80, 0xbe, 0x00, 0x00, 0x40, 0xbf,
    0x00, 0x00, 0x00, 0x3f, 0x00, 0x00, 0x00, 0xbf, 0x00, 0x00, 0x40, 0x3f, 0x00, 0x00, 0x80, 0x3e,
    0x00, 0x00, 0x80, 0xbe, 0x00, 0x00, 0x40, 0xbf, 0x00, 0x00, 0x00, 0x3f, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0xbf, 0x00, 0x00, 0x80, 0x3e, 0x00, 0x00, 0x80, 0xbe, 0x00, 0x00, 0x40, 0xbf,
    0x00, 0x00, 0x00, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xbf, 0x00, 0x00, 0x40, 0x3f,
    0x00, 0x00, 0x80, 0x3e, 0x00, 0x00, 0x40, 0xbf, 0x00, 0x00, 0x00, 0x3f, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0xbf, 0x00, 0x00, 0x40, 0x3f, 0x00, 0x00, 0x80, 0x3e, 0x00, 0x00, 0x80, 0xbe,
    0x00, 0x00, 0x40, 0xbf, 0x2a, 0x29, 0x08, 0x08, 0x10, 0x01, 0x42, 0x01, 0x42, 0x4a, 0x20, 0x00,
    0x00, 0x80, 0xbf, 0x8f, 0xc2, 0x35, 0xbf, 0xf6, 0x28, 0xdc, 0xbe, 0x29, 0x5c, 0x0f, 0xbe, 0x29,
    0x5c, 0x0f, 0x3e, 0xf6, 0x28, 0xdc, 0x3e, 0x8f, 0xc2, 0x35, 0x3f, 0x00, 0x00, 0x80, 0x3f, 0x5a,
    0x13, 0x0a, 0x01, 0x78, 0x12, 0x0e, 0x0a, 0x0c, 0x08, 0x01, 0x12, 0x08, 0x0a, 0x02, 0x08, 0x01,
    0x0a, 0x02, 0x08, 0x08, 0x62, 0x13, 0x0a, 0x01, 0x79, 0x12, 0x0e, 0x0a, 0x0c, 0x08, 0x01, 0x12,
    0x08, 0x0a, 0x02, 0x08, 0x01, 0x0a, 0x02, 0x08, 0x08, 0x42, 0x04, 0x0a, 0x00, 0x10, 0x0d,
};

constexpr size_t kMaxProbeElements = size_t{1} << 22;
constexpr size_t kMaxMessage = 400;

std::mutex& OffsetMutex() {
  static std::mutex m;
  return m;
}
double& OffsetStorage() {
  static double offset = 0.0;
  return offset;
}
bool& PlacementUnknownStorage() {
  static bool v = false;
  return v;
}

bool PlacementUnknownForTesting() {
  std::lock_guard<std::mutex> lock(OffsetMutex());
  return PlacementUnknownStorage();
}

double TestOffset() {
  std::lock_guard<std::mutex> lock(OffsetMutex());
  return OffsetStorage();
}

std::string JsonString(const std::string& text) {
  const std::string valid = ValidUtf8(text);
  std::string out = "\"";
  for (const unsigned char c : valid) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  return out + "\"";
}

bool HasProvider(const std::string& ep) {
  if (ep.empty()) return false;
  for (const std::string& name : OrtAvailableProviders()) {
    if (name == ep) return true;
  }
  return false;
}

void Fail(ProviderProbeResult* r, const char* reason, std::string message) {
  r->can_init = false;
  r->reason = reason;
  // Valid UTF-8 after the cut too: the JSON and the callers' string conversions rely on it.
  r->message = ValidUtf8(OneLineMessage(message, kMaxMessage));
}

#if defined(SHERPA_ONNX_APPLY_ORT_PROVIDER_CXX)

// IEEE half and bfloat16 as floats, for the probe's own inputs and the comparison (no ONNX
// Runtime type needed). A half model is checked within the same tolerance as the others.
float HalfToFloat(uint16_t h) {
  const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
  uint32_t exp = (h >> 10) & 0x1Fu;
  uint32_t man = h & 0x3FFu;
  uint32_t bits;
  if (exp == 0) {
    if (man == 0) {
      bits = sign;
    } else {  // subnormal: normalise
      exp = 127 - 15 + 1;
      while ((man & 0x400u) == 0) {
        man <<= 1;
        --exp;
      }
      man &= 0x3FFu;
      bits = sign | (exp << 23) | (man << 13);
    }
  } else if (exp == 31) {
    bits = sign | 0x7F800000u | (man << 13);
  } else {
    bits = sign | ((exp + 127 - 15) << 23) | (man << 13);
  }
  float f;
  std::memcpy(&f, &bits, sizeof(f));
  return f;
}

uint16_t FloatToHalf(float value) {
  uint32_t x;
  std::memcpy(&x, &value, sizeof(x));
  const uint16_t sign = static_cast<uint16_t>((x >> 16) & 0x8000u);
  int32_t exp = static_cast<int32_t>((x >> 23) & 0xFFu) - 127 + 15;
  uint32_t man = x & 0x7FFFFFu;
  if (exp <= 0) {
    if (exp < -10) return sign;
    man |= 0x800000u;
    const uint32_t shift = static_cast<uint32_t>(14 - exp);
    return static_cast<uint16_t>(sign | ((man + (1u << (shift - 1))) >> shift));
  }
  if (exp >= 31) {
    const bool is_nan = ((x >> 23) & 0xFFu) == 0xFFu && man != 0;
    return static_cast<uint16_t>(sign | (is_nan ? 0x7E00u : 0x7C00u));  // nan, inf or overflow
  }
  return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10) | ((man + 0x1000u) >> 13));
}

float Bfloat16ToFloat(uint16_t b) {
  const uint32_t bits = static_cast<uint32_t>(b) << 16;
  float f;
  std::memcpy(&f, &bits, sizeof(f));
  return f;
}

uint16_t FloatToBfloat16(float value) {
  uint32_t x;
  std::memcpy(&x, &value, sizeof(x));
  return static_cast<uint16_t>((x + 0x8000u) >> 16);
}

// One named float output or integer output of a run, as doubles.
struct Values {
  std::vector<double> v;
  bool exact = false;
};

template <class T>
void AppendAs(const void* data, size_t n, std::vector<double>* out) {
  const T* p = static_cast<const T*>(data);
  for (size_t i = 0; i < n; ++i) out->push_back(static_cast<double>(p[i]));
}

// false: a type the probe does not compare.
bool ReadValues(const Ort::Value& value, Values* out) {
  if (!value.IsTensor()) return false;
  const auto info = value.GetTensorTypeAndShapeInfo();
  const size_t n = info.GetElementCount();
  if (n > kMaxProbeElements) return false;
  const void* data = value.GetTensorData<void>();
  switch (info.GetElementType()) {
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT: AppendAs<float>(data, n, &out->v); out->exact = false; return true;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_DOUBLE: AppendAs<double>(data, n, &out->v); out->exact = false; return true;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16:
      for (size_t i = 0; i < n; ++i) out->v.push_back(HalfToFloat(static_cast<const uint16_t*>(data)[i]));
      out->exact = false;
      return true;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_BFLOAT16:
      for (size_t i = 0; i < n; ++i) out->v.push_back(Bfloat16ToFloat(static_cast<const uint16_t*>(data)[i]));
      out->exact = false;
      return true;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT8: AppendAs<int8_t>(data, n, &out->v); out->exact = true; return true;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8: AppendAs<uint8_t>(data, n, &out->v); out->exact = true; return true;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT16: AppendAs<int16_t>(data, n, &out->v); out->exact = true; return true;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT16: AppendAs<uint16_t>(data, n, &out->v); out->exact = true; return true;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32: AppendAs<int32_t>(data, n, &out->v); out->exact = true; return true;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT32: AppendAs<uint32_t>(data, n, &out->v); out->exact = true; return true;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64: AppendAs<int64_t>(data, n, &out->v); out->exact = true; return true;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT64: AppendAs<uint64_t>(data, n, &out->v); out->exact = true; return true;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_BOOL: AppendAs<bool>(data, n, &out->v); out->exact = true; return true;
    default: return false;
  }
}

size_t ElementSize(ONNXTensorElementDataType t) {
  switch (t) {
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT: return 4;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_DOUBLE: return 8;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT8:
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8:
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_BOOL: return 1;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16:
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_BFLOAT16:
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT16:
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT16: return 2;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32:
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT32: return 4;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64:
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT64: return 8;
    default: return 0;
  }
}

// Synthetic inputs from the model's own input metadata: dynamic dimensions are 1, floats a
// fixed pattern, integers and booleans 0 (valid as an index or a token id in any model). false
// when an input has a type or size the probe does not synthesize.
bool MakeInputs(Ort::Session& session, std::vector<std::string>* names, std::vector<Ort::Value>* inputs) {
  Ort::AllocatorWithDefaultOptions allocator;
  const size_t count = session.GetInputCount();
  if (count == 0) return false;
  for (size_t i = 0; i < count; ++i) {
    Ort::TypeInfo type = session.GetInputTypeInfo(i);
    if (type.GetONNXType() != ONNX_TYPE_TENSOR) return false;
    const auto info = type.GetTensorTypeAndShapeInfo();
    const ONNXTensorElementDataType elem = info.GetElementType();
    const size_t elem_size = ElementSize(elem);
    if (elem_size == 0) return false;
    std::vector<int64_t> shape = info.GetShape();
    size_t n = 1;
    for (int64_t& d : shape) {
      if (d <= 0) d = 1;
      n *= static_cast<size_t>(d);
      if (n > kMaxProbeElements) return false;
    }
    Ort::Value value = Ort::Value::CreateTensor(allocator, shape.data(), shape.size(), elem);
    void* data = value.GetTensorMutableData<void>();
    std::memset(data, 0, n * elem_size);
    if (elem == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
      float* f = static_cast<float*>(data);
      for (size_t k = 0; k < n; ++k) f[k] = (static_cast<float>(k % 13) - 6.0f) / 8.0f;
    } else if (elem == ONNX_TENSOR_ELEMENT_DATA_TYPE_DOUBLE) {
      double* f = static_cast<double*>(data);
      for (size_t k = 0; k < n; ++k) f[k] = (static_cast<double>(k % 13) - 6.0) / 8.0;
    } else if (elem == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16) {
      uint16_t* f = static_cast<uint16_t*>(data);
      for (size_t k = 0; k < n; ++k) f[k] = FloatToHalf((static_cast<float>(k % 13) - 6.0f) / 8.0f);
    } else if (elem == ONNX_TENSOR_ELEMENT_DATA_TYPE_BFLOAT16) {
      uint16_t* f = static_cast<uint16_t*>(data);
      for (size_t k = 0; k < n; ++k) f[k] = FloatToBfloat16((static_cast<float>(k % 13) - 6.0f) / 8.0f);
    }
    Ort::AllocatedStringPtr name = session.GetInputNameAllocated(i, allocator);
    names->emplace_back(name.get());
    inputs->push_back(std::move(value));
  }
  return true;
}

// Runs the session on `inputs`; the comparable outputs (a type the probe does not compare is skipped).
std::vector<Values> RunSession(Ort::Session& session, const std::vector<std::string>& names,
                               const std::vector<Ort::Value>& inputs) {
  Ort::AllocatorWithDefaultOptions allocator;
  std::vector<const char*> in_names;
  for (const std::string& n : names) in_names.push_back(n.c_str());
  std::vector<std::string> out_names;
  for (size_t i = 0; i < session.GetOutputCount(); ++i) {
    out_names.emplace_back(session.GetOutputNameAllocated(i, allocator).get());
  }
  std::vector<const char*> out_ptrs;
  for (const std::string& n : out_names) out_ptrs.push_back(n.c_str());
  auto outputs = session.Run(Ort::RunOptions{nullptr}, in_names.data(), inputs.data(), inputs.size(),
                             out_ptrs.data(), out_ptrs.size());
  std::vector<Values> result;
  for (const Ort::Value& o : outputs) {
    Values v;
    if (ReadValues(o, &v)) {
      result.push_back(std::move(v));
    } else {
      result.push_back(Values{{}, true});  // not comparable: empty and exact, matches an empty one
    }
  }
  return result;
}

std::unique_ptr<Ort::Session> CpuSession(Ort::Env& env, const void* data, size_t size) {
  Ort::SessionOptions options;
  options.SetIntraOpNumThreads(1);
  // The operator types of this session's nodes are what the placement of an EP that ONNX Runtime
  // does not record (XNNPACK) is derived from.
  options.AddConfigEntry("session.record_ep_graph_assignment_info", "1");
  return std::make_unique<Ort::Session>(env, data, size, options);
}

// The cpu baseline: build, make the inputs, run, keep the inputs and outputs. The session is gone
// when this returns, so the provider's session is never loaded next to a second copy of the model
// (peak memory: one load of the model plus its bytes). A model that cannot be built or run on cpu
// here with synthetic inputs (a context binary, a type the probe does not synthesize) has no
// baseline and is not output-checked.
bool CpuBaseline(Ort::Env& env, const char* provider, const void* data, size_t size,
                 std::vector<std::string>* names, std::vector<Ort::Value>* inputs,
                 std::vector<Values>* want, OrtOpCounts* graph_ops) {
  try {
    std::unique_ptr<Ort::Session> cpu = CpuSession(env, data, size);
    *graph_ops = GetOrtSessionOpCounts(&Ort::GetApi(), static_cast<const OrtSession*>(*cpu));
    if (!MakeInputs(*cpu, names, inputs)) return false;
    *want = RunSession(*cpu, *names, *inputs);
    return true;
  } catch (const std::exception& e) {
    OrtProviderLog("probe %s: no cpu baseline: %s", provider, e.what());
    names->clear();
    inputs->clear();
    return false;
  }
}

// Runs the cpu baseline, then builds the provider's session, takes its placement and compares
// its output with the baseline's.
void ProbeSession(const OrtProviderAttempt& attempt, const void* data, size_t size,
                  ProviderProbeResult* r) {
  const OrtApi* api = &Ort::GetApi();
  Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "sherpa-onnx-provider-probe");
  std::vector<std::string> names;
  std::vector<Ort::Value> inputs;
  std::vector<Values> want;
  OrtOpCounts graph_ops;
  const bool have_baseline =
      CpuBaseline(env, attempt.provider.c_str(), data, size, &names, &inputs, &want, &graph_ops);

  std::unique_ptr<Ort::Session> session;
  try {
    Ort::SessionOptions options;
    options.SetIntraOpNumThreads(1);
    if (attempt.provider == "qnn") {
      std::string error;
      if (!AppendQnnForProbe(api, static_cast<OrtSessionOptions*>(options), attempt, &error)) {
        Fail(r, "create_failed", error);
        return;
      }
    } else {
      ApplyOrtProviderAttempt(api, static_cast<OrtSessionOptions*>(options), attempt);
    }
    session = std::make_unique<Ort::Session>(env, data, size, options);
  } catch (const std::exception& e) {
    Fail(r, sherpaonnx::IsOutOfMemory(e) ? "out_of_memory" : "create_failed", e.what());
    return;
  }
  r->session_created = true;

  // An EP whose single-node assignments ONNX Runtime does not record (XNNPACK) is read per operator
  // type from the cpu session's nodes; without it (the model has no cpu session) its placement is
  // unknown, never "no nodes".
  const OrtSessionPlacement placement = DerivePlacementWithBaseline(
      GetOrtSessionPlacement(api, static_cast<const OrtSession*>(*session), attempt), graph_ops);
  const bool placement_known = placement.known && !PlacementUnknownForTesting();
  r->placement_known = placement_known;
  r->partitions = placement.partitions;
  r->ep_nodes = placement.ep_nodes;
  r->total_nodes = placement.total_nodes;
  if (attempt.provider != "cpu") {
    if (!placement_known) {
      Fail(r, "placement_unknown", "ONNX Runtime does not report which provider took the nodes");
      return;
    }
    if (placement.ep_nodes == 0) {
      Fail(r, "no_nodes", "The provider took no node of the model (every node runs on cpu)");
      return;
    }
  }

  if (!have_baseline) {
    r->can_init = true;
    return;
  }
  std::vector<Values> got;
  try {
    got = RunSession(*session, names, inputs);
  } catch (const std::exception& e) {
    Fail(r, "run_failed", std::string("The provider's run failed where cpu's worked: ") + e.what());
    return;
  }
  const double offset = TestOffset();
  bool compared = false;
  bool matches = want.size() == got.size();
  for (size_t i = 0; matches && i < want.size(); ++i) {
    if (want[i].v.empty() && got[i].v.empty()) continue;
    if (offset != 0.0 && !got[i].exact) {
      for (double& x : got[i].v) x += offset;
    }
    compared = true;
    matches = ProbeValuesMatch(want[i].v, got[i].v, want[i].exact);
  }
  r->output_checked = compared;
  r->output_matches = !compared || matches;
  if (compared && !matches) {
    Fail(r, "output_mismatch", "The provider's output differs from cpu's");
    return;
  }
  r->can_init = true;
}

#endif  // SHERPA_ONNX_APPLY_ORT_PROVIDER_CXX

}  // namespace

std::vector<std::string> AvailableProviderNames() {
  static const std::string kSuffix = "ExecutionProvider";
  std::vector<std::string> out;
  for (std::string name : OrtAvailableProviders()) {
    if (name.size() > kSuffix.size() &&
        name.compare(name.size() - kSuffix.size(), kSuffix.size(), kSuffix) == 0) {
      name.resize(name.size() - kSuffix.size());
    }
    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (!name.empty() && std::find(out.begin(), out.end(), name) == out.end()) {
      out.push_back(std::move(name));
    }
  }
  if (std::find(out.begin(), out.end(), "cpu") == out.end()) out.push_back("cpu");
  return out;
}

const std::vector<uint8_t>& ProviderProbeModel() {
  static const std::vector<uint8_t> model(kProbeGemmModel, kProbeGemmModel + sizeof(kProbeGemmModel));
  return model;
}

bool ProbeValuesMatch(const std::vector<double>& want, const std::vector<double>& got, bool exact) {
  if (want.size() != got.size()) return false;
  for (size_t i = 0; i < want.size(); ++i) {
    const double w = want[i];
    const double g = got[i];
    if (std::isnan(w) || std::isnan(g)) {
      if (std::isnan(w) && std::isnan(g)) continue;
      return false;
    }
    if (std::isinf(w) || std::isinf(g)) {
      if (w == g) continue;
      return false;
    }
    if (exact) {
      if (w != g) return false;
    } else if (std::fabs(w - g) > 1e-2 + 1e-2 * std::fabs(w)) {
      // Reduced precision (fp16 on a GPU or neural engine) differs in the third digit.
      return false;
    }
  }
  return true;
}

void SetProbePlacementUnknownForTesting(bool unknown) {
  std::lock_guard<std::mutex> lock(OffsetMutex());
  PlacementUnknownStorage() = unknown;
}

void SetProbeOutputOffsetForTesting(double offset) {
  std::lock_guard<std::mutex> lock(OffsetMutex());
  OffsetStorage() = offset;
}

std::string ProviderProbeResult::ToJson() const {
  std::string out = std::string("{\"providerCompiled\":") + (provider_compiled ? "true" : "false") +
                    ",\"hasAccelerator\":" + (has_accelerator ? "true" : "false") +
                    ",\"canInit\":" + (can_init ? "true" : "false");
  if (!reason.empty()) out += ",\"reason\":" + JsonString(reason);
  if (!message.empty()) out += ",\"message\":" + JsonString(message);
  return out + "}";
}

ProviderProbeResult ProbeProvider(const ProviderProbeRequest& request) {
  const auto started = std::chrono::steady_clock::now();
  ProviderProbeResult r;
  try {
    const ProviderSpec spec = ParseProviderSpec(request.provider);
    const std::string& name = spec.name;
    const HostFacts host = CurrentHostFacts();
    const char* ep = OrtEpNameOf(name);
    r.provider_compiled = name == "cpu" || HasProvider(ep);

    // What the device has. NNAPI and QNN load their system library here, first, and keep it
    // loaded (ort/AcceleratorProbe.h): the session below must never be the first to load it.
    const int api_level = request.android_api > 0 ? request.android_api : host.android_api;
    // QNN: the device is judged from the native facts first (the one judgement of
    // ort/QnnRuntime.h); a device that is no eligible Qualcomm phone never loads a QNN library.
    const std::string qnn_device = name == "qnn" ? QnnDeviceReason(host) : std::string();
    if (name == "xnnpack") {
      r.has_accelerator = r.provider_compiled;
    } else if (name == "nnapi" && host.platform == HostPlatform::kAndroid) {
      PinNnapiLibrary();
      r.has_accelerator = HasNnapiAccelerator(api_level);
    } else if (name == "qnn" && qnn_device == "ok") {
      // The QNN interface table, backend and device (and so the Skel through FastRPC); the same
      // library stays loaded for the session below. Never exits (ort/QnnRuntime.h).
      r.has_accelerator = ProbeQnnRuntime().ok;
    } else if (name == "coreml") {
      r.has_accelerator = request.accelerator_hint > 0;
    }

    // The pre-check an engine's attempt goes through. QNN is the one exception: the SDK's
    // engines have no QNN path of their own, the probe keeps its former behaviour (the QNN EP
    // appended by name with the file's keys).
    if (name == "qnn") {
      if (host.platform != HostPlatform::kAndroid) {
        Fail(&r, "platform", "QNN is for Android only");
      } else if (!spec.error.empty()) {
        Fail(&r, "options_rejected", spec.error);
      } else if (qnn_device != "ok") {
        // The reasons of getQnnDeviceInfo and probeQnnRuntime: soc_unknown, not_qualcomm,
        // unsupported_soc.
        Fail(&r, qnn_device.c_str(), "QNN is not available on this device (" + qnn_device + ")");
      } else if (!r.provider_compiled) {
        Fail(&r, "not_compiled", "QNNExecutionProvider is not in this ONNX Runtime");
      }
    } else {
      const PrecheckResult pre = PrecheckProvider(spec, EngineKind::kOwnSession);
      if (!pre.ok) Fail(&r, pre.reason.c_str(), pre.message);
    }

    if (r.reason.empty()) {
      const bool builtin = !request.HasModel();
      if (builtin && name == "qnn") {
        // The built-in model is not a QNN context binary; QNN has none of its own (the bridge
        // passes the QNN test model).
        Fail(&r, "create_failed", "The QNN probe needs a model");
      } else {
#if defined(SHERPA_ONNX_APPLY_ORT_PROVIDER_CXX)
        if (builtin) {
          const std::vector<uint8_t>& model = ProviderProbeModel();
          ProbeSession(OrtProviderAttemptFromSpec(spec), model.data(), model.size(), &r);
        } else {
          ProbeSession(OrtProviderAttemptFromSpec(spec), request.ModelData(), request.ModelSize(),
                       &r);
        }
#else
        Fail(&r, "not_compiled", "ONNX Runtime headers were not found at build time");
#endif
      }
    }
  } catch (const std::exception& e) {
    Fail(&r, "create_failed", e.what());
  } catch (...) {
    Fail(&r, "create_failed", "unknown C++ exception");
  }
  const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - started).count();
  OrtProviderLog("probe %s: compiled=%d accelerator=%d canInit=%d reason=%s nodes=%zu/%zu partitions=%zu "
                 "checked=%d (%lld ms) %s",
                 request.provider.c_str(), r.provider_compiled ? 1 : 0, r.has_accelerator ? 1 : 0,
                 r.can_init ? 1 : 0, r.reason.empty() ? "-" : r.reason.c_str(), r.ep_nodes, r.total_nodes,
                 r.partitions, r.output_checked ? 1 : 0, ms, r.message.c_str());
  return r;
}

}  // namespace sherpa_onnx
