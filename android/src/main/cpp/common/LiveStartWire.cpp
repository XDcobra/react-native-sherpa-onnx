#include "LiveStartWire.h"

using namespace sherpaonnx::buf;

namespace so_live_start {

namespace {

constexpr const char *kWireErrorCode = "PIPELINE_FAILED";

SoError WireError(size_t index, const char *why) {
  SoError err;
  err.fail = BufFail::Internal;
  err.code = kWireErrorCode;
  err.message = std::string("Invalid start spec ") + std::to_string(index) + ": " + why;
  err.specIndex = static_cast<int>(index);
  return err;
}

}  // namespace

SoError DecodeSpecs(const int32_t *packed, size_t packedLen, size_t n, BufSpec *out) {
  if (n > StartLease::kMaxSpecs) return WireError(StartLease::kMaxSpecs, "too many buffers");
  if (packedLen != n * kSpecStride) return WireError(0, "packed length does not match the ids");
  if (n > 0 && (packed == nullptr || out == nullptr)) return WireError(0, "no specs");
  for (size_t i = 0; i < n; ++i) {
    const int32_t *row = packed + i * kSpecStride;
    const int32_t kind = row[kColKind];
    const int32_t role = row[kColRole];
    const int32_t need = row[kColNeed];
    const int32_t flags = row[kColFlags];
    const int32_t codesId = row[kColCodes];
    if (kind < 0 || kind >= static_cast<int32_t>(BufKind::Invalid)) {
      return WireError(i, "unknown buffer kind");
    }
    if (role < 0 || role > static_cast<int32_t>(Role::Aux)) return WireError(i, "unknown role");
    if (need < 0 || need > static_cast<int32_t>(Need::Finished)) {
      return WireError(i, "unknown state need");
    }
    if ((flags & ~(kFlagCursor | kFlagOptional)) != 0) return WireError(i, "unknown flags");
    if (row[kColSampleRate] < 0 || row[kColChannels] < 0) {
      return WireError(i, "negative sample rate or channel count");
    }
    const StartCodes *codes = nullptr;
    if (codesId != -1) {
      codes = so_start_codes_for(codesId);
      if (codes == nullptr) return WireError(i, "unknown codes id");
    }
    BufSpec spec{static_cast<BufKind>(kind), static_cast<Role>(role), static_cast<Need>(need)};
    spec.expect.sampleRate = row[kColSampleRate];
    spec.expect.channels = row[kColChannels];
    spec.openCursor = (flags & kFlagCursor) != 0;
    spec.optional = (flags & kFlagOptional) != 0;
    spec.codes = codes;
    out[i] = spec;
  }
  return SoError{};
}

SoError Acquire(int codesId, const int32_t *packed, size_t packedLen, const std::string *ids,
                size_t n, StartLease *lease, int32_t *result) {
  const StartCodes *codes = so_start_codes_for(codesId);
  if (codes == nullptr) return WireError(0, "unknown codes id of the start");
  if (lease == nullptr || (n > 0 && (ids == nullptr || result == nullptr))) {
    return WireError(0, "no lease, ids or result");
  }
  BufSpec specs[StartLease::kMaxSpecs];
  SoError decoded = DecodeSpecs(packed, packedLen, n, specs);
  if (decoded) return decoded;
  SoError err = buf_acquire_start(*codes, specs, ids, n, lease);
  if (err) return err;
  for (size_t i = 0; i < n; ++i) {
    int32_t rate = 0;
    if (auto live = lease->liveAudio(i)) {
      rate = live->sampleRate;
    } else if (auto offline = lease->offlineAudio(i)) {
      rate = offline->sampleRate;
    }
    result[i * kResultStride] = lease->cursor(i);
    result[i * kResultStride + 1] = rate;
  }
  return SoError{};
}

}  // namespace so_live_start
