#ifdef __ANDROID__

#include "platform/android/SurfaceTextureInput.h"

#include <GLES2/gl2ext.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <map>
#include <mutex>
#include <vector>

#include "VideoLog.h"
#include "compose/ProbeCache.h"
#include "decode/MemoryPacketSource.h"

namespace sherpa_onnx {
namespace video {

using compose::ExternalMode;
using compose::ExternalPlan;
using compose::FrameBinding;
using compose::GlesGpuDevice;

namespace {

constexpr int64_t kLatchTimeoutUs = 500000;

double NowMs() {
  return std::chrono::duration<double, std::milli>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

int MatrixCodeOf(const VideoTrackInfo& t) { return compose::MatrixCode(t.matrix); }

}  // namespace

// --- SurfaceTextureInput ----------------------------------------------------

Result<std::unique_ptr<SurfaceTextureInput>> SurfaceTextureInput::Create(
    GlesGpuDevice* device, const std::string& decoderName, const ExternalPlan& plan,
    const VideoTrackInfo& track, LatchPath latch, bool callbacks) {
  Result<std::unique_ptr<SurfaceTextureInput>> r;
  if (plan.mode == ExternalMode::Upload) {
    r.status = Status::Fail(kErrInvalidArgument, "the colour plan of this stream is upload");
    return r;
  }
  std::unique_ptr<SurfaceTextureInput> in(new SurfaceTextureInput());
  in->device_ = device;
  in->plan_ = plan;
  in->track_ = track;
  compose::ExternalImageDesc d;
  d.width = track.codedWidth;
  d.height = track.codedHeight;
  auto tex = device->ImportExternal(d);  // also makes the context current
  if (!tex.ok()) {
    r.status = tex.status;
    return r;
  }
  in->texture_ = tex.value;
  auto sink = SurfaceTextureSink::Create(device->GlName(tex.value));
  if (!sink.ok()) {
    r.status = sink.status;
    return r;
  }
  in->sink_ = std::move(sink.value);
  in->sink_->SetLatchPath(latch);  // Java where the NDK one does not exist
  in->decoder_ =
      std::make_shared<SurfaceTextureDecoder>(decoderName, in->sink_->window(), callbacks);
  r.value = std::move(in);
  return r;
}

SurfaceTextureInput::~SurfaceTextureInput() {
  if (decoder_) decoder_->Close();
  decoder_.reset();
  sink_.reset();
  if (texture_ != 0 && device_ != nullptr) device_->ReleaseTexture(texture_);
}

compose::FrameBinder SurfaceTextureInput::binder() {
  return [this](DecodedRawFrame&& frame) { return Bind(std::move(frame)); };
}

Result<FrameBinding> SurfaceTextureInput::Bind(DecodedRawFrame&& frame) {
  Result<FrameBinding> r;
  if (!held_.expired()) {
    r.status = Status::Fail(kErrTryAgain, "the previous SurfaceTexture frame is still in flight");
    return r;
  }
  const double t0 = NowMs();
  r.status = decoder_->Render(frame);
  if (!r.ok()) return r;
  int64_t ts = 0;
  float m[16];
  r.status = sink_->Latch(kLatchTimeoutUs, &ts, m);
  if (!r.ok()) {
    if (r.status.errorCode == kErrTryAgain) {
      r.status = Status::Fail(kErrDecodeFailed, "the rendered frame never reached the SurfaceTexture");
    }
    return r;
  }
  stats_.latchMsTotal += NowMs() - t0;
  ++stats_.latched;
  if (ts != frame.ptsUs * 1000) {
    if (stats_.timestampMismatches++ == 0) {
      VIDEO_LOGW("video.gpu st timestamp %lld ns for pts %lld us (%s)", static_cast<long long>(ts),
                 static_cast<long long>(frame.ptsUs), decoder_->name().c_str());
    }
  }
  FrameBinding& b = r.value;
  if (compose::RemoveCropShrink(m, decoder_->visibleWidth(), decoder_->visibleHeight(),
                                b.externalTransform)) {
    ++stats_.shrinkRemoved;
  }
  std::copy(b.externalTransform, b.externalTransform + 16, stats_.lastTransform);
  b.planes[0] = texture_;
  b.planeCount = 1;
  b.external = true;
  b.encoding.matrix = track_.matrix;
  b.encoding.range = track_.range;
  b.bitDepth = frame.bitDepth;
  b.externalMode = plan_.mode;
  b.externalUndo = plan_.undo;
  b.externalUndoBias = plan_.undoBias;
  b.externalYuv = plan_.yuv;
  if (plan_.mode != ExternalMode::YuvTarget) {
    b.externalChromaShift[0] = plan_.chromaShiftX;
    b.externalChromaShift[1] = plan_.chromaShiftY;
    b.externalToCodes = plan_.driverToCodes;
    b.externalStream = plan_.streamDecode;
  }
  auto token = std::make_shared<int>(0);
  held_ = token;
  b.lease = token;
  return r;
}

// --- The probe --------------------------------------------------------------

namespace {

const char* kProbeVs =
    "#version 300 es\n"
    "out highp vec2 vUv;\n"
    "void main() {\n"
    "  vec2 p = vec2(float((gl_VertexID & 1) * 2 - 1), float((gl_VertexID >> 1) * 2 - 1));\n"
    "  vUv = p * 0.5 + 0.5;\n"  // row 0 of the readback = vUv.y 0 = picture top
    "  gl_Position = vec4(p, 0.0, 1.0);\n"
    "}\n";

// Same coordinate convention as external/external_to_rgb.es.frag.
const char* kProbeFsRgb =
    "#version 300 es\n"
    "#extension GL_OES_EGL_image_external_essl3 : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES uTex;\n"
    "uniform mat4 uT;\n"
    "in highp vec2 vUv;\n"
    "out highp vec4 oColor;\n"
    "void main() {\n"
    "  vec2 st = (uT * vec4(vUv.x, 1.0 - vUv.y, 0.0, 1.0)).xy;\n"
    "  oColor = vec4(texture(uTex, st).rgb, 1.0);\n"
    "}\n";

const char* kProbeFsYuv =
    "#version 300 es\n"
    "#extension GL_EXT_YUV_target : require\n"
    "precision highp float;\n"
    "uniform __samplerExternal2DY2YEXT uTex;\n"
    "uniform mat4 uT;\n"
    "in highp vec2 vUv;\n"
    "out highp vec4 oColor;\n"
    "void main() {\n"
    "  vec2 st = (uT * vec4(vUv.x, 1.0 - vUv.y, 0.0, 1.0)).xy;\n"
    "  oColor = vec4(texture(uTex, st).xyz, 1.0);\n"
    "}\n";

GLuint CompileProgram(const char* fs, std::string* log) {
  auto compile = [&](GLenum type, const char* src) -> GLuint {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
      char buf[512] = {0};
      glGetShaderInfoLog(s, sizeof(buf) - 1, nullptr, buf);
      *log = buf;
      glDeleteShader(s);
      return 0;
    }
    return s;
  };
  GLuint v = compile(GL_VERTEX_SHADER, kProbeVs);
  if (v == 0) return 0;
  GLuint f = compile(GL_FRAGMENT_SHADER, fs);
  if (f == 0) {
    glDeleteShader(v);
    return 0;
  }
  GLuint p = glCreateProgram();
  glAttachShader(p, v);
  glAttachShader(p, f);
  glLinkProgram(p);
  glDeleteShader(v);
  glDeleteShader(f);
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) {
    glDeleteProgram(p);
    *log = "link";
    return 0;
  }
  return p;
}

/** Draws the latched image through `program` into a float target; mean value per patch. */
bool MeasurePatches(GLuint program, GLuint oes, const float transform[16],
                    const compose::ProbeClip& clip, bool floatTarget,
                    std::vector<compose::Vec3>* means) {
  const int w = clip.width, h = clip.height;
  GLuint tex = 0, fbo = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  glTexStorage2D(GL_TEXTURE_2D, 1, floatTarget ? GL_RGBA32F : GL_RGBA16F, w, h);
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
  bool ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  std::vector<float> px(static_cast<size_t>(w) * h * 4);
  if (ok) {
    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    glUseProgram(program);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, oes);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindSampler(0, 0);
    glUniform1i(glGetUniformLocation(program, "uTex"), 0);
    glUniformMatrix4fv(glGetUniformLocation(program, "uT"), 1, GL_FALSE, transform);
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindVertexArray(0);
    glDeleteVertexArrays(1, &vao);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_FLOAT, px.data());
    ok = glGetError() == GL_NO_ERROR;
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &fbo);
  glDeleteTextures(1, &tex);
  if (!ok) return false;
  means->clear();
  constexpr int kMargin = 4;
  for (int i = 0; i < clip.patchCount; ++i) {
    const compose::ProbePatch& p = clip.patches[i];
    double acc[3] = {0, 0, 0};
    int n = 0;
    for (int y = p.y + kMargin; y < p.y + p.height - kMargin; ++y) {
      for (int x = p.x + kMargin; x < p.x + p.width - kMargin; ++x) {
        const float* q = &px[(static_cast<size_t>(y) * w + x) * 4];
        for (int k = 0; k < 3; ++k) acc[k] += q[k];
        ++n;
      }
    }
    means->push_back({acc[0] / n, acc[1] / n, acc[2] / n});
  }
  return true;
}

/** Decodes the clip's one frame (fresh after a flush) and leaves it as the decoder's output. */
Status DecodeClipFrame(SurfaceTextureDecoder* dec, const compose::ProbeClip& clip, int64_t ptsUs,
                       DecodedRawFrame* out) {
  EncodedPacket pkt;
  pkt.ptsUs = ptsUs;
  pkt.dtsUs = ptsUs;
  pkt.flags = kSampleKey;
  pkt.payload.assign(clip.sample, clip.sample + clip.sampleSize);
  Status st = Status::Fail(kErrTryAgain, "input");
  for (int i = 0; i < 100 && !st.ok; ++i) {
    st = dec->Submit(pkt);
    if (!st.ok && st.errorCode != kErrTryAgain) return st;
    if (!st.ok) {
      DecodedRawFrame f;
      dec->ReceiveWait(&f, 10000);
    }
  }
  if (!st.ok) return st;
  st = dec->SignalEnd();
  if (!st.ok) return st;
  for (int i = 0; i < 100; ++i) {
    if (dec->ReceiveWait(out, 20000)) return Status::Ok();
  }
  return Status::Fail(kErrDecodeFailed, "no frame from the probe clip");
}

double Median(std::vector<double> v) {
  if (v.empty()) return -1;
  std::sort(v.begin(), v.end());
  return v[v.size() / 2];
}

std::string Fmt(const char* f, double a, double b = 0, double c = 0) {
  char buf[128];
  std::snprintf(buf, sizeof(buf), f, a, b, c);
  return buf;
}

/** Renders the latched image through `program` into a float target; every pixel. */
bool ReadImage(GLuint program, GLuint oes, const float transform[16], int w, int h,
               bool floatTarget, std::vector<float>* px) {
  GLuint tex = 0, fbo = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  glTexStorage2D(GL_TEXTURE_2D, 1, floatTarget ? GL_RGBA32F : GL_RGBA16F, w, h);
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
  bool ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  px->assign(static_cast<size_t>(w) * h * 4, 0.0f);
  if (ok) {
    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    glUseProgram(program);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, oes);
    // Linear, as the renderer's input stage samples it.
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glBindSampler(0, 0);
    glUniform1i(glGetUniformLocation(program, "uTex"), 0);
    glUniformMatrix4fv(glGetUniformLocation(program, "uT"), 1, GL_FALSE, transform);
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindVertexArray(0);
    glDeleteVertexArrays(1, &vao);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_FLOAT, px->data());
    ok = glGetError() == GL_NO_ERROR;
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &fbo);
  glDeleteTextures(1, &tex);
  return ok;
}

/**
 * The Cb (`ch` 1) or Cr (2) profiles across the clip's patch edges in a full
 * readback (`px`, row 0 on top): `horizontal` across vertical edges (side by
 * side patches), else across horizontal ones. Each profile is the mean over
 * the edge's inner rows (or columns), 4 px either side of the step; the near
 * and far values are the patches' measured means. `value` reads the channel
 * from one pixel.
 */
template <class Value>
void ChromaEdgeProfiles(const std::vector<float>& px, int w, const compose::ProbeClip& clip,
                        const std::vector<compose::Vec3>& means, bool horizontal, int ch,
                        Value value, std::vector<compose::ChromaEdgeProfile>* out) {
  constexpr int kHalf = 4;
  constexpr int kInset = 4;
  for (int i = 0; i < clip.patchCount; ++i) {
    const compose::ProbePatch& a = clip.patches[i];
    for (int j = 0; j < clip.patchCount; ++j) {
      const compose::ProbePatch& b = clip.patches[j];
      const bool adjacent = horizontal ? (b.y == a.y && b.x == a.x + a.width)
                                       : (b.x == a.x && b.y == a.y + a.height);
      if (!adjacent) continue;
      compose::ChromaEdgeProfile prof;
      prof.edge = horizontal ? b.x : b.y;
      prof.first = prof.edge - kHalf;
      prof.nearValue = means[static_cast<size_t>(i)][ch];
      prof.farValue = means[static_cast<size_t>(j)][ch];
      const int across0 = (horizontal ? a.y : a.x) + kInset;
      const int across1 = (horizontal ? a.y + a.height : a.x + a.width) - kInset;
      for (int k = 0; k < 2 * kHalf; ++k) {
        const int along = prof.first + k;
        double acc = 0;
        int n = 0;
        for (int c = across0; c < across1; ++c) {
          const int x = horizontal ? along : c;
          const int y = horizontal ? c : along;
          acc += value(&px[(static_cast<size_t>(y) * w + x) * 4]);
          ++n;
        }
        prof.values.push_back(n > 0 ? acc / n : 0.0);
      }
      out->push_back(std::move(prof));
    }
  }
}

/**
 * The driver's chroma siting through `program` (linear, as the input stage
 * samples): fitted on both axes against the H.264 / HEVC siting (left, centre).
 * `value(px, ch)` reads Cb / Cr in the units of `means`.
 */
template <class Value>
bool MeasureChromaPhase(GLuint program, GLuint oes, const float transform[16],
                        const compose::ProbeClip& clip, bool floatTarget,
                        const std::vector<compose::Vec3>& means, Value value,
                        compose::ChromaPhase* x, compose::ChromaPhase* y) {
  std::vector<float> px;
  if (!ReadImage(program, oes, transform, clip.width, clip.height, floatTarget, &px)) {
    return false;
  }
  for (int axis = 0; axis < 2; ++axis) {
    std::vector<compose::ChromaEdgeProfile> profiles;
    for (int ch = 1; ch <= 2; ++ch) {
      ChromaEdgeProfiles(px, clip.width, clip, means, axis == 0, ch,
                         [&](const float* q) { return value(q, ch); }, &profiles);
    }
    *(axis == 0 ? x : y) = compose::FitChromaPhase(profiles, axis == 0 ? 0.0 : 0.5);
  }
  return true;
}

/**
 * Decodes the textured clip with `decoderName` into the sink and compares it,
 * through `plan`, with every code of the reference decode: luma everywhere,
 * chroma where the reference chroma is flat (3 x 3), so the driver's chroma
 * filter does not count. Errors in codes of the clip's bit depth.
 */
bool CheckDetail(GlesGpuDevice* device, SurfaceTextureSink* sink, GLuint oes,
                 const std::string& decoderName, const compose::ProbeDetailClip& clip,
                 const ExternalPlan& plan, int streamMatrix, ColorRange streamRange,
                 double* lumaError, double* chromaError) {
  // The clip as a stream: track, packets (decode order), timeline.
  compose::ProbeClip as{};
  as.codec = clip.codec;
  as.width = clip.width;
  as.height = clip.height;
  as.bitDepth = clip.bitDepth;
  as.config = clip.config;
  as.configSize = clip.configSize;
  MemoryPacketSource source;
  source.SetTrack(compose::ProbeTrack(as));
  std::vector<EncodedPacket> packets;
  std::vector<SampleEntry> samples;
  for (int i = 0; i < clip.packetCount; ++i) {
    const compose::ProbePacket& p = clip.packets[i];
    EncodedPacket e;
    e.ptsUs = p.ptsUs;
    e.dtsUs = i;
    e.flags = p.key ? kSampleKey : 0;
    e.payload.assign(p.data, p.data + p.size);
    SampleEntry se;
    se.ptsUs = p.ptsUs;
    se.dtsUs = i;
    se.flags = e.flags;
    se.size = static_cast<uint32_t>(p.size);
    samples.push_back(se);
    packets.push_back(std::move(e));
  }
  std::sort(samples.begin(), samples.end(),
            [](const SampleEntry& a, const SampleEntry& b) { return a.ptsUs < b.ptsUs; });
  source.SetPackets(std::move(packets));
  source.mutableTimeline()->AssignImmutable(std::move(samples));
  auto dec = std::make_shared<SurfaceTextureDecoder>(decoderName, sink->window());

  const bool yuv = plan.mode == ExternalMode::YuvTarget;
  std::string log;
  const GLuint prog = CompileProgram(yuv ? kProbeFsYuv : kProbeFsRgb, &log);
  if (prog == 0) return false;
  const int w = clip.width, h = clip.height, cw = w / 2, ch = h / 2;
  const size_t frameCodes = static_cast<size_t>(w) * h + 2 * static_cast<size_t>(cw) * ch;
  compose::AffineMap stream;
  compose::StandardDecode(streamMatrix, streamRange, clip.bitDepth, &stream);
  const double codeMax = std::ldexp(1.0, clip.bitDepth) - 1.0;
  *lumaError = 0;
  *chromaError = 0;
  int64_t current = -1;
  bool measured = true;
  compose::GpuDecodeSession session(
      &source, &source.timeline(), dec, [&](DecodedRawFrame&& f) -> Result<FrameBinding> {
        Result<FrameBinding> r;
        r.status = dec->Render(f);
        int64_t ts = 0;
        float m[16], exact[16];
        if (r.ok()) r.status = sink->Latch(kLatchTimeoutUs, &ts, m);
        if (!r.ok()) return r;
        compose::RemoveCropShrink(m, dec->visibleWidth(), dec->visibleHeight(), exact);
        std::vector<float> px;
        if (!ReadImage(prog, oes, exact, w, h, device->caps().colorBufferFloat, &px)) {
          measured = false;
          return r;
        }
        const uint16_t* Y = clip.codes + frameCodes * static_cast<size_t>(current);
        const uint16_t* U = Y + static_cast<size_t>(w) * h;
        const uint16_t* V = U + static_cast<size_t>(cw) * ch;
        auto chromaFlat = [&](int cx, int cy) {
          for (const uint16_t* P : {U, V}) {
            const int c = P[static_cast<size_t>(cy) * cw + cx];
            for (int dy = -1; dy <= 1; ++dy)
              for (int dx = -1; dx <= 1; ++dx) {
                const int xx = std::clamp(cx + dx, 0, cw - 1), yy = std::clamp(cy + dy, 0, ch - 1);
                if (std::abs(P[static_cast<size_t>(yy) * cw + xx] - c) > 1) return false;
              }
          }
          return true;
        };
        for (int y = 1; y < h - 1; ++y) {
          for (int x = 1; x < w - 1; ++x) {
            const float* v = &px[(static_cast<size_t>(y) * w + x) * 4];
            const compose::Vec3 code = {
                static_cast<double>(Y[static_cast<size_t>(y) * w + x]),
                static_cast<double>(U[static_cast<size_t>(y / 2) * cw + x / 2]),
                static_cast<double>(V[static_cast<size_t>(y / 2) * cw + x / 2])};
            const bool flat = chromaFlat(x / 2, y / 2);
            if (yuv) {
              for (int c = 0; c < 3; ++c) {
                const double e =
                    std::fabs((v[c] - plan.sampleOffset[c]) / plan.sampleScale[c] - code[c]);
                if (c == 0) {
                  *lumaError = std::max(*lumaError, e);
                } else if (flat) {
                  *chromaError = std::max(*chromaError, e);
                }
              }
            } else if (flat) {
              // The driver's RGB, undone, against the stream's RGB of the codes.
              const compose::Vec3 got = compose::Multiply(plan.undo, compose::Vec3{v[0], v[1], v[2]});
              const compose::Vec3 want = compose::Apply(stream, code);
              for (int c = 0; c < 3; ++c) {
                if (want[c] < 0 || want[c] > 1) continue;  // clipped, not comparable
                *chromaError =
                    std::max(*chromaError, std::fabs(got[c] + plan.undoBias[c] - want[c]) * codeMax);
              }
            }
          }
        }
        return r;
      });
  bool ok = session.Open().ok;
  for (int i = 0; ok && measured && i < clip.frameCount; ++i) {
    current = i;
    ok = session.Acquire(i).ok();
  }
  glDeleteProgram(prog);
  dec->Close();
  return ok && measured;
}

}  // namespace

std::string ExternalProbeReport::Line() const {
  std::string s = "PROBE decoder=" + decoder + " clip=" + clip;
  if (!decoded) return s + " error=\"" + error + "\"";
  s += " chosen=" + std::string(compose::ExternalModeName(chosen.mode));
  s += " driver=" + std::string(compose::ExternalModeName(driverRgb.mode)) + " (" + driverRgb.why +
       Fmt(", fit %.3f, check %.2f codes)", driverRgb.fitRms * 255, driverRgb.checkError * 255);
  if (yuvTargetProbed) {
    s += " yuv=" + std::string(compose::ExternalModeName(yuvTarget.mode)) + " (" + yuvTarget.why +
         Fmt(", fit %.3f, check %.2f codes)", yuvTarget.fitRms * 255, yuvTarget.checkError * 255);
  } else {
    s += " yuv=n/a";
  }
  s += Fmt(" ts=%.0f/%.0f", static_cast<double>(timestampNs), static_cast<double>(expectedTimestampNs));
  s += Fmt(" latchMs java=%.3f ndk=%.3f", latchMsJava, latchMsNdk);
  s += " latch=" + std::string(LatchPathName(latchPath));
  s += Fmt(" out=std%.0f/range%.0f/trc%.0f", outputStandard, outputRange, outputTransfer);
  auto phase = [](const compose::ChromaPhase& p) {
    return p.measured ? Fmt("%+.3f", p.shift) : std::string(p.edges > 0 ? "unfit" : "none");
  };
  if (yuvTargetProbed) {
    s += " chromaShift=yuv " + phase(yuvChromaX) + "/" + phase(yuvChromaY);
  }
  s += " driver " + phase(driverChromaX) + "/" + phase(driverChromaY);
  if (detailLumaError >= 0) {
    s += Fmt(" detail=luma %.1f/chroma %.1f codes", detailLumaError, detailChromaError);
  }
  s += Fmt(" T=[%.4f %.4f %.4f", transform[0], transform[5], transform[12]);
  s += Fmt(" %.4f]", transform[13]);
  return s;
}

ExternalProbeReport ProbeExternalColour(GlesGpuDevice* device, const std::string& decoderName,
                                        const compose::ProbeClip& clip) {
  ExternalProbeReport rep;
  rep.decoder = decoderName;
  rep.clip = clip.name;
  const VideoTrackInfo track = compose::ProbeTrack(clip);
  compose::ExternalImageDesc d;
  d.width = clip.width;
  d.height = clip.height;
  auto tex = device->ImportExternal(d);
  if (!tex.ok()) {
    rep.error = tex.status.errorMessage;
    return rep;
  }
  const GLuint oes = device->GlName(tex.value);
  {
    auto sink = SurfaceTextureSink::Create(oes);
    if (!sink.ok()) {
      rep.error = sink.status.errorMessage;
      device->ReleaseTexture(tex.value);
      return rep;
    }
    SurfaceTextureDecoder dec(decoderName, sink.value->window());
    Status st = dec.Configure(track);
    std::vector<double> java, ndk;
    constexpr int kTimed = 5;
    for (int iter = 0; st.ok && iter < 1 + 2 * kTimed; ++iter) {
      if (iter > 0) dec.Flush();
      const LatchPath path = (iter % 2 == 1 || !sink.value->ndkAvailable()) ? LatchPath::Java
                                                                               : LatchPath::Ndk;
      sink.value->SetLatchPath(iter == 0 ? LatchPath::Java : path);
      DecodedRawFrame frame;
      const int64_t pts = 1000 + iter * 33333;
      st = DecodeClipFrame(&dec, clip, pts, &frame);
      if (!st.ok) break;
      const double t0 = NowMs();
      st = dec.Render(frame);
      if (!st.ok) break;
      int64_t ts = 0;
      float m[16];
      st = sink.value->Latch(kLatchTimeoutUs, &ts, m);
      if (!st.ok) break;
      const double ms = NowMs() - t0;
      if (iter > 0) (sink.value->latchPath() == LatchPath::Ndk ? ndk : java).push_back(ms);
      if (iter != 0) continue;
      rep.timestampNs = ts;
      rep.expectedTimestampNs = pts * 1000;
      compose::RemoveCropShrink(m, dec.visibleWidth(), dec.visibleHeight(), rep.transform);
      rep.outputStandard = dec.outputStandard();
      rep.outputRange = dec.outputRange();
      rep.outputTransfer = dec.outputTransfer();
      const bool floatTarget = device->caps().colorBufferFloat;
      std::string log;
      const int matrix = MatrixCodeOf(track);
      GLuint prog = CompileProgram(kProbeFsRgb, &log);
      std::vector<compose::Vec3> means;
      if (prog != 0 && MeasurePatches(prog, oes, rep.transform, clip, floatTarget, &means)) {
        std::vector<compose::ProbeSample> samples;
        for (int i = 0; i < clip.patchCount; ++i) {
          const auto& p = clip.patches[i];
          samples.push_back({{p.code[0], p.code[1], p.code[2]}, means[i], p.fit});
        }
        rep.driverRgb = compose::PlanDriverRgb(samples, matrix, track.range, clip.bitDepth);
        // The driver's chroma siting seen through its RGB (RGB back to codes
        // with the fitted response): the input stage then reads Y' and Cb / Cr
        // of two samples in code space (`PackExternalShifted`).
        compose::AffineMap fit;
        double rms = 0;
        if (compose::FitAffine(samples, &fit, &rms)) {
          const compose::AffineMap toCodes = compose::Inverse(fit);
          std::vector<compose::Vec3> codeMeans;
          for (const auto& m : means) codeMeans.push_back(compose::Apply(toCodes, m));
          if (MeasureChromaPhase(prog, oes, rep.transform, clip, floatTarget, codeMeans,
                                 [&](const float* q, int ch) {
                                   return compose::Apply(toCodes, {q[0], q[1], q[2]})[ch];
                                 },
                                 &rep.driverChromaX, &rep.driverChromaY) &&
              (rep.driverRgb.mode == ExternalMode::DriverAsIs ||
               rep.driverRgb.mode == ExternalMode::DriverUndo)) {
            rep.driverRgb.chromaShiftX = rep.driverChromaX.shift;
            rep.driverRgb.chromaShiftY = rep.driverChromaY.shift;
            rep.driverRgb.chromaWhy =
                "x: " + rep.driverChromaX.why + "; y: " + rep.driverChromaY.why;
          }
        }
      } else {
        rep.driverRgb.why = "sampler probe failed " + log;
      }
      if (prog != 0) glDeleteProgram(prog);
      if (device->caps().yuvTarget) {
        rep.yuvTargetProbed = true;
        prog = CompileProgram(kProbeFsYuv, &log);
        if (prog != 0 && MeasurePatches(prog, oes, rep.transform, clip, floatTarget, &means)) {
          std::vector<compose::ProbeSample> samples;
          for (int i = 0; i < clip.patchCount; ++i) {
            const auto& p = clip.patches[i];
            samples.push_back({{p.code[0], p.code[1], p.code[2]}, means[i], true});
          }
          rep.yuvTarget = compose::PlanYuvTarget(samples, matrix, track.range, clip.bitDepth);
          // Where the driver reconstructs chroma differently from the stream's
          // siting, the input stage samples Cb / Cr that much off.
          compose::ChromaPhase cx, cy;
          if (rep.yuvTarget.mode == ExternalMode::YuvTarget &&
              MeasureChromaPhase(prog, oes, rep.transform, clip, floatTarget, means,
                                 [](const float* q, int ch) { return static_cast<double>(q[ch]); },
                                 &cx, &cy)) {
            rep.yuvChromaX = cx;
            rep.yuvChromaY = cy;
            rep.yuvTarget.chromaShiftX = cx.shift;
            rep.yuvTarget.chromaShiftY = cy.shift;
            rep.yuvTarget.yuv.chromaOffset = {cx.shift / 2.0, cy.shift / 2.0};
            rep.yuvTarget.chromaWhy = "x: " + cx.why + "; y: " + cy.why;
          }
        } else {
          rep.yuvTarget.why = "YUV_target probe failed " + log;
        }
        if (prog != 0) glDeleteProgram(prog);
      }
      rep.decoded = true;
    }
    if (!st.ok && !rep.decoded) rep.error = st.errorMessage;
    rep.latchMsJava = Median(java);
    rep.latchMsNdk = Median(ndk);
    rep.latchPath = rep.latchMsNdk >= 0 && rep.latchMsNdk < rep.latchMsJava ? LatchPath::Ndk
                                                                           : LatchPath::Java;
    dec.Close();
    // Our own matrix when raw samples fit, else the driver's RGB, else upload.
    rep.chosen = rep.yuvTarget.mode == ExternalMode::YuvTarget ? rep.yuvTarget : rep.driverRgb;
    // High bit depth: the decoder must reproduce a textured frame too.
    const compose::ProbeDetailClip* detail =
        clip.bitDepth > 8 ? compose::FindProbeDetailClip(clip.codec, clip.bitDepth) : nullptr;
    if (detail != nullptr && rep.chosen.mode != ExternalMode::Upload) {
      double le = -1, ce = -1;
      constexpr double kDetailBound = 3.0;
      if (!CheckDetail(device, sink.value.get(), oes, decoderName, *detail, rep.chosen,
                       MatrixCodeOf(track), track.range, &le, &ce)) {
        rep.chosen.mode = ExternalMode::Upload;
        rep.chosen.why = "the textured check clip did not decode";
      } else {
        rep.detailLumaError = le;
        rep.detailChromaError = ce;
        if (le > kDetailBound || ce > kDetailBound) {
          rep.chosen.mode = ExternalMode::Upload;
          rep.chosen.why = Fmt("the decoder does not reproduce a textured frame (luma %.1f, chroma "
                               "%.1f codes off the reference decode)",
                               le, ce);
        }
      }
    }
  }
  device->ReleaseTexture(tex.value);
  if (!rep.decoded) rep.chosen.mode = ExternalMode::Upload;
  VIDEO_LOGI("video.gpu %s", rep.Line().c_str());
  return rep;
}

namespace {
compose::ProbeCache<ExternalProbeReport>& ProbeCacheOf() {
  static compose::ProbeCache<ExternalProbeReport> cache;
  return cache;
}
}  // namespace

bool CheckDecoderReproduces(GlesGpuDevice* device, const std::string& decoderName,
                            const compose::ProbeDetailClip& clip, const ExternalPlan& plan,
                            int streamMatrix, ColorRange streamRange, double* lumaError,
                            double* chromaError) {
  compose::ExternalImageDesc d;
  d.width = clip.width;
  d.height = clip.height;
  auto tex = device->ImportExternal(d);
  if (!tex.ok()) return false;
  bool ok = false;
  {
    auto sink = SurfaceTextureSink::Create(device->GlName(tex.value));
    if (sink.ok()) {
      ok = CheckDetail(device, sink.value.get(), device->GlName(tex.value), decoderName, clip, plan,
                       streamMatrix, streamRange, lumaError, chromaError);
    }
  }
  device->ReleaseTexture(tex.value);
  return ok;
}

ExternalProbeReport ExternalPlanFor(GlesGpuDevice* device, const std::string& decoderName,
                                    const VideoTrackInfo& track) {
  const int bits = track.bitDepth > 0 ? track.bitDepth : 8;
  const compose::ProbeClip* clip =
      compose::FindProbeClip(track.codec, bits, track.color, track.codedHeight);
  // The plan is made for the clip's reading of its codes: the stream must be
  // read the same way (matrix, range, depth), else nothing stands for it.
  if (clip != nullptr) {
    const VideoTrackInfo as = compose::ProbeTrack(*clip);
    if (as.matrix != track.matrix || as.range != track.range || as.bitDepth != bits) {
      clip = nullptr;
    }
  }
  if (clip == nullptr) {
    ExternalProbeReport rep;
    rep.decoder = decoderName;
    rep.clip = "none";
    rep.chosen.why = "no probe clip for this stream";
    return rep;
  }
  const std::string key = decoderName + "|" + clip->name;
  // A probe that failed is retried after a while, not kept for the process.
  return ProbeCacheOf().GetOrRun(
      key, [&] { return ProbeExternalColour(device, decoderName, *clip); },
      [](const ExternalProbeReport& r) { return !r.decoded; });
}

void ResetExternalProbeCache() { ProbeCacheOf().Clear(); }

}  // namespace video
}  // namespace sherpa_onnx

#endif  // __ANDROID__
