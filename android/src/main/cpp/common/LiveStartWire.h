#pragma once

/**
 * The packed form of a pipeline start for a bridge that passes numbers (the Android LiveStart
 * JNI entry): one row of kSpecStride int64 per buffer, decoded into BufSpec here so no bridge
 * re-implements the decoding. The Kotlin mirror (com.sherpaonnx.livePipeline.LiveStart) packs
 * the same rows; src/__tests__/startCodesIdAbi.test.ts keeps the enum values and the layout in
 * step with it.
 *
 * Row: kind (sobuf::BufKind), role (sobuf::Role), need (sobuf::Need), expected sample rate
 * (0 = any), expected channels (0 = any), flags (kFlagCursor | kFlagOptional | kFlagPin |
 * kFlagAcceptOffline), rate-of (BufSpec::rateOf: the index of an earlier audio buffer whose
 * sample rate this one must have, -1 = none), start position (the IEEE-754 bits of
 * BufSpec::startUs, a double in microseconds; negative or NaN = none). The codes are the start's
 * module table (one per start).
 *
 * Result: one row of kResultStride int64 per buffer: the cursor id (-1 when none), the sample
 * rate of an audio buffer (0 for other kinds or an empty optional slot), the kind the slot
 * became (differs from the row only for kFlagAcceptOffline), the pin handle (kFlagPin on a slot
 * that became live audio, else 0) and the start sample (-1 when none).
 */

#include "BufAccess.h"
#include "LiveStartCodes.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>

namespace so_live_start {

inline constexpr size_t kSpecStride = 8;
inline constexpr size_t kResultStride = 5;

inline constexpr int64_t kFlagCursor = 1;
inline constexpr int64_t kFlagOptional = 2;
/** The bridge gets a pin of the live entry (so_live_start::PinLiveFn) next to the cursor. */
inline constexpr int64_t kFlagPin = 4;
/** BufSpec::acceptOffline: a live audio role that also takes an offline audio buffer. */
inline constexpr int64_t kFlagAcceptOffline = 8;

/** Column indices of a spec row. */
inline constexpr size_t kColKind = 0;
inline constexpr size_t kColRole = 1;
inline constexpr size_t kColNeed = 2;
inline constexpr size_t kColSampleRate = 3;
inline constexpr size_t kColChannels = 4;
inline constexpr size_t kColFlags = 5;
inline constexpr size_t kColRateOf = 6;
inline constexpr size_t kColStartUs = 7;

/** Column indices of a result row. */
inline constexpr size_t kResCursor = 0;
inline constexpr size_t kResSampleRate = 1;
inline constexpr size_t kResKind = 2;
inline constexpr size_t kResPin = 3;
inline constexpr size_t kResStartSample = 4;

/** The start column of "no start position" (the bits of -1.0). */
inline int64_t NoStartBits() {
  const double none = -1.0;
  int64_t bits = 0;
  std::memcpy(&bits, &none, sizeof bits);
  return bits;
}

/**
 * Makes the bridge's pin of a live entry (an owning handle, never 0 on success) and frees one.
 * The Android bridge pins with the handle type its pinned drains read (AudioBufferNative).
 */
using PinLiveFn = int64_t (*)(const std::shared_ptr<PaLiveEntry> &entry);
using UnpinLiveFn = void (*)(int64_t handle);

/**
 * Decodes `n` rows of `packed` (packedLen values) into `out`. Returns an Internal error
 * (`PIPELINE_FAILED`, specIndex set) for a malformed row: a wrong length, an enum value out of
 * range, unknown flags, a negative or oversized rate or channel count, or a rate-of below -1 or
 * not before its own row.
 * kFlagPin is a bridge flag: it is checked by Acquire, not stored in BufSpec.
 */
SoError DecodeSpecs(const int64_t *packed, size_t packedLen, size_t n, BufSpec *out);

/**
 * DecodeSpecs and buf_acquire_start with the table of `codesId`. On success `result`
 * (n * kResultStride values) holds each slot's cursor (still owned by the lease: the caller
 * claims the cursors once it no longer can fail), audio sample rate, kind, pin and start sample.
 * Pins (kFlagPin rows) are made with `pin` after every check passed and belong to the caller;
 * a pin request without `pin`/`unpin`, or a failed pin, is an Internal error that leaves no pin.
 */
SoError Acquire(int codesId, const int64_t *packed, size_t packedLen, const std::string *ids,
                size_t n, StartLease *lease, int64_t *result, PinLiveFn pin = nullptr,
                UnpinLiveFn unpin = nullptr);

}  // namespace so_live_start
