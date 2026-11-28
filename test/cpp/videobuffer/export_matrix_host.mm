// G5 export matrix on the macOS host: the real export entry point
// (VideoExportSession::Run) with the platform's codecs as iOS registers them
// (VideoToolbox decode / encode, FFmpeg software decoders, libvpx VP9) on the
// GPU compositor (Metal). Reads the case lines that
// scripts/compose/export_matrix.py writes, exports every case into <dir>/out
// and writes <dir>/out/results.json for its `verify` step.
//
//   export_matrix_host <dir>   (cases: <dir>/cases.txt, clips: <dir>)

#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <vector>

#include "AppleGpuExport.h"
#include "VideoRegistry.h"
#include "VideoToolboxDecoder.h"
#include "VideoToolboxEncoder.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecRuntime.h"
#include "decode/DecoderBackend.h"
#include "encode/EncoderBackend.h"
#include "encode/GpuExportVideo.h"
#include "encode/VideoExportSession.h"
#include "image/ImageRegistry.h"

using namespace sherpa_onnx::video;

namespace {

std::vector<std::string> Split(const std::string& s, char c) {
  std::vector<std::string> out;
  std::string cur;
  for (char ch : s) {
    if (ch == c) {
      out.push_back(cur);
      cur.clear();
    } else {
      cur += ch;
    }
  }
  out.push_back(cur);
  return out;
}

std::string Json(const std::string& s) {
  std::string o = "\"";
  for (char ch : s) {
    if (ch == '"' || ch == '\\') o += '\\';
    o += ch;
  }
  return o + "\"";
}

void RegisterPlatformCodecs() {
  using sherpa_onnx::codec::CodecCatalog;
  using sherpa_onnx::codec::Direction;
  using sherpa_onnx::codec::Media;
  using sherpa_onnx::codec::Origin;
  using sherpa_onnx::codec::Provider;
  using sherpa_onnx::codec::Tier;
  auto add = [](const char* name, const char* codec, Direction dir, Tier tier) {
    Provider p;
    p.media = Media::Video;
    p.dir = dir;
    p.codec = codec;
    p.tier = tier;
    p.origin = Origin::Platform;
    p.name = name;
    p.caps.maxW = 8192;
    p.caps.maxH = 8192;
    p.caps.maxBitDepth = 10;
    CodecCatalog::Instance().Register(std::move(p));
  };
  for (const char* codec : {"h264", "hevc"}) {
    add("vt.hw", codec, Direction::Decode, Tier::Hardware);
    add("vt.sw", codec, Direction::Decode, Tier::Software);
    add("vt.hw", codec, Direction::Encode, Tier::Hardware);
    add("vt.sw", codec, Direction::Encode, Tier::Software);
  }
  SetNamedDecoderOpener([](const std::string& name) -> std::unique_ptr<DecoderBackend> {
    return std::make_unique<VideoToolboxDecoder>(name.find(".sw") != std::string::npos
                                                     ? VideoToolboxDecoder::Mode::Software
                                                     : VideoToolboxDecoder::Mode::Hardware);
  });
  SetNamedEncoderOpener([](const std::string& name) -> std::unique_ptr<EncoderBackend> {
    return std::make_unique<VideoToolboxEncoder>(name.find(".sw") != std::string::npos
                                                     ? VideoToolboxEncoder::Mode::Software
                                                     : VideoToolboxEncoder::Mode::Hardware);
  });
  RegisterBundledVideoSwDecoders();
  RegisterBundledVideoSwEncoders();
}

}  // namespace

int main(int argc, char** argv) {
  @autoreleasepool {
    if (argc < 2) {
      std::fprintf(stderr, "usage: export_matrix_host <dir>\n");
      return 2;
    }
    const std::string dir = argv[1];
    const std::string out = dir + "/out";
    mkdir(out.c_str(), 0755);
    VideoRegistry::Instance().SetCacheDir("/tmp");
    sherpa_onnx::codec::CodecRuntime::Instance().Init(8LL * 1024 * 1024 * 1024);
    RegisterPlatformCodecs();
    compose::RegisterAppleGpuExportPlatform();

    std::ifstream in(dir + "/cases.txt");
    std::ostringstream js;
    js << "[\n";
    std::string l;
    int n = 0;
    int failed = 0;
    while (std::getline(in, l)) {
      if (l.empty() || l[0] == '#') continue;
      const auto v = Split(l, '|');
      if (v.size() < 14) continue;
      const std::string name = v[0];
      const std::string clip = dir + "/" + v[1];
      const std::string format = v[2];
      VideoExportOptions opts;
      VideoCodecFromName(v[3], &opts.codec);
      opts.maxSide = std::stoi(v[4]);
      opts.fromUs = std::stoll(v[5]);
      opts.toUs = std::stoll(v[6]);
      if (!v[7].empty()) {
        for (const auto& s : Split(v[7], ',')) {
          ExportRange r;
          if (s[0] == 'b') {
            r = ExportRange::Blank(std::stoll(s.substr(1)));
          } else {
            const auto ft = Split(s, ':');
            r.fromUs = std::stoll(ft[0]);
            r.toUs = std::stoll(ft[1]);
          }
          opts.segments.push_back(r);
        }
      }
      if (!v[8].empty()) {
        for (const auto& o : Split(v[8], ';')) {
          const auto f = Split(o, ',');
          ExportOverlaySpec s;
          s.imagePath = dir + "/" + f[0];
          s.fromUs = std::stoll(f[1]);
          s.toUs = std::stoll(f[2]);
          s.x = std::stod(f[3]);
          s.y = std::stod(f[4]);
          s.w = std::stod(f[5]);
          s.h = std::stod(f[6]);
          s.opacity = std::stod(f[7]);
          opts.overlays.push_back(s);
        }
      }
      if (!v[9].empty()) {
        for (const auto& t : Split(v[9], ';')) {
          const auto f = Split(t, ':');
          ExportTextTrackSpec spec;
          ExportTextCodecFromName(f[0], &spec.codec);
          spec.language = f.size() > 1 ? f[1] : "";
          spec.cues = {{0, 1'000'000, "one"}, {1'000'000, 2'000'000, "two"}};
          opts.textTracks.push_back(spec);
        }
      }
      // E26: the case's texts, as the JSON file `texts/<name>.json` (scripts/compose/text_matrix.py).
      {
        std::ifstream tf(dir + "/texts/" + name + ".json");
        if (tf) {
          std::ostringstream ts;
          ts << tf.rdbuf();
          opts.textsJson = ts.str();
        }
      }
      // E25: the case's composition (colour), `compositions/<name>.json` (colour_matrix.py).
      {
        std::ifstream cf(dir + "/compositions/" + name + ".json");
        if (cf) {
          std::ostringstream cs;
          cs << cf.rdbuf();
          opts.compositionJson = cs.str();
        }
      }
      opts.audioSource = v[10] == "track" ? ExportAudioSource::Track : ExportAudioSource::None;
      const std::string still = v[11];
      setenv("SHERPA_ONNX_EXPORT_PATH", v[12].c_str(), 1);
      opts.bitrate = std::stoi(v[13]);
      // E23: the canvas and per-segment framing, as the API's `framing` array.
      if (v.size() > 14 && !v[14].empty()) {
        for (const auto& n : Split(v[14], ',')) opts.framing.numbers.push_back(std::stod(n));
      }
      if (v.size() > 15) opts.framing.canvasColor = v[15];

      auto opened = VideoRegistry::Instance().CreateOfflineFromFile(clip);
      const std::string file = out + "/" + name + "." + format;
      unlink(file.c_str());
      Status st = opened.ok() ? Status::Ok() : opened.status;
      double ms = 0;
      std::string stillFile;
      std::string expectedSize;
      if (st.ok && !opts.framing.empty()) {
        // What getExportOutputSize says for this case (the canvas part only).
        int ew = 0, eh = 0;
        compose::FramingWire canvasOnly;
        canvasOnly.numbers.assign(opts.framing.numbers.begin(), opts.framing.numbers.begin() + 4);
        canvasOnly.numbers.insert(canvasOnly.numbers.end(), {0, 0.5, 0.5, 1, 0});
        canvasOnly.canvasColor = opts.framing.canvasColor;
        if (ComputeExportOutputSize(opened.value->id(), opts.maxSide, canvasOnly, &ew, &eh).ok) {
          expectedSize = ",\"expectedSize\":{\"width\":" + std::to_string(ew) +
                         ",\"height\":" + std::to_string(eh) + "}";
        }
      }
      if (st.ok) {
        const auto t0 = std::chrono::steady_clock::now();
        st = VideoExportSession::Run(opened.value->id(), file, format, opts, nullptr, nullptr);
        ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                 .count();
        if (st.ok && !still.empty()) {
          std::string img;
          VideoExportOptions so = opts;
          Status s2 = RenderGpuExportStill(opened.value->id(), std::stoll(still), so, &img);
          if (s2.ok) {
            int w = 0, h = 0;
            const uint8_t* p =
                sherpa_onnx::image::ImageRegistry::Instance().GetFrameRgbPtr(img, 0, &w, &h);
            stillFile = out + "/" + name + ".still.ppm";
            FILE* f = std::fopen(stillFile.c_str(), "wb");
            if (f && p) {
              std::fprintf(f, "P6\n%d %d\n255\n", w, h);
              std::fwrite(p, 1, static_cast<size_t>(w) * h * 3, f);
            }
            if (f) std::fclose(f);
            sherpa_onnx::image::ImageRegistry::Instance().Release(img);
          } else {
            stillFile = "error: " + s2.errorCode + " " + s2.errorMessage;
          }
        }
        VideoRegistry::Instance().Release(opened.value->id());
      }
      js << (n++ ? ",\n" : "") << "{\"name\":" << Json(name) << ",\"ok\":" << (st.ok ? "true" : "false")
         << ",\"errorCode\":" << Json(st.errorCode) << ",\"errorMessage\":" << Json(st.errorMessage)
         << ",\"file\":" << Json(file) << ",\"wallMs\":" << ms << ",\"path\":" << Json(v[12])
         << ",\"still\":" << Json(stillFile) << ",\"report\":" << ExportReportToJson(opts.report)
         << expectedSize << "}";
      std::printf("MATRIX %-24s %s %.0f ms %s %s\n", name.c_str(), st.ok ? "ok" : "FAIL", ms,
                  opts.report.encoderInput.c_str(), st.ok ? "" : st.errorMessage.c_str());
      std::fflush(stdout);
      if (!st.ok) ++failed;
    }
    js << "\n]\n";
    std::ofstream(out + "/results.json") << js.str();
    std::printf("%d cases, %d export failures\n", n, failed);
    return failed ? 1 : 0;
  }
}
