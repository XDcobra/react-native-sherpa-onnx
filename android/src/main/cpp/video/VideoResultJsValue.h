#pragma once

#include <algorithm>

#include "VideoImageBridge.h"
#include "audio/VideoAudioExtractor.h"
#include "common/SoValue.h"
#include "demux/FfmpegProbe.h"
#include "encode/GpuExportVideo.h"

namespace sherpa_onnx::video {

inline so::Value BuildVideoErrorJsValue(const std::string& code, const std::string& message) {
  auto out = so::Value::MakeMap();
  out.Set("errorCode", so::Value::String(code));
  out.Set("errorMessage", so::Value::String(message));
  return out;
}

inline so::Value BuildVideoBufferInfoJsValue(const VideoBufferInfo& info) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Reserve(10 + (info.audio ? 6 : 0) + (!info.decoderJson.empty() ? 1 : 0));
  const char* state = "immutable";
  if (info.state == VideoBufferState::Recording) state = "recording";
  else if (info.state == VideoBufferState::Finished) state = "finished";
  out.Set("bufferId", Value::String(info.bufferId));
  out.Set("kind", Value::String(info.kind == VideoKind::Live ? "liveVideoBuffer" : "offlineVideoBuffer"));
  out.Set("state", Value::String(state));
  out.Set("frameCount", Value::Int(info.frameCount));
  out.Set("liveEdgeUs", Value::Int(info.liveEdgeUs));
  out.Set("totalFramesWritten", Value::Int(info.totalFramesWritten));
  out.Set("ringEvictedFrames", Value::Int(info.ringEvictedFrames));
  // The JS bridge expects strings for these two legacy flags.
  out.Set("hasActiveSpool", Value::String(info.hasActiveSpool ? "true" : "false"));
  out.Set("seekableStartUs", Value::Int(info.seekableRange.startUs));
  out.Set("seekableEndUs", Value::Int(info.seekableRange.endUs));
  if (info.audio) {
    const auto& audio = *info.audio;
    out.Set("audioCodec", Value::String(audio.codecName.empty() ? AudioCodecName(audio.codec) : audio.codecName));
    out.Set("audioDecodable", Value::String(audio.decodable ? "true" : "false"));
    out.Set("audioSampleRate", Value::Int(audio.sampleRate));
    out.Set("audioChannels", Value::Int(audio.channels));
    out.Set("audioStartUs", Value::Int(info.audioRange.startUs));
    out.Set("audioDurationUs", Value::Int(info.audioRange.endUs > info.audioRange.startUs
                                            ? info.audioRange.endUs - info.audioRange.startUs : 0));
  }
  if (!info.decoderJson.empty()) out.Set("decoder", Value::String(info.decoderJson));
  return out;
}

inline so::Value BuildVideoDurationJsValue(const VideoFileProbe& probe) {
  auto out = so::Value::MakeMap();
  out.Set("durationUs", so::Value::Int(probe.durationUs));
  out.Set("isExact", so::Value::Bool(probe.durationExact));
  return out;
}

inline so::Value BuildVideoProbeJsValue(const VideoFileProbe& probe, std::string colorJson) {
  using so::Value;
  auto color = Value::MakeMap();
  color.Reserve(4);
  color.Set("primaries", Value::Int(probe.color.primaries));
  color.Set("transfer", Value::Int(probe.color.transfer));
  color.Set("matrix", Value::Int(probe.color.matrix));
  color.Set("range", Value::Int(probe.color.range));
  auto out = Value::MakeMap();
  out.Reserve(10);
  out.Set("inputFormatName", Value::String(probe.inputFormatName));
  out.Set("codecName", Value::String(probe.codecName));
  out.Set("codedWidth", Value::Int(probe.codedWidth));
  out.Set("codedHeight", Value::Int(probe.codedHeight));
  out.Set("displayWidth", Value::Int(probe.displayWidth));
  out.Set("displayHeight", Value::Int(probe.displayHeight));
  out.Set("rotation", Value::Int(probe.rotation));
  out.Set("color", std::move(color));
  out.Set("colorJson", Value::String(std::move(colorJson)));
  if (probe.audioCodecName && !probe.audioCodecName->empty()) {
    out.Set("audioCodecName", Value::String(*probe.audioCodecName));
  }
  return out;
}

inline so::Value BuildVideoAudioTapJsValue(int64_t mediaStartUs) {
  auto out = so::Value::MakeMap();
  out.Set("mediaStartUs", so::Value::Int(mediaStartUs));
  return out;
}

inline so::Value BuildVideoAudioJsValue(const AudioExtractResult& result, const std::string& id,
                                       int64_t durationUs, const std::string& storageKind) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Reserve(12);
  out.Set("bufferId", Value::String(id));
  out.Set("kind", Value::String("offlinePcmBuffer"));
  out.Set("state", Value::String("immutable"));
  out.Set("sampleRate", Value::Int(result.sampleRate));
  out.Set("channelCount", Value::Int(result.channels));
  out.Set("numSamples", Value::Int(result.numSamples));
  out.Set("durationUs", Value::Int(durationUs));
  out.Set("storageKind", Value::String(storageKind));
  out.Set("mediaStartUs", Value::Int(result.mediaStartUs));
  out.Set("sourceCodec", Value::String(result.sourceCodec));
  out.Set("sourceSampleRate", Value::Int(result.sourceSampleRate));
  out.Set("sourceChannels", Value::Int(result.sourceChannels));
  return out;
}

inline so::Value BuildVideoStillJsValue(const std::string& id) {
  auto out = so::Value::MakeMap();
  out.Set("imageBufferId", so::Value::String(id));
  return out;
}

inline so::Value BuildVideoImageJsValue(const ImageBridgeResult& result) {
  auto out = BuildVideoStillJsValue(result.imageBufferId);
  out.Set("frameCount", so::Value::Int(result.frameCount));
  return out;
}

inline so::Value BuildVideoSizeJsValue(int width, int height) {
  auto out = so::Value::MakeMap();
  out.Set("width", so::Value::Int(width));
  out.Set("height", so::Value::Int(height));
  return out;
}

inline so::Value BuildVideoExportJsValue(std::string outputKind, std::string outputPath,
                                        std::string report) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Reserve(3);
  out.Set("outputKind", Value::String(std::move(outputKind)));
  out.Set("outputPath", Value::String(std::move(outputPath)));
  out.Set("report", Value::String(std::move(report)));
  return out;
}

inline so::Value BuildVideoThumbnailsJsValue(const GpuThumbnails& result) {
  using so::Value;
  const size_t count = result.outPtsUs.size();
  if (result.sourceFrames.size() != count || result.sourcePtsUs.size() != count) {
    return BuildVideoErrorJsValue(kErrComposeInternal, "Incomplete thumbnail metadata");
  }
  auto frames = Value::MakeArray();
  frames.Reserve(count);
  for (size_t i = 0; i < count; ++i) {
    auto frame = Value::MakeMap();
    frame.Reserve(3);
    frame.Set("outPtsUs", Value::Int(result.outPtsUs[i]));
    frame.Set("sourceFrameIndex", Value::Int(result.sourceFrames[i]));
    frame.Set("sourcePtsUs", Value::Int(result.sourcePtsUs[i]));
    frames.Push(std::move(frame));
  }
  auto out = BuildVideoStillJsValue(result.imageBufferId);
  out.Reserve(7);
  out.Set("width", Value::Int(result.width));
  out.Set("height", Value::Int(result.height));
  out.Set("renderer", Value::String(result.renderer));
  out.Set("decodePath", Value::String(result.decodePath));
  out.Set("renderMs", Value::Double(result.renderMs));
  out.Set("frames", std::move(frames));
  return out;
}

}  // namespace sherpa_onnx::video
