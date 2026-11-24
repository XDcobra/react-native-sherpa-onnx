// The export renders on the GPU compositor (G5). On macOS the host's Metal
// device runs it (the Apple platform: VideoToolbox in GPU mode where the
// catalog has it, the plane upload for FFmpeg and the fakes, VideoToolbox pool
// or readback into NV12 buffers for the encoders). Other hosts have no GPU
// backend in these tests: the export suites are filtered out there, since
// every export would fail with VIDEO_GPU_UNAVAILABLE.

#include <gtest/gtest.h>

#include <string>

#if defined(__APPLE__)
#include "AppleGpuExport.h"
#endif

namespace {

struct GpuExportHostSetup {
  GpuExportHostSetup() {
#if defined(__APPLE__)
    sherpa_onnx::video::compose::RegisterAppleGpuExportPlatform();
#else
    std::string filter = ::testing::GTEST_FLAG(filter);
    if (filter.empty() || filter == "*") filter = "*";
    ::testing::GTEST_FLAG(filter) =
        filter + (filter.find('-') == std::string::npos ? "-" : ":") +
        "*Export*:*ComposeExportParity*:*ExportColor*:*AudioOffset*";
#endif
  }
} gGpuExportHostSetup;

}  // namespace
