#include "encode/HdrExportSupport.h"

#include <algorithm>

#include "codec/CodecCatalog.h"
#include "encode/EncoderInputMode.h"

namespace sherpa_onnx {
namespace video {

namespace {

std::string Escape(const std::string& s) {
  std::string o;
  for (char c : s) {
    if (c == '"' || c == '\\') {
      o += '\\';
      o += c;
    } else if (static_cast<unsigned char>(c) < 0x20) {
      o += ' ';
    } else {
      o += c;
    }
  }
  return o;
}

}  // namespace

HdrExportSupport QueryHdrExportSupport(const std::vector<codec::Provider>& providers,
                                       const std::function<bool(const std::string&)>& canOpenMain10,
                                       bool dolbyVision) {
  const EncoderInputQuery here = EncoderInputQueryFor(codec::Provider{}, VideoCodec::Hevc, 10);
  return QueryHdrExportSupportOn(here.host, here.androidApi, providers, canOpenMain10, dolbyVision);
}

HdrExportSupport QueryHdrExportSupportOn(EncoderHost host, int androidApi,
                                         const std::vector<codec::Provider>& providers,
                                         const std::function<bool(const std::string&)>& canOpenMain10,
                                         bool dolbyVision) {
  HdrExportSupport s;
  std::string refusals;
  for (const codec::Provider& p : providers) {
    if (p.media != codec::Media::Video || p.dir != codec::Direction::Encode || p.codec != "hevc" ||
        !p.available) {
      continue;
    }
    if (WroteEightBitForTenBit(p.name)) {
      refusals += (refusals.empty() ? "" : "; ") + p.name +
                  ": wrote an 8-bit stream for a 10-bit output in an earlier export";
      continue;
    }
    EncoderInputQuery q = EncoderInputQueryFor(p, VideoCodec::Hevc, 10);
    q.host = host;
    q.androidApi = androidApi;
    // PQ needs FEATURE_HdrEditing; HLG also takes FEATURE_HlgEditing (API 35).
    const EncoderInputChoice pq = ChooseEncoderInput(q);
    q.hlgOutput = true;
    const EncoderInputChoice hlg = ChooseEncoderInput(q);
    if (!hlg.status.ok) {
      refusals += (refusals.empty() ? "" : "; ") + p.name + ": " + hlg.why;
      continue;
    }
    if (canOpenMain10 && !canOpenMain10(p.name)) {
      refusals += (refusals.empty() ? "" : "; ") + p.name + ": no HEVC Main10 session";
      continue;
    }
    if (!s.hlg) {
      s.hlg = true;
      s.hlgEncoder = p.name;
      s.reason = p.name + ": " + hlg.why;
    }
    if (pq.status.ok) {
      // The first by rank that writes PQ: the one a PQ export picks, which
      // may rank after the one an HLG export picks.
      s.pq = true;
      s.pqEncoder = p.name;
      s.reason = p.name + ": " + pq.why;
      break;
    }
    refusals += (refusals.empty() ? "" : "; ") + p.name + " (PQ): " + pq.why;
  }
  s.dolbyVision = s.hlg && dolbyVision;
  if (!s.hlg) {
    s.reason = refusals.empty() ? "no HEVC encoder" : refusals;
  } else if (!s.pq) {
    s.reason += "; no PQ: " + refusals;
  }
  return s;
}

std::vector<codec::Provider> HevcEncodeProviders() {
  std::vector<codec::Provider> out;
  for (const codec::Provider* p :
       codec::CodecCatalog::Instance().Find(codec::Media::Video, codec::Direction::Encode, "hevc")) {
    out.push_back(*p);
  }
  return out;
}

std::string HdrExportSupportToJson(const HdrExportSupport& s) {
  return std::string("{\"hlg\":") + (s.hlg ? "true" : "false") +
         ",\"pq\":" + (s.pq ? "true" : "false") +
         ",\"dolbyVision\":" + (s.dolbyVision ? "true" : "false") + ",\"hlgEncoder\":\"" +
         Escape(s.hlgEncoder) + "\",\"pqEncoder\":\"" + Escape(s.pqEncoder) +
         "\",\"reason\":\"" + Escape(s.reason) + "\"}";
}

}  // namespace video
}  // namespace sherpa_onnx
