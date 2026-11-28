#pragma once

#include <functional>
#include <string>

#include "compose/ColorStage.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * E25: what the platform's preview surface and the display can show. The
 * platform registers a provider (`SetPreviewHdrCapsProvider`); without one
 * the preview has no HDR surface.
 */
struct PreviewHdrCaps {
  /** The display shows more than SDR white (iOS: EDR headroom above 1). */
  bool displayHdr = false;
  /** The presenter can take HLG / PQ signals (iOS: an EDR CAMetalLayer). */
  bool hlgSurface = false;
  bool pqSurface = false;
  /** Why not, when it cannot. */
  std::string why;
};

using PreviewHdrCapsProvider = std::function<PreviewHdrCaps()>;
void SetPreviewHdrCapsProvider(PreviewHdrCapsProvider provider);
PreviewHdrCaps CurrentPreviewHdrCaps();

/** What a preview shows: the export's SDR picture, or HDR on an HDR display. */
struct PreviewRangeDecision {
  compose::OutputRequest request;
  /** "sdr", "hlg" or "pq". */
  std::string resolved = "sdr";
  std::string reason;
  /** H.273 transfer of the presenter's surface (1 SDR, 16 PQ, 18 HLG). */
  int transfer = 1;
};

/**
 * The preview's dynamic range (E25). SDR (the export's default picture, tone
 * mapped) unless `keepHdr` was asked, the clip is HDR / Log, the display is
 * HDR and the presenter takes the clip's format (PQ for PQ clips, HLG
 * otherwise; the other HDR format when only that one is there). Every other
 * case is SDR with the reason. Stills, captures and the parity check stay SDR.
 */
PreviewRangeDecision ResolvePreviewDynamicRange(bool keepHdr, const compose::SourceColor& clip,
                                                const PreviewHdrCaps& caps);

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
