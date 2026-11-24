#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "compose/FrameLifetime.h"
#include "compose/Renderer.h"
#include "compose/Scene.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * Where the compositor's output frames go (G4): an encoder input. One sink per
 * input kind, all behind this interface:
 *  - `ReadbackSink`: `to_output` planes read back through a ring of PBOs
 *    (GLES) or blits (Metal) into NV12 buffers (`EncoderInput::Buffers`: the
 *    bundled libvpx encoder, MediaCodec on API 24-25);
 *  - `SurfaceEncodeSink` (Android): `to_output` RGBA into the encoder's input
 *    Surface, presented with its timestamp;
 *  - `PixelBufferSink` (Apple): both planes into a VideoToolbox pool buffer,
 *    handed to the session once the GPU finished it.
 *
 * A sink has `depth()` slots. A frame takes one when it is recorded and gives
 * it back when the encoder took it. Frames reach the encoder in the order they
 * were recorded, and never before their submission's fence completed.
 */
class OutputSink {
 public:
  virtual ~OutputSink() = default;
  /** Frames that can be between `Record` and the encoder at once. */
  virtual int depth() const = 0;
  /** Frames recorded and not yet handed to the encoder. */
  virtual int inFlight() const = 0;
  /**
   * Records `to_output` of `canvas` for the frame shown at `ptsUs` into a free
   * slot (`inFlight() < depth()`; `VIDEO_INVALID_STATE` otherwise).
   */
  virtual Status Record(Renderer& renderer, const TargetTexture& canvas, int64_t ptsUs) = 0;
  /** The submission holding the frame recorded last was made; its fence. */
  virtual Status Submitted(FenceValue fence, std::vector<EncodedPacket>* out) = 0;
  /**
   * Hands frames whose fence completed to the encoder, oldest first, and
   * collects the encoder's output. With `waitUs` > 0 it waits up to that long
   * for the oldest frame's fence (a full sink); with 0 it never waits.
   */
  virtual Status Pump(int64_t waitUs, std::vector<EncodedPacket>* out) = 0;
  /** Every frame to the encoder, then the encoder's end of stream (`Flush`). */
  virtual Status Finish(std::vector<EncodedPacket>* out) = 0;
  /** Time spent handing frames to the encoder on the caller's thread (a window swap), ms. */
  virtual double presentMs() const { return 0; }
};

struct PipelineOptions {
  /**
   * Wait for every frame to reach the encoder before the next one is rendered
   * (G0's serial spike; the throughput baseline). Off: up to the sink's depth
   * of frames overlap, so the decoder works on N + 1 and the GPU on N while
   * the encoder takes N - 1.
   */
  bool serial = false;
  /** Longest wait for a free slot or a fence before the frame fails. */
  int64_t stallUs = 5'000'000;
};

struct PipelineStats {
  int frames = 0;
  /** Waits for a free sink slot (the encoder was behind). */
  int slotWaits = 0;
  double renderMs = 0;
  /** Parts of `renderMs`: the scene, `to_output` into the sink, the submission. */
  double sceneMs = 0;
  double recordMs = 0;
  double submitMs = 0;
  double waitMs = 0;
  int maxInFlight = 0;
};

/**
 * One job's frames from scene to encoder (G4: the mechanism; the export loop
 * moves onto it in G5). Per frame `Push`:
 *  1. waits only while the sink has no free slot (the oldest frame's fence or
 *     the encoder's back-pressure);
 *  2. renders the scene into the canvas and records `to_output` into the sink;
 *  3. submits, hands the frame's decoder leases to `InFlightFrames` with the
 *     fence (released once the GPU is done: a SurfaceTexture can latch the
 *     next frame only then) and tells the sink;
 *  4. pumps what completed meanwhile, without waiting.
 * One canvas is enough: the GPU runs the submissions in order, so the next
 * frame's canvas pass follows this frame's `to_output`.
 */
class EncodePipeline {
 public:
  EncodePipeline(Renderer* renderer, OutputSink* sink, PipelineOptions options = {});
  ~EncodePipeline();
  EncodePipeline(const EncodePipeline&) = delete;
  EncodePipeline& operator=(const EncodePipeline&) = delete;

  /** Creates the canvas (the output size and the canvas format). */
  Status Begin(int width, int height, TextureFormat canvasFormat);
  /**
   * One output frame. `leases` keep the decoded frames the scene shows alive
   * until the GPU finished reading them.
   */
  Status Push(const Scene& scene, const FrameLookup& frames,
              std::vector<std::shared_ptr<void>> leases, int64_t ptsUs,
              std::vector<EncodedPacket>* out);
  /** Never waits: releases finished leases and pumps the sink. */
  Status Poll(std::vector<EncodedPacket>* out);
  /**
   * Waits until the GPU finished every frame pushed so far and releases their
   * leases (E24: before a source's decoder closes), then pumps the sink.
   */
  Status WaitIdle(std::vector<EncodedPacket>* out);
  /** Every frame to the encoder and its end of stream; releases every lease. */
  Status Finish(std::vector<EncodedPacket>* out);

  size_t heldLeases() const { return held_.held(); }
  const PipelineStats& stats() const { return stats_; }
  const TargetTexture& canvas() const { return canvas_; }

 private:
  Status WaitForSlot(std::vector<EncodedPacket>* out);

  Renderer* renderer_;
  OutputSink* sink_;
  PipelineOptions options_;
  TargetTexture canvas_;
  InFlightFrames held_;
  PipelineStats stats_;
};

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
