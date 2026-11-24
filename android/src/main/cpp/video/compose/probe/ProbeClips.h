#pragma once

#include <cstddef>
#include <cstdint>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * One flat patch of a probe clip, in luma pixels, and the codes an
 * independent decoder (ffmpeg) produced inside it (mean over the patch with a
 * 4-pixel margin; Y, Cb, Cr at the clip's bit depth). `fit` patches are
 * mid-gamut under every candidate matrix and range; the others are the
 * stream's own colour bars (the "does undoing recover them" check).
 */
struct ProbePatch {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  float code[3] = {0, 0, 0};
  bool fit = false;
};

/**
 * A bundled colour-probe clip (`scripts/compose/make_probe_clips.py`): one key
 * frame of a 4 x 4 patch grid, tagged like the streams it stands for. `config`
 * and `sample` are what the demuxer hands a decoder for such a stream (avcC /
 * hvcC and a length-prefixed sample; VP9 raw).
 */
struct ProbeClip {
  const char* name;
  VideoCodec codec;
  int width;
  int height;
  int bitDepth;
  ColorDescription tags;
  const uint8_t* config;
  size_t configSize;
  const uint8_t* sample;
  size_t sampleSize;
  const ProbePatch* patches;
  int patchCount;
};

/** Every bundled clip (ProbeClipData.cpp, generated). */
const ProbeClip* ProbeClips(int* count);

/**
 * A textured frame (testsrc2, rate control with adaptive QP, tagged
 * BT.2020) with every code an independent decoder produced. The probe of a
 * high-bit-depth stream also checks that the decoder and the SurfaceTexture
 * path reproduce it to the code: flat patches only show the response, not
 * that every 10-bit sample of a real picture arrives intact (an 8-bit
 * intermediate, a lossy buffer format or a decoder that narrows chroma would
 * pass them). Fails mean upload.
 */
/** One sample of a probe stream, as the demuxer hands it (decode order). */
struct ProbePacket {
  const uint8_t* data;
  size_t size;
  int64_t ptsUs;
  bool key;
};

struct ProbeDetailClip {
  const char* name;
  VideoCodec codec;
  int width;
  int height;
  int bitDepth;
  const uint8_t* config;
  size_t configSize;
  const ProbePacket* packets;
  int packetCount;
  /** Frames in `codes`, presentation order, each Y then Cb then Cr. */
  int frameCount;
  const uint16_t* codes;
};
const ProbeDetailClip* ProbeDetailClips(int* count);
const ProbeDetailClip* FindProbeDetailClip(VideoCodec codec, int bitDepth);

/**
 * The clip that stands for a stream: same codec and bit depth, the stream's
 * own matrix and range tags (ITU-T H.273; untagged streams pick the
 * untagged clip of their size class, SD below 720 rows, else HD). Transfer:
 * SDR curves, or HLG at 10-bit. Null when none matches (PQ, other curves, an
 * untagged matrix with a full-range flag): the stream then takes the upload
 * path. `ExternalPlanFor` also checks that the clip reads like the stream.
 */
const ProbeClip* FindProbeClip(VideoCodec codec, int bitDepth, const ColorDescription& tags,
                               int height);

/** A VideoTrackInfo for decoding `clip` like a stream (Configure input). */
VideoTrackInfo ProbeTrack(const ProbeClip& clip);

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
