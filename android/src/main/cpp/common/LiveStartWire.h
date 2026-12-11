#pragma once

/**
 * The packed form of a pipeline start for a bridge that passes ints (the Android LiveStart JNI
 * entry): one row of kSpecStride ints per buffer, decoded into BufSpec here so no bridge
 * re-implements the decoding. The Kotlin mirror (com.sherpaonnx.livePipeline.LiveStart) packs
 * the same rows; src/__tests__/startCodesIdAbi.test.ts keeps the enum values and the layout in
 * step with it.
 *
 * Row: kind (sobuf::BufKind), role (sobuf::Role), need (sobuf::Need), expected sample rate
 * (0 = any), expected channels (0 = any), flags (kFlagCursor | kFlagOptional), codes id
 * (StartCodesId of this buffer, -1 = the start's own table).
 *
 * Result: one row of kResultStride ints per buffer: the cursor id (-1 when none) and the sample
 * rate of an audio buffer (0 for other kinds or an empty optional slot).
 */

#include "BufAccess.h"
#include "LiveStartCodes.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace so_live_start {

inline constexpr size_t kSpecStride = 7;
inline constexpr size_t kResultStride = 2;

inline constexpr int32_t kFlagCursor = 1;
inline constexpr int32_t kFlagOptional = 2;

/** Column indices of a spec row. */
inline constexpr size_t kColKind = 0;
inline constexpr size_t kColRole = 1;
inline constexpr size_t kColNeed = 2;
inline constexpr size_t kColSampleRate = 3;
inline constexpr size_t kColChannels = 4;
inline constexpr size_t kColFlags = 5;
inline constexpr size_t kColCodes = 6;

/**
 * Decodes `n` rows of `packed` (packedLen ints) into `out`. Returns an Internal error
 * (`PIPELINE_FAILED`, specIndex set) for a malformed row: a wrong length, an enum value out of
 * range, unknown flags, a negative rate or channel count, or an unknown codes id.
 */
SoError DecodeSpecs(const int32_t *packed, size_t packedLen, size_t n, BufSpec *out);

/**
 * DecodeSpecs and buf_acquire_start with the table of `codesId`. On success `result`
 * (n * kResultStride ints) holds each slot's cursor (still owned by the lease: the caller
 * claims the cursors once it no longer can fail) and audio sample rate.
 */
SoError Acquire(int codesId, const int32_t *packed, size_t packedLen, const std::string *ids,
                size_t n, StartLease *lease, int32_t *result);

}  // namespace so_live_start
