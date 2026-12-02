#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "VideoTypes.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecTypes.h"
#include "compose/CompositionDescription.h"
#include "compose/DecodeAhead.h"
#include "compose/FrameLifetime.h"
#include "compose/GpuDevice.h"
#include "compose/GpuExportPlatform.h"
#include "compose/Renderer.h"
#include "compose/text/TextStage.h"
#include "core/Timeline.h"
#include "decode/DecoderBackend.h"
#include "preview/DisplayDecoderChoice.h"
#include "preview/LayerSources.h"
#include "preview/PreviewComposition.h"
#include "preview/Renderers.h"
#include "preview/VsyncGrid.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * Where the compositor preview shows its frames (G6): the view's window
 * (Android: an EGL window surface on the device's context) or layer (iOS: the
 * drawables of a `CAMetalLayer`). Every call comes from the render thread.
 */
class PreviewPresenter {
 public:
  virtual ~PreviewPresenter() = default;
  /**
   * This frame's target at the view's current size (it can change between
   * frames). `contentWidth` x `contentHeight` is the picture's size (the
   * canvas): a presenter whose layer fits its contents itself (iOS) sizes the
   * drawable from it; a window the view lays out (Android) ignores it.
   * `VIDEO_TRY_AGAIN`: no frame can be shown now (the frame is dropped).
   */
  virtual Result<compose::TargetTexture> BeginFrame(int contentWidth, int contentHeight) = 0;
  /**
   * Submits what was recorded and presents it at `presentAtNs` (the host
   * monotonic clock, ns; <= 0 = as soon as possible). The submission's fence
   * goes to `*fence`.
   */
  virtual Status SubmitAndPresent(int64_t presentAtNs, compose::FenceValue* fence) = 0;
  /** Gives the window / layer back (a GL producer disconnects). Idempotent. */
  virtual void Close() = 0;
  /**
   * True when the view shows a frame at its `presentAtNs` however early it
   * was submitted (iOS `presentDrawable:atTime:`). False: the view shows the
   * newest frame when it next composes (an Android TextureView), so the
   * renderer holds each frame back until shortly before its time.
   */
  virtual bool PresentsAtTime() const { return false; }
};

/** What the compositor preview reports (snapshot `stats.renderer`). */
struct CompositorReadouts {
  /** Frames presented since the renderer started. */
  int64_t presented = 0;
  /** Decoded frames dropped because they were late (never shown). */
  int64_t dropped = 0;
  /** Decoded frames before an exact seek's target (never meant to be shown). */
  int64_t prerollSkipped = 0;
  /** GPU time per frame: submission to fence, mean of the last frames. */
  double gpuMsPerFrame = 0;
  /** Render-thread time per frame (bind, record, present), mean of the last frames. */
  double renderMsPerFrame = 0;
  /** Of that, binding the decoded frame (SurfaceTexture latch or plane upload). */
  double bindMsPerFrame = 0;
  /** "gles3 Mali-G57", "metal Apple M4". */
  std::string gpu;
  /** Decoder provider and how its frames reach the GPU ("surface-texture", "yuv-target", "pixel-buffer", "upload"). */
  std::string decoder;
  std::string decodePath;
  /** E24: the further sources' decoders, `k:provider/path/tier;…` (empty: the clip alone). */
  std::string sourceDecoders;
  bool fellBack = false;
  int canvasWidth = 0;
  int canvasHeight = 0;
  int viewWidth = 0;
  int viewHeight = 0;
  /** Not empty: the renderer failed to start (the error that went to `onFailed`). */
  std::string openError;
  /** E25: what this renderer composes ("sdr", "hlg", "pq") and why (set at creation). */
  std::string dynamicRange = "sdr";
  std::string dynamicRangeReason;
};

struct CompositorOptions {
  /** Owner of the codec arbiter lease (the preview's id). */
  std::string ownerKey = "preview";
  codec::Policy policy = codec::Policy::PreferHardware;
  /**
   * The `Auto` renderer: fail to open (`VIDEO_GPU_UNAVAILABLE`, so the player
   * hands the view to the legacy renderer) when the decoder's frames would
   * reach the GPU through the plane upload instead of a zero-copy path
   * (SurfaceTexture, YUV target, pixel buffer).
   */
  bool zeroCopyOnly = false;
  /**
   * E23: the canvas, fit and crop of the picture (`compose::FramingWire`,
   * one piece); empty = the clip's own size.
   */
  compose::FramingWire framing;
  /**
   * E26 texts as JSON (empty = none), on the clip's timeline (0 = its first
   * frame); drawn by the platform's text engine through the text atlas.
   */
  std::string textsJson;
  /** E25: the composition's output colour request (SDR by default; HDR for an HDR preview). */
  compose::OutputRequest outputRequest;
  /** E25: why (`ResolvePreviewDynamicRange`), reported in the readouts. */
  std::string dynamicRangeReason;
  /** After a decoder failure: software decoders only (one switch per preview). */
  bool softwareOnly = false;
  /** The clip's samples (frame indices for the scene); owned by the player's entry. */
  const Timeline* timeline = nullptr;
  /**
   * E5: a composition (segments, blanks, overlays) instead of the clip as one
   * piece. The renderer then decodes the output frames itself (a
   * `DecodeAhead` over the export's frame sequence) and `Submit` is not used.
   * Needs `entry`.
   */
  std::shared_ptr<const PreviewCompositionSpec> composition;
  std::shared_ptr<VideoEntry> entry;
  /** Device and decoders; default `compose::CreateGpuExportPlatform`. */
  std::function<Result<std::unique_ptr<compose::GpuExportPlatform>>()> makePlatform;
  /** The view's output on that device (required). */
  std::function<Result<std::unique_ptr<PreviewPresenter>>(compose::GpuDevice*)> makePresenter;
  /** The display's vsync grid (Choreographer / CADisplayLink); null = present at the due time. */
  std::shared_ptr<VsyncGrid> vsync;
  int64_t silenceTimeoutNs = SilenceWatchdog::kDefaultTimeoutNs;
  /** Monotonic clock in ns (tests replace it). */
  std::function<int64_t()> now;
};

/**
 * The preview on the GPU compositor (G6): one compositor per preview, driven
 * by the player's clock (the audio clock, or the standalone clock of a clip
 * without sound).
 *
 * Three threads, each with one job:
 *  - The player's pump thread (`Submit`, `Drain`, `Flush`, `SignalEos`) feeds
 *    the decoder, collects its frames (unbound: a MediaCodec output buffer, a
 *    `CVPixelBuffer`, CPU planes) and decides per frame, with the same rules as
 *    the legacy renderers (`FrameScheduler`: drop late frames, wait for early
 *    ones; the first frame after a flush is shown at once, since a seek
 *    freezes the clock). A frame that is due goes to the render thread with
 *    the time it is presented at (snapped to the display's vsync grid).
 *  - The render thread owns the GPU: it opens the device, the decoder (the
 *    codec selector with a GPU-input display request; the probed
 *    SurfaceTexture, the VideoToolbox pixel buffer or the plane upload) and
 *    the presenter, then per frame binds it, builds its scene through the
 *    export's `SceneBuilder` (the clip as one piece: rotation, mirror, the
 *    export's output size), renders the canvas, scales it into the view
 *    (`to_output` RGBA) and presents it with its timestamp.
 *  - The platform's vsync source (Choreographer, CADisplayLink) only updates
 *    the `VsyncGrid`.
 *
 * The render thread never calls back into the player: what it did (frames
 * presented, a failure) is queued and the callbacks run from `Drain` on the
 * pump thread, so a player holding its lock while closing this renderer cannot
 * deadlock against a callback.
 *
 * Kept from the legacy renderers: the silence watchdog (a decoder that takes
 * packets and never emits fails with `VIDEO_CODEC_UNSUPPORTED`, so the player
 * switches once to software), the exact-seek preroll, EOS only after the last
 * frame was shown, and the hand-over: `Close` destroys the window target on
 * the render thread before it returns, so the next producer can connect.
 */
class CompositorRenderer : public IVideoRenderer {
 public:
  explicit CompositorRenderer(CompositorOptions options);
  ~CompositorRenderer() override;
  CompositorRenderer(const CompositorRenderer&) = delete;
  CompositorRenderer& operator=(const CompositorRenderer&) = delete;

  /**
   * Starts the render thread, which opens the GPU, the decoder and the
   * presenter. Does not wait for it (a first decoder probe can take a moment);
   * a failure to open arrives through `onFailed` from `Drain`.
   */
  Status Configure(const VideoTrackInfo& track) override;
  Status Submit(const EncodedPacket& pkt, bool displayFlag, uint64_t gen) override;
  bool ReadyForMore() const override;
  /**
   * A view that presents at the time (iOS) shows a frame at the vsync it
   * names only when the frame reaches it early enough: the frame decisions
   * keep the busy 5 ms pace there. Released up to half a frame later, about
   * a fifth of the frames reached the display a vsync late.
   */
  int64_t PlayingPumpIntervalUs() const override { return presentsAtTime_.load() ? 5'000 : 0; }
  void Flush(uint64_t gen) override;
  void SetPrerollUntil(int64_t tUs) override;
  void SignalEos(uint64_t gen) override;
  void Drain(int64_t clockUs, int64_t nowNs, int64_t vsyncNs) override;
  VideoRenderStats stats() const override;
  void Close() override;

  bool IsSequenceRenderer() const override { return opts_.composition != nullptr; }
  Status StartSequence(int64_t tUs, uint64_t gen, bool soft) override;
  /**
   * E5 `updateComposition`: swaps the composition on the render thread (the
   * overlays are re-uploaded, the scenes follow) while playing. `*timingChanged`
   * is true when the output frames differ (or the other videos' feed had to
   * stop for new sources): the frames of the old ones stop, and
   * the caller restarts the video feed at the same output time (the sound is
   * not touched); the same frames go on, with the new scenes.
   *
   * An update while the render thread still opens waits for the open (X-1):
   * refused only when the open failed or the view went
   * (`VIDEO_PREVIEW_INVALID_STATE`); a composition the render thread cannot
   * build is refused with its code (the preview fails when the old one was torn
   * down already: other video sources). Any thread: it waits for the render
   * thread (up to `timeoutUs` for it to start the update; one it started is
   * waited out), never for the pump.
   */
  Status UpdateComposition(std::shared_ptr<const PreviewCompositionSpec> spec, bool* timingChanged,
                           int64_t timeoutUs = 10'000'000);

  CompositorReadouts readouts() const;
  /** Waits until the render thread opened (or failed to); true when open. */
  bool WaitOpen(int64_t timeoutUs);

  /** The canvas of the frame presented last (the export's picture of that frame), read back. */
  struct Capture {
    std::vector<uint8_t> rgba;
    int width = 0;
    int height = 0;
    /** The clip's frame it shows: pts and presentation index (-1: a blank or another source's frame). */
    int64_t ptsUs = 0;
    int64_t frameIndex = -1;
    /** Its time on the preview's timeline (a composition's output time; the pts for a clip). */
    int64_t outPtsUs = 0;
  };
  /** `VIDEO_INVALID_STATE` before the first frame; waits up to `timeoutUs` for the GPU. */
  Status CaptureLast(Capture* out, int64_t timeoutUs);

 private:
  struct Ready {
    DecodedRawFrame frame;
    bool display = true;
    /** Presentation index on the clip's timeline (-1 unknown). */
    int64_t pres = -1;
    /** Composition: the output frame (-1: a clip preview), blank frames carry no decoded frame. */
    int64_t outIndex = -1;
    bool blank = false;
    /** The time the frame is due on the player's clock (the decoded pts for a clip). */
    int64_t schedPtsUs = 0;
    std::shared_ptr<compose::DecodeAhead> ahead;
    /** E24: the frames of the further sources this output frame shows. */
    std::vector<LayerPart> parts;
  };
  enum class JobKind { Frame, Capture, Reopen, Recompose };
  /** What a recompose did (written by the render thread under `jobsMu_`). */
  struct RecomposeResult {
    Status status = Status::Fail(kErrTryAgain, "pending");
    bool changed = false;
    /** The old composition's layers were closed (a failure leaves no usable composition). */
    bool tornDown = false;
    bool started = false;
    bool done = false;
  };
  struct Job {
    JobKind kind = JobKind::Frame;
    /** Reopen: after a lost session, the further sources' decoders too. */
    bool withLayers = false;
    uint64_t gen = 0;
    DecodedRawFrame frame;
    int64_t presentAtNs = 0;
    bool first = false;
    int64_t outIndex = -1;
    /** The clip's frame (presentation index) of a composition frame; -1: none or unknown. */
    int64_t pres = -1;
    bool blank = false;
    int64_t schedPtsUs = 0;
    std::shared_ptr<compose::DecodeAhead> ahead;
    std::vector<LayerPart> parts;
    std::shared_ptr<const PreviewCompositionSpec> spec;
    std::shared_ptr<RecomposeResult> recompose;
    Capture* capture = nullptr;
    Status* captureStatus = nullptr;
    bool* captureDone = nullptr;
  };
  struct Event {
    uint64_t gen = 0;
    int64_t ptsUs = 0;
    int64_t presentAtNs = 0;
    bool first = false;
  };

  int64_t Now() const;
  void RenderThread();
  Status OpenOnRenderThread();
  void CloseOnRenderThread();
  Status PresentOnRenderThread(Job& job);
  void CaptureOnRenderThread(Job& job);
  /** `withLayers`: after a lost session, the further sources' decoders are opened again too. */
  Status ReopenDecoderOnRenderThread(bool withLayers);
  Status SceneFor(int64_t pres, int64_t ptsUs, compose::Scene* scene);
  /**
   * A frame the presenter cannot take now (iOS in the background): dropped.
   * What was recorded for it is submitted, holding its frames to that fence,
   * so the device does not keep every dropped frame's passes and source
   * images until the next present (Metal: one growing command buffer).
   */
  Status DropRefusedFrame(Job& job, const std::shared_ptr<compose::FrameBinding>& binding,
                          int64_t ptsUs);
  /** The canvas target at the scene's size (made or remade on the render thread). */
  Status EnsureCanvas(const compose::Scene& scene);
  /** A frame is swapped this long before its presentation time, at the earliest. */
  static constexpr int64_t kPresentLeadNs = 4'000'000;
  /** Bound of that wait (a presentation time far ahead is not waited for). */
  static constexpr int64_t kMaxPresentWaitNs = 50'000'000;
  /** Submit, present, hold the frame to the fence and report the frame shown. */
  Status FinishPresent(Job& job, const std::shared_ptr<compose::FrameBinding>& binding,
                       const compose::TargetTexture& view,
                       std::chrono::steady_clock::time_point t0, double bindMs, int64_t ptsUs,
                       int64_t srcPtsUs, int64_t pres);
  Status BuildComposition();
  /** E5: the composition of `opts_.composition` with the decoder's range and the overlays uploaded. */
  Status BuildSequenceComposition(const PreviewCompositionSpec& spec);
  Status RecomposeOnRenderThread(Job& job);
  /** E5 (pump thread, `mu_`): the next frames of the sequence into `ready_` (at most `limit` there). */
  bool PullSequenceLocked(size_t limit);
  void StopSequenceLocked();
  /** A frame of `ready_` that is not shown (`r` is its front). */
  void ReleaseReady(Ready* r);
  /** E24: the clip's frame and the layers' of output frame `of` into `r`, all or none. */
  bool TakeSequenceFrameLocked(const compose::OutputFrame& of, Ready* r);
  /** E24: the layer sources the composition `spec` needs differ from the open ones. */
  bool LayerSourcesChanged(const PreviewCompositionSpec& spec) const;
  void FailLocked(Status st);
  /**
   * X-4 (`mu_`): the decoders lost their session (`IsDecoderSessionLost`):
   * the sequence stops, the decoders are opened again on the render thread and
   * `onDecoderLost` asks the player for a seek. A few times in a row at most
   * (no frame shown in between); then it is a failure.
   */
  void LoseDecoderLocked(const Status& st);
  void EnqueueJob(Job job);
  /** Lock order: `mu_` before `jobsMu_`; the render thread never takes `mu_`. */
  bool TrySignalEndLocked();
  /** Moves decoded frames into `ready_` (at most `limit` there); true when any came. */
  bool PullLocked(size_t limit);

  CompositorOptions opts_;
  VideoTrackInfo track_;

  // Pump-thread state (mu_).
  mutable std::mutex mu_;
  std::shared_ptr<DecoderBackend> decoder_;
  uint64_t gen_ = 0;
  /**
   * The decoder's frames come in presentation order (MediaCodec, FFmpeg).
   * Otherwise (VideoToolbox: decode order) the ready queue is sorted and a
   * frame waits while one before it may still come out (`expectedNext_`),
   * within a deeper queue.
   */
  bool inOrder_ = true;
  size_t readyDepth_ = 3;
  int64_t expectedNext_ = -1;
  bool firstQueued_ = false;
  /** The first frame after the last flush was presented and its event delivered. */
  bool firstSeen_ = false;
  bool eosWanted_ = false;
  bool eosSignaled_ = false;
  bool eosFired_ = false;
  int64_t lastOutputNs_ = 0;
  int64_t prerollUntilUs_ = 0;
  std::unordered_map<int64_t, bool> displayByPts_;
  std::deque<Ready> ready_;
  SilenceWatchdog watchdog_;
  VideoRenderStats stats_{};
  int64_t dropped_ = 0;
  int64_t prerollSkipped_ = 0;
  bool failReported_ = false;
  Status failure_ = Status::Ok();
  bool failed_ = false;
  /** X-4: sessions lost since a frame was last shown, and a seek for the player is due. */
  int lostInARow_ = 0;
  bool lostPending_ = false;

  // E5 sequence state (pump thread, `mu_`).
  std::shared_ptr<compose::DecodeAhead> ahead_;
  /** E24: the clip's next frame, taken while a layer's was not decoded yet. */
  bool mainCarry_ = false;
  int64_t mainCarryPres_ = -1;
  DecodedRawFrame mainCarryFrame_;
  /** The pump side's copy of the composition (frame order, blanks); swapped by `UpdateComposition`. */
  std::shared_ptr<const compose::Composition> seqComp_;
  /** Output frame the next taken frame belongs to, and the sequence's non-blank output frames. */
  int64_t nextOut_ = 0;
  std::vector<int64_t> seqOut_;
  bool seqRequested_ = false;
  int64_t seqRequestUs_ = 0;
  bool seqActive_ = false;
  /**
   * An update runs on the render thread (X-1, X-2): `Drain` neither takes the
   * composition it publishes nor starts a sequence until `UpdateComposition`
   * swapped it in (with the restart of a changed one).
   */
  bool recomposing_ = false;

  // Shared with the render thread (jobsMu_).
  mutable std::mutex jobsMu_;
  std::condition_variable jobsCv_;
  std::deque<Job> jobs_;
  bool busy_ = false;
  bool stop_ = false;
  /** The render thread was started and not closed (read by callers on any thread; `thread_` is not). */
  bool running_ = false;
  bool opened_ = false;
  bool openDone_ = false;
  bool reopening_ = false;
  Status openStatus_ = Status::Ok();
  /** A frame or reopen the render thread failed (picked up by `Drain`). */
  Status renderFailure_ = Status::Ok();
  /** The decoder the render thread opened, for the pump thread to take. */
  std::shared_ptr<DecoderBackend> published_;
  bool publishedInOrder_ = true;
  /** E5: the composition the render thread built (the pump thread takes a copy in `Drain`). */
  std::shared_ptr<const compose::Composition> publishedComp_;
  /** The update in progress changed the frames: `Drain` hands no frame of the old ones on. */
  bool recomposeChangedTiming_ = false;
  std::vector<Event> events_;
  std::atomic<uint64_t> renderGen_{0};
  CompositorReadouts readouts_;
  std::deque<double> gpuMs_;
  std::deque<double> renderMs_;
  std::deque<double> bindMs_;
  /** Frames the presenter could not take (iOS in the background). */
  int64_t droppedRender_ = 0;
  int64_t lastPtsUs_ = 0;
  int64_t lastOutPtsUs_ = 0;
  int64_t lastIndex_ = -1;
  bool havePresented_ = false;

  // Render-thread state (no lock: only that thread touches it).
  std::thread thread_;
  std::unique_ptr<compose::GpuExportPlatform> platform_;
  std::unique_ptr<compose::Renderer> renderer_;
  /** After `renderer_`: destroyed first, it releases its textures into the device. */
  std::unique_ptr<compose::text::TextStage> texts_;
  std::unique_ptr<PreviewPresenter> presenter_;
  /** The presenter's `PresentsAtTime`, read by the pump thread. */
  std::atomic<bool> presentsAtTime_{false};
  compose::GpuSourceDecoder source_;
  codec::Lease lease_;
  codec::Decision decision_;
  compose::TargetTexture canvas_;
  // The last frame went to the view in one pass (`Renderer::DirectToView`):
  // the canvas does not hold it. A capture renders it from this scene and the
  // frame: the still latched image (the binding without its lease), or the
  // pixel buffer's planes (the binding with its lease, until the next frame).
  bool canvasStale_ = false;
  compose::Scene directScene_;
  compose::FrameBinding directBinding_;
  std::unique_ptr<compose::InFlightFrames> inflight_;
  /**
   * E24: the further video sources (layers, segments of other files). Render
   * thread: decoders and bindings; pump thread (`mu_`): their decode-aheads.
   */
  LayerSources layers_;
  /** The generation the layers' bindings belong to (render thread). */
  uint64_t boundGen_ = 0;
  /** The composition the render thread built last (layers are opened again from it). */
  std::shared_ptr<const PreviewCompositionSpec> renderSpec_;
  struct CompositionHolder;
  std::unique_ptr<CompositionHolder> comp_;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
