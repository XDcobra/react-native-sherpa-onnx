#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {

/**
 * E25 detection from the bytes of a stream, without FFmpeg (host-testable):
 * HEVC SEI with the static HDR metadata, the Dolby Vision configuration
 * record, and Apple's log transfer function atom in a QuickTime / MP4 sample
 * entry.
 */

/**
 * One HEVC prefix SEI NAL unit (2-byte header included, emulation prevention
 * bytes still in): mastering display colour volume (payload 137) and content
 * light level (payload 144) are copied into `out`. True when any was found.
 */
bool ParseHevcHdrSei(const uint8_t* nal, size_t size, HdrStaticInfo* out);

/**
 * Every SEI NAL unit of an HEVC configuration record (`hvcC`) or of an access
 * unit (`lengthSize` 1..4: length-prefixed NAL units; 0: Annex-B start codes).
 * Values already present in `out` are kept (the container wins).
 */
void ScanHevcConfigForHdr(const uint8_t* hvcc, size_t size, HdrStaticInfo* out);
void ScanHevcAccessUnitForHdr(const uint8_t* data, size_t size, int lengthSize,
                              HdrStaticInfo* out);

/** `dvcC` / `dvvC` / `dvwC` payload (the 24-byte record). */
bool ParseDolbyVisionRecord(const uint8_t* rec, size_t size, DolbyVisionConfig* out);

/**
 * Apple's log transfer function key in a sample entry: the `logs` atom of
 * the video track's `stsd` entry ("com.apple.rec2020.apple-log" = Apple Log,
 * "com.apple.apple-wide-gamut.apple-log" = Apple Log 2; written by
 * AVFoundation / VideoToolbox with `kVTCompressionPropertyKey_LogTransferFunction`,
 * checked with the macOS 27 writer). `moov` is the payload of the top-level
 * moov box; the first video track (`vide` handler) is read.
 */
StreamLogCurve FindMovLogCurve(const uint8_t* moov, size_t size);

/** The value string of the log transfer function key. */
StreamLogCurve LogCurveFromName(const char* name, size_t length);

using PreadFn = std::function<int64_t(void* buf, size_t size, int64_t offset)>;

/** The moov payload of an mp4 / mov file read through `pread` (at most 64 MB). */
bool ReadMoovPayload(const PreadFn& pread, int64_t fileSize, std::vector<uint8_t>* out);

}  // namespace video
}  // namespace sherpa_onnx
