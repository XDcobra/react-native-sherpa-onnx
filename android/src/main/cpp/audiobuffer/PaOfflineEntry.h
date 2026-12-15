#pragma once

/**
 * PaOfflineEntry + PaMmapRegion — shared AudioBuffer offline SoT.
 * Lifted from ios/audio/bridge/SherpaOnnx+PipelineAudio.mm
 */

#include "PaFileIdentity.h"
#include "../common/SoReleaseNoThrow.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#ifdef __OBJC__
#import <Foundation/Foundation.h>
#endif

struct PaMmapRegion {
  void *addr = MAP_FAILED;
  size_t length = 0;
  size_t dataOffsetBytes = 0;
  bool deleteOnRelease = true;
  std::string filePath;
  /**
   * Identity, size and mtime of the file when it was mapped. A file mapped without being
   * owned (deleteOnRelease false: a caller's spool) is registered in pa_adopted_files until
   * the region is released.
   */
  PaFileStamp stamp;
  bool tracked = false;

  PaMmapRegion() = default;
  PaMmapRegion(const PaMmapRegion &) = delete;
  PaMmapRegion &operator=(const PaMmapRegion &) = delete;
  PaMmapRegion(PaMmapRegion &&o) noexcept
      : addr(o.addr), length(o.length), dataOffsetBytes(o.dataOffsetBytes),
        deleteOnRelease(o.deleteOnRelease), filePath(std::move(o.filePath)), stamp(o.stamp),
        tracked(o.tracked) {
    o.addr = MAP_FAILED;
    o.length = 0;
    o.dataOffsetBytes = 0;
    o.tracked = false;
  }
  PaMmapRegion &operator=(PaMmapRegion &&o) noexcept {
    if (this != &o) {
      sherpaonnx::SoReleaseNoThrow([this] { release(); });
      addr = o.addr;
      length = o.length;
      dataOffsetBytes = o.dataOffsetBytes;
      deleteOnRelease = o.deleteOnRelease;
      filePath = std::move(o.filePath);
      stamp = o.stamp;
      tracked = o.tracked;
      o.addr = MAP_FAILED;
      o.length = 0;
      o.dataOffsetBytes = 0;
      o.tracked = false;
    }
    return *this;
  }
  ~PaMmapRegion() { sherpaonnx::SoReleaseNoThrow([this] { release(); }); }

  bool isValid() const { return addr != MAP_FAILED && addr != nullptr && length > dataOffsetBytes; }
  const float *floatPtr() const {
    if (!isValid()) return nullptr;
    const uint8_t *base = reinterpret_cast<const uint8_t *>(addr);
    return reinterpret_cast<const float *>(base + dataOffsetBytes);
  }
  int numSamples() const {
    return isValid() ? (int)((length - dataOffsetBytes) / sizeof(float)) : 0;
  }

  void release() {
    if (isValid()) {
      munmap(addr, length);
      addr = MAP_FAILED;
      length = 0;
    }
    if (tracked) {
      pa_adopted_files::remove(stamp);
      tracked = false;
    }
    if (deleteOnRelease && !filePath.empty()) {
      unlink(filePath.c_str());
    }
    filePath.clear();
  }

  /**
   * True when the file this region maps without owning it was changed in place from outside:
   * the path still names the same inode and its size or mtime moved. A file that is gone,
   * moved or replaced by another inode is not a change: the mapping keeps the old inode.
   * Files the SDK owns (deleteOnRelease) are not checked.
   */
  bool sourceModified() const {
    if (!tracked || deleteOnRelease || filePath.empty()) return false;
    struct stat st {};
    if (::stat(filePath.c_str(), &st) != 0) return false;
    const PaFileStamp now = PaFileStamp::fromStat(st);
    if (!now.sameInode(stamp)) return false;
    return !now.sameContentStamp(stamp);
  }

  static std::unique_ptr<PaMmapRegion> mapFile(const std::string &path,
                                               size_t dataOffsetBytes = 0,
                                               bool deleteOnRelease = true) {
    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) return nullptr;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= (off_t)dataOffsetBytes) {
      close(fd);
      return nullptr;
    }
    void *mapped = mmap(nullptr, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (mapped == MAP_FAILED) return nullptr;
    auto region = std::make_unique<PaMmapRegion>();
    region->addr = mapped;
    region->length = (size_t)st.st_size;
    region->dataOffsetBytes = dataOffsetBytes;
    region->deleteOnRelease = deleteOnRelease;
    region->filePath = path;
    region->stamp = PaFileStamp::fromStat(st);
    if (!deleteOnRelease) {
      // Compare later like with like: stamp from the path, as sourceModified() does (see
      // PaFileIdentity.h). The registry keeps the mapped inode's own identity.
      struct stat byPath {};
      if (::stat(path.c_str(), &byPath) == 0 &&
          static_cast<uint64_t>(byPath.st_ino) == region->stamp.ino &&
          static_cast<uint64_t>(byPath.st_dev) == region->stamp.dev) {
        region->stamp = PaFileStamp::fromStat(byPath);
      }
      pa_adopted_files::add(region->stamp);
      region->tracked = true;
    }
    return region;
  }

  static std::unique_ptr<PaMmapRegion> createFromSamples(const float *samples,
                                                         size_t count,
                                                         const std::string &tempDir,
                                                         const std::string &bufferId) {
    std::string path = tempDir + "/pa_off_" + bufferId + ".f32";
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return nullptr;
    size_t bytes = count * sizeof(float);
    const uint8_t *src = reinterpret_cast<const uint8_t *>(samples);
    size_t remaining = bytes;
    // Chunked writes: one huge write() can be refused or cut short on some platforms.
    constexpr size_t kWriteChunkBytes = 8u * 1024u * 1024u;
    while (remaining > 0) {
      ssize_t n = write(fd, src, std::min(remaining, kWriteChunkBytes));
      if (n < 0) {
        if (errno == EINTR) continue;
        close(fd);
        unlink(path.c_str());
        return nullptr;
      }
      if (n == 0) {
        close(fd);
        unlink(path.c_str());
        return nullptr;
      }
      src += n;
      remaining -= (size_t)n;
    }
    close(fd);
    auto region = mapFile(path);
    if (!region) unlink(path.c_str());  // never leave a file nothing owns
    return region;
  }
};

struct PaOfflineEntry {
  std::string bufferId;
  int sampleRate = 0;
  int channelCount = 0;
  std::vector<float> samples;
  std::unique_ptr<PaMmapRegion> mmapRegion;

  bool isMmapBacked() const { return mmapRegion && mmapRegion->isValid(); }
  std::string storageKind() const { return isMmapBacked() ? "mmap" : "ram"; }
  int numSamples() const {
    return isMmapBacked() ? mmapRegion->numSamples() : (int)samples.size();
  }
  /** Length in microseconds, from the frames. Samples are interleaved: a stereo buffer holds two per frame. */
  int64_t durationUs() const {
    return sampleRate > 0
               ? static_cast<int64_t>(numSamples()) / std::max(channelCount, 1) * int64_t{1000000} /
                     sampleRate
               : 0;
  }
  const float *floatPtr() const {
    if (isMmapBacked()) return mmapRegion->floatPtr();
    return samples.empty() ? nullptr : samples.data();
  }
  /** The caller's file this buffer maps was changed in place (see PaMmapRegion::sourceModified). */
  bool sourceModified() const { return mmapRegion && mmapRegion->sourceModified(); }

#ifdef __OBJC__
  NSDictionary *toDict() const {
    return @{
      @"bufferId" : [NSString stringWithUTF8String:bufferId.c_str()],
      @"kind" : @"offlinePcmBuffer",
      @"state" : @"immutable",
      @"sampleRate" : @(sampleRate),
      @"channelCount" : @(channelCount),
      @"numSamples" : @(numSamples()),
      @"durationUs" : @((double)durationUs()),
      @"storageKind" : [NSString stringWithUTF8String:storageKind().c_str()]
    };
  }
#endif

  std::vector<float> readAllSamples() const {
    if (!isMmapBacked()) return samples;
    const float *ptr = mmapRegion->floatPtr();
    int n = mmapRegion->numSamples();
    return std::vector<float>(ptr, ptr + n);
  }

  std::vector<float> readSlice(int startSample, int count) const {
    int total = numSamples();
    int safeStart = std::max(0, startSample);
    if (safeStart >= total) return {};
    int actualCount = std::min(count, total - safeStart);
    const float *base = floatPtr();
    if (!base) return {};
    return std::vector<float>(base + safeStart, base + safeStart + actualCount);
  }

  void release() {
    if (mmapRegion) {
      mmapRegion->release();
      mmapRegion.reset();
    }
    samples.clear();
    samples.shrink_to_fit();
  }
};
