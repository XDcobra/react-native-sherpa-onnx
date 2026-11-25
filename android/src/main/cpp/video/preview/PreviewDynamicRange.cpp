#include "preview/PreviewDynamicRange.h"

#include <mutex>

namespace sherpa_onnx {
namespace video {
namespace preview {

namespace {
std::mutex gMu;
PreviewHdrCapsProvider gProvider;
}  // namespace

void SetPreviewHdrCapsProvider(PreviewHdrCapsProvider provider) {
  std::lock_guard<std::mutex> l(gMu);
  gProvider = std::move(provider);
}

PreviewHdrCaps CurrentPreviewHdrCaps() {
  PreviewHdrCapsProvider p;
  {
    std::lock_guard<std::mutex> l(gMu);
    p = gProvider;
  }
  if (p) return p();
  PreviewHdrCaps none;
  none.why = "this platform's preview has no HDR surface (Android: an EGL BT.2020 HLG / PQ "
             "window colour space is not built yet)";
  return none;
}

PreviewRangeDecision ResolvePreviewDynamicRange(bool keepHdr, const compose::SourceColor& clip,
                                                const PreviewHdrCaps& caps) {
  PreviewRangeDecision d;
  if (!keepHdr) {
    d.reason = "dynamicRange 'sdr' (the export's picture)";
    return d;
  }
  if (!compose::IsHdrSource(clip)) {
    d.reason = "the clip is SDR";
    return d;
  }
  if (!caps.displayHdr) {
    d.reason = caps.why.empty() ? "the display is not HDR" : caps.why;
    return d;
  }
  const bool pqClip = clip.log == compose::LogCurve::None &&
                      compose::FamilyOfTransfer(clip.transfer) == compose::TransferFamily::Pq;
  bool pq = pqClip ? caps.pqSurface : false;
  bool hlg = pqClip ? false : caps.hlgSurface;
  if (!pq && !hlg) {
    // The other HDR format, when only that one is there.
    pq = caps.pqSurface;
    hlg = !pq && caps.hlgSurface;
  }
  if (!pq && !hlg) {
    d.reason = caps.why.empty() ? "no HDR surface" : caps.why;
    return d;
  }
  d.request.range = compose::DynamicRange::KeepHdr;
  d.request.format = pq ? compose::HdrFormat::Pq : compose::HdrFormat::Hlg;
  d.resolved = pq ? "pq" : "hlg";
  d.transfer = pq ? compose::h273::kTransferPq : compose::h273::kTransferHlg;
  d.reason = "HDR display";
  return d;
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
