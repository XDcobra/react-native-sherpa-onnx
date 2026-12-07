// A minimal ONNX model writer for host tests of the provider probe: a protobuf encoder for the
// few messages a small graph needs (no onnx package, no generated code). Models are built in the
// test, so each test shows the model it probes.
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace onnx_test {

using Bytes = std::vector<uint8_t>;

inline void Varint(Bytes* out, uint64_t n) {
  while (n >= 0x80) {
    out->push_back(static_cast<uint8_t>(n | 0x80));
    n >>= 7;
  }
  out->push_back(static_cast<uint8_t>(n));
}

inline void Tag(Bytes* out, int num, int wire) { Varint(out, static_cast<uint64_t>(num) << 3 | wire); }

inline void Len(Bytes* out, int num, const Bytes& payload) {
  Tag(out, num, 2);
  Varint(out, payload.size());
  out->insert(out->end(), payload.begin(), payload.end());
}

inline void Str(Bytes* out, int num, const std::string& s) {
  Len(out, num, Bytes(s.begin(), s.end()));
}

inline void Int(Bytes* out, int num, uint64_t v) {
  Tag(out, num, 0);
  Varint(out, v);
}

// ONNX TensorProto.DataType values used by the tests.
enum DataType { kFloat = 1, kInt64 = 7, kString = 8, kBool = 9, kFloat16 = 10, kBFloat16 = 16 };

// A dimension: >= 0 is a fixed size, < 0 a dynamic one (a named dim_param).
struct Dim {
  int64_t size;
};

struct ValueInfo {
  std::string name;
  DataType type;
  std::vector<int64_t> dims;
};

struct Attribute {
  std::string name;
  int64_t value;  // an INT attribute
};

struct Node {
  std::string op;
  std::vector<std::string> inputs;
  std::vector<std::string> outputs;
  std::vector<Attribute> attributes;
};

// A constant int64 or float initializer.
struct Initializer {
  std::string name;
  DataType type;
  std::vector<int64_t> dims;
  Bytes raw;
};

inline Initializer Int64Constant(const std::string& name, const std::vector<int64_t>& values) {
  Initializer t{name, kInt64, {static_cast<int64_t>(values.size())}, {}};
  t.raw.resize(values.size() * 8);
  std::memcpy(t.raw.data(), values.data(), t.raw.size());
  return t;
}

inline Bytes ValueInfoBytes(const ValueInfo& v) {
  Bytes shape;
  for (int64_t d : v.dims) {
    Bytes dim;
    if (d >= 0) Int(&dim, 1, static_cast<uint64_t>(d));
    else Str(&dim, 2, "N");
    Len(&shape, 1, dim);
  }
  Bytes tensor;
  Int(&tensor, 1, v.type);
  Len(&tensor, 2, shape);
  Bytes type;
  Len(&type, 1, tensor);
  Bytes out;
  Str(&out, 1, v.name);
  Len(&out, 2, type);
  return out;
}

inline Bytes BuildModel(const std::string& graph_name, const std::vector<Node>& nodes,
                        const std::vector<Initializer>& initializers,
                        const std::vector<ValueInfo>& inputs, const std::vector<ValueInfo>& outputs) {
  Bytes graph;
  for (const Node& n : nodes) {
    Bytes node;
    for (const auto& i : n.inputs) Str(&node, 1, i);
    for (const auto& o : n.outputs) Str(&node, 2, o);
    Str(&node, 4, n.op);
    for (const Attribute& a : n.attributes) {
      Bytes attr;
      Str(&attr, 1, a.name);
      Int(&attr, 3, static_cast<uint64_t>(a.value));
      Int(&attr, 20, 2);  // AttributeType INT
      Len(&node, 5, attr);
    }
    Len(&graph, 1, node);
  }
  Str(&graph, 2, graph_name);
  for (const Initializer& t : initializers) {
    Bytes tensor;
    for (int64_t d : t.dims) Int(&tensor, 1, static_cast<uint64_t>(d));
    Int(&tensor, 2, t.type);
    Str(&tensor, 8, t.name);
    Len(&tensor, 9, t.raw);
    Len(&graph, 5, tensor);
  }
  for (const ValueInfo& v : inputs) Len(&graph, 11, ValueInfoBytes(v));
  for (const ValueInfo& v : outputs) Len(&graph, 12, ValueInfoBytes(v));
  Bytes model;
  Int(&model, 1, 8);  // ir_version
  Str(&model, 2, "sherpa-onnx-test");
  Len(&model, 7, graph);
  Bytes opset;
  Str(&opset, 1, "");
  Int(&opset, 2, 13);
  Len(&model, 8, opset);
  return model;
}

}  // namespace onnx_test
