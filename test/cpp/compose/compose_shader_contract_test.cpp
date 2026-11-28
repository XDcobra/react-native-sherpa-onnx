// The contract between the C++ side and the generated shaders: std140 block
// offsets (C++ structs vs SPIRV-Cross reflection), the shared constants
// (curve and mask codes), the generated source table, and the uniform packing
// of a draw, the input stage and the output stage.

#include "compose/ShaderUniforms.h"
#include "compose/shaders/generated/ShaderSources.h"

#include <cmath>
#include <cstddef>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;

namespace {

const char* kShaderDir = "android/src/main/cpp/video/compose/shaders/";

std::string ReadFile(const std::string& path) {
  std::ifstream f(path);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

/** "const int PREFIX_NAME = 3;" lines of a GLSL file. */
std::map<std::string, int> GlslConstants(const std::string& file, const std::string& prefix) {
  std::map<std::string, int> out;
  const std::string text = ReadFile(std::string(kShaderDir) + file);
  const std::regex re("const int " + prefix + "_([A-Z0-9_]+) = ([0-9]+);");
  for (auto it = std::sregex_iterator(text.begin(), text.end(), re);
       it != std::sregex_iterator(); ++it) {
    out[(*it)[1]] = std::stoi((*it)[2]);
  }
  return out;
}

struct Layout {
  std::map<std::string, std::map<std::string, int>> members;
  std::map<std::string, int> sizes;
  std::map<std::string, int> bindings;
};

Layout ReadLayout() {
  Layout l;
  std::ifstream f(std::string(kShaderDir) + "generated/layout.txt");
  std::string line;
  while (std::getline(f, line)) {
    std::istringstream in(line);
    std::string kind;
    in >> kind;
    if (kind == "member") {
      std::string block, member;
      int offset = 0;
      in >> block >> member >> offset;
      l.members[block][member] = offset;
    } else if (kind == "ubo") {
      std::string block, word;
      int binding = 0, size = 0;
      in >> block >> word >> binding >> word >> size;
      l.bindings[block] = binding;
      l.sizes[block] = size;
    }
  }
  return l;
}

/** "vec4 name;" members of a GLSL struct, in order. */
std::vector<std::string> GlslStructMembers(const std::string& file, const std::string& name) {
  const std::string text = ReadFile(std::string(kShaderDir) + file);
  const size_t at = text.find("struct " + name + " {");
  std::vector<std::string> out;
  if (at == std::string::npos) return out;
  const std::string body = text.substr(at, text.find("};", at) - at);
  const std::regex re("vec4 ([A-Za-z0-9_]+);");
  for (auto it = std::sregex_iterator(body.begin(), body.end(), re);
       it != std::sregex_iterator(); ++it) {
    out.push_back((*it)[1]);
  }
  return out;
}

}  // namespace

TEST(ComposeShaderContract, UniformBlocksMatchTheReflection) {
  const Layout l = ReadLayout();
  ASSERT_FALSE(l.members.empty()) << "run from the repo root; generated/layout.txt missing";
  const std::map<std::string, std::map<std::string, size_t>> cpp = {
      {"PassUniforms", {{"target", offsetof(PassUniforms, target)}}},
      {"DrawUniforms",
       {{"target", offsetof(DrawUniforms, target)},
        {"box", offsetof(DrawUniforms, box)},
        {"rot", offsetof(DrawUniforms, rot)},
        {"src", offsetof(DrawUniforms, src)},
        {"mask", offsetof(DrawUniforms, mask)},
        {"borderColor", offsetof(DrawUniforms, borderColor)},
        {"border", offsetof(DrawUniforms, border)},
        {"colour", offsetof(DrawUniforms, colour)}}},
      {"ColourUniforms",
       {{"colour", offsetof(ColourUniforms, colour)},
        {"flags", offsetof(ColourUniforms, flags)}}},
      {"YuvUniforms",
       {{"m0", offsetof(YuvUniforms, m0)},
        {"m1", offsetof(YuvUniforms, m1)},
        {"m2", offsetof(YuvUniforms, m2)},
        {"scale", offsetof(YuvUniforms, scale)},
        {"bias", offsetof(YuvUniforms, bias)},
        {"chroma", offsetof(YuvUniforms, chroma)},
        {"luma", offsetof(YuvUniforms, luma)}}},
      {"OutputUniforms",
       {{"m0", offsetof(OutputUniforms, m0)},
        {"m1", offsetof(OutputUniforms, m1)},
        {"m2", offsetof(OutputUniforms, m2)},
        {"scale", offsetof(OutputUniforms, scale)},
        {"bias", offsetof(OutputUniforms, bias)},
        {"chroma", offsetof(OutputUniforms, chroma)}}},
      {"BlurUniforms", {{"dir", offsetof(BlurUniforms, dir)}}},
  };
  const std::map<std::string, size_t> sizes = {
      {"PassUniforms", sizeof(PassUniforms)},   {"DrawUniforms", sizeof(DrawUniforms)},
      {"ColourUniforms", sizeof(ColourUniforms)}, {"YuvUniforms", sizeof(YuvUniforms)},
      {"OutputUniforms", sizeof(OutputUniforms)}, {"BlurUniforms", sizeof(BlurUniforms)},
  };
  for (const auto& block : cpp) {
    ASSERT_TRUE(l.members.count(block.first)) << block.first;
    const auto& glsl = l.members.at(block.first);
    EXPECT_EQ(glsl.size(), block.second.size()) << block.first << " member count";
    for (const auto& m : block.second) {
      ASSERT_TRUE(glsl.count(m.first)) << block.first << "." << m.first;
      EXPECT_EQ(static_cast<size_t>(glsl.at(m.first)), m.second)
          << block.first << "." << m.first;
    }
    EXPECT_EQ(static_cast<size_t>(l.sizes.at(block.first)), sizes.at(block.first))
        << block.first << " size";
  }
  EXPECT_EQ(l.bindings.at("PassUniforms"), 0);
  EXPECT_EQ(l.bindings.at("DrawUniforms"), 1);
  EXPECT_EQ(l.bindings.at("YuvUniforms"), 1);
}

TEST(ComposeShaderContract, ColourStageStructMatchesTheCppStruct) {
  // The reflection lists the struct member only; its vec4s must follow the
  // C++ order (every member a vec4, so std140 offsets are 16 * index).
  const std::vector<std::pair<std::string, size_t>> cpp = {
      {"stage", offsetof(ColourStageUniforms, stage)},
      {"nits", offsetof(ColourStageUniforms, nits)},
      {"eetf", offsetof(ColourStageUniforms, eetf)},
      {"eetf709", offsetof(ColourStageUniforms, eetf709)},
      {"gamut0", offsetof(ColourStageUniforms, gamut0)},
      {"gamut1", offsetof(ColourStageUniforms, gamut1)},
      {"gamut2", offsetof(ColourStageUniforms, gamut2)},
      {"sdr0", offsetof(ColourStageUniforms, sdr0)},
      {"sdr1", offsetof(ColourStageUniforms, sdr1)},
      {"sdr2", offsetof(ColourStageUniforms, sdr2)},
      {"modes", offsetof(ColourStageUniforms, modes)},
      {"lut", offsetof(ColourStageUniforms, lut)},
      {"lutMin3", offsetof(ColourStageUniforms, lutMin3)},
      {"lutMax3", offsetof(ColourStageUniforms, lutMax3)},
      {"lutMin1", offsetof(ColourStageUniforms, lutMin1)},
      {"lutMax1", offsetof(ColourStageUniforms, lutMax1)},
  };
  const std::vector<std::string> glsl = GlslStructMembers("colour_stage.glsl", "ColourStage");
  ASSERT_EQ(glsl.size(), cpp.size());
  for (size_t i = 0; i < cpp.size(); ++i) {
    EXPECT_EQ(glsl[i], cpp[i].first) << i;
    EXPECT_EQ(cpp[i].second, 16 * i) << cpp[i].first;
  }
  EXPECT_EQ(sizeof(ColourStageUniforms), 16 * cpp.size());
}

TEST(ComposeShaderContract, SharedConstantsMatchTheCppEnums) {
  const auto curves = GlslConstants("colour.glsl", "CURVE");
  const std::map<std::string, Curve> want = {
      {"IDENTITY", Curve::Identity}, {"BT1886", Curve::Bt1886}, {"SRGB", Curve::Srgb},
      {"PQ", Curve::Pq},             {"HLG", Curve::Hlg},       {"LINEAR", Curve::Linear},
      {"APPLE_LOG", Curve::AppleLog}};
  ASSERT_EQ(curves.size(), want.size());
  for (const auto& w : want) {
    ASSERT_TRUE(curves.count(w.first)) << w.first;
    EXPECT_EQ(curves.at(w.first), static_cast<int>(w.second)) << w.first;
  }
  const auto masks = GlslConstants("draw_uniforms.glsl", "MASK");
  ASSERT_EQ(masks.size(), 4u);
  EXPECT_EQ(masks.at("NONE"), MaskCode(MaskShape::None));
  EXPECT_EQ(masks.at("RECT"), MaskCode(MaskShape::Rect));
  EXPECT_EQ(masks.at("ROUNDED"), MaskCode(MaskShape::Rounded));
  EXPECT_EQ(masks.at("CIRCLE"), MaskCode(MaskShape::Circle));
  const auto luts = GlslConstants("colour.glsl", "LUT");
  ASSERT_EQ(luts.size(), 4u);
  EXPECT_EQ(luts.at("NONE"), static_cast<int>(LutMode::None));
  EXPECT_EQ(luts.at("REC709"), static_cast<int>(LutMode::Rec709));
  EXPECT_EQ(luts.at("LINEAR"), static_cast<int>(LutMode::Linear));
  EXPECT_EQ(luts.at("SIGNAL"), static_cast<int>(LutMode::Signal));
  const auto gamut = GlslConstants("colour.glsl", "GAMUT");
  ASSERT_EQ(gamut.size(), 3u);
  EXPECT_EQ(gamut.at("IDENTITY"), static_cast<int>(GamutMode::Identity));
  EXPECT_EQ(gamut.at("MATRIX"), static_cast<int>(GamutMode::Matrix));
  EXPECT_EQ(gamut.at("COMPRESS"), static_cast<int>(GamutMode::Compress));
  EXPECT_EQ(GlslConstants("colour.glsl", "LUT1D").at("ROW_WIDTH"), kLut1dRowWidth);
  EXPECT_EQ(GlslConstants("colour.glsl", "EETF").at("INVERSE_STEPS"), kEetfInverseSteps);
}

TEST(ComposeShaderContract, GeneratedSourceTable) {
  using namespace sherpa_onnx::video::compose::shaders;
  std::set<std::string> entries;
  std::set<std::string> programs;
  for (const ShaderSource* s : kAll) {
    programs.insert(std::string(s->name) + "." + s->stage);
    EXPECT_TRUE(entries.insert(s->mslEntry).second) << "duplicate entry " << s->mslEntry;
    const std::string gles = s->gles;
    const std::string msl = s->msl;
    EXPECT_EQ(gles.rfind("#version 300 es", 0), 0u) << s->name;
    EXPECT_EQ(gles.find("mediump"), std::string::npos) << s->name << ": highp everywhere";
    if (std::string(s->stage) == "frag") {
      EXPECT_NE(gles.find("precision highp float;"), std::string::npos) << s->name;
    }
    EXPECT_NE(msl.find(s->mslEntry), std::string::npos) << s->name;
    EXPECT_NE(msl.find("#include <metal_stdlib>"), std::string::npos) << s->name;
    // The binding convention: 0 PassUniforms, 1 the program's block, 2.. textures.
    ASSERT_GT(s->bindingCount, 0) << s->name;
    for (int i = 0; i < s->bindingCount; ++i) {
      const ShaderBinding& b = s->bindings[i];
      if (b.kind == BindingKind::UniformBlock) {
        EXPECT_EQ(b.binding, std::string(b.name) == "PassUniforms" ? 0 : 1) << s->name << " " << b.name;
      } else {
        EXPECT_GE(b.binding, 2) << s->name << " " << b.name;
        EXPECT_NE(gles.find(b.name), std::string::npos) << s->name << " " << b.name;
      }
    }
  }
  const std::set<std::string> want = {
      "fullscreen.vert",   "draw.vert",        "draw.frag",         "yuv_to_rgb.frag",
      "yuv_to_rgb_uint.frag", "colour.frag",   "blur.frag",         "to_output_y.frag",
      "to_output_uv.frag", "to_output_rgba.frag"};
  EXPECT_EQ(programs, want);
  const std::string ext = kExternalToRgbFragGles;
  EXPECT_NE(ext.find("samplerExternalOES"), std::string::npos);
  EXPECT_NE(ext.find("__samplerExternal2DY2YEXT"), std::string::npos);
}

// --- Packing -------------------------------------------------------------------

TEST(ComposeShaderContract, PackDrawGeometry) {
  Draw d;
  d.source.width = 200;
  d.source.height = 100;
  d.source.alpha = AlphaMode::Premultiplied;
  d.srcRect = {50, 25, 100, 50};
  d.dst.cx = 320;
  d.dst.cy = 180;
  d.dst.width = 400;
  d.dst.rotationDeg = 90;
  d.dst.mirror = true;
  d.mask.shape = MaskShape::Rounded;
  d.mask.cornerRadius = 12;
  d.mask.feather = 1.5;
  d.opacity = 0.75;
  d.border.width = 3;
  d.border.color = {1, 0.5, 0.25, 0.8};
  const DrawUniforms u = PackDraw(d, 640, 360, true);
  EXPECT_FLOAT_EQ(u.target[0], 640);
  EXPECT_FLOAT_EQ(u.target[1], 360);
  EXPECT_FLOAT_EQ(u.target[2], -1) << "GLES render-to-texture flips";
  EXPECT_FLOAT_EQ(u.box[0], 320);
  EXPECT_FLOAT_EQ(u.box[1], 180);
  EXPECT_FLOAT_EQ(u.box[2], 200);
  EXPECT_FLOAT_EQ(u.box[3], 100) << "height follows the source rect aspect";
  EXPECT_NEAR(u.rot[0], 0, 1e-7);
  EXPECT_NEAR(u.rot[1], 1, 1e-7);
  EXPECT_FLOAT_EQ(u.rot[2], -1) << "mirrored";
  EXPECT_FLOAT_EQ(u.rot[3], 1.5) << "AA masks expand the quad by the feather";
  EXPECT_FLOAT_EQ(u.src[0], 0.25);
  EXPECT_FLOAT_EQ(u.src[1], 0.25);
  EXPECT_FLOAT_EQ(u.src[2], 0.5);
  EXPECT_FLOAT_EQ(u.src[3], 0.5);
  EXPECT_FLOAT_EQ(u.mask[0], MaskCode(MaskShape::Rounded));
  EXPECT_FLOAT_EQ(u.mask[1], 12);
  EXPECT_FLOAT_EQ(u.mask[2], 1.5);
  EXPECT_FLOAT_EQ(u.mask[3], 0.75);
  EXPECT_FLOAT_EQ(u.borderColor[1], 0.5);
  EXPECT_FLOAT_EQ(u.borderColor[3], 0.8);
  EXPECT_FLOAT_EQ(u.border[0], 3);
  EXPECT_FLOAT_EQ(u.border[1], 1) << "premultiplied source";
  EXPECT_FLOAT_EQ(u.colour.stage[0], 1) << "identity stage";

  Draw hard = d;
  hard.mask.shape = MaskShape::None;
  hard.source.alpha = AlphaMode::Opaque;
  hard.dst.mirror = false;
  hard.dst.height = 60;
  const DrawUniforms h = PackDraw(hard, 640, 360, false);
  EXPECT_FLOAT_EQ(h.rot[3], 0) << "hard edges: the quad is the box";
  EXPECT_FLOAT_EQ(h.rot[2], 1);
  EXPECT_FLOAT_EQ(h.box[3], 30) << "explicit height";
  EXPECT_FLOAT_EQ(h.border[1], 0);
  EXPECT_FLOAT_EQ(h.target[2], 1);
}

TEST(ComposeShaderContract, PackColourStage) {
  ColorStageDesc s;
  OutputColor pq;
  pq.primaries = 9;
  pq.transfer = 16;
  ASSERT_TRUE(BuildColorStage(ImageSourceColor(), pq, {}, &s).ok);
  const ColourStageUniforms u = PackColourStage(s);
  EXPECT_FLOAT_EQ(u.stage[0], 0);
  EXPECT_FLOAT_EQ(u.stage[1], static_cast<float>(Curve::Srgb));
  EXPECT_FLOAT_EQ(u.stage[2], static_cast<float>(Curve::Pq));
  EXPECT_FLOAT_EQ(u.stage[3], 0) << "no tone map";
  EXPECT_FLOAT_EQ(u.modes[1], static_cast<float>(GamutMode::Matrix)) << "709 -> 2020";
  EXPECT_FLOAT_EQ(u.nits[0], 203.0f / 10000.0f);
  EXPECT_FLOAT_EQ(u.nits[2], 1000.0f);
  EXPECT_FLOAT_EQ(u.gamut0[0], static_cast<float>(s.gamut.m[0]));
  EXPECT_FLOAT_EQ(u.gamut1[2], static_cast<float>(s.gamut.m[5]));
  EXPECT_FLOAT_EQ(u.gamut2[1], static_cast<float>(s.gamut.m[7]));
  EXPECT_FLOAT_EQ(u.lut[0], 0) << "no LUT";
  EXPECT_FLOAT_EQ(u.modes[0], static_cast<float>(LutMode::None));
  // A tone-mapping stage packs its flag and the EETF the shader evaluates.
  SourceColor hdr;
  hdr.primaries = 9;
  hdr.transfer = 16;
  hdr.peakNits = 4000;
  OutputColor sdr;
  ASSERT_TRUE(BuildColorStage(hdr, sdr, {}, &s).ok);
  const ColourStageUniforms t = PackColourStage(s);
  EXPECT_EQ(static_cast<int>(t.stage[3]) & kStageToneMap, kStageToneMap);
  EXPECT_FLOAT_EQ(t.eetf[0], static_cast<float>(PqInverseEotf(0)));
  EXPECT_NEAR(t.eetf[1], PqInverseEotf(4000) - PqInverseEotf(0), 1e-6);
  EXPECT_NEAR(t.eetf[3], 1.5 * t.eetf[2] - 0.5, 1e-6);
  EXPECT_FLOAT_EQ(t.modes[1], static_cast<float>(GamutMode::Compress)) << "2020 -> 709";
  EXPECT_NEAR(t.gamut0[3] + t.gamut1[3] + t.gamut2[3], 1.0, 1e-6) << "BT.709 luma weights";
}

TEST(ComposeShaderContract, PackInputAndOutputStages) {
  YuvPlaneFormat f;
  f.matrix = h273::kMatrixBt709;
  f.bitDepth = 10;
  f.layout = PlaneLayout::Msb16;
  YuvToRgbParams in;
  ASSERT_TRUE(MakeYuvToRgb(f, &in));
  const YuvUniforms y = PackYuvToRgb(in, 1920, 1080);
  EXPECT_FLOAT_EQ(y.m0[2], static_cast<float>(in.m[2]));
  EXPECT_FLOAT_EQ(y.m1[1], static_cast<float>(in.m[4]));
  EXPECT_FLOAT_EQ(y.scale[0], static_cast<float>(in.scale[0]));
  EXPECT_FLOAT_EQ(y.bias[1], static_cast<float>(in.bias[1]));
  EXPECT_FLOAT_EQ(y.chroma[0], 0.25f);
  EXPECT_FLOAT_EQ(y.chroma[2], 960);
  EXPECT_FLOAT_EQ(y.chroma[3], 540);
  EXPECT_FLOAT_EQ(y.luma[0], 1920);
  EXPECT_FLOAT_EQ(y.luma[1], 1080);

  RgbToYuvParams out;
  ASSERT_TRUE(MakeRgbToYuv(f, &out));
  const OutputUniforms o = PackToOutput(out, 1920, 1080);
  EXPECT_FLOAT_EQ(o.m2[0], static_cast<float>(out.m[6]));
  EXPECT_FLOAT_EQ(o.scale[2], static_cast<float>(out.scale[2]));
  EXPECT_FLOAT_EQ(o.bias[0], static_cast<float>(out.bias[0]));
  EXPECT_FLOAT_EQ(o.chroma[0], 0.25f);
  EXPECT_FLOAT_EQ(o.chroma[2], 1920);
  const OutputUniforms rgba = PackToOutputRgba(Identity3());
  EXPECT_FLOAT_EQ(rgba.m0[0], 1);
  EXPECT_FLOAT_EQ(rgba.m0[1], 0);
  EXPECT_FLOAT_EQ(rgba.m2[2], 1);

  const PassUniforms p = PackPass(64, 32, false);
  EXPECT_FLOAT_EQ(p.target[0], 64);
  EXPECT_FLOAT_EQ(p.target[1], 32);
  EXPECT_FLOAT_EQ(p.target[2], 1);
}
