#include "compose/CubeLut.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>

#include "compose/ColorMath.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

Status Bad(size_t line, const std::string& what) {
  return Status::Fail(kErrInvalidArgument,
                      "lut: line " + std::to_string(line) + ": " + what);
}

bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v'; }

/** Splits on blanks (tabs included). */
std::vector<std::string> Words(const std::string& s) {
  std::vector<std::string> out;
  size_t i = 0;
  while (i < s.size()) {
    while (i < s.size() && IsSpace(s[i])) ++i;
    size_t j = i;
    while (j < s.size() && !IsSpace(s[j])) ++j;
    if (j > i) out.push_back(s.substr(i, j - i));
    i = j;
  }
  return out;
}

/**
 * A decimal number (sign, digits, point, exponent), independent of the C
 * locale. False for anything else (hex, inf, nan, trailing characters).
 */
bool ParseNumber(const std::string& w, double* out) {
  size_t i = 0;
  bool neg = false;
  if (i < w.size() && (w[i] == '+' || w[i] == '-')) {
    neg = w[i] == '-';
    ++i;
  }
  double mant = 0;
  int scale = 0;
  bool digits = false;
  while (i < w.size() && w[i] >= '0' && w[i] <= '9') {
    mant = mant * 10 + (w[i] - '0');
    digits = true;
    ++i;
  }
  if (i < w.size() && w[i] == '.') {
    ++i;
    while (i < w.size() && w[i] >= '0' && w[i] <= '9') {
      mant = mant * 10 + (w[i] - '0');
      --scale;
      digits = true;
      ++i;
    }
  }
  if (!digits) return false;
  if (i < w.size() && (w[i] == 'e' || w[i] == 'E')) {
    ++i;
    bool eneg = false;
    if (i < w.size() && (w[i] == '+' || w[i] == '-')) {
      eneg = w[i] == '-';
      ++i;
    }
    int e = 0;
    bool edigits = false;
    while (i < w.size() && w[i] >= '0' && w[i] <= '9') {
      e = std::min(e * 10 + (w[i] - '0'), 100000);
      edigits = true;
      ++i;
    }
    if (!edigits) return false;
    scale += eneg ? -e : e;
  }
  if (i != w.size()) return false;
  double v = mant * std::pow(10.0, scale);
  if (!std::isfinite(v)) return false;
  *out = neg ? -v : v;
  return true;
}

bool ParseInt(const std::string& w, long long* out) {
  if (w.empty() || w.size() > 9) return false;
  long long v = 0;
  for (char c : w) {
    if (c < '0' || c > '9') return false;
    v = v * 10 + (c - '0');
  }
  *out = v;
  return true;
}

double Normalised(double v, double lo, double hi) {
  return std::clamp((v - lo) / (hi - lo), 0.0, 1.0);
}

}  // namespace

Status ParseCubeLut(const std::string& textIn, CubeLut* out) {
  *out = CubeLut{};
  std::string text = textIn;
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
      static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
    text.erase(0, 3);
  }
  bool domainAdobe = false;
  bool range1d = false;
  bool range3d = false;
  std::array<double, 3> dmin{0, 0, 0};
  std::array<double, 3> dmax{1, 1, 1};
  std::vector<float> values;
  bool inData = false;
  size_t lineNo = 0;
  size_t pos = 0;
  while (pos <= text.size()) {
    size_t end = text.find('\n', pos);
    if (end == std::string::npos) end = text.size();
    std::string line = text.substr(pos, end - pos);
    pos = end + 1;
    ++lineNo;
    const size_t hash = line.find('#');
    if (hash != std::string::npos) line.erase(hash);
    const std::vector<std::string> w = Words(line);
    if (w.empty()) {
      if (end == text.size()) break;
      continue;
    }
    const std::string& key = w[0];
    const bool numeric = (key[0] >= '0' && key[0] <= '9') || key[0] == '-' || key[0] == '+' ||
                         key[0] == '.';
    if (numeric) {
      if (out->size1d == 0 && out->size3d == 0) {
        return Bad(lineNo, "data before LUT_1D_SIZE / LUT_3D_SIZE");
      }
      if (w.size() != 3) return Bad(lineNo, "a data line needs three numbers");
      for (const auto& s : w) {
        double v = 0;
        if (!ParseNumber(s, &v)) return Bad(lineNo, "not a number: " + s);
        values.push_back(static_cast<float>(v));
      }
      inData = true;
    } else {
      if (inData) return Bad(lineNo, "keyword " + key + " after the data");
      long long n = 0;
      if (key == "TITLE") {
        const size_t q0 = line.find('"');
        const size_t q1 = line.rfind('"');
        out->title = q0 != std::string::npos && q1 > q0 ? line.substr(q0 + 1, q1 - q0 - 1) : "";
      } else if (key == "LUT_1D_SIZE") {
        if (w.size() != 2 || !ParseInt(w[1], &n) || n < 2 || n > kCubeMax1dSize) {
          return Bad(lineNo, "LUT_1D_SIZE must be 2.." + std::to_string(kCubeMax1dSize));
        }
        if (out->size1d != 0) return Bad(lineNo, "LUT_1D_SIZE twice");
        out->size1d = static_cast<int>(n);
      } else if (key == "LUT_3D_SIZE") {
        if (w.size() != 2 || !ParseInt(w[1], &n) || n < 2 || n > kCubeMax3dSize) {
          return Bad(lineNo, "LUT_3D_SIZE must be 2.." + std::to_string(kCubeMax3dSize));
        }
        if (out->size3d != 0) return Bad(lineNo, "LUT_3D_SIZE twice");
        out->size3d = static_cast<int>(n);
      } else if (key == "DOMAIN_MIN" || key == "DOMAIN_MAX") {
        if (w.size() != 4) return Bad(lineNo, key + " needs three numbers");
        auto& d = key == "DOMAIN_MIN" ? dmin : dmax;
        for (int c = 0; c < 3; ++c) {
          if (!ParseNumber(w[1 + c], &d[c])) return Bad(lineNo, "not a number: " + w[1 + c]);
        }
        domainAdobe = true;
      } else if (key == "LUT_1D_INPUT_RANGE" || key == "LUT_3D_INPUT_RANGE") {
        if (w.size() != 3) return Bad(lineNo, key + " needs two numbers");
        double lo = 0;
        double hi = 0;
        if (!ParseNumber(w[1], &lo) || !ParseNumber(w[2], &hi)) {
          return Bad(lineNo, key + ": not a number");
        }
        auto& mn = key == "LUT_1D_INPUT_RANGE" ? out->domain1dMin : out->domain3dMin;
        auto& mx = key == "LUT_1D_INPUT_RANGE" ? out->domain1dMax : out->domain3dMax;
        mn = {lo, lo, lo};
        mx = {hi, hi, hi};
        (key == "LUT_1D_INPUT_RANGE" ? range1d : range3d) = true;
      } else {
        return Bad(lineNo, "unknown keyword " + key);
      }
    }
    if (end == text.size()) break;
  }
  if (out->size1d == 0 && out->size3d == 0) {
    return Bad(lineNo, "no LUT_1D_SIZE or LUT_3D_SIZE");
  }
  if (domainAdobe) {
    // DOMAIN_* applies to the one LUT of an Adobe file (both if a file has both
    // and no Resolve ranges).
    if (!range1d) {
      out->domain1dMin = dmin;
      out->domain1dMax = dmax;
    }
    if (!range3d) {
      out->domain3dMin = dmin;
      out->domain3dMax = dmax;
    }
  }
  for (int c = 0; c < 3; ++c) {
    if (!(out->domain1dMax[c] > out->domain1dMin[c]) ||
        !(out->domain3dMax[c] > out->domain3dMin[c])) {
      return Bad(lineNo, "the domain maximum must be above the minimum");
    }
  }
  const size_t want1 = static_cast<size_t>(out->size1d) * 3;
  const size_t n3 = static_cast<size_t>(out->size3d);
  const size_t want3 = n3 * n3 * n3 * 3;
  if (values.size() != want1 + want3) {
    return Bad(lineNo, "expected " + std::to_string((want1 + want3) / 3) + " entries, found " +
                           std::to_string(values.size() / 3));
  }
  out->data1d.assign(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(want1));
  out->data3d.assign(values.begin() + static_cast<std::ptrdiff_t>(want1), values.end());
  return Status::Ok();
}

Status LoadCubeLutFile(const std::string& path, CubeLut* out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    return Status::Fail(kErrInvalidArgument, "lut: cannot open " + path);
  }
  f.seekg(0, std::ios::end);
  const std::streamoff size = f.tellg();
  if (size < 0 || static_cast<size_t>(size) > kCubeMaxFileBytes) {
    return Status::Fail(kErrInvalidArgument, "lut: " + path + " is larger than 64 MB");
  }
  f.seekg(0, std::ios::beg);
  std::string text(static_cast<size_t>(size), '\0');
  f.read(&text[0], size);
  if (!f) {
    return Status::Fail(kErrInvalidArgument, "lut: cannot read " + path);
  }
  return ParseCubeLut(text, out);
}

std::array<double, 3> ApplyCubeLut(const CubeLut& lut, const std::array<double, 3>& rgb) {
  Vec3 v = rgb;
  if (lut.size1d > 0) {
    const Vec3 n = {Normalised(v[0], lut.domain1dMin[0], lut.domain1dMax[0]),
                    Normalised(v[1], lut.domain1dMin[1], lut.domain1dMax[1]),
                    Normalised(v[2], lut.domain1dMin[2], lut.domain1dMax[2])};
    v = SampleLut1D({lut.size1d, lut.data1d.data()}, n);
  }
  if (lut.size3d > 0) {
    const Vec3 n = {Normalised(v[0], lut.domain3dMin[0], lut.domain3dMax[0]),
                    Normalised(v[1], lut.domain3dMin[1], lut.domain3dMax[1]),
                    Normalised(v[2], lut.domain3dMin[2], lut.domain3dMax[2])};
    v = SampleLutTetrahedral({lut.size3d, lut.data3d.data()}, n);
  }
  return v;
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
