/**
 * sherpa-onnx-diarization-init-defaults.h
 *
 * The single source of the diarization init defaults of both engines: the offline engine
 * (segmentation + embedding model, clustering) and the streaming engine (one sortformer model,
 * hysteresis post-processing). The option rows (kDiarizationInitRows in
 * sherpa-onnx-diarization-offline-init.h, kStreamingDiarizationInitRows in
 * sherpa-onnx-diarization-streaming-init.h) and the engine configs take their defaults from here;
 * the bridges (Kotlin, ObjC++, the TS option builders) hold no literal. The TS docs
 * (diarization/types.ts, diarization/streamingTypes.ts) and the docs pages state the same values;
 * a jest guard compares them with this file. Durations cross the bridge in milliseconds (padding in
 * microseconds) and are stored in seconds; the constants below are in the public unit. Header-only.
 */

#ifndef SHERPA_ONNX_DIARIZATION_INIT_DEFAULTS_H
#define SHERPA_ONNX_DIARIZATION_INIT_DEFAULTS_H

#include <cstdint>

namespace sherpaonnx {

struct DiarizationInitDefaults {
  static constexpr float kWindowShiftRatio = 0.1f;
  /** <= 0 clusters by threshold. */
  static constexpr int32_t kNumClusters = -1;
  static constexpr float kThreshold = 0.5f;
  static constexpr bool kComputeConfidence = false;
  /** Drop speaker turns shorter than this, in ms. */
  static constexpr int32_t kMinDurationOnMs = 300;
  /** Merge same-speaker gaps up to this, in ms. */
  static constexpr int32_t kMinDurationOffMs = 500;
  static constexpr float kMinActiveRatio = 0.2f;
  static constexpr int32_t kNumThreads = 1;
  static constexpr const char* kProvider = "cpu";
  static constexpr bool kDebug = false;
};

struct StreamingDiarizationInitDefaults {
  static constexpr int32_t kNumThreads = 1;
  static constexpr const char* kProvider = "cpu";
  static constexpr bool kDebug = false;
  static constexpr float kOnset = 0.5f;
  static constexpr float kOffset = 0.5f;
  /** Padding before / after each segment, in microseconds. */
  static constexpr int32_t kPadOnsetUs = 0;
  static constexpr int32_t kPadOffsetUs = 0;
  static constexpr int32_t kMinDurationOnMs = 0;
  static constexpr int32_t kMinDurationOffMs = 500;
  /** Median filter window across time, in model frames (>= 1). */
  static constexpr int32_t kMedianWindow = 11;
  /** < 0: derived from the model metadata. */
  static constexpr int32_t kChunkLen = -1;
  static constexpr int32_t kRightContext = -1;
  static constexpr int32_t kFifoLen = -1;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_DIARIZATION_INIT_DEFAULTS_H
