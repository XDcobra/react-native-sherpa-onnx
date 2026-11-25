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
    EncoderInputQuery q = EncoderInputQueryFor(p, VideoCodec::Hevc, 10);
    q.host = host;
    q.androidApi = androidApi;
    const EncoderInputChoice c = ChooseEncoderInput(q);
    if (!c.status.ok) {
      refusals += (refusals.empty() ? "" : "; ") + p.name + ": " + c.why;
      continue;
    }
    if (canOpenMain10 && !canOpenMain10(p.name)) {
      refusals += (refusals.empty() ? "" : "; ") + p.name + ": no HEVC Main10 session";
      continue;
    }
    s.hlg = s.pq = true;
    s.dolbyVision = dolbyVision;
    s.encoder = p.name;
    s.reason = p.name + ": " + c.why;
    return s;
  }
  s.reason = refusals.empty() ? "no HEVC encoder" : refusals;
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
         ",\"dolbyVision\":" + (s.dolbyVision ? "true" : "false") + ",\"encoder\":\"" +
         Escape(s.encoder) + "\",\"reason\":\"" + Escape(s.reason) + "\"}";
}

}  // namespace video
}  // namespace sherpa_onnx
