#pragma once

#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

#include "VideoTypes.h"
#include "core/ColorConvert.h"
#include "core/FrameLease.h"
#include "core/FrameSlab.h"

namespace sherpa_onnx {
namespace video {

/**
 * A cached frame: its presentation index and its timeline pts. In a live
 * buffer a late B-frame moves the frames after it one index up, so the index
 * alone could name another frame than the one stored under it; with the pts
 * a stale entry is never hit (it ages out), and `frameIndex` of a hit is the
 * frame's index now.
 */
struct CacheKey {
  int64_t presentationIndex = -1;
  int64_t ptsUs = 0;  // the timeline's pts of the frame
  int maxSideBucket = 0;
  VideoPixelFormat format = VideoPixelFormat::Nv12;
  bool applyTransform = true;
  bool packed = false;

  bool operator==(const CacheKey& o) const {
    return presentationIndex == o.presentationIndex && ptsUs == o.ptsUs &&
           maxSideBucket == o.maxSideBucket && format == o.format &&
           applyTransform == o.applyTransform && packed == o.packed;
  }
};

struct CacheKeyHash {
  size_t operator()(const CacheKey& k) const {
    size_t h = std::hash<int64_t>{}(k.presentationIndex);
    h ^= std::hash<int64_t>{}(k.ptsUs) + 0x9e3779b9 + (h << 6) + (h >> 2);
    h ^= std::hash<int>{}(k.maxSideBucket) + 0x9e3779b9 + (h << 6) + (h >> 2);
    h ^= std::hash<int>{}(static_cast<int>(k.format)) + 0x9e3779b9 + (h << 6) +
         (h >> 2);
    return h;
  }
};

class DecodedFrameCache : public std::enable_shared_from_this<DecodedFrameCache> {
 public:
  DecodedFrameCache();
  ~DecodedFrameCache();

  void SetCacheDir(const std::string& dir, const std::string& slabKey = {});
  void SetRamThreshold(int64_t bytes);

  Result<VideoFrameLease> Lookup(const CacheKey& key);
  bool Contains(const CacheKey& key) const;
  /** `encoding`: matrix and range of `src` as the decoder delivered it. */
  Status InsertNv12(const CacheKey& key, const Nv12View& src, int64_t ptsUs,
                    const YuvEncoding& encoding);
  /** Stores `view.encoding` with the frame (see VideoFrameView::encoding). */
  Status InsertView(const CacheKey& key, const VideoFrameView& view,
                    int64_t ptsUs);

  Result<VideoFrameLease> Pin(const CacheKey& key);
  /**
   * Drops `key` from the cache: now if no lease holds it, else when its last
   * lease is released. For frames a forward-only reader will not ask again.
   */
  void Discard(const CacheKey& key);
  void ShrinkToPinned();
  void ClearUnpinned();
  int64_t residentBytes() const;
  int cachedCount() const;
  int decodeInserts() const { return decodeInserts_; }

  FrameSlab& slab() { return slab_; }
  void UnpinSlot(int slot, int64_t bytes);

 private:
  struct Entry {
    CacheKey key;
    int slot = -1;
    int64_t ptsUs = 0;
    int64_t bytes = 0;
    YuvEncoding encoding;
    int pins = 0;
    /** Erase when the last lease is released (see Discard). */
    bool discard = false;
    std::list<CacheKey>::iterator lruIt;
  };
  using EntryMap = std::unordered_map<CacheKey, Entry, CacheKeyHash>;

  bool EvictOneUnlocked();
  /** Releases the entry's budget and frees exactly its slab slot. */
  void EraseUnlocked(EntryMap::iterator it);
  Result<VideoFrameLease> MakeLeaseUnlocked(const CacheKey& key);

  mutable std::mutex mu_;
  FrameSlab slab_;
  EntryMap map_;
  std::list<CacheKey> lru_;
  int decodeInserts_ = 0;
};

}  // namespace video
}  // namespace sherpa_onnx
