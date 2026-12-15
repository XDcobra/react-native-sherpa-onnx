/**
 * sherpa-onnx-alignment-init-defaults.h
 *
 * The single source of the alignment init defaults. The option rows (kAlignmentInitRows in
 * sherpa-onnx-alignment-init.h) and AlignmentEngineConfig take their defaults from here; the
 * bridges (Kotlin, ObjC++) hold no literal. The TS docs (alignment/types.ts,
 * docs/alignment-offline.md) state the same values; a jest guard compares them with this file.
 * Header-only.
 */

#ifndef SHERPA_ONNX_ALIGNMENT_INIT_DEFAULTS_H
#define SHERPA_ONNX_ALIGNMENT_INIT_DEFAULTS_H

#include <cstdint>

namespace sherpaonnx {

struct AlignmentInitDefaults {
  /**
   * ONNX Runtime intra-op threads. 0 = ONNX Runtime's own choice (no SetIntraOpNumThreads call);
   * unlike the other engines (default 1) the alignment model has always left it to ONNX Runtime.
   * A set value is a whole number >= 1.
   */
  static constexpr int32_t kNumThreads = 0;
  static constexpr const char* kProvider = "cpu";
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_ALIGNMENT_INIT_DEFAULTS_H
