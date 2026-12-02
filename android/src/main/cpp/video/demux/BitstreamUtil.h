#pragma once

#include <cstdint>
#include <vector>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {

struct NalInfo {
  bool isKey = false;
  bool isNonRef = false;
  uint8_t nalType = 0;
};

class BitstreamUtil {
 public:
  /** AVCC (4-byte length prefix) → Annex-B start codes. */
  static Status AvccToAnnexB(const uint8_t* data, size_t size,
                             std::vector<uint8_t>* out);
  static Status AnnexBToAvcc(const uint8_t* data, size_t size,
                             std::vector<uint8_t>* out);

  static bool LooksAvcc(const uint8_t* data, size_t size);

  /**
   * Byte width of the NAL length prefix a sample uses, from the avcC / hvcC
   * `lengthSizeMinusOne` field. 4 when `config` is not a parsable record.
   */
  static int NalLengthSize(VideoCodec codec, const std::vector<uint8_t>& config);
  /** `nalLenSize`-byte length-prefixed NAL units → Annex-B start codes. */
  static Status LengthPrefixedToAnnexB(const uint8_t* data, size_t size,
                                       int nalLenSize,
                                       std::vector<uint8_t>* out);
  /** True when `data` parses as one or more `nalLenSize` length-prefixed NALs. */
  static bool LooksLengthPrefixed(const uint8_t* data, size_t size,
                                  int nalLenSize);
  /**
   * Sample as MediaCodec wants it: Annex-B. Length-prefixed samples are
   * converted with the width named by `config`; Annex-B samples and VP9 pass
   * through (`*converted` false, `out` untouched).
   */
  static Status SampleToAnnexB(VideoCodec codec,
                               const std::vector<uint8_t>& config,
                               const uint8_t* data, size_t size,
                               std::vector<uint8_t>* out, bool* converted);
  /**
   * As `SampleToAnnexB`, written into `dst` (`cap` bytes, e.g. a codec's input
   * buffer) instead of a vector: no intermediate copy. `*written` is the
   * converted size when `*converted` is true; otherwise `dst` is untouched and
   * the caller queues `data` as it is. Fails with `kErrDecodeFailed` when the
   * converted sample does not fit `cap`.
   */
  static Status SampleToAnnexBInto(VideoCodec codec,
                                   const std::vector<uint8_t>& config,
                                   const uint8_t* data, size_t size,
                                   uint8_t* dst, size_t cap, size_t* written,
                                   bool* converted);
  static bool LooksAnnexB(const uint8_t* data, size_t size);

  /**
   * Drops the VPS/SPS/PPS NAL units of one HEVC sample (`annexB` or
   * `nalLenSize`-byte length-prefixed), keeping the framing of what is left.
   * `out` is only written, and `*stripped` set, when something was dropped. A
   * sample that does not parse is left alone.
   */
  static Status StripHevcParameterSets(const uint8_t* data, size_t size,
                                       bool annexB, int nalLenSize,
                                       std::vector<uint8_t>* out,
                                       bool* stripped);

  static NalInfo InspectH264AccessUnit(const uint8_t* data, size_t size,
                                       bool avcc);
  static NalInfo InspectHevcAccessUnit(const uint8_t* data, size_t size,
                                       bool avcc);

  /** Pull SPS/PPS (H.264) or VPS/SPS/PPS (HEVC) from avcC / hvcC. */
  static Status ExtractH264ParameterSets(const std::vector<uint8_t>& avcc,
                                         std::vector<std::vector<uint8_t>>* sps,
                                         std::vector<std::vector<uint8_t>>* pps);
  static Status ExtractHevcParameterSets(
      const std::vector<uint8_t>& hvcc, std::vector<std::vector<uint8_t>>* vps,
      std::vector<std::vector<uint8_t>>* sps,
      std::vector<std::vector<uint8_t>>* pps);

  /**
   * The colour an H.264 SPS declares in its VUI (`video_signal_type`), read
   * from an avcC record. A stream MP4 / MOV opens without a codec probe has
   * no other source for it when the file has no `colr` box. `out` is
   * left unspecified (2 / 2 / 2 / 0) for every field the VUI does not carry.
   * Returns false when no SPS parses; `out` is untouched then.
   */
  static bool ReadH264SpsColour(const std::vector<uint8_t>& avcc,
                                ColorDescription* out);

  /** Annex-B CSD for AMediaCodec (`csd-0` / optional `csd-1`). */
  struct AnnexBCsd {
    std::vector<uint8_t> csd0;
    std::vector<uint8_t> csd1;
  };
  static Status MakeAnnexBCsd(VideoCodec codec, const std::vector<uint8_t>& config,
                              AnnexBCsd* out);
};

}  // namespace video
}  // namespace sherpa_onnx
