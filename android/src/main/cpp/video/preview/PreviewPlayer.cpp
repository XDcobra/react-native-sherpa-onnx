#include "preview/PreviewPlayer.h"

#include "VideoLog.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecPolicy.h"
#include "codec/CodecRuntime.h"
#include "core/Timeline.h"
#include "core/Uuid.h"
#include "image/ImageRegistry.h"
#include "compose/GpuExportPlatform.h"
#include "compose/SceneBuilder.h"
#include "preview/CompositorRenderer.h"
#include "preview/LayerSources.h"
#include "preview/SurfaceHandOver.h"
#include "mix/AudioMixer.h"
#include "mix/MixBridge.h"
#include "VideoRegistry.h"

#ifdef __ANDROID__
#include "platform/android/EglPreviewPresenter.h"
#include "platform/android/FfmpegSurfaceRenderer.h"
#include "platform/android/MediaCodecSurfaceRenderer.h"
#include <android/native_window.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <sstream>

#if defined(__APPLE__)
#include <mach/mach_time.h>
#endif
#if defined(__linux__) || defined(__ANDROID__)
#include <time.h>
#endif

namespace sherpa_onnx {
namespace video {
namespace preview {

namespace {

/** Close the renderer that holds the view and drop it (`CloseHeld` of the shared slot). */
void CloseHeld(std::shared_ptr<IVideoRenderer>& slot) {
  if (slot) {
    slot->Close();
    slot.reset();
  }
}

int64_t HostNowNs() {
#if defined(__APPLE__)
  static mach_timebase_info_data_t tb;
  static bool once = false;
  if (!once) {
    mach_timebase_info(&tb);
    once = true;
  }
  return static_cast<int64_t>(mach_absolute_time() * tb.numer / tb.denom);
#elif defined(__linux__) || defined(__ANDROID__)
  struct timespec ts {};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
#else
  using namespace std::chrono;
  return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch())
      .count();
#endif
}

std::string AudioStatusJson(const PreviewPlayer& p, const VideoBufferInfo& info) {
  const auto d = p.state().audioDecision;
  if (d == AudioDecision::Off || p.state().audioOff) {
    return "{\"status\":\"off\"}";
  }
  if (d == AudioDecision::Absent) {
    return "{\"status\":\"unavailable\",\"reason\":\"absent\","
           "\"code\":\"VIDEO_NO_AUDIO_TRACK\",\"codec\":null}";
  }
  if (d == AudioDecision::Unsupported) {
    std::string codec = "null";
    if (info.audio) {
      codec = std::string("\"") +
              (info.audio->codecName.empty()
                   ? AudioCodecName(info.audio->codec)
                   : info.audio->codecName) +
              "\"";
    }
    return "{\"status\":\"unavailable\",\"reason\":\"unsupportedCodec\","
           "\"code\":\"VIDEO_AUDIO_CODEC_UNSUPPORTED\",\"codec\":" +
           codec + "}";
  }
  std::string codec = "unknown";
  int sr = 0, ch = 0;
  if (info.audio) {
    codec = info.audio->codecName.empty() ? AudioCodecName(info.audio->codec)
                                          : info.audio->codecName;
    sr = info.audio->sampleRate;
    ch = info.audio->channels;
  }
  const char* st = p.muted() ? "muted" : "playing";
  std::ostringstream o;
  o << "{\"status\":\"" << st << "\",\"codec\":\"" << codec
    << "\",\"sampleRate\":" << sr << ",\"channels\":" << ch << "}";
  return o.str();
}

}  // namespace

PreviewPlayer::PreviewPlayer(std::string id, std::shared_ptr<VideoEntry> entry,
                             PreviewPlayerOptions opts)
    : id_(std::move(id)), entry_(std::move(entry)), opts_(std::move(opts)) {
  state_.audioRequired = opts_.controller.audioRequired;
  state_.audioOff = opts_.controller.audioOff;
  state_.loop = opts_.controller.loop;
  desiredLoop_.store(opts_.controller.loop);
  state_.pauseOnBackground = opts_.controller.pauseOnBackground;
  state_.isLive = opts_.controller.isLive;
  state_.liveTargetLatencyUs = opts_.controller.liveTargetLatencyUs;
  state_.liveMaxLatencyUs = opts_.controller.liveMaxLatencyUs;
  state_.audioDecision = opts_.audioDecision;
  state_.noAudio = opts_.audioDecision != AudioDecision::Track;
  state_.audioPlayable = opts_.audioDecision == AudioDecision::Track;
  volume_ = opts_.volume;
  muted_ = opts_.muted;
  if (entry_) {
    auto info = entry_->Info();
    state_.isRecording = info.state == VideoBufferState::Recording;
    state_.seekableStartUs = info.seekableRange.startUs;
    state_.seekableEndUs = info.seekableRange.endUs;
    state_.liveEdgeUs = info.liveEdgeUs;
  }
  clock_ = std::make_unique<MonotonicClock>();
}

PreviewPlayer::~PreviewPlayer() {
  StopPump();
#ifdef __ANDROID__
  // Close the renderer before the window goes: its producer must disconnect.
  vfeed_.reset();
  video_ = nullptr;
  ownedVideo_.reset();
  if (window_ != nullptr) {
    ANativeWindow_release(window_);
    window_ = nullptr;
  }
#endif
}

int64_t PreviewPlayer::NowNs() const { return HostNowNs(); }

HandleResult PreviewPlayer::Post(const PreviewInput& input, int64_t nowMediaUs,
                                 int64_t nowNs) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  // Apply the latest setLoop even if it raced with this Post (JS can enable
  // loop while Playing; the pump may already be inside Handle/EOS).
  state_.loop = desiredLoop_.load();
  state_.noVideoRenderer = video_ == nullptr;
  PreviewInput resolved = input;
  if (input.kind == PreviewInputKind::StepFrame) {
    bool atEdge = false;
    int64_t toIdx = -1;
    int64_t targetUs =
        input.stepDir < 0 ? nowMediaUs - 1 : nowMediaUs + 1;
    const Timeline* tl = entry_ ? entry_->timeline() : nullptr;
    if (timing_) {
      // A composition steps over its output frames (blanks included), from
      // the frame shown at the position: the last one that started at or
      // before it (`FrameNear` is the nearest one, a frame ahead past a
      // frame's middle).
      compose::OutputFrame cur;
      bool found = timing_->FrameNear(nowMediaUs, &cur).ok;
      if (found && cur.outPtsUs > nowMediaUs && cur.index > 0) {
        found = timing_->FrameAt(cur.index - 1, &cur).ok;
      }
      if (found) {
        const int64_t idx = cur.index + input.stepDir;
        compose::OutputFrame next;
        if (idx < 0 || idx >= timing_->frameCount() || !timing_->FrameAt(idx, &next).ok) {
          atEdge = true;
        } else {
          targetUs = next.outPtsUs;
        }
      }
    } else if (tl) {
      toIdx = tl->NeighborSample(nowMediaUs, input.stepDir, &atEdge);
      SampleEntry s;
      if (toIdx >= 0 && tl->Get(toIdx, &s).ok) {
        targetUs = s.ptsUs;
      }
    }
    if (atEdge) {
      HandleResult edge;
      edge.state = state_;
      return edge;
    }
    resolved.tUs = targetUs;
    resolved.hasTarget = true;
  }
  auto r = PlaybackController::Handle(state_, resolved, nowMediaUs, nowNs);
  if (r.status.ok) {
    const PreviewState prev = state_.state;
    r.state.loop = desiredLoop_.load();
    state_ = r.state;
    ExecuteEffects(r.effects);
    if (prev != state_.state) {
      std::ostringstream j;
      j << "{\"state\":\"" << PreviewStateName(state_.state)
        << "\",\"previousState\":\"" << PreviewStateName(prev)
        << "\",\"positionMs\":" << (state_.positionUs / 1000) << "}";
      Emit("stateChanged", j.str());
    }
  } else {
    VIDEO_LOGW("video.preview.reject id=%s input=%s state=%s code=%s msg=%s",
               id_.c_str(), PreviewInputKindName(input.kind),
               PreviewStateName(state_.state), r.status.errorCode.c_str(),
               r.status.errorMessage.c_str());
  }
  return r;
}

void PreviewPlayer::SetClock(std::unique_ptr<IPlaybackClock> clock) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  clock_ = std::move(clock);
  if (clock_ && clockRate_ > 0) clock_->SetRate(clockRate_, state_.positionUs);
}

void PreviewPlayer::SetAudioRenderer(IAudioRenderer* r) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (r != audio_) afeed_.reset();
  audio_ = r;
}

void PreviewPlayer::TakeAudioRenderer(std::unique_ptr<IAudioRenderer> r) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  // The feeder holds the old output: it goes before that output does.
  afeed_.reset();
  ownedAudio_ = std::move(r);
  audio_ = ownedAudio_.get();
}

void PreviewPlayer::Emit(const std::string& type, const std::string& json) {
  PreviewRegistry::Instance().Emit(type, id_, json);
}

void PreviewPlayer::EmitProgress(bool force) {
  const int64_t posMs = state_.positionUs / 1000;
  const int intervalMs =
      opts_.progressIntervalMs < 50
          ? 50
          : (opts_.progressIntervalMs > 5000 ? 5000 : opts_.progressIntervalMs);
  const int64_t intervalNs = static_cast<int64_t>(intervalMs) * 1'000'000LL;
  const int64_t nowNs = NowNs();
  if (!force) {
    if (posMs == lastEmittedPosMs_) return;
    if (lastProgressEmitNs_ > 0 && nowNs - lastProgressEmitNs_ < intervalNs) {
      return;
    }
  }
  lastEmittedPosMs_ = posMs;
  lastProgressEmitNs_ = nowNs;
  const int64_t wallMs =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count();
  std::ostringstream j;
  j << "{\"positionMs\":" << posMs << ",\"seekableRange\":{\"startMs\":"
    << (state_.seekableStartUs / 1000) << ",\"endMs\":"
    << (state_.seekableEndUs / 1000) << "},\"liveEdgeMs\":";
  if (state_.isLive) {
    j << (state_.liveEdgeUs / 1000);
  } else {
    j << "null";
  }
  j << ",\"nativeTimestampMs\":" << wallMs << "}";
  Emit("progress", j.str());
}

void PreviewPlayer::SetVolume(float v) {
  volume_ = v < 0 ? 0 : (v > 1 ? 1 : v);
  if (audio_) audio_->SetVolume(muted_ ? 0.f : volume_);
}

void PreviewPlayer::SetMuted(bool muted) {
  muted_ = muted;
  if (audio_) audio_->SetVolume(muted_ ? 0.f : volume_);
}

void PreviewPlayer::SetLoop(bool loop) {
  desiredLoop_.store(loop);
  std::lock_guard<std::recursive_mutex> lock(mu_);
  state_.loop = loop;
  opts_.controller.loop = loop;
  if (loop && state_.state == PreviewState::Ended) {
    PreviewInput in;
    in.kind = PreviewInputKind::Play;
    Post(in, state_.positionUs, NowNs());
  }
}

std::string PreviewPlayer::SnapshotJson() const {
  // The renderer can be replaced on another thread (view attach / detach).
  std::lock_guard<std::recursive_mutex> lock(mu_);
  VideoBufferInfo info;
  if (entry_) info = entry_->Info();
  const int64_t posMs = state_.positionUs / 1000;
  const bool liveRec = state_.isLive && state_.isRecording;
  std::ostringstream o;
  o << "{\"playerId\":\"" << id_ << "\",\"bufferId\":\""
    << (entry_ ? entry_->id() : "") << "\",\"bufferKind\":\""
    << (info.kind == VideoKind::Live ? "liveVideoBuffer" : "offlineVideoBuffer")
    << "\",\"state\":\"" << PreviewStateName(state_.state)
    << "\",\"positionMs\":" << posMs << ",\"durationMs\":";
  if (liveRec) {
    o << "null";
  } else if (timing_) {
    o << (timing_->durationUs() / 1000);
  } else {
    o << (info.seekableRange.endUs / 1000);
  }
  o << ",\"seekableRange\":{\"startMs\":" << (state_.seekableStartUs / 1000)
    << ",\"endMs\":" << (state_.seekableEndUs / 1000) << "},\"liveEdgeMs\":";
  if (state_.isLive) {
    o << (state_.liveEdgeUs / 1000);
  } else {
    o << "null";
  }
  o << ",\"atLiveEdge\":" << (state_.atLiveEdge ? "true" : "false")
    << ",\"playbackRate\":1,\"videoAttached\":"
    << (state_.videoAttached ? "true" : "false") << ",\"audio\":"
    << AudioStatusJson(*this, info) << ",\"stats\":{\"framesRendered\":";
  VideoRenderStats st;
  if (video_) st = video_->stats();
  const int64_t underruns = audio_ ? audio_->UnderrunCount() : 0;
  o << st.rendered << ",\"framesDropped\":" << st.dropped
    << ",\"audioUnderruns\":" << (underruns > 0 ? underruns : 0)
    << ",\"mixAttached\":" << (audioProvider_ ? "true" : "false")
    << ",\"avOffsetMs\":" << st.avOffsetMsMean << ",\"renderer\":" << RendererJson()
    << ",\"sync\":" << SyncJson() << "}";
  int vw = 0;
  int vh = 0;
  if (VideoSize(&vw, &vh)) {
    o << ",\"videoSize\":{\"width\":" << vw << ",\"height\":" << vh << "}";
  }
  if (timing_) {
    o << ",\"composition\":{\"durationMs\":" << (timing_->durationUs() / 1000)
      << ",\"frames\":" << timing_->frameCount() << ",\"fps\":" << timing_->fps()
      << ",\"pieces\":" << timing_->plan().pieces.size() << ",\"overlays\":"
      << (composition_ ? composition_->overlays.size() : 0) << ",\"audio\":\""
      << (composition_ && composition_->audio == CompositionAudio::None
              ? "none"
              : (audioProvider_ && !trackMixer_ ? "mix" : "track"))
      << "\"}";
  }
  o << "}";
  return o.str();
}

bool PreviewPlayer::VideoSize(int* width, int* height) const {
  if (!entry_ || !entry_->packets()) return false;
  const VideoTrackInfo& t = entry_->packets()->track();
  if (t.codedWidth <= 0 || t.codedHeight <= 0) return false;
  compose::FramingSpec spec;
  if (!compose::ParseFraming(opts_.framing, 1, &spec).ok ||
      !compose::ValidateCanvas(spec.canvas).ok) {
    spec = compose::FramingSpec{};
  }
  compose::CanvasOutputSize(spec.canvas, t.displayWidth, t.displayHeight, t.codedWidth,
                            t.codedHeight, t.transform.rotationDegrees, 0, width, height);
  return true;
}

namespace {

std::string JsonEscape(const std::string& s) {
  std::string o;
  o.reserve(s.size() + 2);
  for (char c : s) {
    if (c == '"' || c == '\\') {
      o += '\\';
      o += c;
    } else if (static_cast<unsigned char>(c) < 0x20) {
      o += ' ';
    } else {
      o += c;
    }
  }
  return o;
}

std::string Num(double v) {
  if (!std::isfinite(v)) return "null";
  char b[48];
  std::snprintf(b, sizeof(b), "%.3f", v);
  return b;
}

std::string ErrorJson(const char* code, const std::string& message) {
  return std::string("{\"errorCode\":\"") + code + "\",\"message\":\"" + JsonEscape(message) +
         "\"}";
}

}  // namespace

void PreviewPlayer::RecordFrameShown() {
  const int64_t now = NowNs();
  std::lock_guard<std::mutex> l(shownMu_);
  shownNs_.push_back(now);
  while (!shownNs_.empty() && now - shownNs_.front() > 1'000'000'000LL) shownNs_.pop_front();
}

std::string PreviewPlayer::RendererJson() const {
  if (video_ == nullptr) return "null";
  double fps = 0;
  {
    const int64_t now = NowNs();
    std::lock_guard<std::mutex> l(shownMu_);
    for (int64_t t : shownNs_) fps += now - t <= 1'000'000'000LL ? 1 : 0;
  }
  std::ostringstream o;
  o << "{\"requested\":\"" << RendererModeName(opts_.renderer) << "\",\"fps\":" << fps;
  if (const auto* c = dynamic_cast<const CompositorRenderer*>(video_)) {
    const CompositorReadouts r = c->readouts();
    o << ",\"kind\":\"compositor\",\"framesPresented\":" << r.presented
      << ",\"framesDropped\":" << r.dropped << ",\"prerollSkipped\":" << r.prerollSkipped
      << ",\"gpuMsPerFrame\":" << Num(r.gpuMsPerFrame)
      << ",\"renderMsPerFrame\":" << Num(r.renderMsPerFrame)
      << ",\"bindMsPerFrame\":" << Num(r.bindMsPerFrame) << ",\"gpu\":\"" << JsonEscape(r.gpu)
      << "\",\"decoders\":[";
    if (!r.decoder.empty()) {
      o << "{\"provider\":\"" << JsonEscape(r.decoder) << "\",\"path\":\""
        << JsonEscape(r.decodePath) << "\",\"source\":0}";
    }
    // E24: the further sources' decoders, `k:provider/path/tier;…`.
    std::istringstream layers(r.sourceDecoders);
    std::string item;
    while (std::getline(layers, item, ';')) {
      const size_t colon = item.find(':');
      const size_t slash1 = item.find('/', colon == std::string::npos ? 0 : colon);
      const size_t slash2 = slash1 == std::string::npos ? std::string::npos : item.find('/', slash1 + 1);
      if (colon == std::string::npos || slash2 == std::string::npos) continue;
      o << ",{\"provider\":\"" << JsonEscape(item.substr(colon + 1, slash1 - colon - 1))
        << "\",\"path\":\"" << JsonEscape(item.substr(slash1 + 1, slash2 - slash1 - 1))
        << "\",\"tier\":\"" << JsonEscape(item.substr(slash2 + 1)) << "\",\"source\":"
        << item.substr(0, colon) << "}";
    }
    o << "],\"canvas\":{\"width\":" << r.canvasWidth << ",\"height\":" << r.canvasHeight
      << "},\"view\":{\"width\":" << r.viewWidth << ",\"height\":" << r.viewHeight
      << "},\"fellBack\":" << (r.fellBack ? "true" : "false");
    // E25: what this renderer was built to show (SDR, or HDR on an HDR display), and why.
    o << ",\"dynamicRange\":\"" << r.dynamicRange << "\",\"dynamicRangeReason\":\""
      << JsonEscape(r.dynamicRangeReason) << "\"";
    if (!r.openError.empty()) o << ",\"error\":\"" << JsonEscape(r.openError) << "\"";
    o << "}";
    return o.str();
  }
  const VideoRenderStats st = video_->stats();
  std::string provider = legacyDecoder_;
  std::string path = "display-layer";
#ifdef __ANDROID__
  provider = displayDecision_.provider;
  path = dynamic_cast<const FfmpegSurfaceRenderer*>(video_) != nullptr ? "ffmpeg-cpu" : "surface";
  const bool fellBack = displayDecision_.fellBack;
#else
  const bool fellBack = false;
#endif
  o << ",\"kind\":\"legacy\",\"framesPresented\":" << st.rendered
    << ",\"framesDropped\":" << st.dropped
    << ",\"prerollSkipped\":0,\"gpuMsPerFrame\":null,\"renderMsPerFrame\":null,"
       "\"bindMsPerFrame\":null,\"gpu\":null,\"decoders\":[";
  if (!provider.empty()) {
    o << "{\"provider\":\"" << JsonEscape(provider) << "\",\"path\":\"" << path << "\"}";
  }
  o << "],\"canvas\":null,\"view\":null,\"fellBack\":" << (fellBack ? "true" : "false")
    << ",\"dynamicRange\":\"sdr\",\"dynamicRangeReason\":\"legacy renderer\"}";
  return o.str();
}

PreviewRangeDecision PreviewPlayer::DynamicRange() const {
  compose::SourceColor clip;
  if (entry_ && entry_->packets()) {
    const VideoTrackInfo& t = entry_->packets()->track();
    clip = compose::SourceColorForTrack(t, t.range);
  }
  return ResolvePreviewDynamicRange(opts_.keepHdr, clip, CurrentPreviewHdrCaps());
}

bool PreviewPlayer::HdrOrLogClip() const {
  if (!entry_ || !entry_->packets()) return false;
  const VideoTrackInfo& t = entry_->packets()->track();
  return compose::IsHdrSource(compose::SourceColorForTrack(t, t.range));
}

RendererMode PreviewPlayer::ResolvedRenderer() const {
  if (composition_) {
    // A composition needs the compositor (the legacy renderers cannot composite).
    return ResolveRendererMode(opts_.renderer, PreviewHost::Other, compose::HasGpuExportPlatform(),
                               false, state_.isLive, 0, true);
  }
  if (forceLegacy_) return RendererMode::Legacy;
#if defined(__ANDROID__)
  const PreviewHost host = PreviewHost::Android;
#elif defined(__APPLE__)
  const PreviewHost host = PreviewHost::Apple;
#else
  const PreviewHost host = PreviewHost::Other;
#endif
  bool hardware = false;
  double pixelsPerSecond = 0;
  if (entry_ && entry_->packets()) {
    const VideoTrackInfo& t = entry_->packets()->track();
    if (t.nominalFps.num > 0 && t.nominalFps.den > 0) {
      pixelsPerSecond = static_cast<double>(t.codedWidth) * t.codedHeight * t.nominalFps.num /
                        t.nominalFps.den;
    }
    // Would the GPU path decode this stream in hardware (the Auto rule)?
    auto req = MakeDisplayRequest(
        entry_->packets()->track(),
        sherpa_onnx::codec::CodecRuntime::Instance().ResolveVideo(
            sherpa_onnx::codec::Use::Display, opts_.decodePolicy, entry_->decodePolicy()),
        id_);
    req.stream.gpuInput = true;
    const auto plan =
        sherpa_onnx::codec::MakePlan(req, sherpa_onnx::codec::CodecCatalog::Instance());
    for (const auto& step : plan.steps) {
      if (step.provider == nullptr) continue;
      hardware = step.provider->tier == sherpa_onnx::codec::Tier::Hardware;
      break;
    }
  }
  // Framed pictures (E23), texts (E26) and HDR / Log clips (E25) are the
  // compositor's: Auto must not hand the view to a legacy renderer.
  const RendererMode requested =
      opts_.renderer == RendererMode::Auto &&
              AutoKeepsCompositor(!opts_.framing.empty(), !opts_.textsJson.empty(), HdrOrLogClip())
          ? RendererMode::Compositor
          : opts_.renderer;
  return ResolveRendererMode(requested, host, compose::HasGpuExportPlatform(), hardware,
                             state_.isLive, pixelsPerSecond);
}

PreviewPlayer::CompositorBase PreviewPlayer::compositorBase() const {
  CompositorBase b;
  b.ownerKey = id_;
  b.timeline = entry_ ? entry_->timeline() : nullptr;
  b.vsync = vsync_;
  // A composition cannot go to the legacy renderer: never hand over on the upload path.
  b.zeroCopyOnly = opts_.renderer == RendererMode::Auto &&
                   !AutoKeepsCompositor(!opts_.framing.empty(), !opts_.textsJson.empty(),
                                        HdrOrLogClip()) &&
                   composition_ == nullptr;
  b.framing = opts_.framing;
  b.textsJson = opts_.textsJson;
  {
    const PreviewRangeDecision range = DynamicRange();
    b.outputRequest = range.request;
    b.surfaceTransfer = range.transfer;
    b.dynamicRangeReason = range.reason;
  }
  if (composition_) {
    b.composition = [this] { return composition(); };
    b.entry = entry_;
  }
  b.policy = sherpa_onnx::codec::CodecRuntime::Instance().ResolveVideo(
      sherpa_onnx::codec::Use::Display, opts_.decodePolicy,
      entry_ ? entry_->decodePolicy() : std::nullopt);
  return b;
}

Status PreviewPlayer::AttachCompositor(CompositorFactory compositor, LegacyFactory legacy) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  compositorFactory_ = std::move(compositor);
  legacyFactory_ = std::move(legacy);
  rendererFailPending_.store(false);
  // The previous renderer gives the view back before the compositor opens on it.
  vfeed_.reset();
  video_ = nullptr;
  CloseHeld(ownedVideo_);
  usingCompositor_ = false;
  if (!entry_ || !entry_->packets() || !compositorFactory_) {
    return Status::Fail(kErrPreviewRenderFailed, "compositor preview without a clip");
  }
  auto r = compositorFactory_(compositorSwitched_);
  Status st = r ? r->Configure(entry_->packets()->track())
                : Status::Fail(kErrPreviewRenderFailed, "no compositor");
  if (!st.ok) {
    if (r) r->Close();
    VIDEO_LOGW("video.preview compositor did not start: %s", st.errorMessage.c_str());
    if (opts_.renderer == RendererMode::Auto && legacyFactory_) {
      forceLegacy_ = true;
      return legacyFactory_();
    }
    return st;
  }
  ownedVideo_ = std::move(r);
  video_ = ownedVideo_.get();
  usingCompositor_ = true;
  VIDEO_LOGI("video.preview renderer=compositor requested=%s", RendererModeName(opts_.renderer));
  PreviewInput in;
  in.kind = PreviewInputKind::SurfaceAttached;
  Post(in, state_.positionUs, NowNs());
  return Status::Ok();
}

void PreviewPlayer::HandleCompositorFailure() {
  const Status fail = rendererFail_;
  const bool decoderProblem = fail.errorCode == kErrCodecUnsupported ||
                              fail.errorCode == kErrDecodeFailed ||
                              fail.errorCode == kErrDecoderUnavailable ||
                              fail.errorCode == kErrSwDecoderDisabled;
  VIDEO_LOGW("video.preview compositor failed (%s: %s)", fail.errorCode.c_str(),
             fail.errorMessage.c_str());
  if (decoderProblem && compositorFactory_ && !compositorSwitched_ && entry_ &&
      entry_->packets()) {
    // One switch per preview, to a software decoder from the current position.
    compositorSwitched_ = true;
    vfeed_.reset();
    video_ = nullptr;
    CloseHeld(ownedVideo_);
    auto r = compositorFactory_(true);
    if (r && r->Configure(entry_->packets()->track()).ok) {
      ownedVideo_ = std::move(r);
      video_ = ownedVideo_.get();
      VIDEO_LOGW("video.preview compositor: switching to a software decoder");
      PreviewInput in;
      in.kind = PreviewInputKind::SurfaceAttached;
      Post(in, state_.positionUs, NowNs());
      return;
    }
  }
  if (!decoderProblem && opts_.renderer == RendererMode::Auto && legacyFactory_ && !forceLegacy_ &&
      composition_ == nullptr) {
    // The GPU path cannot run on this device: the legacy renderer, once.
    forceLegacy_ = true;
    vfeed_.reset();
    video_ = nullptr;
    CloseHeld(ownedVideo_);
    usingCompositor_ = false;
    VIDEO_LOGW("video.preview compositor: handing the view to the legacy renderer");
    if (legacyFactory_().ok) return;
  }
  PreviewInput in;
  in.kind = PreviewInputKind::RendererFailed;
  Post(in, state_.positionUs, NowNs());
}

std::string PreviewPlayer::CaptureFrameJson(const std::string& compareTo) {
  // The compositor stays alive while it is waited for; the pump goes on (X-2).
  std::shared_ptr<IVideoRenderer> held;
  {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    if (dynamic_cast<CompositorRenderer*>(video_) == nullptr) {
      return ErrorJson(kErrPreviewInvalidState,
                       video_ == nullptr ? "the preview has no view"
                                         : "captureFrame needs the compositor renderer");
    }
    if (ownedVideo_.get() != video_) {
      return ErrorJson(kErrPreviewInvalidState, "the preview's compositor is not its own");
    }
    held = ownedVideo_;
  }
  auto* c = static_cast<CompositorRenderer*>(held.get());
  CompositorRenderer::Capture cap;
  Status st = c->CaptureLast(&cap, 3'000'000);
  if (!st.ok) return ErrorJson(kErrPreviewInvalidState, st.errorMessage);
  const size_t n = static_cast<size_t>(cap.width) * cap.height;
  image::RgbFrame rgb;
  rgb.width = cap.width;
  rgb.height = cap.height;
  rgb.sourceVideoBufferId = entry_ ? entry_->id() : "";
  rgb.sourcePtsUs = cap.ptsUs;
  rgb.sourceFrameIndex = cap.frameIndex;
  rgb.rgb.resize(n * 3);
  for (size_t i = 0; i < n; ++i) {
    rgb.rgb[i * 3] = cap.rgba[i * 4];
    rgb.rgb[i * 3 + 1] = cap.rgba[i * 4 + 1];
    rgb.rgb[i * 3 + 2] = cap.rgba[i * 4 + 2];
  }
  std::ostringstream o;
  if (!compareTo.empty()) {
    int w = 0, h = 0;
    auto pin = image::ImageRegistry::Instance().PinFrame(compareTo, 0);
    if (!pin || pin.width() != cap.width || pin.height() != cap.height) {
      return ErrorJson(kErrPreviewInvalidArgument,
                       "compareTo must be an image of " + std::to_string(cap.width) + "x" +
                           std::to_string(cap.height) +
                           (pin ? " (it is " + std::to_string(pin.width()) + "x" +
                                      std::to_string(pin.height()) + ")"
                                : " (not found)"));
    }
    (void)w;
    (void)h;
    double se = 0, sa = 0;
    int maxErr = 0;
    for (size_t i = 0; i < n * 3; ++i) {
      const int d = std::abs(static_cast<int>(rgb.rgb[i]) - static_cast<int>(pin.data()[i]));
      maxErr = std::max(maxErr, d);
      se += static_cast<double>(d) * d;
      sa += d;
    }
    const double mse = se / static_cast<double>(n * 3);
    const double psnr = mse <= 0 ? 99.0 : 10.0 * std::log10(255.0 * 255.0 / mse);
    o << ",\"psnrDb\":" << Num(psnr) << ",\"maxError\":" << maxErr
      << ",\"meanError\":" << Num(sa / static_cast<double>(n * 3));
  }
  const std::string img = image::ImageRegistry::Instance().CreateEmpty();
  if (!image::ImageRegistry::Instance().AppendRgbFrame(img, std::move(rgb),
                                                       image::ImageThresholdPathType::HeapOrigin)) {
    image::ImageRegistry::Instance().Release(img);
    return ErrorJson(kErrPreviewInvalidState, "could not store the captured frame");
  }
  std::ostringstream j;
  j << "{\"imageBufferId\":\"" << img << "\",\"width\":" << cap.width
    << ",\"height\":" << cap.height << ",\"sourcePtsUs\":" << cap.ptsUs
    << ",\"sourceFrameIndex\":" << cap.frameIndex << ",\"outputPtsUs\":" << cap.outPtsUs
    << o.str() << "}";
  return j.str();
}

void PreviewPlayer::StartFeeds(const PreviewEffect& e) {
  gen_.store(e.gen);
  sync_.holdoffNs = NowNs() + 1'500'000'000LL;
  if (video_ && entry_) {
    if (video_->IsSequenceRenderer()) {
      // E5: the compositor decodes the composition's output frames itself.
      vfeed_.reset();
      (void)video_->StartSequence(e.tUs, e.gen, false);
    } else {
      vfeed_ = std::make_unique<VideoFeeder>(entry_, video_);
      vfeed_->Start(e.tUs, e.mode, e.gen);
      video_->SetPrerollUntil(e.mode == ::sherpa_onnx::video::SeekMode::Accurate
                                  ? vfeed_->targetUs()
                                  : e.tUs);
    }
    video_->onFirstFrameShown = [this](uint64_t g, int64_t pts) {
      PreviewInput in;
      in.kind = PreviewInputKind::FirstFrameShown;
      in.gen = g;
      in.shownPtsUs = pts;
      Post(in, pts, NowNs());
      std::ostringstream j;
      j << "{\"positionMs\":" << (pts / 1000) << "}";
      Emit("firstFrameRendered", j.str());
      int vw = 0;
      int vh = 0;
      // Only a size that changed since the last event (a seek shows a first frame too).
      if (VideoSize(&vw, &vh) &&
          videoSizeSent_.exchange((static_cast<int64_t>(vw) << 32) | vh) !=
              ((static_cast<int64_t>(vw) << 32) | vh)) {
        std::ostringstream sz;
        sz << "{\"width\":" << vw << ",\"height\":" << vh << "}";
        Emit("videoSize", sz.str());
      }
    };
    video_->onEos = [this](uint64_t g) {
      const uint64_t current = gen_.load();
      if (g != 0 && g != current) {
        return;
      }
      PreviewInput in;
      in.kind = PreviewInputKind::VideoEos;
      Post(in, state_.positionUs, NowNs());
    };
    video_->onFrameShown = [this](uint64_t, int64_t) { RecordFrameShown(); };
    video_->onDecoderLost = [this](uint64_t g) {
      // X-4: the decoder was opened again (its session was lost in the
      // background); the picture restarts at the position, as a seek.
      if (g != gen_.load()) return;
      PreviewInput in;
      in.kind = PreviewInputKind::Seek;
      in.mode = ::sherpa_onnx::video::SeekMode::Accurate;
      in.tUs = state_.positionUs;
      (void)Post(in, state_.positionUs, NowNs());
    };
    video_->onFramePresented = [this](uint64_t g, int64_t pts, int64_t at) {
      if (g == gen_.load()) RecordPresented(pts, at);
    };
    video_->onFailed = [this](Status st) {
      bool switchable = usingCompositor_;
#ifdef __ANDROID__
      switchable = switchable || window_ != nullptr;
#endif
      if (switchable) {
        // Runs on the pump thread: PumpOnce decides between a decoder switch
        // (or the compositor's hand-over) and the generic renderer failure.
        rendererFail_ = std::move(st);
        rendererFailPending_.store(true);
        return;
      }
      PreviewInput in;
      in.kind = PreviewInputKind::RendererFailed;
      Post(in, state_.positionUs, NowNs());
    };
  }
  if (audio_ && entry_ && state_.audioPlayable &&
      (entry_->audioTrack() != nullptr || audioProvider_ != nullptr)) {
    afeed_ = std::make_unique<AudioFeeder>(entry_, audio_, audioProvider_);
    // A composition's sound ends with its picture; a provider needs no clip track.
    if (timing_) afeed_->SetDurationUs(timing_->durationUs());
    const AudioTrackInfo none;
    (void)afeed_->Configure(entry_->audioTrack() != nullptr ? *entry_->audioTrack() : none);
    if (AudioRate() > 0) {
      audioClock_.sampleRate = AudioRate();
    }
    afeed_->Start(e.tUs, e.gen);
    afeed_->onEos = [this](uint64_t g) {
      PreviewInput in;
      in.kind = PreviewInputKind::AudioEos;
      in.gen = g;
      Post(in, state_.positionUs, NowNs());
    };
    audio_->SetVolume(muted_ ? 0.f : volume_);
    audio_->onFailed = [this](Status st) {
      PreviewInput in;
      in.kind = PreviewInputKind::AudioFailed;
      in.status = st;
      Post(in, state_.positionUs, NowNs());
    };
  }
  if (video_ || audio_) EnsurePump();
}

void PreviewPlayer::ExecuteEffects(const std::vector<PreviewEffect>& fx) {
  PreviewInput pendingShown;
  bool haveShown = false;
  for (const auto& e : fx) {
    switch (e.kind) {
      case PreviewEffectKind::RequestDecoder: {
        auto slot = DecoderPool::Instance().AcquireSlot(DecoderClass::Display,
                                                        id_, 0);
        if (slot.ok()) {
          displaySlot_ = std::move(slot.value);
        } else {
          VIDEO_LOGW("video.preview decoder busy %s",
                     slot.status.errorMessage.c_str());
        }
        break;
      }
      case PreviewEffectKind::ReleaseDecoder:
        displaySlot_.Reset();
        break;
      case PreviewEffectKind::ClockSetRate:
        clockRate_ = e.rate;
        if (clock_) clock_->SetRate(e.rate, e.tUs);
        if (e.rate > 0 && audio_ && !state_.audioEos) {
          int64_t head = audio_->HeadPosition();
          int64_t fp = 0;
          int64_t nt = 0;
          if (audio_->Timestamp(&fp, &nt)) {
            head = fp;
          }
          if (AudioRate() > 0) {
            audioClock_.sampleRate = AudioRate();
          }
          audioClock_.ResetSegment(e.tUs, head, NowNs());
          audioClock_.framesWritten = audio_->FramesWritten();
          audioClock_.rate = e.rate;
        }
        break;
      case PreviewEffectKind::AudioStart:
        // An output whose stream ended has nothing left to play: a start would run
        // it empty (an underrun) until the loop seek or the end.
        // (unless it still holds sound the end of the clip waits for)
        if (audio_ && (!audioDrain_.ended() || !audio_->PlayedOut())) {
          audio_->Start();
        }
        break;
      case PreviewEffectKind::AudioPause:
        if (audio_) audio_->Pause();
        break;
      case PreviewEffectKind::FlushAll:
        gen_.store(e.gen);
        if (video_) video_->Flush(e.gen);
        if (audio_) audio_->Flush(e.gen);
        audioDrain_.Reset();
        drainWaitSinceNs_ = 0;
        if (vfeed_) vfeed_->Flush(e.gen);
        if (afeed_) afeed_->Flush(e.gen);
        break;
      case PreviewEffectKind::StartFeed:
        StartFeeds(e);
        if (!video_) {
          pendingShown.kind = PreviewInputKind::FirstFrameShown;
          pendingShown.gen = e.gen;
          pendingShown.shownPtsUs = e.tUs;
          haveShown = true;
        }
        break;
      case PreviewEffectKind::EmitSeekCompleted: {
        const char* mode = "exact";
        if (e.mode == ::sherpa_onnx::video::SeekMode::Keyframe) {
          mode = "keyframe";
        }
        if (e.mode == ::sherpa_onnx::video::SeekMode::ClosestKeyframe) {
          mode = "closestKeyframe";
        }
        std::ostringstream j;
        j << "{\"result\":{\"status\":\"completed\",\"requestedMs\":"
          << (e.tUs / 1000) << ",\"actualMs\":" << (e.actualUs / 1000)
          << "},\"mode\":\"" << mode << "\"}";
        Emit("seekCompleted", j.str());
        EmitProgress(true);
        break;
      }
      case PreviewEffectKind::EmitEnded:
        Emit("ended", "{}");
        break;
      case PreviewEffectKind::EmitError: {
        std::ostringstream j;
        j << "{\"code\":\"" << e.code << "\",\"message\":\"" << e.message
          << "\"}";
        Emit("error", j.str());
        break;
      }
      case PreviewEffectKind::EmitAudioUnavailable: {
        std::ostringstream j;
        j << "{\"reason\":\"" << e.code << "\",\"code\":\"" << e.message
          << "\",\"message\":\"" << e.message
          << "\",\"codec\":null,\"atMs\":" << (e.tUs / 1000)
          << ",\"videoContinues\":true}";
        Emit("audioUnavailable", j.str());
        break;
      }
      case PreviewEffectKind::EmitPositionEvicted: {
        std::ostringstream j;
        j << "{\"previousMs\":" << (state_.positionUs / 1000) << ",\"newMs\":"
          << (e.actualUs / 1000) << "}";
        Emit("positionEvicted", j.str());
        break;
      }
      case PreviewEffectKind::EmitSeekClamped: {
        std::ostringstream j;
        j << "{\"requestedMs\":" << (e.tUs / 1000) << ",\"actualMs\":"
          << (e.actualUs / 1000) << ",\"reason\":\"" << e.message << "\"}";
        Emit("seekClamped", j.str());
        break;
      }
      case PreviewEffectKind::SwitchMonotonicClock: {
        int64_t now = clock_ ? clock_->NowMediaUs() : state_.positionUs;
        auto mono = std::make_unique<MonotonicClock>();
        mono->SetRate(1, now);
        clock_ = std::move(mono);
        if (audio_) audio_->Close();
        break;
      }
      default:
        break;
    }
  }
  if (haveShown) {
    // Apply without nested Post while still in Post's lock: update via Handle.
    auto r = PlaybackController::Handle(state_, pendingShown, pendingShown.shownPtsUs,
                                        NowNs());
    if (r.status.ok) {
      state_ = r.state;
      // Without a renderer nothing else reports the first frame: its effects
      // (clock rate, audio start, seekCompleted) are the only way the seek ends.
      ExecuteEffects(r.effects);
    }
  }
}

void PreviewPlayer::PumpOnce() {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (rendererFailPending_.exchange(false)) {
    if (usingCompositor_) {
      HandleCompositorFailure();
    } else {
#ifdef __ANDROID__
      HandleRendererFailure();
#endif
    }
  }
  int64_t clockUs = state_.positionUs;
  if (clock_) clockUs = clock_->NowMediaUs();
  // An audio-mastered clock (iOS synchronizer) already is the audio time. The
  // AudioTrack-style estimate needs head/timestamp reports that only the
  // Android renderer provides; on iOS it stayed at 0 while audio was queued.
  const bool clockIsAudio = clock_ && clock_->audioMastered();
  if (!clockIsAudio && audio_ && state_.audioPlayable && !state_.audioEos &&
      state_.state == PreviewState::Playing) {
    int64_t fp = 0, nt = 0;
    if (audio_->Timestamp(&fp, &nt)) {
      audioClock_.OnTimestamp(fp, nt);
    } else {
      audioClock_.OnHead(audio_->HeadPosition());
    }
    audioClock_.framesWritten = audio_->FramesWritten();
    bool snapped = false;
    clockUs = audioClock_.ApplyGuards(audioClock_.Media(NowNs()), NowNs(),
                                      &snapped);
    state_.positionUs = clockUs;
  } else if (clock_) {
    state_.positionUs = clockUs;
  }
  if (state_.state == PreviewState::Playing) {
    EmitProgress(false);
  }
  if (vfeed_) vfeed_->Pump();
  if (afeed_) afeed_->Pump();
  {
    // A failure the renderer met while the feeder submitted (a decoder that lost its
    // session): handled here, off the feeder's stack, because it restarts the feed.
    Status lost;
    if (video_ && video_->TakeFailure(&lost)) {
      PreviewInput in;
      in.kind = PreviewInputKind::RendererFailed;
      in.status = lost;
      Post(in, state_.positionUs, NowNs());
    }
  }
  // The sound is over and all of it is in the output: tell the output now (it plays
  // what it holds and stops) rather than leave it started until it runs empty before
  // the picture ends (the platform counts that as an underrun, once per loop).
  if (audio_ && state_.audioEos && state_.state == PreviewState::Playing &&
      audioDrain_.ShouldEnd(true, audio_->FramesWritten())) {
    audio_->EndOfStream();
  }
  // The end of the sound ends the clip when there is no picture or the picture ended
  // before it: the controller waits for the output to play what it still holds (the
  // feeder is done up to a few hundred ms ahead of the speaker) before it ends and
  // pauses the output. A stuck output (never reports it played out) does not hold the
  // end back for long.
  if (state_.audioEos && !state_.audioDrained &&
      state_.state == PreviewState::Playing) {
    const int64_t now = NowNs();
    if (drainWaitSinceNs_ == 0) drainWaitSinceNs_ = now;
    constexpr int64_t kMaxDrainWaitNs = 1'500'000'000LL;
    if (!audio_ || audio_->PlayedOut() ||
        now - drainWaitSinceNs_ > kMaxDrainWaitNs) {
      const bool timedOut = audio_ && !audio_->PlayedOut();
      VIDEO_LOGI("video.preview.audio drained id=%s written=%lld waitedMs=%lld%s",
                 id_.c_str(),
                 static_cast<long long>(audio_ ? audio_->FramesWritten() : 0),
                 static_cast<long long>((now - drainWaitSinceNs_) / 1000000),
                 timedOut ? " timeout" : "");
      drainWaitSinceNs_ = 0;
      PreviewInput in;
      in.kind = PreviewInputKind::AudioDrained;
      in.gen = gen_.load();
      Post(in, clockUs, now);
    }
  }
  // A paused picture stays: the clock stands still, so the frame after it
  // would be one frame early and still be shown. Decoded frames wait in the
  // renderer until playback resumes or the next seek flushes them.
  const bool holdPicture = state_.state == PreviewState::Paused ||
                           state_.state == PreviewState::Ready;
  if (video_ && !holdPicture) {
#ifdef __ANDROID__
    const int64_t vs =
        static_cast<int64_t>(1e9 / (refreshHz_ > 1 ? refreshHz_ : 60.0));
#else
    const int64_t vs = 16'666'666;
#endif
    video_->Drain(clockUs, NowNs(), vs);
  }
}

int PreviewPlayer::AudioRate() const {
  if (audioProvider_) return audioProvider_->sampleRate();
  if (entry_ && entry_->audioTrack()) return entry_->audioTrack()->sampleRate;
  return 0;
}

Status PreviewPlayer::SetAudioProvider(std::shared_ptr<IPcmProvider> provider) {
  std::lock_guard<std::mutex> serial(compositionMu_);
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (provider && (audio_ == nullptr || !state_.audioPlayable)) {
    return Status::Fail(kErrPreviewAudioUnsupported,
                        "this preview has no audio output (the clip has no playable "
                        "audio track)");
  }
  // The old feeder stops now (it may hold the previous provider): whatever
  // the seek below does, nothing renders the old sound after this returns.
  afeed_.reset();
  if (audio_) audio_->Flush(gen_.load());
  audioProvider_ = std::move(provider);
  if (composition_) {
    // A mixer replaces the clip's cut track; none gives the track back.
    trackMixer_.reset();
    if (!audioProvider_) {
      Status st = ApplyCompositionAudioLocked();
      if (!st.ok) return st;
    }
  }
  // Restart the feeds where the preview is, with the new sound.
  PreviewInput in;
  in.kind = PreviewInputKind::Seek;
  in.mode = ::sherpa_onnx::video::SeekMode::Accurate;
  in.tUs = state_.positionUs;
  // A preview that has not started yet takes the provider at its first start.
  (void)Post(in, state_.positionUs, NowNs());
  return Status::Ok();
}

// --- E5: the composition ---------------------------------------------------------

std::shared_ptr<const PreviewCompositionSpec> PreviewPlayer::composition() const {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  return composition_;
}

int64_t PreviewPlayer::compositionDurationUs() const {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  return timing_ ? timing_->durationUs() : 0;
}

bool PreviewPlayer::CompositionAudioFormat(int* sampleRate, int* channels) const {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  if (!composition_ || !state_.audioPlayable) return false;
  if (audioProvider_) {
    *sampleRate = audioProvider_->sampleRate();
    *channels = std::min(audioProvider_->channels(), 2);
    return true;
  }
  if (composition_->audio == CompositionAudio::Mix) {
    // The mixer is attached later: its format is not known yet; stereo 48 kHz is
    // what a mix plan defaults to, and the output follows the provider on open.
    *sampleRate = 48000;
    *channels = 2;
    return true;
  }
  return false;
}

struct PreviewPlayer::CompositionAudioPlan {
  CompositionAudio audio = CompositionAudio::Track;
  /** Some source of the composition has a playable sound. */
  bool trackOk = false;
  /** The clip has no audio track (and no other source sounds). */
  bool absent = false;
  /** Track: the clip's track (and the other sources') cut like the picture. */
  mix::MixPlan plan;
  /** Track, no mixer playing yet: the new one (taken at the commit). */
  std::shared_ptr<mix::AudioMixer> created;
};

Status PreviewPlayer::PrepareCompositionAudio(const PreviewCompositionSpec& spec,
                                              const compose::Composition& timing, bool haveMixer,
                                              CompositionAudioPlan* out) const {
  const AudioTrackInfo* track = entry_->audioTrack();
  const bool clipOk = SourceHasAudio(entry_);
  // E24: other sources (segments of other files, video layers) sound too.
  bool trackOk = clipOk;
  int channels = clipOk ? std::clamp(track->channels, 1, 2) : 1;
  if (spec.loaded) {
    for (const auto& v : spec.loaded->videos) {
      if (v && v != entry_ && SourceHasAudio(v)) {
        trackOk = true;
        channels = std::max(channels, std::clamp(v->audioTrack()->channels, 1, 2));
      }
    }
  }
  out->audio = spec.audio;
  out->trackOk = trackOk;
  out->absent = track == nullptr && !trackOk;
  if (spec.audio != CompositionAudio::Track || !trackOk) return Status::Ok();
  // The clip's track cut like the picture: a mix with one clip per source piece
  // of the snapped plan (the export's `TrackMixPlan`), exact ranges.
  const int rate = clipOk && track->sampleRate > 0 ? track->sampleRate : 48000;
  out->plan = spec.loaded ? CompositionTrackMix(*spec.loaded, timing.plan(), rate, channels)
                          : mix::TrackMixPlan(timing.plan(), entry_->id(), rate, channels);
  if (haveMixer) return Status::Ok();  // a live swap of the plan, before the commit
  auto created = mix::AudioMixer::Create(out->plan, VideoRegistry::Instance().cacheDir(), nullptr);
  if (!created.ok()) return created.status;
  created.value->SetExactVideoRanges(true);
  // The exact-range flag is read when sources are acquired: rebuild with it set.
  Status st = created.value->Update(out->plan, nullptr);
  if (!st.ok) return st;
  out->created = created.value;
  return Status::Ok();
}

void PreviewPlayer::CommitCompositionAudioLocked(CompositionAudioPlan& p) {
  auto silence = [&] {
    trackMixer_.reset();
    audioProvider_.reset();
    afeed_.reset();
  };
  if (p.audio == CompositionAudio::None) {
    state_.audioDecision = AudioDecision::Off;
    state_.audioOff = true;
    state_.audioPlayable = false;
    state_.noAudio = true;
    silence();
    return;
  }
  state_.audioOff = false;
  if (p.audio == CompositionAudio::Mix) {
    // The sound is a mixer attached with `SetAudioProvider`.
    state_.audioDecision = AudioDecision::Track;
    state_.audioPlayable = true;
    state_.noAudio = false;
    if (trackMixer_) silence();
    return;
  }
  if (!p.trackOk) {
    state_.audioDecision = p.absent ? AudioDecision::Absent : AudioDecision::Unsupported;
    state_.audioPlayable = false;
    state_.noAudio = true;
    silence();
    return;
  }
  state_.audioDecision = AudioDecision::Track;
  state_.audioPlayable = true;
  state_.noAudio = false;
  if (p.created) {
    trackMixer_ = p.created;
    audioProvider_ = mix::bridge::MakePreviewProvider(trackMixer_);
    afeed_.reset();
  }
}

Status PreviewPlayer::ApplyCompositionAudioLocked() {
  CompositionAudioPlan p;
  Status st = PrepareCompositionAudio(*composition_, *timing_, trackMixer_ != nullptr, &p);
  if (!st.ok) return st;
  if (trackMixer_ && p.audio == CompositionAudio::Track && p.trackOk) {
    // Live swap at a block boundary: the sound neither flushes nor restarts.
    st = trackMixer_->Update(p.plan, nullptr);
    if (!st.ok) return st;
  }
  CommitCompositionAudioLocked(p);
  return Status::Ok();
}

Status PreviewPlayer::SetComposition(std::shared_ptr<const PreviewCompositionSpec> spec) {
  // One update at a time. The player's lock only for the checks and the
  // commit: loading, image decodes, the timing and the sound's plan, and the
  // wait for the render thread run while the pump goes on feeding (X-2).
  std::lock_guard<std::mutex> serial(compositionMu_);
  if (!spec) return Status::Fail(kErrPreviewInvalidArgument, "composition is missing");
  std::shared_ptr<mix::AudioMixer> runningMixer;
  {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    if (!entry_ || state_.isLive || entry_->timeline() == nullptr) {
      return Status::Fail(kErrPreviewInvalidArgument,
                          "a composition needs an offline video buffer");
    }
    if (opts_.renderer == RendererMode::Legacy) {
      return Status::Fail(kErrPreviewInvalidArgument,
                          "a composition needs the compositor: renderer 'legacy' cannot composite "
                          "segments, blanks or overlays");
    }
    if (!compose::HasGpuExportPlatform()) {
      return Status::Fail(kErrGpuUnavailable,
                          "a composition needs the GPU compositor, which this device cannot start");
    }
    if (video_ != nullptr && !video_->IsSequenceRenderer()) {
      return Status::Fail(kErrPreviewInvalidState,
                          "set the composition before a view is attached (the view runs the clip)");
    }
    runningMixer = trackMixer_;
  }
  std::shared_ptr<LoadedComposition> loaded;
  if (!spec->compositionJson.empty() && !spec->loaded) {
    // E24: the sources stay alive with the composition (their entries).
    auto own = std::make_shared<PreviewCompositionSpec>(*spec);
    loaded = std::make_shared<LoadedComposition>();
    Status ls = LoadComposition(spec->compositionJson, entry_, entry_->id(), loaded.get());
    if (!ls.ok) {
      return Status::Fail(ls.errorCode == kErrInvalidArgument ? kErrPreviewInvalidArgument
                                                               : ls.errorCode.c_str(),
                          ls.errorMessage);
    }
    own->loaded = loaded;
    spec = std::move(own);
  }
  auto built = BuildPreviewTiming(*entry_, *spec);
  if (!built.ok()) {
    return Status::Fail(built.status.errorCode == kErrDecoderBudget ? kErrDecoderBudget
                                                                    : kErrPreviewInvalidArgument,
                        built.status.errorMessage);
  }
  if (loaded) {
    // E24: over the decoder budget the composition is refused here, not by the view.
    Status bst = LayerSources::Check(*loaded, built.value, id_);
    if (!bst.ok) return bst;
    // The images are decoded now, while their files are open (as the overlays).
    Status ist = DecodeLoadedImages(loaded.get(), built.value.width(), built.value.height());
    if (!ist.ok) return Status::Fail(kErrPreviewInvalidArgument, ist.errorMessage);
  }
  // The overlay images are decoded here, for the canvas: their files are open
  // only during this call (and the GPU may not be there yet).
  {
    auto own = std::make_shared<PreviewCompositionSpec>(*spec);
    own->overlayImages.clear();
    for (size_t i = 0; i < own->overlays.size(); ++i) {
      OverlayImage img;
      Status ist = LoadOverlayImage(own->overlays[i], i, built.value.width(),
                                    built.value.height(), &img);
      if (!ist.ok) return Status::Fail(kErrPreviewInvalidArgument, ist.errorMessage);
      own->overlayImages.push_back(std::move(img));
    }
    spec = std::move(own);
  }
  auto timing = std::make_shared<const compose::Composition>(std::move(built.value));
  CompositionAudioPlan audio;
  {
    Status ast = PrepareCompositionAudio(*spec, *timing, runningMixer != nullptr, &audio);
    if (!ast.ok) return ast;
  }

  // The view's compositor takes it first (X-1); the player only after it did.
  // A compositor made meanwhile (a software switch) was made from the previous
  // composition: it is updated too.
  std::shared_ptr<IVideoRenderer> updated;
  std::shared_ptr<const PreviewCompositionSpec> beforeSpec;
  bool changed = false;
  bool soundSwapped = false;
  // A compositor that took the new composition goes back to the old one (and
  // its feed restarts when that changed the frames).
  auto setBack = [&] {
    if (!updated || !beforeSpec) return;
    bool back = false;
    auto* c = static_cast<CompositorRenderer*>(updated.get());
    if (!c->UpdateComposition(beforeSpec, &back).ok || !back) return;
    std::lock_guard<std::recursive_mutex> lock(mu_);
    if (video_ != updated.get()) return;
    const uint64_t g = gen_.load();
    video_->Flush(g);
    (void)video_->StartSequence(state_.positionUs, g, state_.state == PreviewState::Playing);
  };
  for (int round = 0;; ++round) {
    std::shared_ptr<IVideoRenderer> current;
    {
      std::lock_guard<std::recursive_mutex> lock(mu_);
      if (video_ != nullptr && !video_->IsSequenceRenderer()) {
        return Status::Fail(kErrPreviewInvalidState,
                            "set the composition before a view is attached (the view runs the clip)");
      }
      if (ownedVideo_.get() == video_ && dynamic_cast<CompositorRenderer*>(video_) != nullptr) {
        current = ownedVideo_;
      }
      beforeSpec = composition_;
      if (soundSwapped && (current == updated || round > 3)) {
        // --- The commit ---
        const bool first = composition_ == nullptr;
        const bool hadProvider = audioProvider_ != nullptr;
        composition_ = spec;
        timing_ = timing;
        CommitCompositionAudioLocked(audio);
        state_.seekableStartUs = 0;
        state_.seekableEndUs = timing_->durationUs();
        state_.positionUs = std::clamp<int64_t>(state_.positionUs, 0, timing_->durationUs());
        if (current && current == updated && changed) {
          // Changed frames restart the video feed alone at the same output
          // time; the sound was swapped live.
          const uint64_t g = gen_.load();
          video_->Flush(g);
          (void)video_->StartSequence(state_.positionUs, g, state_.state == PreviewState::Playing);
        }
        // The output's stream was ended (the sound reached its end): a new plan is swapped into
        // the mixer, but the feeder is done and the output stopped, so the feeds restart at the
        // position (flush, then start) to play what the new plan has from there.
        // The sound is cut or padded to the picture: a new length applies to the running feed
        // at once, and a feed already written to the old, shorter end starts over too.
        bool longerAfterItsEnd = false;
        if (afeed_) {
          longerAfterItsEnd = afeed_->fedToEnd() && timing_->durationUs() > afeed_->durationUs();
          afeed_->SetDurationUs(timing_->durationUs());
        }
        const bool audioChanged = first || (audioProvider_ != nullptr) != hadProvider ||
                                  audioDrain_.ended() || longerAfterItsEnd;
        if (state_.state == PreviewState::Ready || state_.state == PreviewState::Paused ||
            state_.state == PreviewState::Preparing || audioChanged) {
          // Feeds start over at the (clamped) position: a view not yet attached, or a
          // new kind of sound.
          if (state_.state != PreviewState::Idle && state_.state != PreviewState::Preparing &&
              state_.state != PreviewState::Released) {
            PreviewInput in;
            in.kind = PreviewInputKind::Seek;
            in.mode = ::sherpa_onnx::video::SeekMode::Accurate;
            in.tUs = state_.positionUs;
            (void)Post(in, state_.positionUs, NowNs());
          }
        }
        return Status::Ok();
      }
    }
    if (current != updated && current) {
      Status u = static_cast<CompositorRenderer*>(current.get())->UpdateComposition(spec, &changed);
      if (!u.ok) {
        // Refused: nothing was taken (a compositor updated before is set back).
        setBack();
        return u;
      }
    }
    updated = current;
    if (!soundSwapped) {
      if (runningMixer && audio.audio == CompositionAudio::Track && audio.trackOk) {
        // Live swap at a block boundary: the sound neither flushes nor restarts.
        Status st = runningMixer->Update(audio.plan, nullptr);
        if (!st.ok) {
          setBack();
          return st;
        }
      }
      soundSwapped = true;
    }
  }
}

void PreviewPlayer::RecordPresented(int64_t ptsUs, int64_t presentAtNs) {
  if (presentAtNs <= 0 || state_.state != PreviewState::Playing) return;
  // A start or a seek restarts the sound and the picture: the first moments are
  // not steady playback (they would read as drift).
  if (NowNs() < sync_.holdoffNs) return;
  // The sound has ended (a picture that runs on after it): nothing plays to be
  // in sync with. The output's timestamps stopped with it, and its last one,
  // extrapolated, would count whatever happened since (a pause there read as
  // an offset of the pause's length for every frame after it).
  if (state_.audioEos) return;
  bool ok = false;
  int64_t heard = audioClock_.DeviceMedia(presentAtNs, &ok);
  if (!ok && clock_ && clock_->audioMastered()) {
    // iOS: the synchronizer's media time is the audio.
    heard = clock_->NowMediaUs() + (presentAtNs - NowNs()) / 1000;
    ok = true;
  }
  if (!ok) return;
  const double offsetUs = static_cast<double>(heard - ptsUs);
  SyncStats& s = sync_;
  const int64_t now = NowNs();
  if (s.firstNs == 0) {
    s.firstNs = now;
    s.bucketStartNs = now;
  }
  s.window.push_back({now, offsetUs});
  while (!s.window.empty() && now - s.window.front().atNs > 1'000'000'000LL) s.window.pop_front();
  ++s.count;
  if (s.count % 30 == 0) {
    // For the host scripts: the display's own record (SurfaceFlinger's desired present time is
    // `presentAtNs`) against this, frame by frame.
    VIDEO_LOGI("video.preview.sync n=%lld pts=%lld at=%lld heard=%lld offsetUs=%.0f",
               static_cast<long long>(s.count), static_cast<long long>(ptsUs),
               static_cast<long long>(presentAtNs), static_cast<long long>(heard), offsetUs);
  }
  s.sumUs += offsetUs;
  s.maxAbsUs = std::max(s.maxAbsUs, std::abs(offsetUs));
  s.bucketSum += offsetUs;
  ++s.bucketN;
  if (now - s.bucketStartNs >= 5'000'000'000LL && s.bucketN > 0) {
    s.trend.emplace_back(static_cast<double>(now - s.firstNs) / 1e9,
                         s.bucketSum / s.bucketN / 1000.0);
    s.bucketStartNs = now;
    s.bucketSum = 0;
    s.bucketN = 0;
    if (s.trend.size() > 400) s.trend.erase(s.trend.begin(), s.trend.begin() + 100);
  }
}

std::string PreviewPlayer::SyncJson() const {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  const SyncStats& s = sync_;
  if (s.count == 0) return "{}";
  double win = 0;
  double winMax = 0;
  for (const auto& x : s.window) {
    win += x.offsetUs;
    winMax = std::max(winMax, std::abs(x.offsetUs));
  }
  if (!s.window.empty()) win /= static_cast<double>(s.window.size());
  // Least squares slope of the 5 s means: ms per minute.
  double slope = 0;
  if (s.trend.size() >= 3) {
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    const double n = static_cast<double>(s.trend.size());
    for (const auto& p : s.trend) {
      sx += p.first;
      sy += p.second;
      sxx += p.first * p.first;
      sxy += p.first * p.second;
    }
    const double den = n * sxx - sx * sx;
    if (den > 0) slope = (n * sxy - sx * sy) / den * 60.0;
  }
  const double fps = timing_ ? timing_->fps() : 30;
  std::ostringstream o;
  o << "{\"offsetMs\":" << Num(win / 1000.0) << ",\"windowMaxAbsMs\":" << Num(winMax / 1000.0)
    << ",\"meanMs\":" << Num(s.sumUs / static_cast<double>(s.count) / 1000.0)
    << ",\"maxAbsMs\":" << Num(s.maxAbsUs / 1000.0) << ",\"driftMsPerMin\":" << Num(slope)
    << ",\"frames\":" << s.count << ",\"frameMs\":" << Num(1000.0 / fps)
    << ",\"trendPoints\":" << s.trend.size() << "}";
  return o.str();
}

void PreviewPlayer::EnsurePump() {
  std::lock_guard<std::mutex> lock(pumpMu_);
  if (pumpClosed_ || pump_.joinable()) return;
  pumpRun_.store(true);
  pump_ = std::thread([this] {
    while (pumpRun_.load()) {
      PumpOnce();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  });
}

void PreviewPlayer::StopPump() {
  std::thread t;
  {
    std::lock_guard<std::mutex> lock(pumpMu_);
    pumpClosed_ = true;
    pumpRun_.store(false);
    t = std::move(pump_);
  }
  // Joined outside the lock: the pump thread may itself be inside EnsurePump.
  if (t.joinable()) {
    if (t.get_id() == std::this_thread::get_id()) {
      t.detach();
    } else {
      t.join();
    }
  }
}

void PreviewPlayer::SetDisplayLease(sherpa_onnx::codec::Lease lease) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  displayLease_ = std::move(lease);
}

bool PreviewPlayer::HoldsDisplayLease() const {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  return static_cast<bool>(displayLease_);
}

void PreviewPlayer::DetachVideoRenderer() {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  rendererFailPending_.store(false);
  if (video_ != nullptr || ownedVideo_ || vfeed_) {
    PreviewInput in;
    in.kind = PreviewInputKind::SurfaceDetached;
    Post(in, state_.positionUs, NowNs());
    vfeed_.reset();
    video_ = nullptr;
    // A compositor gives the view back on its render thread before this returns.
    CloseHeld(ownedVideo_);
  }
  usingCompositor_ = false;
  compositorFactory_ = nullptr;
  legacyFactory_ = nullptr;
  legacyDecoder_.clear();
  // The decoder is closed: its slot in the arbiter goes back to the pool so a
  // second preview can use the hardware decoder while this view is detached.
  displayLease_.Reset();
#ifdef __ANDROID__
  // The window reference from nativeAttachSurface ends with the renderer.
  if (window_ != nullptr) {
    ANativeWindow_release(window_);
    window_ = nullptr;
  }
#endif
}

#ifdef __ANDROID__
std::unique_ptr<IVideoRenderer> PreviewPlayer::MakeSurfaceRenderer(
    const sherpa_onnx::codec::Provider* provider, const VideoTrackInfo& track,
    Status* st) {
  if (provider != nullptr &&
      provider->origin == sherpa_onnx::codec::Origin::Bundled) {
    // The bundled FFmpeg decoder: CPU frames posted to the surface.
    auto r = std::make_unique<FfmpegSurfaceRenderer>();
    r->SetWindow(window_);
    r->SetRefreshHz(refreshHz_);
    *st = r->Configure(track);
    if (!st->ok) return nullptr;
    return r;
  }
  auto r = std::make_unique<MediaCodecSurfaceRenderer>();
  r->SetWindow(window_);
  r->SetRefreshHz(refreshHz_);
  if (provider != nullptr) r->SetAllowedCodecName(provider->name);
  *st = r->Configure(track);
  if (!st->ok) return nullptr;
  return r;
}

Status PreviewPlayer::AttachSurface(ANativeWindow* window, double refreshHz) {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  refreshHz_ = refreshHz > 1 ? refreshHz : 60.0;
  vsync_->SetPeriod(static_cast<int64_t>(1e9 / refreshHz_));
  // A renderer still holding the previous window lets go of it first: the
  // next decoder can only connect to a window nothing else produces to.
  vfeed_.reset();
  video_ = nullptr;
  CloseHeld(ownedVideo_);
  usingCompositor_ = false;
  window_ = AdoptWindow(window_, window, ANativeWindow_release);
  if (ResolvedRenderer() == RendererMode::Compositor && entry_ && entry_->packets() &&
      entry_->timeline() != nullptr) {
    // G6: the compositor draws into the window through EGL.
    ANativeWindow* w = window_;
    const CompositorBase base = compositorBase();
    auto factory = [w, base](bool softwareOnly) -> std::unique_ptr<IVideoRenderer> {
      CompositorOptions o;
      o.ownerKey = base.ownerKey;
      o.policy = base.policy;
      o.softwareOnly = softwareOnly;
      o.timeline = base.timeline;
      o.vsync = base.vsync;
      o.zeroCopyOnly = base.zeroCopyOnly;
      o.framing = base.framing;
      if (base.composition) {
        o.composition = base.composition();
        o.entry = base.entry;
      }
      o.textsJson = base.textsJson;
      o.outputRequest = base.outputRequest;
      o.dynamicRangeReason = base.dynamicRangeReason;
      auto vs = base.vsync;
      o.makePresenter = [w, vs](compose::GpuDevice* d) {
        return EglPreviewPresenter::Create(d, w, vs);
      };
      return std::make_unique<CompositorRenderer>(std::move(o));
    };
    return AttachCompositor(factory, [this]() { return AttachSurfaceLegacy(); });
  }
  return AttachSurfaceLegacy();
}

Status PreviewPlayer::AttachSurfaceLegacy() {
  std::lock_guard<std::recursive_mutex> lock(mu_);
  vfeed_.reset();
  video_ = nullptr;
  CloseHeld(ownedVideo_);
  usingCompositor_ = false;
  std::unique_ptr<IVideoRenderer> r;
  Status failure = Status::Ok();
  if (entry_ && entry_->packets()) {
    const VideoTrackInfo& track = entry_->packets()->track();
    const auto req = MakeDisplayRequest(
        track,
        sherpa_onnx::codec::CodecRuntime::Instance().ResolveVideo(
            sherpa_onnx::codec::Use::Display, opts_.decodePolicy,
            entry_->decodePolicy()),
        id_);
    displayPlan_ = sherpa_onnx::codec::MakePlan(
        req, sherpa_onnx::codec::CodecCatalog::Instance());
    displayLease_.Reset();
    std::vector<const sherpa_onnx::codec::PlanStep*> order;
    // A preview that already switched decoders starts on the one that works.
    for (const auto& step : displayPlan_.steps) {
      if (step.provider && step.provider->name == fallbackProvider_) {
        order.push_back(&step);
      }
    }
    for (const auto& step : displayPlan_.steps) {
      if (step.provider && step.provider->name != fallbackProvider_) {
        order.push_back(&step);
      }
    }
    for (const auto* step : order) {
      auto lease = sherpa_onnx::codec::CodecArbiter::Instance().TryAcquire(
          step->resource, id_);
      if (!lease.ok()) continue;
      Status st = Status::Ok();
      auto made = MakeSurfaceRenderer(step->provider, track, &st);
      if (!made) {
        VIDEO_LOGW("video.preview decoder %s cannot open this stream: %s",
                   step->provider->name.c_str(), st.errorMessage.c_str());
        failure = st;
        continue;
      }
      SetDisplayLease(std::move(lease.value));
      displayDecision_ = sherpa_onnx::codec::Decision();
      displayDecision_.tier = step->provider->tier;
      displayDecision_.origin = step->provider->origin;
      displayDecision_.provider = step->provider->name;
      displayFallback_.MarkTried(step->provider->name);
      VIDEO_LOGI("video.preview decoder=%s tier=%s", step->provider->name.c_str(),
                 step->provider->tier == sherpa_onnx::codec::Tier::Hardware
                     ? "hardware"
                     : "software");
      r = std::move(made);
      break;
    }
    if (!r && !order.empty() && !failure.ok) return failure;
    if (!r) {
      // No catalog row: MediaCodec's default decoder, as before.
      Status st = Status::Ok();
      r = MakeSurfaceRenderer(nullptr, track, &st);
      if (!r) return st;
    }
  } else {
    auto m = std::make_unique<MediaCodecSurfaceRenderer>();
    m->SetWindow(window_);
    m->SetRefreshHz(refreshHz_);
    r = std::move(m);
  }
  ownedVideo_ = std::move(r);
  video_ = ownedVideo_.get();
  PreviewInput in;
  in.kind = PreviewInputKind::SurfaceAttached;
  Post(in, state_.positionUs, NowNs());
  return Status::Ok();
}

/**
 * The renderer reported that its decoder cannot show the stream (a decoder
 * that never emits a frame, or a CPU render failure). Switch once to the
 * bundled FFmpeg decoder and resume at the current position; otherwise
 * report the generic renderer failure.
 */
void PreviewPlayer::HandleRendererFailure() {
  const std::string failed = displayDecision_.provider;
  const bool decoderProblem =
      rendererFail_.errorCode == kErrCodecUnsupported ||
      rendererFail_.errorCode == kErrDecodeFailed ||
      rendererFail_.errorCode == kErrDecoderUnavailable;
  const sherpa_onnx::codec::Provider* next = nullptr;
  if (decoderProblem && window_ != nullptr && entry_ && entry_->packets()) {
    next = displayFallback_.Next(displayPlan_, failed);
  }
  if (next != nullptr) {
    const VideoTrackInfo& track = entry_->packets()->track();
    VIDEO_LOGW(
        "video.preview decoder=%s could not show this stream (%s), switching "
        "to %s",
        failed.c_str(), rendererFail_.errorMessage.c_str(), next->name.c_str());
    // Close the failed decoder before the next one opens (and before the
    // surface is touched by a different producer).
    vfeed_.reset();
    video_ = nullptr;
    CloseHeld(ownedVideo_);
    displayLease_.Reset();
    displaySlot_.Reset();
    const sherpa_onnx::codec::PlanStep* step = nullptr;
    for (const auto& s : displayPlan_.steps) {
      if (s.provider == next) step = &s;
    }
    if (step != nullptr) {
      auto lease = sherpa_onnx::codec::CodecArbiter::Instance().TryAcquire(
          step->resource, id_);
      if (lease.ok()) {
        Status st = Status::Ok();
        auto made = MakeSurfaceRenderer(next, track, &st);
        if (made) {
          SetDisplayLease(std::move(lease.value));
          displayDecision_ = sherpa_onnx::codec::Decision();
          displayDecision_.tier = next->tier;
          displayDecision_.origin = next->origin;
          displayDecision_.provider = next->name;
          displayDecision_.fellBack = true;
          fallbackProvider_ = next->name;
          ownedVideo_ = std::move(made);
          video_ = ownedVideo_.get();
          PreviewInput in;
          in.kind = PreviewInputKind::SurfaceAttached;
          Post(in, state_.positionUs, NowNs());
          return;
        }
        VIDEO_LOGW("video.preview fallback decoder %s failed to open: %s",
                   next->name.c_str(), st.errorMessage.c_str());
      }
    }
  }
  PreviewInput in;
  in.kind = PreviewInputKind::RendererFailed;
  Post(in, state_.positionUs, NowNs());
}

void PreviewPlayer::DetachSurface() { DetachVideoRenderer(); }

void PreviewPlayer::SetRefreshHz(double hz) {
  refreshHz_ = hz > 1 ? hz : 60.0;
  vsync_->SetPeriod(static_cast<int64_t>(1e9 / refreshHz_));
  auto* s = dynamic_cast<MediaCodecSurfaceRenderer*>(video_);
  if (s) s->SetRefreshHz(refreshHz_);
}
#endif

PreviewRegistry& PreviewRegistry::Instance() {
  static PreviewRegistry inst;
  return inst;
}

std::shared_ptr<PreviewPlayer> PreviewRegistry::Create(
    std::shared_ptr<VideoEntry> entry, PreviewPlayerOptions opts) {
  auto p = std::make_shared<PreviewPlayer>("vprev_" + UuidV4(), std::move(entry),
                                           std::move(opts));
  std::lock_guard<std::mutex> lock(mu_);
  map_[p->id()] = p;
  return p;
}

std::shared_ptr<PreviewPlayer> PreviewRegistry::Get(const std::string& id) {
  std::lock_guard<std::mutex> lock(mu_);
  auto it = map_.find(id);
  return it == map_.end() ? nullptr : it->second;
}

bool PreviewRegistry::Release(const std::string& id) {
  std::shared_ptr<PreviewPlayer> p;
  {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = map_.find(id);
    if (it == map_.end()) return false;
    p = it->second;
    map_.erase(it);
  }
  if (p) {
    p->StopPump();
    PreviewInput in;
    in.kind = PreviewInputKind::Release;
    p->Post(in, p->state().positionUs);
  }
  return true;
}

std::vector<std::string> PreviewRegistry::Ids() {
  std::lock_guard<std::mutex> lock(mu_);
  std::vector<std::string> out;
  out.reserve(map_.size());
  for (const auto& kv : map_) out.push_back(kv.first);
  return out;
}

void PreviewRegistry::NotifyAppBackground() {
  std::vector<std::shared_ptr<PreviewPlayer>> players;
  {
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto& kv : map_) players.push_back(kv.second);
  }
  for (const auto& p : players) {
    PreviewInput in;
    in.kind = PreviewInputKind::AppBackground;
    p->Post(in, p->state().positionUs);
  }
}

void PreviewRegistry::SetEventSink(EventFn fn) {
  std::lock_guard<std::mutex> lock(mu_);
  events_ = std::move(fn);
}

void PreviewRegistry::Emit(const std::string& type, const std::string& playerId,
                           const std::string& json) {
  EventFn fn;
  {
    std::lock_guard<std::mutex> lock(mu_);
    fn = events_;
  }
  if (fn) fn(type, playerId, json);
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
