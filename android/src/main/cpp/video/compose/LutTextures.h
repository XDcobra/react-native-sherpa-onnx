#pragma once

#include "../../common/SoReleaseNoThrow.h"
#include <memory>
#include <string>
#include <vector>

#include "VideoTypes.h"
#include "compose/ColorStage.h"
#include "compose/CubeLut.h"
#include "compose/GpuDevice.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * One `.cube` LUT on the GPU (E25): the 3D LUT as an RGBA16F 3D texture, the
 * 1D LUT as an RGBA16F 2D texture of `kLut1dRowWidth` entries per row. The
 * entries are kept as the GPU stores them (rounded to half floats), so the CPU
 * reference (`EvaluateColorStage`) evaluates the same table.
 */
struct UploadedLut {
  uint32_t texture3d = 0;
  uint32_t texture1d = 0;
  int size3d = 0;
  int size1d = 0;
  std::vector<float> data3d;
  std::vector<float> data1d;
  std::array<double, 3> domain3dMin{0, 0, 0};
  std::array<double, 3> domain3dMax{1, 1, 1};
  std::array<double, 3> domain1dMin{0, 0, 0};
  std::array<double, 3> domain1dMax{1, 1, 1};

  /** The look of a draw: this LUT at `strength` in `space`. */
  ColorOps::Lut LookOf(double strength, LutInputSpace space) const;
};

/** The LUTs of one composition, released through the device. */
class LutTextures {
 public:
  explicit LutTextures(GpuDevice* device = nullptr) : device_(device) {}
  LutTextures(const LutTextures&) = delete;
  LutTextures& operator=(const LutTextures&) = delete;
  ~LutTextures() { sherpaonnx::SoReleaseNoThrow([this] { Release(); }); }

  void SetDevice(GpuDevice* device) { device_ = device; }
  /** Parses (`LoadCubeLutFile`) and uploads; the LUT stays until `Release`. */
  Result<const UploadedLut*> Load(const std::string& path);
  Result<const UploadedLut*> Upload(const CubeLut& lut);
  void Release();
  size_t count() const { return luts_.size(); }

 private:
  GpuDevice* device_ = nullptr;
  std::vector<std::unique_ptr<UploadedLut>> luts_;
};

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
