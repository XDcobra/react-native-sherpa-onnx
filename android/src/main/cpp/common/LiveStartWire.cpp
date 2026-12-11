#include "LiveStartWire.h"

#include <limits>

using namespace sherpaonnx::buf;

namespace so_live_start {

namespace {

constexpr const char *kWireErrorCode = "PIPELINE_FAILED";
constexpr int64_t kKnownFlags = kFlagCursor | kFlagOptional | kFlagPin | kFlagAcceptOffline;

SoError WireError(size_t index, const char *why) {
  SoError err;
  err.fail = BufFail::Internal;
  err.code = kWireErrorCode;
  err.message = std::string("Invalid start spec ") + std::to_string(index) + ": " + why;
  err.specIndex = static_cast<int>(index);
  return err;
}

bool IntInRange(int64_t v) { return v >= 0 && v <= std::numeric_limits<int>::max(); }

}  // namespace

SoError DecodeSpecs(const int64_t *packed, size_t packedLen, size_t n, BufSpec *out) {
  if (n > StartLease::kMaxSpecs) return WireError(StartLease::kMaxSpecs, "too many buffers");
  if (packedLen != n * kSpecStride) return WireError(0, "packed length does not match the ids");
  if (n > 0 && (packed == nullptr || out == nullptr)) return WireError(0, "no specs");
  for (size_t i = 0; i < n; ++i) {
    const int64_t *row = packed + i * kSpecStride;
    const int64_t kind = row[kColKind];
    const int64_t role = row[kColRole];
    const int64_t need = row[kColNeed];
    const int64_t flags = row[kColFlags];
    const int64_t codesId = row[kColCodes];
    if (kind < 0 || kind >= static_cast<int64_t>(BufKind::Invalid)) {
      return WireError(i, "unknown buffer kind");
    }
    if (role < 0 || role > static_cast<int64_t>(Role::Aux)) return WireError(i, "unknown role");
    if (need < 0 || need > static_cast<int64_t>(Need::Finished)) {
      return WireError(i, "unknown state need");
    }
    if ((flags & ~kKnownFlags) != 0) return WireError(i, "unknown flags");
    if (!IntInRange(row[kColSampleRate]) || !IntInRange(row[kColChannels])) {
      return WireError(i, "negative or oversized sample rate or channel count");
    }
    const StartCodes *codes = nullptr;
    if (codesId != -1) {
      codes = codesId < 0 || codesId > std::numeric_limits<int>::max()
                  ? nullptr
                  : so_start_codes_for(static_cast<int>(codesId));
      if (codes == nullptr) return WireError(i, "unknown codes id");
    }
    BufSpec spec{static_cast<BufKind>(kind), static_cast<Role>(role), static_cast<Need>(need)};
    spec.expect.sampleRate = static_cast<int>(row[kColSampleRate]);
    spec.expect.channels = static_cast<int>(row[kColChannels]);
    spec.openCursor = (flags & kFlagCursor) != 0;
    spec.optional = (flags & kFlagOptional) != 0;
    spec.acceptOffline = (flags & kFlagAcceptOffline) != 0;
    spec.codes = codes;
    std::memcpy(&spec.startUs, &row[kColStartUs], sizeof spec.startUs);
    out[i] = spec;
  }
  return SoError{};
}

SoError Acquire(int codesId, const int64_t *packed, size_t packedLen, const std::string *ids,
                size_t n, StartLease *lease, int64_t *result, PinLiveFn pin, UnpinLiveFn unpin) {
  const StartCodes *codes = so_start_codes_for(codesId);
  if (codes == nullptr) return WireError(0, "unknown codes id of the start");
  if (lease == nullptr || (n > 0 && (ids == nullptr || result == nullptr))) {
    return WireError(0, "no lease, ids or result");
  }
  BufSpec specs[StartLease::kMaxSpecs];
  SoError decoded = DecodeSpecs(packed, packedLen, n, specs);
  if (decoded) return decoded;
  for (size_t i = 0; i < n; ++i) {
    if ((packed[i * kSpecStride + kColFlags] & kFlagPin) == 0) continue;
    if (specs[i].kind != BufKind::LiveAudio) return WireError(i, "a pin needs a live audio buffer");
    if (pin == nullptr || unpin == nullptr) return WireError(i, "a pin without a pinner");
  }
  SoError err = buf_acquire_start(*codes, specs, ids, n, lease);
  if (err) return err;
  for (size_t i = 0; i < n; ++i) {
    int64_t *row = result + i * kResultStride;
    int64_t rate = 0;
    int64_t handle = 0;
    auto live = lease->liveAudio(i);
    if (live) {
      rate = live->sampleRate;
      if ((packed[i * kSpecStride + kColFlags] & kFlagPin) != 0) {
        handle = pin(live);
        if (handle == 0) {
          for (size_t j = 0; j < i; ++j) {
            if (result[j * kResultStride + kResPin] != 0) unpin(result[j * kResultStride + kResPin]);
          }
          lease->reset();
          return WireError(i, "could not pin the live buffer");
        }
      }
    } else if (auto offline = lease->offlineAudio(i)) {
      rate = offline->sampleRate;
    }
    row[kResCursor] = lease->cursor(i);
    row[kResSampleRate] = rate;
    row[kResKind] = static_cast<int64_t>(lease->kind(i));
    row[kResPin] = handle;
    row[kResStartSample] = lease->startSample(i);
  }
  return SoError{};
}

}  // namespace so_live_start
