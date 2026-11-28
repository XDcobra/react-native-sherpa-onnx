#include "compose/probe/ProbeClips.h"

#include "compose/ColorMath.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

/** BT.601 has two H.273 matrix codes, BT.2020 NCL / CL two more. */
int MatrixClass(int m) {
  switch (m) {
    case h273::kMatrixBt470bg:
    case h273::kMatrixBt601:
      return h273::kMatrixBt601;
    case h273::kMatrixBt2020Cl:
      return h273::kMatrixBt2020Ncl;
    default:
      return m;
  }
}

bool IsHlg(int transfer) { return transfer == h273::kTransferHlg; }

}  // namespace

const ProbeClip* FindProbeClip(VideoCodec codec, int bitDepth, const ColorDescription& tags,
                               int height) {
  int count = 0;
  const ProbeClip* clips = ProbeClips(&count);
  const int matrix = MatrixClass(tags.matrix);
  const bool untagged = matrix == h273::kUnspecified;
  // Only transfers a clip stands for: SDR, and HLG at 10-bit. PQ and other
  // curves have no clip, so such streams take the upload path.
  const bool sdrTransfer = tags.transfer == h273::kUnspecified || tags.transfer == h273::kTransferBt709 ||
                           tags.transfer == h273::kTransferBt601 ||
                           tags.transfer == h273::kTransferBt2020_10 ||
                           tags.transfer == h273::kTransferBt2020_12;
  if (!sdrTransfer && !(bitDepth > 8 && IsHlg(tags.transfer))) return nullptr;
  // The untagged clips are limited range; an untagged matrix with a full
  // range flag has none.
  if (untagged && tags.range == h273::kRangeFull) return nullptr;
  // An unspecified range is limited (what the SDK reads it as).
  const int range = tags.range == h273::kRangeFull ? h273::kRangeFull : h273::kRangeLimited;
  const ProbeClip* best = nullptr;
  for (int i = 0; i < count; ++i) {
    const ProbeClip& c = clips[i];
    if (c.codec != codec || c.bitDepth != bitDepth) continue;
    const int cm = MatrixClass(c.tags.matrix);
    if (untagged) {
      if (cm != h273::kUnspecified) continue;
      // Size class: drivers may pick a matrix by size for untagged streams.
      if ((height >= 720) != (c.height >= 720)) continue;
      best = &c;
      continue;
    }
    if (cm != matrix) continue;
    const int cr = c.tags.range == h273::kRangeFull ? h273::kRangeFull : h273::kRangeLimited;
    if (cr != range) continue;
    if (bitDepth > 8 && IsHlg(c.tags.transfer) != IsHlg(tags.transfer)) continue;
    best = &c;
  }
  return best;
}

const ProbeDetailClip* FindProbeDetailClip(VideoCodec codec, int bitDepth) {
  int count = 0;
  const ProbeDetailClip* clips = ProbeDetailClips(&count);
  for (int i = 0; i < count; ++i) {
    if (clips[i].codec == codec && clips[i].bitDepth == bitDepth) return &clips[i];
  }
  return nullptr;
}

VideoTrackInfo ProbeTrack(const ProbeClip& clip) {
  VideoTrackInfo t;
  t.codec = clip.codec;
  t.codedWidth = clip.width;
  t.codedHeight = clip.height;
  t.displayWidth = clip.width;
  t.displayHeight = clip.height;
  t.bitDepth = clip.bitDepth;
  t.color = clip.tags;
  t.range = clip.tags.range == h273::kRangeFull ? ColorRange::Full : ColorRange::Limited;
  switch (MatrixClass(clip.tags.matrix)) {
    case h273::kMatrixBt709:
      t.matrix = ColorMatrix::Bt709;
      break;
    case h273::kMatrixBt2020Ncl:
      t.matrix = ColorMatrix::Bt2020;
      break;
    case h273::kMatrixBt601:
      t.matrix = ColorMatrix::Bt601;
      break;
    default:
      t.matrix = InferColorMatrix(clip.height, ColorMatrix::Bt601, false);
      break;
  }
  t.nominalFps = {30, 1};
  t.codecConfig.assign(clip.config, clip.config + clip.configSize);
  return t;
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
