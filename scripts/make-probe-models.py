#!/usr/bin/env python3
"""Writes the tiny ONNX models of the execution-provider probe (ort/ProviderProbe.cpp) and of its
host tests, without the onnx package (a minimal protobuf writer).

  probe-gemm.onnx   y = Relu(Gemm(x, W, B)); x, y float32 (1, 8); W (8, 8), B (8) constant; opset 13.
                    Gemm is the one operator every execution provider takes (XNNPACK, NNAPI from
                    API 27, Core ML, QNN); the whole graph is one partition for Core ML.
  probe-sign.onnx   y = Sign(x); x, y float32 (1, 8). No execution provider takes Sign: a host
                    fixture for "the provider took no node".
  probe-conv.onnx       y = Conv(x, W); x, y float32 (1, 1, 4, 4), 3x3 kernel, pads 1.
  probe-conv-relu.onnx  y = Relu(Conv(x, W)): the activation fusion XNNPACK records as a group.
  probe-qdq-conv.onnx   a QDQ int8 convolution (Q/DQ around the input, the int8 weight and the output):
                        the quantized group XNNPACK records. Host fixtures of the XNNPACK placement
                        derivation (ort/ApplyOrtProvider.h, DerivePlacementWithBaseline).

Usage: make-probe-models.py <out dir> [--cpp] [--header <file>]
  --cpp     prints the byte arrays for the C++ sources
  --header  writes the host-test models (conv, conv-relu, qdq-conv) as a C++ header
"""
import struct
import sys


def varint(n):
    out = bytearray()
    while True:
        b = n & 0x7F
        n >>= 7
        if n:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)


def field(num, wire, payload):
    return varint(num << 3 | wire) + payload


def ld(num, data):
    if isinstance(data, str):
        data = data.encode()
    return field(num, 2, varint(len(data)) + data)


def vi(num, value):
    return field(num, 0, varint(value))


def tensor(name, dims, floats):
    body = b"".join(vi(1, d) for d in dims) + vi(2, 1) + ld(8, name) + ld(9, struct.pack("<%df" % len(floats), *floats))
    return body


def attr_ints(name, values):
    return ld(1, name) + b"".join(vi(8, v) for v in values) + vi(20, 7)


def attr_int(name, value):
    return ld(1, name) + vi(3, value) + vi(20, 2)


def node(op, inputs, outputs, attrs=()):
    return (b"".join(ld(1, i) for i in inputs) + b"".join(ld(2, o) for o in outputs) + ld(4, op) +
            b"".join(ld(5, a) for a in attrs))


def tensor_raw(name, dims, dtype, data):
    """A tensor with raw bytes (int8 = 3, uint8 = 2)."""
    return b"".join(vi(1, d) for d in dims) + vi(2, dtype) + ld(8, name) + ld(9, data)


def value_info(name, dims):
    shape = b"".join(ld(1, vi(1, d)) for d in dims)
    tensor_type = vi(1, 1) + ld(2, shape)
    return ld(1, name) + ld(2, ld(1, tensor_type))


def model(graph_name, nodes, inits, inputs, outputs):
    graph = b"".join(ld(1, n) for n in nodes) + ld(2, graph_name)
    graph += b"".join(ld(5, t) for t in inits)
    graph += b"".join(ld(11, value_info(n, d)) for n, d in inputs)
    graph += b"".join(ld(12, value_info(n, d)) for n, d in outputs)
    return vi(1, 8) + ld(2, "sherpa-onnx-test") + ld(7, graph) + ld(8, ld(1, "") + vi(2, 13))


W = [((i * 3 + j * 5) % 7 - 3) / 4.0 for i in range(8) for j in range(8)]
B = [-1.0, -0.71, -0.43, -0.14, 0.14, 0.43, 0.71, 1.0]

GEMM = model(
    "probe_gemm",
    [node("Gemm", ["x", "W", "B"], ["g"]), node("Relu", ["g"], ["y"])],
    [tensor("W", [8, 8], W), tensor("B", [8], B)],
    [("x", [1, 8])],
    [("y", [1, 8])],
)
SIGN = model("probe_sign", [node("Sign", ["x"], ["y"])], [], [("x", [1, 8])], [("y", [1, 8])])


CONV_W = [((i * 5) % 7 - 3) / 8.0 for i in range(9)]
CONV_ATTRS = [attr_ints("kernel_shape", [3, 3]), attr_ints("pads", [1, 1, 1, 1])]
IMG = [1, 1, 4, 4]

CONV = model(
    "probe_conv",
    [node("Conv", ["x", "W"], ["y"], CONV_ATTRS)],
    [tensor("W", [1, 1, 3, 3], CONV_W)],
    [("x", IMG)],
    [("y", IMG)],
)
CONV_RELU = model(
    "probe_conv_relu",
    [node("Conv", ["x", "W"], ["c"], CONV_ATTRS), node("Relu", ["c"], ["y"])],
    [tensor("W", [1, 1, 3, 3], CONV_W)],
    [("x", IMG)],
    [("y", IMG)],
)
QDQ_CONV = model(
    "probe_qdq_conv",
    [
        node("QuantizeLinear", ["x", "xs", "xz"], ["xq"]),
        node("DequantizeLinear", ["xq", "xs", "xz"], ["xd"]),
        node("DequantizeLinear", ["Wq", "ws", "wz"], ["Wd"]),
        node("Conv", ["xd", "Wd"], ["c"], CONV_ATTRS),
        node("QuantizeLinear", ["c", "ys", "yz"], ["cq"]),
        node("DequantizeLinear", ["cq", "ys", "yz"], ["y"]),
    ],
    [
        tensor("xs", [], [0.05]),
        tensor_raw("xz", [], 2, bytes([128])),
        tensor_raw("Wq", [1, 1, 3, 3], 3, bytes([(v * 3) & 0xFF for v in (1, 2, 3, 0, -1, -2, 2, 1, 0)])),
        tensor("ws", [], [0.02]),
        tensor_raw("wz", [], 3, bytes([0])),
        tensor("ys", [], [0.05]),
        tensor_raw("yz", [], 2, bytes([128])),
    ],
    [("x", IMG)],
    [("y", IMG)],
)


def cpp_array(name, data):
    lines = ["const unsigned char %s[] = {" % name]
    for i in range(0, len(data), 16):
        lines.append("    " + ", ".join("0x%02x" % b for b in data[i:i + 16]) + ",")
    lines.append("};")
    return "\n".join(lines)


if __name__ == "__main__":
    out = sys.argv[1]
    for fname, data in (("probe-gemm.onnx", GEMM), ("probe-sign.onnx", SIGN), ("probe-conv.onnx", CONV),
                        ("probe-conv-relu.onnx", CONV_RELU), ("probe-qdq-conv.onnx", QDQ_CONV)):
        with open("%s/%s" % (out, fname), "wb") as f:
            f.write(data)
    if "--cpp" in sys.argv:
        print("// probe-gemm.onnx (%d bytes)" % len(GEMM))
        print(cpp_array("kProbeGemmModel", GEMM))
        print("// probe-sign.onnx (%d bytes)" % len(SIGN))
        print(cpp_array("kProbeSignModel", SIGN))
    if "--header" in sys.argv:
        with open(sys.argv[sys.argv.index("--header") + 1], "w") as f:
            f.write("// Generated by scripts/make-probe-models.py --header; do not edit.\n")
            f.write("// Models of the XNNPACK placement derivation tests (provider_probe_host_test.cpp).\n")
            f.write("#pragma once\n\nnamespace sherpa_onnx::probe_models {\n\n")
            for cname, data in (("kConvModel", CONV), ("kConvReluModel", CONV_RELU), ("kQdqConvModel", QDQ_CONV)):
                f.write(cpp_array(cname, data) + "\n\n")
            f.write("}  // namespace sherpa_onnx::probe_models\n")
