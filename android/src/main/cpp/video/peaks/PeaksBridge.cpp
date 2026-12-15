#include "peaks/PeaksBridge.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <memory>
#include <mutex>
#include <sstream>

#include "SoCancel.h"
#include "compose/ColorString.h"
#include "peaks/PeaksCompute.h"
#include "peaks/PeaksRaster.h"
#include "peaks/PeaksStore.h"

namespace sherpa_onnx {
namespace video {
namespace peaks {
namespace bridge {

namespace {

std::string Escape(const std::string& s) {
  std::string o;
  for (char c : s) {
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char b[8];
          std::snprintf(b, sizeof(b), "\\u%04x", c);
          o += b;
        } else {
          o += c;
        }
    }
  }
  return o;
}

}  // namespace

std::string ErrorJson(const std::string& code, const std::string& message) {
  return "{\"errorCode\":\"" + Escape(code) + "\",\"message\":\"" + Escape(message) + "\"}";
}

std::string Compute(int kind, const std::string& ref, const std::vector<double>& n,
                    const std::string& operationId) {
  if (kind < 0 || kind > 2 || n.size() < 6) {
    return ErrorJson(kErrPeaksInvalid, "peaks: bad request");
  }
  PeaksRequest r;
  r.kind = static_cast<PeaksSourceKind>(kind);
  r.ref = ref;
  r.channels = static_cast<int>(n[0]);
  r.bucketUs = static_cast<int64_t>(n[1]);
  r.buckets = static_cast<int64_t>(n[2]);
  r.fromUs = static_cast<int64_t>(n[3]);
  r.toUs = static_cast<int64_t>(n[4]);
  r.maxBuckets = static_cast<int64_t>(n[5]);
  // A cancel can come before the call registers (the platform queues the call, or copies its
  // file source first): the call then starts cancelled (common/SoCancel.h).
  sherpaonnx::cancel::ScopedCancel cancel(operationId, sherpaonnx::cancel::Early::kHonour);
  PeaksStats stats;
  auto res = ComputePeaks(r, cancel.flag(), &stats);
  if (!res.ok()) return ErrorJson(res.status.errorCode, res.status.errorMessage);
  const PeaksData& d = *res.value;
  const size_t bytes = d.byteLength();
  const std::string id = PeaksStore::Instance().Put(res.value);
  std::ostringstream o;
  o << "{\"peaksId\":\"" << id << "\",\"bucketCount\":" << d.bucketCount()
    << ",\"bucketUs\":" << d.bucketUs << ",\"channels\":" << d.channels
    << ",\"sampleRate\":" << d.sampleRate << ",\"durationUs\":" << d.durationUs()
    << ",\"startUs\":" << d.startUs << ",\"byteLength\":" << bytes << ",\"computeMs\":"
    << static_cast<double>(stats.computeMicros) / 1000.0 << ",\"workingBytes\":"
    << stats.workingBytes << ",\"decodedFrames\":" << stats.decodedFrames
    << ",\"storeBytes\":" << PeaksStore::Instance().TotalBytes() << "}";
  return o.str();
}

std::string RenderImage(const std::string& peaksId, const std::vector<double>& n,
                        const std::string& waveColor, const std::string& backgroundColor) {
  if (n.size() < 6) return ErrorJson(kErrPeaksInvalid, "peaks image: bad request");
  auto data = PeaksStore::Instance().Get(peaksId);
  if (!data) return ErrorJson(kErrPeaksNotFound, "peaks " + peaksId + " were released");
  RasterOptions o;
  o.fromBucket = static_cast<int64_t>(n[0]);
  o.bucketsPerImage = static_cast<int64_t>(n[1]);
  o.images = static_cast<int>(n[2]);
  o.width = static_cast<int>(n[3]);
  o.height = static_cast<int>(n[4]);
  o.gain = static_cast<float>(n[5]);
  // The caller's colour strings, read by the one parser (an RGB image: no alpha).
  compose::Rgba colors[2];
  const std::string* given[2] = {&waveColor, &backgroundColor};
  const char* field[2] = {"waveColor", "backgroundColor"};
  for (int c = 0; c < 2; ++c) {
    std::string error;
    if (!compose::ParseOpaqueColorString(*given[c], field[c], &colors[c], &error)) {
      return ErrorJson(kErrPeaksInvalid, error);
    }
  }
  auto byte = [](double v) {
    return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0));
  };
  o.wave[0] = byte(colors[0].r);
  o.wave[1] = byte(colors[0].g);
  o.wave[2] = byte(colors[0].b);
  o.background[0] = byte(colors[1].r);
  o.background[1] = byte(colors[1].g);
  o.background[2] = byte(colors[1].b);
  std::string id;
  auto st = RasterizePeaks(*data, o, &id);
  if (!st.ok) return ErrorJson(st.errorCode, st.errorMessage);
  std::ostringstream out;
  out << "{\"imageBufferId\":\"" << id << "\",\"width\":" << o.width << ",\"height\":"
      << o.height << ",\"images\":" << o.images << ",\"bucketCount\":" << data->bucketCount()
      << "}";
  return out.str();
}

std::string Release(const std::string& peaksId) {
  const bool had = PeaksStore::Instance().Release(peaksId);
  return std::string("{\"released\":") + (had ? "true" : "false") + "}";
}

std::string Stats() {
  std::ostringstream o;
  o << "{\"count\":" << PeaksStore::Instance().Count()
    << ",\"bytes\":" << PeaksStore::Instance().TotalBytes() << "}";
  return o.str();
}

}  // namespace bridge
}  // namespace peaks
}  // namespace video
}  // namespace sherpa_onnx
