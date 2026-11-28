#pragma once

#include <array>
#include <string>
#include <vector>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * A `.cube` LUT (E25): the Adobe / Resolve text format.
 *
 * - `LUT_1D_SIZE n` (2..65536) and / or `LUT_3D_SIZE n` (2..65). With both
 *   (Resolve's shaper form) the 1D entries come first and the 1D LUT is
 *   applied before the 3D one.
 * - `DOMAIN_MIN r g b` / `DOMAIN_MAX r g b` (Adobe; one domain for the LUT the
 *   file holds), or `LUT_1D_INPUT_RANGE lo hi` / `LUT_3D_INPUT_RANGE lo hi`
 *   (Resolve; per LUT). Default 0..1. Each max must be above its min.
 * - `TITLE "..."`, `#` comments, blank lines, CRLF line ends and a UTF-8 BOM
 *   are accepted. Keywords come before the data.
 * - Data: three numbers per line, red fastest in the 3D LUT. Numbers are read
 *   without the C locale (a decimal point always).
 *
 * Anything else fails with `VIDEO_INVALID_ARGUMENT` and the line number: an
 * unknown keyword, a size out of range, a wrong entry count, a number that
 * does not parse, a non-finite value.
 */
struct CubeLut {
  std::string title;
  /** 0 = none. Entries are RGB triplets (`size * 3` floats). */
  int size1d = 0;
  std::vector<float> data1d;
  std::array<double, 3> domain1dMin{0, 0, 0};
  std::array<double, 3> domain1dMax{1, 1, 1};
  /** 0 = none. `size^3` RGB triplets, red fastest (index `(b * n + g) * n + r`). */
  int size3d = 0;
  std::vector<float> data3d;
  std::array<double, 3> domain3dMin{0, 0, 0};
  std::array<double, 3> domain3dMax{1, 1, 1};
};

inline constexpr int kCubeMax3dSize = 65;
inline constexpr int kCubeMax1dSize = 65536;
/** Larger files are refused before parsing (a 65^3 LUT is about 9 MB of text). */
inline constexpr size_t kCubeMaxFileBytes = 64u << 20;

Status ParseCubeLut(const std::string& text, CubeLut* out);
Status LoadCubeLutFile(const std::string& path, CubeLut* out);

/**
 * The CPU reference of applying the file's LUTs to one RGB value: each domain
 * maps to 0..1 (clamped), the 1D LUT, then the 3D LUT (tetrahedral), as the
 * colour stage's shader does.
 */
std::array<double, 3> ApplyCubeLut(const CubeLut& lut, const std::array<double, 3>& rgb);

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
