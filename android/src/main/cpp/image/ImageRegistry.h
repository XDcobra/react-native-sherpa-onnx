#pragma once

#include "ImageFileLazyBackend.h"
#include "ImageMmapThreshold.h"
#include "ImageTypes.h"
#include "decode/ImageDecoder.h"
#include "live/LiveImageEntry.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace sherpa_onnx {

namespace pdf {
class PdfLazyBackend;
}  // namespace pdf

namespace image {

/**
 * Offline ImageBuffer registry (C++ source of truth).
 * Buffer ids: img_off_<uuid>. Per-frame backing: RAM or mmap (.rgb8 temp file).
 * Lazy-lru PDF / file buffers: placeholder slots + retained backend; at most
 * hotFrames hold decoded RGB. File create (CreateFromFiles / Bytes) is lazy.
 */
class ImageRegistry {
 public:
  using ProgressFn = std::function<void(int done, int total, const std::string& phase)>;
  using CancelFn = std::function<bool()>;

  static ImageRegistry& Instance();

  /** Configure mmap threshold inputs (call once from platform init). */
  void ConfigureThreshold(ImageThresholdPlatform platform, uint64_t totalRamBytes);

  /** Cache directory for mmap temp files (required before FileOrigin mmap). */
  void SetCacheDir(const std::string& cacheDir);

  std::string CreateEmpty();

  struct CreateResult {
    bool ok = false;
    std::string bufferId;
    std::string errorCode;
    std::string errorMessage;
    ImageBufferInfo info;
  };

  CreateResult CreateLive(const LiveImageOptions& opts);
  LiveImageEntry::Status AppendLiveCompressed(const std::string& bufferId,
                                              std::vector<uint8_t> bytes);
  LiveImageEntry::Status FinishLive(const std::string& bufferId);

  /**
   * Index files into a lazy buffer (no RGB until EnsureFrame / GetFrameRgbPtr).
   * pathOrigin=FileOrigin for threshold. On cancel: no buffer registered.
   */
  CreateResult CreateFromFiles(const std::vector<std::string>& paths,
                               const DecodeOptions& opts,
                               ProgressFn progress = {},
                               CancelFn cancel = {});

  CreateResult CreateFromBytesList(const std::vector<std::vector<uint8_t>>& blobs,
                                   const DecodeOptions& opts,
                                   ImageThresholdPathType pathType,
                                   ProgressFn progress = {},
                                   CancelFn cancel = {});

  /** Adopt a pre-decoded RGB8 frame (e.g. HEIC platform path) into a new or existing buffer. */
  bool AppendRgbFrame(const std::string& bufferId, RgbFrame frame,
                      ImageThresholdPathType pathType = ImageThresholdPathType::HeapOrigin);

  CreateResult CreateFromRgbFrames(std::vector<RgbFrame> frames,
                                   ImageThresholdPathType pathType);

  /**
   * Create a lazy-lru PDF buffer: frameCount placeholders (cold), retain session.
   * pages_1based empty = all document pages. hotFrames clamped to 1..32.
   */
  CreateResult CreateLazyPdfSlots(
      std::unique_ptr<pdf::PdfLazyBackend> backend,
      const std::vector<int>& pages_1based,
      int hotFrames);

  /** Per-frame metadata of a lazy buffer created from a backend. */
  struct LazyFrameMeta {
    int sectionIndex = -1;
    std::string href;
    int pageNumber = 0;
  };

  /**
   * Lazy-lru buffer over an encoded-image backend (paths, bytes or loaders,
   * e.g. archive entries): one cold slot per backend slot, with `meta[i]` and
   * the backend's expected sizes. hotFrames clamped to 1..32.
   */
  CreateResult CreateLazyFromBackend(std::shared_ptr<ImageFileLazyBackend> backend,
                                     const std::vector<LazyFrameMeta>& meta,
                                     ImageThresholdPathType pathType, int hotFrames);

  struct EnsureResult {
    bool ok = false;
    std::string errorCode;
    std::string errorMessage;
    ImageFrameInfo info;
  };

  /**
   * Ensure frame RGB is resident (rasterize if cold lazy slot).
   * Updates LRU; may evict coldest hot frame; schedules ±1 prefetch.
   * No-op success for already-hot / non-lazy frames (returns frame info).
   */
  EnsureResult EnsureFrame(const std::string& bufferId, int frameIndex);
  /** EnsureFrame without scheduling neighbour prefetch (used by the prefetcher). */
  EnsureResult EnsureFrameNoPrefetch(const std::string& bufferId, int frameIndex);

  /** Drop RGB for a hot frame; keep pageNumber/dpi metadata. */
  bool EvictFrame(const std::string& bufferId, int frameIndex);

  bool GetInfo(const std::string& bufferId, ImageBufferInfo& out) const;
  bool GetFrameInfo(const std::string& bufferId, int frameIndex,
                    ImageFrameInfo& out) const;

  /**
   * Zero-copy RGB pointer (mmap or RAM). Valid only until the frame is
   * evicted, upgraded to mmap or released — prefer PinFrame for anything that
   * reads while other threads use the buffer. On cold lazy frames: sync
   * EnsureFrame first.
   */
  const uint8_t* GetFrameRgbPtr(const std::string& bufferId, int frameIndex,
                                int* outWidth, int* outHeight);

  /**
   * Zero-copy RGB that stays valid while the pin lives. A pinned frame is not
   * evicted, not moved to mmap, and not freed by Release (the buffer's memory
   * is kept until the last pin goes away). Cold lazy frames are ensured first.
   * Live buffers return an unpinned pointer (their ring has its own rules).
   */
  class FramePin {
   public:
    FramePin() = default;
    FramePin(const FramePin&) = delete;
    FramePin& operator=(const FramePin&) = delete;
    FramePin(FramePin&& other) noexcept;
    FramePin& operator=(FramePin&& other) noexcept;
    ~FramePin();

    const uint8_t* data() const { return data_; }
    int width() const { return width_; }
    int height() const { return height_; }
    explicit operator bool() const { return data_ != nullptr; }
    void reset();

   private:
    friend class ImageRegistry;
    std::string bufferId_;
    int frameIndex_ = -1;  // -1: nothing to unpin
    const uint8_t* data_ = nullptr;
    int width_ = 0;
    int height_ = 0;
  };

  FramePin PinFrame(const std::string& bufferId, int frameIndex);

  /** Host-test helper: pins currently held on a frame (released buffers included). */
  int FramePinCount(const std::string& bufferId, int frameIndex) const;

  bool Release(const std::string& bufferId);

  /** Startup orphan sweep: prefix img_off_, suffix .rgb8, older than maxAgeMs. */
  int SweepOrphanedTempFiles(int64_t maxAgeMs = 3'600'000);

  /** Re-evaluate threshold after appends (post-adopt upgrade). */
  void MaybeUpgradeToMmap(const std::string& bufferId, ImageThresholdPathType pathType);

  /** Host-test helper: file-lazy DecodeFrame call count, or -1 if not file-lazy. */
  int FileLazyDecodeCount(const std::string& bufferId) const;

  /** Host-test helper: live decoder count, or -1 if not a live buffer. */
  int LiveDecodeCount(const std::string& bufferId) const;

  /**
   * Host-test helper: number of hot (decoded) frames, counted under one lock,
   * or -1 if not a lazy buffer. A per-frame scan of GetFrameInfo is not
   * atomic against the neighbour prefetch that loads and evicts concurrently.
   */
  int HotFrameCount(const std::string& bufferId) const;

 private:
  ImageRegistry() = default;

  struct MmapFrame {
    std::string path;
    void* addr = nullptr;  // MAP_FAILED / nullptr when unmapped
    size_t length = 0;
    int width = 0;
    int height = 0;

    bool valid() const;
    const uint8_t* rgbPtr() const;
    void unmap();
    void unlinkFile();
  };

  struct Frame {
    int width = 0;
    int height = 0;
    // Size once decoded, known before decoding (lazy PDF page, archive image); 0 = unknown.
    int expectedWidth = 0;
    int expectedHeight = 0;
    ImageStorageKind kind = ImageStorageKind::Ram;
    std::vector<uint8_t> ram;  // empty when mmap or cold
    MmapFrame mmap;
    int pageNumber = 0;
    int dpi = 0;
    int sectionIndex = -1;
    std::string href;
    std::string sourceVideoBufferId;
    int64_t sourcePtsUs = -1;
    int64_t sourceFrameIndex = -1;
    std::string decoderProvider;
    std::string decoderTier;
    std::string decoderOrigin;
    uint64_t lruTick = 0;
    int pins = 0;  // FramePin holders; pinned RGB is never cleared or moved
  };

  struct Entry {
    std::string bufferId;
    std::vector<Frame> frames;
    ImageThresholdPathType pathType = ImageThresholdPathType::HeapOrigin;
    ImageBufferState state = ImageBufferState::Immutable;
    int hotFramesLimit = 0;
    uint64_t lruClock = 0;
    uint64_t generation = 0;
    std::shared_ptr<pdf::PdfLazyBackend> pdfLazy;
    std::shared_ptr<ImageFileLazyBackend> fileLazy;

    Entry();
    ~Entry();
    Entry(Entry&&) noexcept;
    Entry& operator=(Entry&&) noexcept;
    Entry(const Entry&) = delete;
    Entry& operator=(const Entry&) = delete;

    int64_t totalBytes() const;
    ImageStorageKind storageKind() const;
    int hotCount() const;
    bool isHot(size_t index) const;
  };

  mutable std::mutex mu_;
  std::unordered_map<std::string, Entry> entries_;
  // Released buffers that still had pinned frames; freed on the last unpin.
  std::unordered_map<std::string, Entry> released_;
  std::unordered_map<std::string, std::shared_ptr<LiveImageEntry>> liveEntries_;
  std::string cacheDir_;
  ImageThresholdPlatform platform_ = ImageThresholdPlatform::Android;
  ImageRamClass ramClass_ = ImageRamClass::Mid;
  bool thresholdConfigured_ = false;

  std::string NewBufferId();
  std::string NewLiveBufferId();
  int64_t ThresholdFor(ImageThresholdPathType pathType) const;
  bool WriteFrameToMmap(Frame& frame, const std::string& bufferId, int frameIndex);
  bool UpgradeEntryLocked(Entry& entry);
  CreateResult FinishCreateLocked(Entry entry);
  void ClearFrameRgbLocked(Frame& frame);
  void TouchLruLocked(Entry& entry, int frameIndex);
  void EvictUntilUnderLimitLocked(Entry& entry);
  void FillFrameInfoLocked(const Frame& f, int frameIndex, ImageFrameInfo& out) const;
  void Unpin(const std::string& bufferId, int frameIndex);
  void ScheduleNeighborPrefetch(const std::string& bufferId, int frameIndex,
                                uint64_t generation, int frameCount);
  void PrefetchWorkerLoop();
  EnsureResult EnsureFrameImpl(const std::string& bufferId, int frameIndex,
                               bool prefetchNeighbours, FramePin* pinOut = nullptr);
  /** Pins a hot frame of entries_[bufferId] (mu_ held). */
  void PinLocked(Entry& entry, int frameIndex, FramePin* pin);

  // One worker thread for neighbour prefetch; short, de-duplicated queue
  // (a scrolling reader calls EnsureFrame per row, so one thread per call
  // would pile up).
  struct PrefetchJob {
    std::string bufferId;
    int frameIndex = 0;
    uint64_t generation = 0;
  };
  std::mutex prefetchMu_;
  std::condition_variable prefetchCv_;
  std::deque<PrefetchJob> prefetchQueue_;
  bool prefetchWorkerStarted_ = false;
};

}  // namespace image
}  // namespace sherpa_onnx
