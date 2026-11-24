#include "encode/VideoExportSession.h"

#include "VideoFrameAccess.h"
#include "VideoLog.h"
#include "VideoRegistry.h"
#include "audio/VideoAudioExtractor.h"
#include "mix/AudioMixer.h"
#include "mix/MixRender.h"
#include "codec/CodecRuntime.h"
#include "codec/CodecSelector.h"
#include "core/ColorConvert.h"
#include "demux/BitstreamUtil.h"
#include "encode/EncoderBackend.h"
#include "compose/SceneBuilder.h"
#include "encode/ExportMux.h"
#include "encode/CompositionSources.h"
#include "encode/GpuExportVideo.h"
#include "live/LiveVideoEntry.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <fcntl.h>
#include <memory>
#include <unistd.h>
#include <vector>
#include <cstdlib>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
}
#endif

namespace sherpa_onnx {
namespace video {

const char* ExportPhaseName(ExportPhase phase) {
  switch (phase) {
    case ExportPhase::Audio:
      return "audio";
    case ExportPhase::Finishing:
      return "finishing";
    case ExportPhase::Paused:
      return "paused";
    case ExportPhase::Resumed:
      return "resumed";
    case ExportPhase::Video:
    default:
      return "video";
  }
}

namespace {

std::string JsonString(const std::string& v) {
  std::string o = "\"";
  for (char c : v) {
    if (c == '"' || c == '\\') {
      o += '\\';
      o += c;
    } else if (static_cast<unsigned char>(c) < 0x20) {
      o += ' ';
    } else {
      o += c;
    }
  }
  return o + "\"";
}

}  // namespace

std::string ExportReportToJson(const ExportReport& r) {
  std::string j = "{";
  j += "\"renderer\":" + JsonString(r.renderer);
  j += ",\"decodePath\":" + JsonString(r.decodePath);
  j += ",\"encoderInput\":" + JsonString(r.encoderInput);
  j += ",\"encoderInputReason\":" + JsonString(r.encoderInputWhy);
  j += ",\"colourPlan\":" + JsonString(r.colourPlan);
  j += ",\"colour\":{\"primaries\":" + std::to_string(r.color.primaries) +
       ",\"transfer\":" + std::to_string(r.color.transfer) +
       ",\"matrix\":" + std::to_string(r.color.matrix) +
       ",\"range\":" + std::to_string(r.color.range) + "}";
  j += ",\"width\":" + std::to_string(r.width);
  j += ",\"height\":" + std::to_string(r.height);
  j += ",\"durationUs\":" + std::to_string(r.durationUs);
  j += ",\"frames\":" + std::to_string(r.frames);
  j += ",\"videoMs\":" + std::to_string(static_cast<int64_t>(r.videoMs + 0.5));
  j += ",\"setupMs\":" + std::to_string(static_cast<int64_t>(r.setupMs + 0.5));
  j += ",\"renderMs\":" + std::to_string(static_cast<int64_t>(r.renderMs + 0.5));
  j += ",\"encoderWaitMs\":" + std::to_string(static_cast<int64_t>(r.encoderWaitMs + 0.5));
  j += ",\"bindMs\":" + std::to_string(static_cast<int64_t>(r.bindMs + 0.5));
  j += ",\"sceneMs\":" + std::to_string(static_cast<int64_t>(r.sceneMs + 0.5));
  j += ",\"recordMs\":" + std::to_string(static_cast<int64_t>(r.recordMs + 0.5));
  j += ",\"submitMs\":" + std::to_string(static_cast<int64_t>(r.submitMs + 0.5));
  j += ",\"presentMs\":" + std::to_string(static_cast<int64_t>(r.presentMs + 0.5));
  j += ",\"decodeWaits\":" + std::to_string(r.decodeWaits);
  j += ",\"decodedFrames\":" + std::to_string(r.decodedFrames);
  j += ",\"decoderSeeks\":" + std::to_string(r.decoderSeeks);
  j += ",\"decoders\":" + std::to_string(r.decoders);
  j += ",\"configAfterFrames\":" + std::to_string(r.configAfterFrames);
  j += ",\"configByFlush\":" + std::string(r.configByFlush ? "true" : "false");
  j += ",\"pauses\":" + std::to_string(r.pauses);
  return j + "}";
}

namespace {

#ifdef HAVE_FFMPEG
bool Cancelled(std::atomic<bool>* flag) {
  return flag != nullptr && flag->load();
}

/** Emits progress only when the percent or the phase changes; never goes back. */
class ProgressReporter {
 public:
  explicit ProgressReporter(VideoExportSession::ProgressFn fn)
      : fn_(std::move(fn)) {}

  void Report(int percent, int64_t encodedUs, ExportPhase phase) {
    if (!fn_) {
      return;
    }
    percent = std::clamp(percent, last_ < 0 ? 0 : last_, 99);
    if (percent == last_ && phase == phase_) {
      return;
    }
    last_ = percent;
    phase_ = phase;
    fn_(percent, encodedUs, phase);
  }

  void Done(int64_t encodedUs) {
    if (fn_) {
      fn_(100, encodedUs, ExportPhase::Finishing);
    }
  }

 private:
  VideoExportSession::ProgressFn fn_;
  int last_ = -1;
  ExportPhase phase_ = ExportPhase::Audio;
};

bool HasAudio(const std::shared_ptr<VideoEntry>& e) {
  return e && e->audioTrack() != nullptr && e->audioTrack()->decodable &&
         e->audioTimeline() != nullptr && !e->audioTimeline()->empty();
}

/** E24: the composition's sources as the mixer sees them. */
std::vector<mix::CompositionAudioSource> AudioSourcesOf(const LoadedComposition& loaded) {
  std::vector<mix::CompositionAudioSource> out;
  for (size_t k = 0; k < loaded.sourceCount(); ++k) {
    mix::CompositionAudioSource a;
    a.id = loaded.ids[k];
    a.hasAudio = HasAudio(loaded.videos[k]);
    if (a.hasAudio) a.audioEndUs = loaded.videos[k]->audioTimeline()->endUs();
    out.push_back(a);
  }
  return out;
}

std::vector<mix::CompositionLayerSound> LayerSoundsOf(const LoadedComposition& loaded) {
  std::vector<mix::CompositionLayerSound> out;
  for (const auto& l : loaded.spec.layers) {
    mix::CompositionLayerSound s;
    s.source = l.layer.sourceIndex;
    s.fromUs = l.layer.fromUs;
    s.toUs = l.layer.toUs;
    s.sourceInUs = l.layer.sourceInUs;
    s.volume = l.volume;
    out.push_back(s);
  }
  return out;
}

/**
 * The composition's own sound cut like the picture: a mix with one clip per
 * source piece of the plan (from that piece's source), placed where the piece
 * starts on the output timeline, and one clip per video layer with its volume
 * (E24). Blanks, stills and ranges no track covers are silence. Mono or
 * stereo like the tracks, at the clip's rate (48 kHz when only layers sound).
 */
Status TrackMixSource(const LoadedComposition& loaded, const ExportPlan& plan, int rate,
                      int channels, std::atomic<bool>* cancel, ProgressReporter* progress,
                      int phaseSpan, std::shared_ptr<ExportPcmSource>* out) {
  const mix::MixPlan mp = mix::CompositionMixPlan(plan, AudioSourcesOf(loaded),
                                                  LayerSoundsOf(loaded), rate, channels);
  auto st = mix::ValidateMixPlan(mp);
  if (!st.ok) {
    return st;
  }
  mix::SourceStore store(rate, mp.channels, VideoRegistry::Instance().cacheDir());
  store.SetExactVideoRanges(true);
  const auto needs = mix::SourceNeeds(mp);
  std::vector<mix::SourcePtr> sources;
  for (size_t i = 0; i < needs.size(); ++i) {
    auto src = store.Acquire(needs[i], cancel);
    if (!src.ok()) {
      return src.status;
    }
    sources.push_back(std::move(src.value));
    progress->Report(static_cast<int>((i + 1) * phaseSpan / needs.size()), 0,
                     ExportPhase::Audio);
  }
  auto compiled = std::make_shared<mix::CompiledMix>();
  st = mix::CompileMix(mp, sources, compiled.get());
  if (!st.ok) {
    return st;
  }
  *out = std::make_shared<mix::MixPcmSource>(std::move(compiled));
  return Status::Ok();
}
#endif  // HAVE_FFMPEG

}  // namespace

Status VideoExportSession::Run(const std::string& bufferId,
                               const std::string& outPath,
                               const std::string& format,
                               VideoExportOptions& opts,
                               std::atomic<bool>* cancel, ProgressFn progressFn) {
  if (bufferId.empty() || outPath.empty()) {
    return Status::Fail(kErrInvalidArgument, "export path");
  }
  if (format != "mp4" && format != "mov" && format != "mkv" &&
      format != "webm") {
    return Status::Fail(kErrInvalidArgument, "export format");
  }
  if (opts.codec == VideoCodec::Vp9 && format != "webm" && format != "mkv") {
    return Status::Fail(kErrInvalidArgument,
                        "codec vp9 requires format webm or mkv");
  }
  if (opts.audioSource == ExportAudioSource::Pcm &&
      (!opts.audioPcm || opts.audioPcm->sampleRate() <= 0)) {
    return Status::Fail(kErrInvalidArgument, "audio buffer missing");
  }
  for (size_t i = 0; i < opts.textTracks.size(); ++i) {
    if (!ContainerSupportsTextCodec(format, opts.textTracks[i].codec)) {
      return Status::Fail(
          kErrInvalidArgument,
          "text track " + std::to_string(i) + ": " +
              ExportTextCodecName(opts.textTracks[i].codec) + " cannot go into " + format);
    }
  }
  auto entry = VideoRegistry::Instance().Get(bufferId);
  if (!entry) {
    return Status::Fail(kErrBufferNotFound, bufferId);
  }
  if (entry->state() == VideoBufferState::Recording) {
    return Status::Fail(kErrInvalidState, "recording live has no export");
  }
  if (!entry->timeline() || entry->timeline()->empty()) {
    return Status::Fail(kErrInvalidArgument, "empty timeline");
  }
  VIDEO_LOGI(
      "video.export begin format=%s codec=%s buffer=%s audio=%d segments=%zu "
      "blanks=%zu overlays=%zu",
      format.c_str(), VideoCodecName(opts.codec), bufferId.c_str(),
      static_cast<int>(opts.audioSource), opts.segments.size(),
      static_cast<size_t>(std::count_if(
          opts.segments.begin(), opts.segments.end(),
          [](const ExportRange& r) { return r.isBlank(); })),
      opts.overlays.size());
#ifndef HAVE_FFMPEG
  (void)cancel;
  (void)progressFn;
  return Status::Fail(kErrFfmpegDisabled, "exportVideo mux");
#else
  if (Cancelled(cancel)) {
    return Status::Fail(kErrCancelled, "export");
  }
  ProgressReporter progress(std::move(progressFn));

  const int64_t tlStart = entry->timeline()->startUs();
  const int64_t tlEnd = entry->timeline()->endUs();
  // E24: the further sources (videos, images) and the layers.
  LoadedComposition loaded;
  {
    auto st = LoadComposition(opts.compositionJson, entry, bufferId, &loaded);
    if (!st.ok) {
      return st;
    }
  }
  std::vector<ExportRange> ranges = opts.segments;
  if (ranges.empty()) {
    ExportRange r;
    r.fromUs = std::max(opts.fromUs, tlStart);
    r.toUs = opts.toUs < 0 ? tlEnd : opts.toUs;
    if (r.toUs <= r.fromUs) {
      return Status::Fail(kErrInvalidArgument, "empty export range");
    }
    ranges.push_back(r);
  }
  const VideoTrackInfo& srcTrack = entry->packets()->track();
  const int fps = compose::ExportFps(entry->timeline(), srcTrack.nominalFps);
  // Range rule (see Timeline::FirstSampleAtOrAfterMid): a piece is the whole
  // frames whose midpoint lies in its range. Picture and sound are both cut
  // at the edges of those frames, so every piece's audio is exactly as long as
  // its picture and A/V stays aligned at every seam.
  ExportPlan plan;
  {
    auto st = BuildLoadedPlan(loaded, ranges, fps, &plan);
    if (!st.ok) {
      return st;
    }
  }

  // Sound first: decoding the clip's track for the exported ranges.
  std::shared_ptr<ExportPcmSource> pcm;
  int audioSpan = 0;
  if (opts.audioSource == ExportAudioSource::Pcm) {
    pcm = opts.audioPcm;
  } else if (opts.audioSource == ExportAudioSource::Track &&
             std::any_of(loaded.videos.begin(), loaded.videos.end(), HasAudio)) {
    audioSpan = 5;
    // The clip's rate and channels; with sources or layers stereo, and 48 kHz
    // when the clip itself has no track.
    const bool own = HasAudio(entry);
    const int rate = own && entry->audioTrack()->sampleRate > 0
                         ? entry->audioTrack()->sampleRate
                         : 48000;
    int channels = own ? std::clamp(entry->audioTrack()->channels, 1, 2) : 1;
    for (const auto& v : loaded.videos) {
      if (v != entry && HasAudio(v)) channels = std::max(channels, std::clamp(v->audioTrack()->channels, 1, 2));
    }
    progress.Report(0, 0, ExportPhase::Audio);
    auto st = TrackMixSource(loaded, plan, rate, channels, cancel, &progress,
                             audioSpan, &pcm);
    if (!st.ok) {
      return st;
    }
  }

  // The picture on the GPU compositor (G5), muxed with the sound above.
  GpuExportJob job;
  job.bufferId = bufferId;
  job.entry = entry;
  job.outPath = outPath;
  job.format = format;
  job.opts = &opts;
  job.plan = &plan;
  job.loaded = &loaded;
  job.fps = fps;
  job.pcm = pcm.get();
  job.cancel = cancel;
  const int64_t planUs = plan.durationUs;
  job.progress = [&progress, audioSpan, planUs](int64_t encodedUs, ExportPhase phase) {
    if (phase != ExportPhase::Finishing) {
      const int64_t clamped = std::clamp<int64_t>(encodedUs, 0, planUs);
      progress.Report(audioSpan + static_cast<int>((clamped * (99 - audioSpan)) /
                                                   std::max<int64_t>(planUs, 1)),
                      encodedUs, phase);
    } else {
      progress.Report(99, encodedUs, phase);
    }
  };
  auto st = RunGpuExportVideo(job);
  if (!st.ok) {
    return st;
  }
  progress.Done(planUs);
  return Status::Ok();
#endif
}

}  // namespace video
}  // namespace sherpa_onnx
