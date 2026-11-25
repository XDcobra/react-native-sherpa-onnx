#pragma once

#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "codec/CodecTypes.h"
#include "encode/EncoderInputMode.h"

namespace sherpa_onnx {
namespace video {

/** E25 `getHdrExportSupport()`: what `exportVideo({ dynamicRange: 'keepHdr' })` can write here. */
struct HdrExportSupport {
  bool hlg = false;
  bool pq = false;
  bool dolbyVision = false;
  /** The encoder a keep-HDR HLG export would pick (first by rank that writes HLG), or "". */
  std::string hlgEncoder;
  /** The encoder a keep-HDR PQ export would pick (first by rank that writes PQ), or "". */
  std::string pqEncoder;
  /** Why not (the refusals of every HEVC encoder), or what was found. */
  std::string reason;
};

/**
 * Runs the export's own encoder input decision (`ChooseEncoderInput`, 10-bit
 * HEVC) over `providers` (the codec catalog's HEVC encoders, by rank): the
 * first that takes 10-bit input makes HLG and PQ possible. `canOpenMain10`
 * (Apple: a VideoToolbox HEVC Main10 session opens; null = trust the
 * catalog) confirms it. `dolbyVision`: the platform regenerates Dolby Vision
 * metadata (Apple, VTHDRPerFrameMetadataGenerationSession), only with HLG.
 */
HdrExportSupport QueryHdrExportSupport(const std::vector<codec::Provider>& providers,
                                       const std::function<bool(const std::string&)>& canOpenMain10,
                                       bool dolbyVision);

/**
 * The same with the platform of the query set (`EncoderInputQueryFor` reads
 * it from the build): host tests ask for Android's decision at an API level.
 */
HdrExportSupport QueryHdrExportSupportOn(EncoderHost host, int androidApi,
                                         const std::vector<codec::Provider>& providers,
                                         const std::function<bool(const std::string&)>& canOpenMain10,
                                         bool dolbyVision);

/**
 * Encoders that took a 10-bit (Main10) Surface output at configure and then
 * wrote an 8-bit stream (the SPS check, `HevcConfigIsTenBit`): known only
 * after a first keep-HDR export with them. From then on `getHdrExportSupport`
 * leaves them out and the export's selector skips them, so both agree with
 * what the encoder really writes (for the rest of the process).
 */
namespace detail {
struct EightBitWriters {
  std::mutex mu;
  std::set<std::string> names;
};
inline EightBitWriters& EightBitWritersInstance() {
  static EightBitWriters w;
  return w;
}
}  // namespace detail

// Inline (one instance per process): the platform encoder records, the export
// and the support query read, and the device harnesses link only the encoder.
inline void RecordEightBitTenBitEncoder(const std::string& encoder) {
  auto& w = detail::EightBitWritersInstance();
  std::lock_guard<std::mutex> l(w.mu);
  w.names.insert(encoder);
}
inline bool WroteEightBitForTenBit(const std::string& encoder) {
  auto& w = detail::EightBitWritersInstance();
  std::lock_guard<std::mutex> l(w.mu);
  return w.names.count(encoder) > 0;
}
inline void ClearEightBitTenBitEncodersForTests() {
  auto& w = detail::EightBitWritersInstance();
  std::lock_guard<std::mutex> l(w.mu);
  w.names.clear();
}

/** The catalog's HEVC encoders, by rank (the order the selector tries them). */
std::vector<codec::Provider> HevcEncodeProviders();

std::string HdrExportSupportToJson(const HdrExportSupport& s);

}  // namespace video
}  // namespace sherpa_onnx
