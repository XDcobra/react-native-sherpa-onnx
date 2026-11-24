#include "encode/VideoExportSession.h"

#include "VideoFrameAccess.h"
#include "VideoLog.h"
#include "VideoRegistry.h"
#include "audio/VideoAudioExtractor.h"
#include "codec/CodecRuntime.h"
#include "codec/CodecSelector.h"
#include "core/ColorConvert.h"
#include "core/Uuid.h"
#include "demux/BitstreamUtil.h"
#include "encode/EncoderBackend.h"
#include "compose/SceneBuilder.h"
#include "encode/ExportMux.h"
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

int64_t FramesAt(int64_t us, int rate) {
  return static_cast<int64_t>(
      std::llround(static_cast<double>(us) * rate / 1000000.0));
}

/**
 * Decodes the clip's audio for every piece into one PCM source in output
 * order; each piece covers exactly its duration (silence for a blank and where
 * the track has no audio, e.g. before a late audio start).
 */
Status ExtractTrackAudio(const std::shared_ptr<VideoEntry>& entry,
                         const ExportPlan& plan, int rate,
                         std::atomic<bool>* cancel, ProgressReporter* progress,
                         int phaseSpan,
                         std::shared_ptr<ConcatPcmSource>* out) {
  auto concat = std::make_shared<ConcatPcmSource>(rate);
  const std::string dir = VideoRegistry::Instance().cacheDir();
  const size_t n = plan.pieces.size();
  for (size_t i = 0; i < n; ++i) {
    const ExportPiece& p = plan.pieces[i];
    const int64_t length =
        FramesAt(p.outEndUs(), rate) - FramesAt(p.outStartUs, rate);
    if (p.blank) {
      auto ap = concat->Append({"", 0, 0, length});
      if (!ap.ok) {
        return ap;
      }
      progress->Report(static_cast<int>((i + 1) * phaseSpan / n), 0,
                       ExportPhase::Audio);
      continue;
    }
    const std::string path = (dir.empty() ? std::string("/tmp") : dir) +
                             "/vid_exp_" + UuidV4() + ".f32";
    AudioExtractOptions a;
    a.rangeStartUs = p.srcFromUs;
    a.rangeEndUs = p.srcToUs;
    a.targetSampleRate = rate;
    AudioExtractResult res;
    auto st = VideoAudioExtractor::Run(
        entry, a, path, cancel,
        [&](int pct, int64_t) {
          progress->Report(static_cast<int>((i * 100 + pct) * phaseSpan /
                                            (n * 100)),
                           0, ExportPhase::Audio);
        },
        &res);
    if (!st.ok) {
      unlink(path.c_str());
      if (st.errorCode == kErrCancelled) {
        return st;
      }
      if (st.errorCode == kErrInvalidArgument ||
          st.errorCode == kErrAudioDecodeFailed) {
        // The track has no audio in this range (it ends early or starts late).
        VIDEO_LOGI("video.export piece %zu: no audio in range (%s), silence", i,
                   st.errorMessage.c_str());
        auto ap = concat->Append({"", 0, 0, length});
        if (!ap.ok) {
          return ap;
        }
        continue;
      }
      return st;
    }
    ConcatPcmSource::Part part;
    part.path = path;
    part.lead = std::max<int64_t>(0, FramesAt(res.mediaStartUs - p.srcFromUs, rate));
    part.available = res.numSamples;
    part.length = length;
    auto ap = concat->Append(std::move(part));
    if (!ap.ok) {
      unlink(path.c_str());
      return ap;
    }
  }
  *out = std::move(concat);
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
  ExportPlan plan;
  {
    auto st = BuildExportPlan(ranges, tlStart, tlEnd, &plan);
    if (!st.ok) {
      return st;
    }
  }

  const VideoTrackInfo& srcTrack = entry->packets()->track();
  const int fps = compose::ExportFps(entry->timeline(), srcTrack.nominalFps);
  // Range rule (see Timeline::FirstSampleAtOrAfterMid): a piece is the whole
  // frames whose midpoint lies in its range. Picture and sound are both cut
  // at the edges of those frames, so every piece's audio is exactly as long as
  // its picture and A/V stays aligned at every seam.
  compose::SnapPlanToFrames(entry->timeline(), fps, &plan);

  // Sound first: decoding the clip's track for the exported ranges.
  std::shared_ptr<ExportPcmSource> pcm;
  int audioSpan = 0;
  if (opts.audioSource == ExportAudioSource::Pcm) {
    pcm = opts.audioPcm;
  } else if (opts.audioSource == ExportAudioSource::Track &&
             entry->audioTrack() != nullptr && entry->audioTrack()->decodable &&
             entry->audioTimeline() != nullptr &&
             !entry->audioTimeline()->empty()) {
    audioSpan = 5;
    const int rate = entry->audioTrack()->sampleRate > 0
                         ? entry->audioTrack()->sampleRate
                         : 48000;
    std::shared_ptr<ConcatPcmSource> concat;
    progress.Report(0, 0, ExportPhase::Audio);
    auto st = ExtractTrackAudio(entry, plan, rate, cancel, &progress, audioSpan,
                                &concat);
    if (!st.ok) {
      return st;
    }
    pcm = std::move(concat);
  }

  // The picture on the GPU compositor (G5), muxed with the sound above.
  GpuExportJob job;
  job.bufferId = bufferId;
  job.entry = entry;
  job.outPath = outPath;
  job.format = format;
  job.opts = &opts;
  job.plan = &plan;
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
