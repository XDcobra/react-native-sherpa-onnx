#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "compose/GpuDecodeSession.h"
#include "core/PacketSource.h"
#include "core/Timeline.h"
#include "decode/DecoderBackend.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * Decode-ahead for one source of a GPU job (G5). A thread of its own runs a
 * `GpuDecodeSession` over a known sequence of presentation indices (the
 * export's source frames in output order: segments in any order, repeats,
 * seeks between them) and keeps up to `depth` decoded frames ready, unbound.
 * The export thread takes them in order and binds them itself: a SurfaceTexture
 * latch and a plane upload need the device's thread, so this thread never
 * touches the GPU or the binder; it only feeds packets and collects frames.
 *
 * A frame still holds its decoder buffer (an unrendered MediaCodec output
 * buffer, a `CVPixelBuffer`, CPU planes) until the export thread binds or drops
 * it, so a decoder needs `depth` buffers beyond its own pipeline.
 *
 * A decode error stops the thread at that position. The frames before it are
 * still handed out; `Take` then returns the error with `failedAt()` set, so the
 * caller can fall back to another decoder from there.
 */
class DecodeAhead {
 public:
  struct Options {
    /** Frames kept ready (2-3: one being bound, one or two waiting). */
    size_t depth = 3;
    /** Bound on one decoder wait inside the session (tries x 20 ms). */
    int maxWaits = 150;
    /**
     * Set by the owner of a job that can be cancelled (an export): the thread
     * stops waiting for the decoder and `Take` returns `VIDEO_CANCELLED` within
     * a few milliseconds, not after the decoder's wait (seconds) ran out.
     */
    const std::atomic<bool>* cancel = nullptr;
  };

  /** `decoder` is configured for the source's track; the session does not configure it again. */
  DecodeAhead(PacketSource* source, const Timeline* timeline,
              std::shared_ptr<DecoderBackend> decoder, std::vector<int64_t> sequence,
              size_t start = 0);
  DecodeAhead(PacketSource* source, const Timeline* timeline,
              std::shared_ptr<DecoderBackend> decoder, std::vector<int64_t> sequence,
              size_t start, Options options);
  ~DecodeAhead();
  DecodeAhead(const DecodeAhead&) = delete;
  DecodeAhead& operator=(const DecodeAhead&) = delete;

  /** Starts the thread at `sequence[start]`. */
  void Start();
  /**
   * The next frame of the sequence (its presentation index in `*pres`). Waits
   * up to `timeoutUs` for it. Fails with the decoder's error once the thread
   * stopped on one (`failedAt()` is that position), `VIDEO_CANCELLED` after
   * `Stop` or when `Options::cancel` is set, `VIDEO_DECODE_FAILED` on a timeout.
   */
  Status Take(int64_t* pres, DecodedRawFrame* out, int64_t timeoutUs);
  /**
   * The export thread bound (or dropped) the frame it took last. A seek
   * (decoder flush) waits until every frame handed out was bound: a flush
   * takes back the decoder's output buffers, which would make those frames
   * stale (a MediaCodec buffer not yet rendered into its SurfaceTexture).
   */
  void Bound();
  /** Stops the thread and drops the frames it held (their buffers go back). */
  void Stop();

  /** Position in the sequence of the next `Take`. */
  size_t position() const;
  /** Position the decoder failed at, or -1. */
  int64_t failedAt() const;
  /** Most frames that were ready at once (tests, stats). */
  size_t maxReady() const;
  /** Takes that had to wait for the decoder (it was behind the GPU / encoder). */
  int64_t starved() const;
  int seeks() const;
  /** Frames the decoder produced (bound or dropped behind a target). */
  int64_t decoded() const;
  /** Seeks that waited for the export thread to bind what came before. */
  int64_t seekWaits() const;

 private:
  struct Ready {
    int64_t pres = -1;
    DecodedRawFrame frame;
  };
  void Run();

  PacketSource* source_;
  const Timeline* timeline_;
  std::shared_ptr<DecoderBackend> decoder_;
  std::vector<int64_t> sequence_;
  size_t start_;
  Options options_;

  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Ready> ready_;
  size_t produced_ = 0;  // sequence positions decoded (from start_)
  size_t taken_ = 0;     // positions handed out (from start_)
  size_t bound_ = 0;     // positions the export thread bound (from start_)
  bool stop_ = false;
  /** `stop_` for the session, which waits on the decoder without `mu_`. */
  std::atomic<bool> stopping_{false};
  bool finished_ = false;
  Status error_;
  int64_t failedAt_ = -1;
  size_t maxReady_ = 0;
  int64_t starved_ = 0;
  int seeks_ = 0;
  int64_t decoded_ = 0;
  int64_t seekWaits_ = 0;
  std::thread thread_;
};

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
