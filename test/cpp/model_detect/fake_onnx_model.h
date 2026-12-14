/**
 * fake_onnx_model.h
 *
 * Test-only helpers: a tiny ModelProto byte string with a large skippable graph and
 * arbitrary `metadata_props`, plus temp-directory and file-writing helpers. Do not use
 * in production code.
 */
#ifndef FAKE_ONNX_MODEL_H
#define FAKE_ONNX_MODEL_H

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace fake_onnx {

namespace fs = std::filesystem;

inline void PutVarint(std::string* out, uint64_t v) {
  while (v >= 0x80) {
    out->push_back(static_cast<char>((v & 0x7f) | 0x80));
    v >>= 7;
  }
  out->push_back(static_cast<char>(v));
}

inline void PutLengthDelimited(std::string* out, uint64_t field, const std::string& bytes) {
  PutVarint(out, (field << 3) | 2);
  PutVarint(out, bytes.size());
  out->append(bytes);
}

inline std::string Entry(const std::string& key, const std::string& value) {
  std::string e;
  PutLengthDelimited(&e, 1, key);
  PutLengthDelimited(&e, 2, value);
  return e;
}

/**
 * ModelProto: ir_version, producer, a large graph (skipped by the reader), opset, then
 * one `metadata_props` entry per pair in `props` (in order).
 */
inline std::string FakeOnnxModel(
    const std::vector<std::pair<std::string, std::string>>& props) {
  std::string m;
  PutVarint(&m, (1 << 3) | 0);  // ir_version
  PutVarint(&m, 8);
  PutLengthDelimited(&m, 2, "test");                     // producer_name
  PutLengthDelimited(&m, 7, std::string(1 << 20, 'g'));  // graph (skipped)
  std::string opset;
  PutVarint(&opset, (2 << 3) | 0);
  PutVarint(&opset, 17);
  PutLengthDelimited(&m, 8, opset);  // opset_import
  for (const auto& kv : props) {
    PutLengthDelimited(&m, 14, Entry(kv.first, kv.second));
  }
  return m;
}

/** Fresh empty directory under the system temp dir (removed first when it exists). */
inline fs::path TempDir(const std::string& name) {
  fs::path dir = fs::temp_directory_path() / ("onnx_meta_test_" + name);
  fs::remove_all(dir);
  fs::create_directories(dir);
  return dir;
}

/** Writes `bytes` to `path`, creating missing parent directories. */
inline void WriteFile(const fs::path& path, const std::string& bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

}  // namespace fake_onnx

#endif  // FAKE_ONNX_MODEL_H
