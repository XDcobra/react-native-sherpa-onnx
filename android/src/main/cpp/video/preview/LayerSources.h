#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "VideoTypes.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecTypes.h"
#include "compose/DecodeAhead.h"
#include "compose/DecoderBudget.h"
#include "compose/FrameLifetime.h"
#include "compose/GpuExportPlatform.h"
#include "compose/SceneBuilder.h"
#include "encode/CompositionSources.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * One decoded frame of a further video source (E24: a layer, a segment of
 * another file) for one output frame: the unbound frame, or `reuse` of the
 * frame bound last for that source (a 24 fps layer on a 30 fps output shows a
 * frame twice; it is decoded once).
 */
struct LayerPart {
  int source = 0;
  int64_t frame = -1;
  bool reuse = false;
  DecodedRawFrame raw;
  std::shared_ptr<compose::DecodeAhead> ahead;
};

/**
 * E24: the further video sources (k >= 1) of a composition preview.
 *
 * Render thread: `Open` plans every video source of the composition against
 * the decoder budget (the preview keeps each one open for the whole
 * composition, the clip's included) and opens their decoders on the device;
 * `Bind` binds a part (or takes the frame bound last), `Lookup` gives a draw
 * its frame when it is the one the draw names; `Close` after the pump stopped.
 *
 * Pump thread (under the renderer's lock): `Start` runs one decode-ahead per
 * source over its frames from an output frame on; `Pull` gives the parts of
 * one output frame, all or none (frames taken while another source was not
 * ready wait in `carry`); `Drop` hands a dropped frame's parts on to the next
 * output frame that shows the same frame, else releases them; `Stop`.
 */
class LayerSources {
 public:
  // --- render thread ---
  /**
   * Opens a decoder per used video source k >= 1 of `comp` (the composition
   * built from `loaded`), sharing `owner`'s arbiter lease; plans and reserves
   * the budget for them and the clip (`mainStream`, when the clip shows).
   */
  Status Open(compose::GpuExportPlatform* platform, const LoadedComposition& loaded,
              const compose::Composition& comp, const std::string& owner, codec::Policy policy);
  /** The decoders a preview of `comp` keeps open (the clip's and every used video source). */
  static std::vector<compose::SourceUse> Uses(const LoadedComposition& loaded,
                                              const compose::Composition& comp);
  /**
   * Plans them against the decoder budget without opening anything
   * (`VIDEO_DECODER_BUDGET_EXCEEDED`); what `owner`'s preview holds now is
   * not counted (its new composition replaces it).
   */
  static Status Check(const LoadedComposition& loaded, const compose::Composition& comp,
                      const std::string& owner);
  /**
   * A preview without other videos: its clip's decoder counts in the decoder
   * budget until `Close` (a lone source never fails the plan).
   */
  Status HoldClip(const VideoTrackInfo& track, int64_t frames, const std::string& owner);
  /** The budget reservation a preview of `owner` holds. */
  static std::string ReservationKey(const std::string& owner);
  /** Closes the decoders (the pump stopped first); drops the bindings. */
  void Close();
  /** The buffers the open decoders read (to tell a changed composition); any thread. */
  std::vector<std::string> openIds() const;
  bool empty() const { return decoders_.empty(); }

  /**
   * Binds `part` (or takes the frame bound last for a reuse). A one-image
   * source (SurfaceTexture) answers TRY_AGAIN while its previous frame is
   * read: `collect` releases what the GPU finished.
   */
  Status Bind(LayerPart& part, const std::function<void()>& collect);
  /** The binding of source `k` when it holds `frame`; null otherwise. */
  const compose::FrameBinding* Lookup(int k, int64_t frame) const;
  /** Bindings this frame used, for the in-flight list. */
  void HoldBindings(compose::InFlightFrames* inflight, compose::FenceValue fence) const;
  /** After a flush or seek: the frames bound so far are not the next ones. */
  void ResetBindings();
  /** `k:provider/path/tier;…` of the open decoders (the snapshot readout). */
  std::string Describe() const;
  int decoderCount() const { return static_cast<int>(decoders_.size()); }

  // --- pump thread ---
  /** The decoders the render thread opened (taken under the renderer's lock). */
  struct Published {
    int source = 0;
    std::shared_ptr<VideoEntry> entry;
    std::shared_ptr<DecoderBackend> decoder;
  };
  std::vector<Published> published() const;
  /** Starts a decode-ahead per source over its frames of output frames `[first, end)`. */
  void Start(const std::vector<Published>& decoders, const compose::Composition& comp,
             int64_t first);
  void Stop();
  /**
   * The parts (sources k >= 1) of output frame `of`: true with all of them,
   * false when one is not decoded yet (none is lost) or failed (`*fail`).
   */
  bool Pull(const compose::Composition& comp, const compose::OutputFrame& of,
            std::vector<LayerPart>* parts, Status* fail);
  /**
   * `parts` of a frame that is not shown: each unbound frame goes on to the
   * first of `later` (the queued frames, in order) that reuses it, else waits
   * for the next pull of it, else is released to its decode-ahead.
   */
  void Drop(std::vector<LayerPart>* parts, const std::vector<std::vector<LayerPart>*>& later);
  bool running() const { return !aheads_.empty(); }

 private:
  struct Decoder {
    int source = 0;
    std::shared_ptr<VideoEntry> entry;
    compose::GpuSourceDecoder dec;
    codec::Lease lease;
    codec::Decision decision;
    bool software = false;
    std::shared_ptr<compose::FrameBinding> bound;
    int64_t boundFrame = -1;
  };
  struct Ahead {
    int source = 0;
    std::shared_ptr<compose::DecodeAhead> ahead;
    /** The frame taken last for an output frame (a reuse names it). */
    int64_t lastTaken = -1;
    int64_t lastTakenOut = -2;
    /** A frame taken but not handed to the render thread yet. */
    bool hasCarry = false;
    int64_t carryFrame = -1;
    DecodedRawFrame carry;
  };
  Ahead* AheadOf(int k);

  // Render thread.
  std::vector<Decoder> decoders_;
  compose::DecoderReservation reservation_;
  // Published to the pump thread.
  mutable std::mutex pubMu_;
  std::vector<Published> published_;
  // Pump thread.
  std::vector<Ahead> aheads_;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
