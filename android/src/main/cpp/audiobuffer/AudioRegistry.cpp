#include "AudioRegistry.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <random>
#include <sstream>
#include <sys/stat.h>

// Always weak so SegEngine.cpp can provide the strong definitions.
#if defined(__GNUC__) || defined(__clang__)
#define PA_WEAK_STUB __attribute__((weak))
#else
#define PA_WEAK_STUB
#endif

PA_WEAK_STUB void seg_engine_on_audio_append(const std::string & /*liveBufferId*/,
                                             const float * /*samples*/, size_t /*count*/,
                                             int /*sampleRate*/,
                                             int64_t /*totalSamplesWritten*/) {}
PA_WEAK_STUB void seg_engine_on_buffer_finalized(const std::string & /*bufferId*/) {}
PA_WEAK_STUB void seg_engine_on_buffer_released(const std::string & /*bufferId*/) {}

std::unordered_map<std::string, std::shared_ptr<PaOfflineEntry>> g_pa_offline;
std::unordered_map<std::string, std::shared_ptr<PaLiveEntry>> g_pa_live;
std::unordered_set<std::string> g_pa_invalidated_live_ids;
std::mutex g_pa_mutex;

namespace {

std::mutex g_pa_config_mutex;
std::string g_pa_cache_dir = "/tmp";
bool g_pa_threshold_configured = false;

enum class PaDeviceRamClass { LOW, MID, HIGH, VERY_HIGH };
enum class PaThresholdPathType { FILE_ORIGIN, HEAP_ORIGIN };

struct PaThresholdSnapshot {
  PaDeviceRamClass ramClass = PaDeviceRamClass::MID;
  long fileOriginThresholdBytes = 8L * 1024L * 1024L;
  long heapOriginThresholdBytes = 12L * 1024L * 1024L;
};

constexpr long kPaMb = 1024L * 1024L;
constexpr long kPaMinThresholdBytes = 4L * kPaMb;
constexpr long kPaMaxThresholdBytes = 32L * kPaMb;
constexpr uint64_t kPaLowRamMaxBytes = 3ULL * 1024ULL * 1024ULL * 1024ULL;
constexpr uint64_t kPaMidRamMaxBytes = 6ULL * 1024ULL * 1024ULL * 1024ULL;
constexpr uint64_t kPaHighRamMaxBytes = 12ULL * 1024ULL * 1024ULL * 1024ULL;
constexpr double kPaFileOriginBaseMb = 8.0;
constexpr double kPaHeapOriginBaseMb = 12.0;
constexpr double kPaMultiplierLow = 0.75;
constexpr double kPaMultiplierMid = 1.0;
constexpr double kPaMultiplierHigh = 1.5;
constexpr double kPaMultiplierVeryHigh = 2.0;

PaThresholdSnapshot gPaThresholdSnapshot;

PaDeviceRamClass classifyRam(uint64_t totalRamBytes) {
  if (totalRamBytes <= kPaLowRamMaxBytes) return PaDeviceRamClass::LOW;
  if (totalRamBytes <= kPaMidRamMaxBytes) return PaDeviceRamClass::MID;
  if (totalRamBytes <= kPaHighRamMaxBytes) return PaDeviceRamClass::HIGH;
  return PaDeviceRamClass::VERY_HIGH;
}

double multiplierFor(PaDeviceRamClass ramClass) {
  switch (ramClass) {
    case PaDeviceRamClass::LOW:
      return kPaMultiplierLow;
    case PaDeviceRamClass::MID:
      return kPaMultiplierMid;
    case PaDeviceRamClass::HIGH:
      return kPaMultiplierHigh;
    case PaDeviceRamClass::VERY_HIGH:
      return kPaMultiplierVeryHigh;
  }
  return kPaMultiplierMid;
}

long clampThreshold(long bytes) {
  return std::max(kPaMinThresholdBytes, std::min(kPaMaxThresholdBytes, bytes));
}

long computeThresholdBytes(PaThresholdPathType pathType) {
  switch (pathType) {
    case PaThresholdPathType::FILE_ORIGIN:
      return gPaThresholdSnapshot.fileOriginThresholdBytes;
    case PaThresholdPathType::HEAP_ORIGIN:
      return gPaThresholdSnapshot.heapOriginThresholdBytes;
  }
  return gPaThresholdSnapshot.heapOriginThresholdBytes;
}

void sweepDirByPrefix(const std::string &dir, const char *prefix, const char *suffix,
                      int maxAgeSec) {
  DIR *d = opendir(dir.c_str());
  if (!d) return;
  const auto now = std::chrono::system_clock::now();
  const auto nowSec =
      std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
  size_t prefixLen = std::strlen(prefix);
  size_t suffixLen = suffix ? std::strlen(suffix) : 0;
  while (dirent *ent = readdir(d)) {
    const char *name = ent->d_name;
    if (std::strncmp(name, prefix, prefixLen) != 0) continue;
    if (suffix) {
      size_t nlen = std::strlen(name);
      if (nlen < suffixLen || std::strcmp(name + nlen - suffixLen, suffix) != 0) continue;
    }
    std::string full = dir + "/" + name;
    struct stat st {};
    if (stat(full.c_str(), &st) != 0) continue;
    if (nowSec - (long)st.st_mtime > maxAgeSec) {
      unlink(full.c_str());
    }
  }
  closedir(d);
}

}  // namespace

namespace {
/** A buffer that maps a caller's file refuses reads once that file was changed in place. */
bool SourceModified(const std::shared_ptr<PaOfflineEntry> &entry, std::string *errorCode,
                    std::string *errorMessage) {
  if (!entry || !entry->sourceModified()) return false;
  if (errorCode) *errorCode = "AUDIO_BUFFER_SOURCE_MODIFIED";
  if (errorMessage) {
    *errorMessage =
        "The file this audio buffer maps was changed after the buffer was created";
  }
  return true;
}
}  // namespace

void pa_configure_cache_dir(const std::string &cacheDir) {
  std::lock_guard<std::mutex> lock(g_pa_config_mutex);
  if (!cacheDir.empty()) g_pa_cache_dir = cacheDir;
}

// Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (B — mmap threshold).
void pa_configure_threshold(uint64_t totalRamBytes) {
  std::lock_guard<std::mutex> lock(g_pa_config_mutex);
  PaDeviceRamClass ramClass = classifyRam(totalRamBytes);
  double multiplier = multiplierFor(ramClass);
  gPaThresholdSnapshot.ramClass = ramClass;
  gPaThresholdSnapshot.fileOriginThresholdBytes =
      clampThreshold((long)(kPaFileOriginBaseMb * multiplier * (double)kPaMb));
  gPaThresholdSnapshot.heapOriginThresholdBytes =
      clampThreshold((long)(kPaHeapOriginBaseMb * multiplier * (double)kPaMb));
  g_pa_threshold_configured = true;
}

std::string pa_temp_dir() {
  std::lock_guard<std::mutex> lock(g_pa_config_mutex);
  return g_pa_cache_dir;
}

std::string pa_generate_id(const char *prefix) {
  // Match TS dashed UUID; do not use unpadded std::hex.
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  std::uniform_int_distribution<uint64_t> dist;
  const uint64_t a = dist(rng);
  const uint64_t b = dist(rng);
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%s_%08x-%04x-%04x-%04x-%012llx", prefix,
                static_cast<unsigned>(a >> 32), static_cast<unsigned>((a >> 16) & 0xffffu),
                static_cast<unsigned>(a & 0xffffu), static_cast<unsigned>((b >> 48) & 0xffffu),
                static_cast<unsigned long long>(b & 0xffffffffffffULL));
  return std::string(buf);
}

// Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (B — mmap threshold).
std::shared_ptr<PaOfflineEntry> pa_create_entry_with_threshold(const std::string &bufferId,
                                                               int sampleRate, int channelCount,
                                                               std::vector<float> &samples) {
  if (!g_pa_threshold_configured) {
    pa_configure_threshold(6ULL * 1024ULL * 1024ULL * 1024ULL);
  }
  auto entry = std::make_shared<PaOfflineEntry>();
  entry->bufferId = bufferId;
  entry->sampleRate = sampleRate;
  entry->channelCount = channelCount;

  long rawSize = (long)samples.size() * (long)sizeof(float);
  long threshold = computeThresholdBytes(PaThresholdPathType::HEAP_ORIGIN);
  if (rawSize >= threshold) {
    auto region =
        PaMmapRegion::createFromSamples(samples.data(), samples.size(), pa_temp_dir(), bufferId);
    if (region) {
      entry->mmapRegion = std::move(region);
      return entry;
    }
  }
  entry->samples = std::move(samples);
  return entry;
}

void pa_upgradeToMmapIfNeeded(const std::string &bufferId) {
  std::shared_ptr<PaOfflineEntry> entry;
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    auto it = g_pa_offline.find(bufferId);
    if (it == g_pa_offline.end()) return;
    entry = it->second;
  }
  if (entry->isMmapBacked()) return;
  long rawSize = (long)entry->samples.size() * (long)sizeof(float);
  long threshold = computeThresholdBytes(PaThresholdPathType::HEAP_ORIGIN);
  if (rawSize < threshold) return;

  auto region = PaMmapRegion::createFromSamples(entry->samples.data(), entry->samples.size(),
                                                pa_temp_dir(), bufferId);
  if (!region) return;

  auto upgraded = std::make_shared<PaOfflineEntry>();
  upgraded->bufferId = entry->bufferId;
  upgraded->sampleRate = entry->sampleRate;
  upgraded->channelCount = entry->channelCount;
  upgraded->mmapRegion = std::move(region);

  std::lock_guard<std::mutex> lock(g_pa_mutex);
  auto it = g_pa_offline.find(bufferId);
  if (it == g_pa_offline.end() || it->second != entry || it->second->isMmapBacked()) return;
  it->second = upgraded;
}

bool pa_create_offline_from_f32_file(const std::string &f32Path, int sampleRate, int channelCount,
                                     std::string *bufferIdOut, std::string *errorCode,
                                     std::string *errorMessage) {
  if (!bufferIdOut || !errorCode || !errorMessage) return false;
  struct stat st {};
  if (stat(f32Path.c_str(), &st) != 0 || st.st_size <= 0) {
    *errorCode = "VIDEO_SPOOL_IO";
    *errorMessage = "extract f32 missing";
    return false;
  }
  int numSamples = (int)(st.st_size / (off_t)sizeof(float));
  if (numSamples <= 0) {
    *errorCode = "VIDEO_AUDIO_DECODE_FAILED";
    *errorMessage = "no samples in range";
    return false;
  }
  std::string bufferId = pa_generate_id("off");
  auto entry = std::make_shared<PaOfflineEntry>();
  entry->bufferId = bufferId;
  entry->sampleRate = sampleRate;
  entry->channelCount = channelCount;
  long threshold = computeThresholdBytes(PaThresholdPathType::FILE_ORIGIN);
  if ((long)st.st_size >= threshold) {
    auto region = PaMmapRegion::mapFile(f32Path, 0, true);
    if (!region) {
      unlink(f32Path.c_str());
      *errorCode = "VIDEO_SPOOL_IO";
      *errorMessage = "mmap extract f32";
      return false;
    }
    entry->mmapRegion = std::move(region);
  } else {
    std::vector<float> samples((size_t)numSamples);
    FILE *rf = fopen(f32Path.c_str(), "rb");
    if (!rf) {
      unlink(f32Path.c_str());
      *errorCode = "VIDEO_SPOOL_IO";
      *errorMessage = "read extract f32";
      return false;
    }
    size_t nread = fread(samples.data(), sizeof(float), (size_t)numSamples, rf);
    fclose(rf);
    unlink(f32Path.c_str());
    if (nread != (size_t)numSamples) {
      *errorCode = "VIDEO_SPOOL_IO";
      *errorMessage = "short extract f32";
      return false;
    }
    entry->samples = std::move(samples);
  }
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    g_pa_offline[bufferId] = entry;
  }
  *bufferIdOut = bufferId;
  return true;
}

void pa_sweepOrphanedTempFiles(int maxAgeSec) {
  sweepDirByPrefix(pa_temp_dir(), "pa_off_", ".f32", maxAgeSec);
}

void pa_sweepOrphanedOrchestrationFiles(int maxAgeSec) {
  // Orchestration spools live in resolveAppBaseDir('tmp'): the temp dir itself on iOS,
  // its "tmp" subfolder on Android (cacheDir/tmp). Sweep both.
  const std::string dir = pa_temp_dir();
  sweepDirByPrefix(dir, "orch_", nullptr, maxAgeSec);
  sweepDirByPrefix(dir + "/tmp", "orch_", nullptr, maxAgeSec);
}

void pa_cleanupOrphanedOrchestrationFiles(int maxAgeSec) {
  pa_sweepOrphanedOrchestrationFiles(maxAgeSec);
}

// Short g_pa_mutex hold: return shared_ptr so append/drain run outside the registry lock.
// Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #11).
std::shared_ptr<PaLiveEntry> pa_get_live_entry(const std::string &bufferId) {
  std::lock_guard<std::mutex> lock(g_pa_mutex);
  auto it = g_pa_live.find(bufferId);
  if (it == g_pa_live.end()) return nullptr;
  return it->second;
}

bool pa_is_live_invalidated(const std::string &bufferId) {
  std::lock_guard<std::mutex> lock(g_pa_mutex);
  return g_pa_invalidated_live_ids.find(bufferId) != g_pa_invalidated_live_ids.end();
}

BufFail pa_classify_live(const std::string &bufferId, std::shared_ptr<PaLiveEntry> *out) {
  std::lock_guard<std::mutex> lock(g_pa_mutex);
  auto it = g_pa_live.find(bufferId);
  if (it != g_pa_live.end()) {
    if (out) *out = it->second;
    return BufFail::None;
  }
  return g_pa_invalidated_live_ids.count(bufferId) > 0 ? BufFail::Moved : BufFail::NotFound;
}

void pa_set_live_lookup_error(BufFail fail, const std::string &bufferId, std::string *errorCode,
                              std::string *errorMessage) {
  if (fail == BufFail::Moved) {
    if (errorCode) *errorCode = kSoBufferInvalidatedCode;
    if (errorMessage) *errorMessage = so_moved_message("Live audio buffer", bufferId);
  } else {
    if (errorCode) *errorCode = "AUDIO_BUFFER_NOT_FOUND";
    if (errorMessage) *errorMessage = "Live buffer not found";
  }
}

/**
 * A refused append: the entry is looked at again, so a buffer released or moved after the
 * lookup answers its not-found / invalidated code; only a buffer still registered (finalized)
 * is AUDIO_BUFFER_NOT_RECORDING.
 */
void pa_set_refused_append_error(const std::string &bufferId, const std::exception &e,
                                        std::string *errorCode, std::string *errorMessage) {
  if (const BufFail fail = pa_classify_live(bufferId, nullptr); fail != BufFail::None) {
    pa_set_live_lookup_error(fail, bufferId, errorCode, errorMessage);
    return;
  }
  if (errorCode) *errorCode = "AUDIO_BUFFER_NOT_RECORDING";
  if (errorMessage) *errorMessage = e.what();
}

std::shared_ptr<PaOfflineEntry> pa_get_offline_entry(const std::string &bufferId) {
  std::lock_guard<std::mutex> lock(g_pa_mutex);
  auto it = g_pa_offline.find(bufferId);
  if (it == g_pa_offline.end()) return nullptr;
  return it->second;
}

bool pa_acquire_offline_sample_view(const std::string &bufferId, int startSample,
                                    int endSampleExclusive, PaOfflineSampleView *out,
                                    std::string *errorCode, std::string *errorMessage) {
  if (!out) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "out must be non-null";
    return false;
  }
  *out = PaOfflineSampleView{};

  const bool full = startSample < 0 && endSampleExclusive < 0;
  if (!full && (startSample < 0 || endSampleExclusive < 0)) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) {
      *errorMessage =
          "startSample and endSampleExclusive must both be >= 0, or both < 0 for the full buffer";
    }
    return false;
  }
  if (!full && startSample > endSampleExclusive) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "startSample must be <= endSampleExclusive";
    return false;
  }

  auto entry = pa_get_offline_entry(bufferId);
  if (!entry) {
    if (errorCode) *errorCode = "AUDIO_BUFFER_NOT_FOUND";
    if (errorMessage) *errorMessage = "Offline buffer not found";
    return false;
  }

  if (SourceModified(entry, errorCode, errorMessage)) return false;
  const int total = entry->numSamples();
  int start = 0;
  int end = total;
  if (!full) {
    start = std::min(std::max(startSample, 0), total);
    end = std::min(std::max(endSampleExclusive, 0), total);
    if (start > end) start = end;
  }
  const int count = std::max(0, end - start);
  const float *base = entry->floatPtr();
  out->entry = std::move(entry);
  out->sampleRate = out->entry->sampleRate;
  out->count = static_cast<size_t>(count);
  out->data = (count > 0 && base != nullptr) ? base + start : nullptr;
  return true;
}

bool pa_read_offline_samples(const std::string &bufferId, std::vector<float> *samples,
                             int *sampleRate) {
  if (!samples || !sampleRate) return false;
  std::shared_ptr<PaOfflineEntry> entry;
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    auto it = g_pa_offline.find(bufferId);
    if (it == g_pa_offline.end()) return false;
    entry = it->second;
  }
  if (SourceModified(entry, nullptr, nullptr)) return false;
  *sampleRate = entry->sampleRate;
  *samples = entry->readAllSamples();
  return true;
}

bool pa_create_offline_from_samples(const float *samples, size_t count, int sampleRate,
                                    int channelCount, std::string *json, std::string *errorCode,
                                    std::string *errorMessage) {
  if (!samples || count == 0 || sampleRate <= 0 || channelCount <= 0) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "Invalid audio samples or format";
    return false;
  }
  std::string bufferId = pa_generate_id("off");
  std::vector<float> owned(samples, samples + count);
  auto entry = pa_create_entry_with_threshold(bufferId, sampleRate, channelCount, owned);
  if (!entry) {
    if (errorCode) *errorCode = "AUDIO_INTERNAL_ERROR";
    if (errorMessage) *errorMessage = "Failed to create offline audio entry";
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    g_pa_offline[bufferId] = entry;
  }
  if (json) {
    *json = std::string("{\"bufferId\":\"") + bufferId +
            "\",\"kind\":\"offlinePcmBuffer\",\"state\":\"immutable\",\"sampleRate\":" +
            std::to_string(entry->sampleRate) + ",\"channelCount\":" +
            std::to_string(entry->channelCount) +
            ",\"numSamples\":" + std::to_string(entry->numSamples()) +
            ",\"durationUs\":" + std::to_string(entry->durationUs()) + "}";
  }
  return true;
}

bool pa_get_offline_samples_slice(const std::string &bufferId, int startFrame, int frameCount,
                                  std::vector<float> *out, std::string *errorCode,
                                  std::string *errorMessage) {
  if (!out) return false;
  if (startFrame < 0 || frameCount < 0) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "startFrame/frameCount must be >= 0";
    return false;
  }
  std::shared_ptr<PaOfflineEntry> entry;
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    auto it = g_pa_offline.find(bufferId);
    if (it == g_pa_offline.end()) {
      if (errorCode) *errorCode = "AUDIO_BUFFER_NOT_FOUND";
      if (errorMessage) *errorMessage = "Offline buffer not found";
      return false;
    }
    entry = it->second;
  }
  if (SourceModified(entry, errorCode, errorMessage)) return false;
  *out = entry->readSlice(startFrame, frameCount);
  return true;
}

bool pa_copy_offline_samples(const std::string &bufferId, int startSample, float *dest,
                             int maxSamples, int *outCopied, std::string *errorCode,
                             std::string *errorMessage) {
  if (outCopied) *outCopied = 0;
  if (!dest) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "dest must be non-null";
    return false;
  }
  if (startSample < 0 || maxSamples < 0) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "startSample/maxSamples must be >= 0";
    return false;
  }
  if (maxSamples == 0) {
    return true;
  }
  std::shared_ptr<PaOfflineEntry> entry;
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    auto it = g_pa_offline.find(bufferId);
    if (it == g_pa_offline.end()) {
      if (errorCode) *errorCode = "AUDIO_BUFFER_NOT_FOUND";
      if (errorMessage) *errorMessage = "Offline buffer not found";
      return false;
    }
    entry = it->second;
  }
  if (SourceModified(entry, errorCode, errorMessage)) return false;
  const int total = entry->numSamples();
  const int safeStart = startSample;
  if (safeStart >= total) {
    return true;
  }
  const int actual = std::min(maxSamples, total - safeStart);
  const float *base = entry->floatPtr();
  if (!base) {
    return true;
  }
  std::memcpy(dest, base + safeStart, static_cast<size_t>(actual) * sizeof(float));
  if (outCopied) *outCopied = actual;
  return true;
}

bool pa_copy_offline_frames(const std::string &bufferId, int64_t startFrame, float *dest,
                            int64_t destFloats, int64_t *outFrames, std::string *errorCode,
                            std::string *errorMessage) {
  if (outFrames) *outFrames = 0;
  if (!dest) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "dest must be non-null";
    return false;
  }
  if (startFrame < 0 || destFloats < 0) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "startFrame/destFloats must be >= 0";
    return false;
  }
  std::shared_ptr<PaOfflineEntry> entry;
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    auto it = g_pa_offline.find(bufferId);
    if (it == g_pa_offline.end()) {
      if (errorCode) *errorCode = "AUDIO_BUFFER_NOT_FOUND";
      if (errorMessage) *errorMessage = "Offline buffer not found";
      return false;
    }
    entry = it->second;
  }
  if (SourceModified(entry, errorCode, errorMessage)) return false;
  const int64_t ch = std::max(entry->channelCount, 1);
  const int64_t totalFrames = static_cast<int64_t>(entry->numSamples()) / ch;
  const int64_t fit = destFloats / ch;
  if (startFrame >= totalFrames || fit == 0) {
    return true;
  }
  const float *base = entry->floatPtr();
  if (!base) {
    return true;
  }
  const int64_t frames = std::min(fit, totalFrames - startFrame);
  std::memcpy(dest, base + startFrame * ch, static_cast<size_t>(frames * ch) * sizeof(float));
  if (outFrames) *outFrames = frames;
  return true;
}

bool pa_get_offline_channel_count(const std::string &bufferId, int *channelCount,
                                  std::string *errorCode, std::string *errorMessage) {
  std::lock_guard<std::mutex> lock(g_pa_mutex);
  auto it = g_pa_offline.find(bufferId);
  if (it == g_pa_offline.end()) {
    if (errorCode) *errorCode = "AUDIO_BUFFER_NOT_FOUND";
    if (errorMessage) *errorMessage = "Offline buffer not found";
    return false;
  }
  if (channelCount) *channelCount = std::max(it->second->channelCount, 1);
  return true;
}

bool pa_get_live_samples_slice(const std::string &bufferId, int startFrame, int frameCount,
                               std::vector<float> *out, std::string *errorCode,
                               std::string *errorMessage) {
  if (!out) return false;
  if (startFrame < 0 || frameCount < 0) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "startFrame/frameCount must be >= 0";
    return false;
  }
  std::shared_ptr<PaLiveEntry> live;
  if (const BufFail fail = pa_classify_live(bufferId, &live); fail != BufFail::None) {
    pa_set_live_lookup_error(fail, bufferId, errorCode, errorMessage);
    return false;
  }
  *out = live->getSamplesSlice(startFrame, frameCount);
  return true;
}

bool pa_copy_live_samples_slice(const std::string &bufferId, int startFrame, int frameCount,
                                float *dest, int maxSamples, int *outCopied,
                                std::string *errorCode, std::string *errorMessage) {
  if (outCopied) *outCopied = 0;
  if (!dest) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "dest must be non-null";
    return false;
  }
  if (startFrame < 0 || frameCount < 0 || maxSamples < 0) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "startFrame/frameCount/maxSamples must be >= 0";
    return false;
  }
  if (maxSamples == 0 || frameCount == 0) {
    return true;
  }
  std::shared_ptr<PaLiveEntry> live;
  if (const BufFail fail = pa_classify_live(bufferId, &live); fail != BufFail::None) {
    pa_set_live_lookup_error(fail, bufferId, errorCode, errorMessage);
    return false;
  }
  int n = live->copySamplesSliceInto(startFrame, frameCount, dest, maxSamples);
  if (outCopied) *outCopied = n;
  return true;
}

/**
 * Resolve live under g_pa_mutex, append under entry ringMutex (no registry lock across PCM).
 * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #11).
 */
bool pa_append_samples_to_live(const std::string &bufferId, const float *samples, size_t count,
                               int sampleRate, std::string *errorCode, std::string *errorMessage,
                               size_t *written) {
  if (written) *written = 0;
  if (!samples || count == 0 || sampleRate <= 0) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "Invalid samples or sample rate";
    return false;
  }
  std::shared_ptr<PaLiveEntry> live;
  if (const BufFail fail = pa_classify_live(bufferId, &live); fail != BufFail::None) {
    pa_set_live_lookup_error(fail, bufferId, errorCode, errorMessage);
    return false;
  }
  try {
    if (live->tryAppendSamples(samples, count, sampleRate,
                               PaLiveAppendOrigin::ingress(PaLiveIngressSource::Append), false,
                               nullptr, written) == PaLiveEntry::AppendResult::APPENDED) {
      return true;
    }
    pa_set_refused_append_error(
        bufferId, std::runtime_error("Cannot append to finalized LiveBuffer"), errorCode,
        errorMessage);
    return false;
  } catch (const std::runtime_error &e) {
    pa_set_refused_append_error(bufferId, e, errorCode, errorMessage);
    return false;
  }
}

bool pa_append_samples_to_live_waiting(const std::string &bufferId, const float *samples,
                                       size_t count, int sampleRate, PaLiveAppendOrigin origin,
                                       const std::atomic<bool> *abort, bool *cancelled,
                                       std::string *errorCode, std::string *errorMessage,
                                       size_t *written) {
  if (cancelled) *cancelled = false;
  if (written) *written = 0;
  if (!samples || count == 0 || sampleRate <= 0) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "Invalid samples or sample rate";
    return false;
  }
  std::shared_ptr<PaLiveEntry> live;
  if (const BufFail fail = pa_classify_live(bufferId, &live); fail != BufFail::None) {
    pa_set_live_lookup_error(fail, bufferId, errorCode, errorMessage);
    return false;
  }
  try {
    switch (live->tryAppendSamples(samples, count, sampleRate, origin, /*backpressure=*/true,
                                   abort, written)) {
      case PaLiveEntry::AppendResult::APPENDED:
        return true;
      case PaLiveEntry::AppendResult::CANCELLED:
        if (cancelled) *cancelled = true;
        if (errorCode) *errorCode = "AUDIO_APPEND_CANCELLED";
        if (errorMessage) *errorMessage = "The append was cancelled while it waited for room";
        return false;
      case PaLiveEntry::AppendResult::BUFFER_FINALIZED:
        break;
    }
    pa_set_refused_append_error(
        bufferId, std::runtime_error("Cannot append to finalized LiveBuffer"), errorCode,
        errorMessage);
    return false;
  } catch (const std::runtime_error &e) {
    pa_set_refused_append_error(bufferId, e, errorCode, errorMessage);
    return false;
  }
}

/**
 * Int16→f32 in stack chunks; resolve live once (no full-length float temp).
 * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #4).
 */
bool pa_append_int16_samples_to_live(const std::string &bufferId, const int16_t *samples,
                                     size_t count, int sampleRate, std::string *errorCode,
                                     std::string *errorMessage, size_t *written,
                                     PaLiveIngressSource source) {
  if (written) *written = 0;
  if (!samples || count == 0 || sampleRate <= 0) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "Invalid samples or sample rate";
    return false;
  }
  std::shared_ptr<PaLiveEntry> live;
  if (const BufFail fail = pa_classify_live(bufferId, &live); fail != BufFail::None) {
    pa_set_live_lookup_error(fail, bufferId, errorCode, errorMessage);
    return false;
  }
  constexpr size_t kChunk = 4096;
  std::array<float, kChunk> converted{};
  size_t offset = 0;
  size_t chunkWritten = 0;
  const auto origin = PaLiveAppendOrigin::ingress(source);
  try {
    if (source == PaLiveIngressSource::Mic && sampleRate != live->sampleRate) {
      if (live->tryAppendForeignInt16(samples, count, sampleRate, origin, written) ==
          PaLiveEntry::AppendResult::APPENDED) return true;
      throw std::runtime_error("Cannot append to finalized LiveBuffer");
    }
    while (offset < count) {
      const size_t n = std::min(kChunk, count - offset);
      PaLiveEntry::AppendResult result;
      if (sampleRate != live->sampleRate) {
        result = live->tryAppendForeignInt16(samples + offset, n, sampleRate, origin, &chunkWritten);
      } else {
        for (size_t i = 0; i < n; ++i) {
          converted[i] = static_cast<float>(samples[offset + i]) / 32768.0f;
        }
        result = live->tryAppendSamples(converted.data(), n, sampleRate, origin, false, nullptr,
                                        &chunkWritten);
      }
      if (result != PaLiveEntry::AppendResult::APPENDED) {
        throw std::runtime_error("Cannot append to finalized LiveBuffer");
      }
      if (written) *written += chunkWritten;
      chunkWritten = 0;
      offset += n;
    }
    return true;
  } catch (const std::runtime_error &e) {
    if (written) *written += chunkWritten;
    pa_set_refused_append_error(bufferId, e, errorCode, errorMessage);
    return false;
  }
}

#if defined(__APPLE__)
#include <Accelerate/Accelerate.h>

/**
 * vDSP_vflt16 + scale vs portable scalar convert.
 * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (D-I1).
 */
bool pa_append_int16_samples_to_live_vdsp(const std::string &bufferId, const int16_t *samples,
                                          size_t count, int sampleRate, std::string *errorCode,
                                          std::string *errorMessage) {
  if (!samples || count == 0 || sampleRate <= 0) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "Invalid samples or sample rate";
    return false;
  }
  std::shared_ptr<PaLiveEntry> live;
  if (const BufFail fail = pa_classify_live(bufferId, &live); fail != BufFail::None) {
    pa_set_live_lookup_error(fail, bufferId, errorCode, errorMessage);
    return false;
  }
  constexpr size_t kChunk = 4096;
  std::array<float, kChunk> converted{};
  const float scale = 1.0f / 32768.0f;
  size_t offset = 0;
  try {
    const auto origin = PaLiveAppendOrigin::ingress(PaLiveIngressSource::Append);
    while (offset < count) {
      const size_t n = std::min(kChunk, count - offset);
      if (sampleRate != live->sampleRate) {
        if (live->tryAppendForeignInt16(samples + offset, n, sampleRate, origin) !=
            PaLiveEntry::AppendResult::APPENDED) {
          throw std::runtime_error("Cannot append to finalized LiveBuffer");
        }
      } else {
        vDSP_vflt16(samples + offset, 1, converted.data(), 1, n);
        vDSP_vsmul(converted.data(), 1, &scale, converted.data(), 1, n);
        live->appendSamples(converted.data(), n, sampleRate, origin, false);
      }
      offset += n;
    }
    return true;
  } catch (const std::runtime_error &e) {
    pa_set_refused_append_error(bufferId, e, errorCode, errorMessage);
    return false;
  }
}
#endif

bool pa_append_offline_to_live(const std::string &liveBufferId, const std::string &offlineBufferId,
                               std::string *errorCode, std::string *errorMessage) {
  std::shared_ptr<PaLiveEntry> live;
  if (const BufFail fail = pa_classify_live(liveBufferId, &live); fail != BufFail::None) {
    pa_set_live_lookup_error(fail, liveBufferId, errorCode, errorMessage);
    return false;
  }
  auto offline = pa_get_offline_entry(offlineBufferId);
  if (!offline) {
    if (errorCode) *errorCode = "AUDIO_BUFFER_NOT_FOUND";
    if (errorMessage) *errorMessage = "Offline buffer not found";
    return false;
  }
  if (SourceModified(offline, errorCode, errorMessage)) return false;
  const float *ptr = offline->floatPtr();
  const int n = offline->numSamples();
  if (n < 0) {
    if (errorCode) *errorCode = "AUDIO_INTERNAL_ERROR";
    if (errorMessage) *errorMessage = "Invalid offline sample count";
    return false;
  }
  if (n == 0) return true;
  if (!ptr) {
    if (errorCode) *errorCode = "AUDIO_INTERNAL_ERROR";
    if (errorMessage) *errorMessage = "Offline floatPtr unavailable";
    return false;
  }
  constexpr int kChunk = 8192;
  try {
    for (int offset = 0; offset < n; offset += kChunk) {
      const int count = std::min(kChunk, n - offset);
      live->appendSamples(ptr + offset, static_cast<size_t>(count), offline->sampleRate,
                          PaLiveAppendOrigin::ingress(PaLiveIngressSource::AppendOffline), false);
    }
    return true;
  } catch (const std::runtime_error &e) {
    pa_set_refused_append_error(liveBufferId, e, errorCode, errorMessage);
    return false;
  }
}

bool pa_clone_offline(const std::string &sourceBufferId, std::string *offlineBufferIdOut,
                      std::string *errorCode, std::string *errorMessage) {
  PaOfflineSampleView view;
  std::string code;
  std::string message;
  if (!pa_acquire_offline_sample_view(sourceBufferId, -1, -1, &view, &code, &message)) {
    if (errorCode) *errorCode = code.empty() ? "AUDIO_BUFFER_NOT_FOUND" : code;
    if (errorMessage) *errorMessage = message.empty() ? "Offline buffer not found" : message;
    return false;
  }
  const float *ptr = view.data;
  const size_t n = view.count;
  if (n > 0 && !ptr) {
    if (errorCode) *errorCode = "AUDIO_INTERNAL_ERROR";
    if (errorMessage) *errorMessage = "Offline floatPtr unavailable";
    return false;
  }
  const std::shared_ptr<PaOfflineEntry> &source = view.entry;
  std::string bufferId = pa_generate_id("off");
  if (!g_pa_threshold_configured) {
    pa_configure_threshold(6ULL * 1024ULL * 1024ULL * 1024ULL);
  }
  std::shared_ptr<PaOfflineEntry> entry;
  if (n > 0 && static_cast<int64_t>(n) * static_cast<int64_t>(sizeof(float)) >=
                   static_cast<int64_t>(computeThresholdBytes(PaThresholdPathType::HEAP_ORIGIN))) {
    // A large clone is written straight from the source into its file: no heap copy of the
    // whole recording first (that doubled the footprint of the very buffers that are mapped).
    auto region = PaMmapRegion::createFromSamples(ptr, n, pa_temp_dir(), bufferId);
    if (!region) {
      // A heap copy of a buffer this large is what the file is there to avoid.
      if (errorCode) *errorCode = "AUDIO_FILE_WRITE_FAILED";
      if (errorMessage) *errorMessage = "Failed to write the cloned audio to a temporary file";
      return false;
    }
    entry = std::make_shared<PaOfflineEntry>();
    entry->bufferId = bufferId;
    entry->sampleRate = source->sampleRate;
    entry->channelCount = source->channelCount;
    entry->mmapRegion = std::move(region);
  } else {
    std::vector<float> owned;
    if (n > 0) {
      owned.assign(ptr, ptr + n);
    }
    entry = pa_create_entry_with_threshold(bufferId, source->sampleRate, source->channelCount,
                                           owned);
  }
  if (!entry) {
    if (errorCode) *errorCode = "AUDIO_INTERNAL_ERROR";
    if (errorMessage) *errorMessage = "Failed to clone offline buffer";
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    g_pa_offline[bufferId] = entry;
  }
  if (offlineBufferIdOut) *offlineBufferIdOut = bufferId;
  return true;
}

bool pa_create_offline_from_difference(const std::string &mixBufferId,
                                       const std::string &partBufferId, float gain,
                                       std::string *offlineBufferIdOut, std::string *errorCode,
                                       std::string *errorMessage) {
  auto fail = [&](const char *code, const std::string &message) {
    if (errorCode) *errorCode = code;
    if (errorMessage) *errorMessage = message;
    return false;
  };
  if (!std::isfinite(gain)) {
    return fail("AUDIO_INVALID_ARGUMENT", "gain must be a finite number");
  }
  auto mix = pa_get_offline_entry(mixBufferId);
  if (!mix) return fail("AUDIO_BUFFER_NOT_FOUND", "Offline buffer not found: " + mixBufferId);
  auto part = pa_get_offline_entry(partBufferId);
  if (!part) return fail("AUDIO_BUFFER_NOT_FOUND", "Offline buffer not found: " + partBufferId);
  if (mix->sampleRate != part->sampleRate) {
    return fail("AUDIO_SAMPLE_RATE_MISMATCH",
                "Sample rates differ: " + std::to_string(mix->sampleRate) + " Hz and " +
                    std::to_string(part->sampleRate) + " Hz");
  }
  if (mix->channelCount != part->channelCount) {
    return fail("AUDIO_CHANNEL_COUNT_MISMATCH",
                "Channel counts differ: " + std::to_string(mix->channelCount) + " and " +
                    std::to_string(part->channelCount));
  }
  for (const auto &source : {mix, part}) {
    if (source->sourceModified()) {
      return fail("AUDIO_BUFFER_SOURCE_MODIFIED",
                  "The file an audio buffer maps was changed after the buffer was created");
    }
  }
  const float *mixPtr = mix->floatPtr();
  const float *partPtr = part->floatPtr();
  const int mixCount = mix->numSamples();
  const int partCount = part->numSamples();
  if (mixCount < 0 || partCount < 0 || (mixCount > 0 && !mixPtr) ||
      (partCount > 0 && !partPtr)) {
    return fail("AUDIO_INTERNAL_ERROR", "Offline floatPtr unavailable");
  }
  // Interleaved samples line up frame by frame because the channel counts match.
  const size_t common = static_cast<size_t>(std::min(mixCount, partCount));
  std::vector<float> out(static_cast<size_t>(std::max(mixCount, partCount)));
  for (size_t i = 0; i < common; ++i) out[i] = mixPtr[i] - gain * partPtr[i];
  for (size_t i = common; i < static_cast<size_t>(mixCount); ++i) out[i] = mixPtr[i];
  for (size_t i = common; i < static_cast<size_t>(partCount); ++i) out[i] = -gain * partPtr[i];

  std::string bufferId = pa_generate_id("off");
  auto entry = pa_create_entry_with_threshold(bufferId, mix->sampleRate, mix->channelCount, out);
  if (!entry) return fail("AUDIO_INTERNAL_ERROR", "Failed to create offline buffer");
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    g_pa_offline[bufferId] = entry;
  }
  if (offlineBufferIdOut) *offlineBufferIdOut = bufferId;
  return true;
}

// The holder's looks below read `unregistered_` (set under g_pa_mutex when the id left the
// registry, never cleared) instead of looking the id up: no lock and no id hash per idle round.
// The id argument is kept for the callers that only have an id (pa_live_cursor_at_end).
int pa_live_entry_cursor_at_end(const std::shared_ptr<PaLiveEntry> &live,
                                const std::string & /*liveBufferId*/, int cursorId) {
  if (!live || cursorId < 0) return -1;
  const int state = live->cursorAtEnd(cursorId);
  // Read to the end of a finished recording is final: the id may vanish right after.
  if (state == 1) return 1;
  if (state < 0) return -1;
  return live->unregistered_ ? -1 : 0;
}

int pa_live_entry_input_state(const std::shared_ptr<PaLiveEntry> &live,
                              const std::string & /*liveBufferId*/) {
  if (!live) return -1;
  // FINISHED never reverts and the holder keeps the samples, whatever happens to the id.
  if (live->state == PaLiveEntry::FINISHED) return 1;
  if (!live->released_ && !live->unregistered_) return 0;
  // The id is gone: a finalize that came before the release (read after the flag) still
  // counts as finished.
  return live->state == PaLiveEntry::FINISHED ? 1 : -1;
}

int pa_live_entry_input_at_end(const std::shared_ptr<PaLiveEntry> &live,
                               const std::string & /*liveBufferId*/, int cursorId) {
  if (!live || cursorId < 0) return -1;
  const int state = live->cursorAtEnd(cursorId);
  if (state != 0) return state;
  // Finished but not read to its end: the holder reads the rest, whatever happens to the id.
  if (live->state == PaLiveEntry::FINISHED) return 0;
  if (!live->released_ && !live->unregistered_) return 0;
  // The id is gone: only a finalize that came before the release (read after the flag) lets
  // the reader go on.
  return live->state == PaLiveEntry::FINISHED ? 0 : -1;
}

int pa_live_cursor_at_end(const std::string &liveBufferId, int cursorId) {
  return pa_live_entry_cursor_at_end(pa_get_live_entry(liveBufferId), liveBufferId, cursorId);
}

bool pa_drain_entry_cursor_into(const std::shared_ptr<PaLiveEntry> &live, int cursorId,
                                float *dest, int maxSamples, int *outCopied,
                                std::string *errorCode, std::string *errorMessage) {
  if (outCopied) *outCopied = 0;
  if (!live || !dest || maxSamples < 0 || cursorId < 0) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "live entry, dest and cursorId/maxSamples must be valid";
    return false;
  }
  if (maxSamples == 0) return true;
  try {
    int n = live->drainCursorInto(cursorId, dest, maxSamples);
    if (outCopied) *outCopied = n;
    return true;
  } catch (const SoCodedError &e) {
    // AUDIO_CURSOR_LAG_EXCEEDED: the cursor fell behind the retained data.
    if (errorCode) *errorCode = e.code();
    if (errorMessage) *errorMessage = e.what();
    return false;
  } catch (const std::runtime_error &e) {
    if (errorCode) *errorCode = "AUDIO_INVALID_STATE";
    if (errorMessage) *errorMessage = e.what();
    return false;
  }
}

bool pa_drain_cursor_into(const std::string &liveBufferId, int cursorId, float *dest,
                          int maxSamples, int *outCopied, std::string *errorCode,
                          std::string *errorMessage) {
  if (outCopied) *outCopied = 0;
  if (!dest) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "dest must be non-null";
    return false;
  }
  if (maxSamples < 0 || cursorId < 0) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "cursorId/maxSamples must be >= 0";
    return false;
  }
  if (maxSamples == 0) {
    return true;
  }
  std::shared_ptr<PaLiveEntry> live;
  if (const BufFail fail = pa_classify_live(liveBufferId, &live); fail != BufFail::None) {
    pa_set_live_lookup_error(fail, liveBufferId, errorCode, errorMessage);
    return false;
  }
  return pa_drain_entry_cursor_into(live, cursorId, dest, maxSamples, outCopied, errorCode,
                                    errorMessage);
}

bool pa_get_offline_metadata(const std::string &bufferId, int *sampleRate, int *numSamples,
                             std::string *errorCode, std::string *errorMessage) {
  if (!sampleRate || !numSamples) return false;
  std::shared_ptr<PaOfflineEntry> entry;
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    auto it = g_pa_offline.find(bufferId);
    if (it == g_pa_offline.end()) {
      if (errorCode) *errorCode = "AUDIO_BUFFER_NOT_FOUND";
      if (errorMessage) *errorMessage = "Offline buffer not found";
      return false;
    }
    entry = it->second;
  }
  *sampleRate = entry->sampleRate;
  *numSamples = entry->numSamples();
  return true;
}

bool pa_adopt_offline_samples_if_empty(const std::string &bufferId, std::vector<float> &&samples,
                                       std::string *errorCode, std::string *errorMessage,
                                       int producerSampleRate) {
  int targetSampleRate = 0;
  int targetChannelCount = 0;
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    auto it = g_pa_offline.find(bufferId);
    if (it == g_pa_offline.end()) {
      if (errorCode) *errorCode = "AUDIO_BUFFER_NOT_FOUND";
      if (errorMessage) *errorMessage = "Offline buffer not found";
      return false;
    }
    if (it->second->numSamples() > 0) {
      if (errorCode) *errorCode = "AUDIO_INVALID_STATE";
      if (errorMessage) *errorMessage = "Offline buffer is not empty";
      return false;
    }
    targetSampleRate = producerSampleRate > 0 ? producerSampleRate : it->second->sampleRate;
    targetChannelCount = it->second->channelCount;
  }
  auto replacement =
      pa_create_entry_with_threshold(bufferId, targetSampleRate, targetChannelCount, samples);
  if (!replacement) {
    if (errorCode) *errorCode = "AUDIO_INTERNAL_ERROR";
    if (errorMessage) *errorMessage = "Failed to adopt samples into offline buffer";
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    auto it = g_pa_offline.find(bufferId);
    if (it == g_pa_offline.end()) {
      if (errorCode) *errorCode = "AUDIO_BUFFER_NOT_FOUND";
      if (errorMessage) *errorMessage = "Offline buffer not found";
      return false;
    }
    if (it->second->numSamples() > 0) {
      if (errorCode) *errorCode = "AUDIO_INVALID_STATE";
      if (errorMessage) *errorMessage = "Offline buffer is not empty";
      return false;
    }
    it->second = replacement;
  }
  return true;
}

bool pa_create_empty_offline(int sampleRate, int channelCount, std::string *bufferIdOut,
                             std::string *errorCode, std::string *errorMessage) {
  if (sampleRate <= 0 || channelCount != 1) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "Invalid sampleRate/channelCount";
    return false;
  }
  std::string bufferId = pa_generate_id("off");
  auto entry = std::make_shared<PaOfflineEntry>();
  entry->bufferId = bufferId;
  entry->sampleRate = sampleRate;
  entry->channelCount = channelCount;
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    g_pa_offline[bufferId] = entry;
  }
  if (bufferIdOut) *bufferIdOut = bufferId;
  return true;
}

bool pa_create_live(int sampleRate, int channelCount, double windowSec,
                    const std::string &spoolPathOrEmpty, bool emitAppendEvents,
                    int appendEventMinIntervalMs, std::string *bufferIdOut,
                    std::string *errorCode, std::string *errorMessage) {
  PaLiveSpoolOptions spool;
  spool.path = spoolPathOrEmpty;
  return pa_create_live(sampleRate, channelCount, windowSec, spool, emitAppendEvents,
                        appendEventMinIntervalMs, bufferIdOut, errorCode, errorMessage);
}

namespace {
std::mutex g_pa_frames_sink_mutex;
PaLiveFramesAppendedSink g_pa_frames_sink;
}  // namespace

void pa_set_live_frames_appended_sink(PaLiveFramesAppendedSink sink) {
  std::lock_guard<std::mutex> lock(g_pa_frames_sink_mutex);
  g_pa_frames_sink = std::move(sink);
}

bool pa_valid_spool_max_seconds(double maxSeconds) {
  return maxSeconds == 0 || (std::isfinite(maxSeconds) && maxSeconds > 0);
}

bool pa_create_live(int sampleRate, int channelCount, double windowSec,
                    const PaLiveSpoolOptions &spool, bool emitAppendEvents,
                    int appendEventMinIntervalMs, std::string *bufferIdOut,
                    std::string *errorCode, std::string *errorMessage) {
  if (sampleRate <= 0 || channelCount != 1 || !(windowSec > 0)) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "Invalid live buffer args";
    return false;
  }
  if (!pa_valid_spool_max_seconds(spool.maxSeconds)) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "retention maxMs must be a finite number > 0";
    return false;
  }
  std::string bufferId = pa_generate_id("live");
  // JS append, offline append and the live video tap write here without a platform
  // wrapper: the entry sends their framesAppended events to the registry's sink.
  auto onFrames = [bufferId, sampleRate](const PaLiveFramesAppendedPayload &payload) {
    PaLiveFramesAppendedSink sink;
    {
      std::lock_guard<std::mutex> lock(g_pa_frames_sink_mutex);
      sink = g_pa_frames_sink;
    }
    if (sink) sink(bufferId, sampleRate, payload);
  };
  auto entry = std::make_shared<PaLiveEntry>(bufferId, sampleRate, channelCount, windowSec,
                                            spool.path, emitAppendEvents,
                                            appendEventMinIntervalMs, onFrames);
  if (!spool.path.empty() && !entry->hasActiveSpool) {
    // A spool was asked for and the file cannot be created or its header written (bad path,
    // no permission, no space left). Recording without it would lose the "whole session"
    // guarantee. A write that fails later is reported through PaLiveEntry::spoolFailed.
    if (errorCode) *errorCode = "AUDIO_SPOOL_UNAVAILABLE";
    if (errorMessage) *errorMessage = "Cannot open the live spool file: " + spool.path;
    return false;
  }
  if (entry->hasActiveSpool) {
    entry->isTemporarySpool = spool.temporary;
    entry->setSpoolMaxSeconds(spool.maxSeconds);
  }
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    g_pa_live[bufferId] = entry;
  }
  if (bufferIdOut) *bufferIdOut = bufferId;
  return true;
}

bool pa_finalize_live(const std::string &liveBufferId, std::string *errorCode,
                      std::string *errorMessage) {
  std::shared_ptr<PaLiveEntry> live;
  if (const BufFail fail = pa_classify_live(liveBufferId, &live); fail != BufFail::None) {
    pa_set_live_lookup_error(fail, liveBufferId, errorCode, errorMessage);
    return false;
  }
  live->finalize_();
  return true;
}

bool pa_release_buffer(const std::string &bufferId) {
  std::shared_ptr<PaOfflineEntry> off;
  std::shared_ptr<PaLiveEntry> live;
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    auto oit = g_pa_offline.find(bufferId);
    if (oit != g_pa_offline.end()) {
      off = oit->second;
      g_pa_offline.erase(oit);
    }
    auto lit = g_pa_live.find(bufferId);
    if (lit != g_pa_live.end()) {
      live = lit->second;
      // Under g_pa_mutex, before the erase: a holder that sees the id gone also sees the flag.
      if (live) live->unregistered_ = true;
      g_pa_live.erase(lit);
    }
  }
  // Views hold another shared_ptr. Only tear storage down when this is the last owner
  // so an in-flight pa_acquire view stays valid after the id leaves the registry.
  if (off && off.use_count() == 1) off->release();
  if (live && live.use_count() == 1) live->release();
  return off || live;
}

bool pa_populate_offline_from_source_if_empty(const std::string &targetBufferId,
                                              const std::string &sourceBufferId,
                                              std::string *errorCode, std::string *errorMessage) {
  if (targetBufferId == sourceBufferId) return true;
  std::lock_guard<std::mutex> lock(g_pa_mutex);
  auto targetIt = g_pa_offline.find(targetBufferId);
  if (targetIt == g_pa_offline.end() || !targetIt->second) {
    if (errorCode) *errorCode = "AUDIO_BUFFER_NOT_FOUND";
    if (errorMessage) *errorMessage = "Offline target buffer not found";
    return false;
  }
  auto sourceIt = g_pa_offline.find(sourceBufferId);
  if (sourceIt == g_pa_offline.end() || !sourceIt->second) {
    if (errorCode) *errorCode = "AUDIO_BUFFER_NOT_FOUND";
    if (errorMessage) *errorMessage = "Offline source buffer not found";
    return false;
  }
  auto target = targetIt->second;
  auto source = sourceIt->second;
  if (target->numSamples() > 0) {
    if (errorCode) *errorCode = "AUDIO_INVALID_STATE";
    if (errorMessage) *errorMessage = "Offline target buffer is not empty";
    return false;
  }
  if (target->sampleRate != source->sampleRate || target->channelCount != source->channelCount) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "Offline target/source format mismatch";
    return false;
  }
  auto replacement = std::make_shared<PaOfflineEntry>();
  replacement->bufferId = targetBufferId;
  replacement->sampleRate = source->sampleRate;
  replacement->channelCount = source->channelCount;
  if (source->isMmapBacked()) {
    replacement->mmapRegion = std::move(source->mmapRegion);
  } else {
    replacement->samples = std::move(source->samples);
  }
  g_pa_offline[targetBufferId] = replacement;
  g_pa_offline.erase(sourceBufferId);
  return true;
}

long pa_file_origin_threshold_bytes() {
  if (!g_pa_threshold_configured) {
    pa_configure_threshold(6ULL * 1024ULL * 1024ULL * 1024ULL);
  }
  return gPaThresholdSnapshot.fileOriginThresholdBytes;
}

long pa_heap_origin_threshold_bytes() {
  if (!g_pa_threshold_configured) {
    pa_configure_threshold(6ULL * 1024ULL * 1024ULL * 1024ULL);
  }
  return gPaThresholdSnapshot.heapOriginThresholdBytes;
}
