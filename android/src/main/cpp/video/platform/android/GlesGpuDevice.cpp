#ifdef __ANDROID__

#include "platform/android/GlesGpuDevice.h"

#include <EGL/eglext.h>
#include <GLES2/gl2ext.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "compose/HalfFloat.h"
#include "compose/ShaderPrograms.h"
#include "compose/ShaderUniforms.h"

#ifndef EGL_OPENGL_ES3_BIT_KHR
#define EGL_OPENGL_ES3_BIT_KHR 0x0040
#endif
#ifndef GL_R16_EXT
#define GL_R16_EXT 0x822A
#endif
#ifndef GL_RG16_EXT
#define GL_RG16_EXT 0x822C
#endif

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

using shaders::BindingKind;
using shaders::ShaderBinding;

Status Fail(const std::string& what) { return Status::Fail(kErrInvalidArgument, what); }

Status Unavailable(const std::string& what) {
  return Status::Fail(kErrGpuUnavailable, "OpenGL ES 3.0 is not available: " + what);
}

std::string Hex(GLenum e) {
  char b[16];
  std::snprintf(b, sizeof(b), "0x%04x", e);
  return b;
}

/** Drains the GL error queue; returns the first error. */
GLenum TakeGlError() {
  GLenum first = GL_NO_ERROR;
  for (GLenum e = glGetError(); e != GL_NO_ERROR; e = glGetError()) {
    if (first == GL_NO_ERROR) {
      first = e;
    }
  }
  return first;
}

Status GlCheck(const char* what) {
  const GLenum e = TakeGlError();
  return e == GL_NO_ERROR ? Status::Ok() : Fail(std::string(what) + ": GL error " + Hex(e));
}

struct GlFormat {
  GLenum internal;
  GLenum format;
  GLenum type;
};

GlFormat FormatOf(TextureFormat f) {
  switch (f) {
    case TextureFormat::Rgba8:
      return {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE};
    case TextureFormat::Rgba16F:
      return {GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT};
    case TextureFormat::Rgb10A2:
      return {GL_RGB10_A2, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV};
    case TextureFormat::R8:
      return {GL_R8, GL_RED, GL_UNSIGNED_BYTE};
    case TextureFormat::Rg8:
      return {GL_RG8, GL_RG, GL_UNSIGNED_BYTE};
    case TextureFormat::R16:
      return {GL_R16_EXT, GL_RED, GL_UNSIGNED_SHORT};
    case TextureFormat::Rg16:
      return {GL_RG16_EXT, GL_RG, GL_UNSIGNED_SHORT};
    case TextureFormat::R16Uint:
      return {GL_R16UI, GL_RED_INTEGER, GL_UNSIGNED_SHORT};
    case TextureFormat::Rg16Uint:
      return {GL_RG16UI, GL_RG_INTEGER, GL_UNSIGNED_SHORT};
  }
  return {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE};
}

const char* FormatName(TextureFormat f) {
  switch (f) {
    case TextureFormat::Rgba8:
      return "RGBA8";
    case TextureFormat::Rgba16F:
      return "RGBA16F";
    case TextureFormat::Rgb10A2:
      return "RGB10_A2";
    case TextureFormat::R8:
      return "R8";
    case TextureFormat::Rg8:
      return "RG8";
    case TextureFormat::R16:
      return "R16";
    case TextureFormat::Rg16:
      return "RG16";
    case TextureFormat::R16Uint:
      return "R16UI";
    case TextureFormat::Rg16Uint:
      return "RG16UI";
  }
  return "?";
}

GLuint CompileShader(GLenum type, const char* src, std::string* log) {
  GLuint s = glCreateShader(type);
  glShaderSource(s, 1, &src, nullptr);
  glCompileShader(s);
  GLint ok = 0;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char buf[1024] = {0};
    glGetShaderInfoLog(s, sizeof(buf) - 1, nullptr, buf);
    *log = buf;
    glDeleteShader(s);
    return 0;
  }
  return s;
}

void AssignBindings(GLuint program, const ShaderBinding* b, int n) {
  glUseProgram(program);
  for (int i = 0; i < n; ++i) {
    if (b[i].kind == BindingKind::UniformBlock) {
      const GLuint index = glGetUniformBlockIndex(program, b[i].name);
      if (index != GL_INVALID_INDEX) {
        glUniformBlockBinding(program, index, static_cast<GLuint>(b[i].binding));
      }
    } else {
      const GLint loc = glGetUniformLocation(program, b[i].name);
      if (loc >= 0) {
        glUniform1i(loc, b[i].binding);
      }
    }
  }
}

GLenum TargetOfKind(BindingKind k) {
  switch (k) {
    case BindingKind::Sampler3D:
      return GL_TEXTURE_3D;
    case BindingKind::SamplerExternal:
      return GL_TEXTURE_EXTERNAL_OES;
    default:
      return GL_TEXTURE_2D;
  }
}

/** The external stage with its variant line after `#version`. */
std::string ExternalSource(bool yuvTarget) {
  std::string src = shaders::kExternalToRgbFragGles;
  if (yuvTarget) {
    const size_t eol = src.find('\n');
    src.insert(eol + 1, "#define COMPOSE_YUV_TARGET 1\n");
  }
  return src;
}

}  // namespace

Result<std::unique_ptr<GlesGpuDevice>> GlesGpuDevice::Create(const GlesDeviceOptions& options) {
  Result<std::unique_ptr<GlesGpuDevice>> r;
  std::unique_ptr<GlesGpuDevice> d(new GlesGpuDevice());
  r.status = d->Init(options);
  if (r.status.ok) {
    r.value = std::move(d);
  }
  return r;
}

Status GlesGpuDevice::Init(const GlesDeviceOptions& options) {
  display_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (display_ == EGL_NO_DISPLAY || !eglInitialize(display_, nullptr, nullptr)) {
    display_ = EGL_NO_DISPLAY;
    return Unavailable("no EGL display");
  }
  const char* ext = eglQueryString(display_, EGL_EXTENSIONS);
  eglExtensions_ = ext ? ext : "";
  const bool surfaceless =
      (" " + eglExtensions_ + " ").find(" EGL_KHR_surfaceless_context ") != std::string::npos;
  const bool windows = options.windowFormat == TextureFormat::Rgba8 ||
                       options.windowFormat == TextureFormat::Rgb10A2;
  noConfigContext_ =
      windows &&
      (" " + eglExtensions_ + " ").find(" EGL_KHR_no_config_context ") != std::string::npos;
  EGLConfig config = nullptr;
  if (windows && !noConfigContext_) {
    // The context must be compatible with the window surfaces: create it with
    // a window config (that also makes the pbuffer, unless surfaceless).
    config = ChooseConfig(options.windowFormat,
                          EGL_WINDOW_BIT | (surfaceless ? 0 : EGL_PBUFFER_BIT),
                          options.windowFormat == TextureFormat::Rgba8);
    if (config == nullptr) {
      return Unavailable(std::string("EGL has no ") +
                         (options.windowFormat == TextureFormat::Rgb10A2 ? "RGBA1010102" : "RGBA8888") +
                         " window config for OpenGL ES 3 (and no EGL_KHR_no_config_context)");
    }
    contextWindowFormat_ = options.windowFormat;
  } else {
    const EGLint attrs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
                            EGL_SURFACE_TYPE,    surfaceless ? 0 : EGL_PBUFFER_BIT,
                            EGL_RED_SIZE,        8,
                            EGL_GREEN_SIZE,      8,
                            EGL_BLUE_SIZE,       8,
                            EGL_ALPHA_SIZE,      8,
                            EGL_NONE};
    EGLint n = 0;
    if (!eglChooseConfig(display_, attrs, &config, 1, &n) || n < 1) {
      return Unavailable("EGL has no config for OpenGL ES 3");
    }
  }
  contextConfig_ = noConfigContext_ ? nullptr : config;
  presentationTime_ =
      reinterpret_cast<PresentationTimeFn>(eglGetProcAddress("eglPresentationTimeANDROID"));
  const EGLint ctxAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  // EGL_NO_CONFIG_KHR is a null config.
  context_ = eglCreateContext(display_, noConfigContext_ ? nullptr : config, options.shareContext,
                              ctxAttrs);
  if (context_ == EGL_NO_CONTEXT) {
    return Unavailable("eglCreateContext for ES 3 failed (EGL error " + Hex(eglGetError()) + ")");
  }
  if (!surfaceless) {
    const EGLint pb[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    pbuffer_ = eglCreatePbufferSurface(display_, config, pb);
    if (pbuffer_ == EGL_NO_SURFACE) {
      return Unavailable("no pbuffer surface (EGL error " + Hex(eglGetError()) + ")");
    }
  }
  if (!MakeCurrent()) {
    return Unavailable("eglMakeCurrent failed (EGL error " + Hex(eglGetError()) + ")");
  }
  const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
  const char* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
  caps_.version = version ? version : "";
  caps_.renderer = renderer ? renderer : "";
  int major = 0;
  int minor = 0;
  if (std::sscanf(caps_.version.c_str(), "OpenGL ES %d.%d", &major, &minor) != 2 || major < 3) {
    return Unavailable("the driver reports \"" + caps_.version + "\"");
  }
  GLint count = 0;
  glGetIntegerv(GL_NUM_EXTENSIONS, &count);
  for (GLint i = 0; i < count; ++i) {
    const char* e = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, i));
    if (e) {
      glExtensions_ += std::string(" ") + e;
    }
  }
  glExtensions_ += " ";
  caps_.backend = Backend::Gles3;
  caps_.glesVersion = major * 10 + minor;
  caps_.colorBufferHalfFloat = HasGlExtension("GL_EXT_color_buffer_half_float");
  caps_.colorBufferFloat = HasGlExtension("GL_EXT_color_buffer_float");
  caps_.textureNorm16 = HasGlExtension("GL_EXT_texture_norm16") && !options.disableNorm16;
  caps_.yuvTarget = HasGlExtension("GL_EXT_YUV_target");
  caps_.externalEssl3 = HasGlExtension("GL_OES_EGL_image_external_essl3");
  caps_.renderTargetFlipY = true;
  GLint maxSize = 0;
  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxSize);
  caps_.maxTextureSize = maxSize;

  glGenVertexArrays(1, &vao_);
  glBindVertexArray(vao_);
  glGenBuffers(1, &passUbo_);
  glGenBuffers(1, &drawUbo_);
  glGenSamplers(1, &linear_);
  glGenSamplers(1, &nearest_);
  for (GLuint s : {linear_, nearest_}) {
    const GLint f = s == linear_ ? GL_LINEAR : GL_NEAREST;
    glSamplerParameteri(s, GL_TEXTURE_MIN_FILTER, f);
    glSamplerParameteri(s, GL_TEXTURE_MAG_FILTER, f);
    glSamplerParameteri(s, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glSamplerParameteri(s, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glSamplerParameteri(s, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
  }
  glDisable(GL_DITHER);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_STENCIL_TEST);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_CULL_FACE);
  glDisable(GL_BLEND);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

  // An RGBA16F target is only used where it is renderable; confirm the claim.
  if (caps_.glesVersion >= 32 || caps_.colorBufferHalfFloat || caps_.colorBufferFloat) {
    TextureDesc probe;
    probe.format = TextureFormat::Rgba16F;
    probe.width = probe.height = 4;
    probe.renderable = true;
    auto t = CreateTexture(probe);
    auto rt = t.ok() ? CreateRenderTarget(t.value) : Result<uint32_t>{};
    if (!rt.ok()) {
      caps_.colorBufferHalfFloat = caps_.colorBufferFloat = false;
      caps_.glesVersion = std::min(caps_.glesVersion, 31);
    } else {
      ReleaseRenderTarget(rt.value);
    }
    if (t.ok()) {
      ReleaseTexture(t.value);
    }
  }

  // Dummies for texture slots a command leaves empty (the LUT of a draw).
  const uint64_t zero = 0;
  for (auto kind : {BindingKind::Sampler2D, BindingKind::Sampler3D, BindingKind::USampler2D}) {
    TextureDesc d;
    d.type = kind == BindingKind::Sampler3D ? TextureType::Lut3D : TextureType::Tex2D;
    d.format = kind == BindingKind::USampler2D ? TextureFormat::R16Uint
               : kind == BindingKind::Sampler3D ? TextureFormat::Rgba16F
                                                : TextureFormat::Rgba8;
    d.width = d.height = d.depth = 1;
    auto t = CreateTexture(d);
    if (!t.ok()) {
      return t.status;
    }
    TextureUpload u;
    u.data = &zero;
    u.stride = 8;
    u.width = u.height = 1;
    Status st = UploadTexture(t.value, u);
    if (!st.ok) {
      return st;
    }
    dummies_[static_cast<int>(kind)] = t.value;
  }
  return GlCheck("device setup");
}

GlesGpuDevice::~GlesGpuDevice() {
  if (display_ == EGL_NO_DISPLAY) {
    return;
  }
  if (context_ != EGL_NO_CONTEXT && MakeCurrent()) {
    for (auto& kv : readbacks_) {
      glDeleteBuffers(1, &kv.second.pbo);
    }
    for (auto& kv : pboPool_) {
      glDeleteBuffers(1, &kv.second);
    }
    for (auto& kv : fences_) {
      glDeleteSync(kv.second);
    }
    for (auto& kv : targets_) {
      if (kv.second.fbo != 0) {
        glDeleteFramebuffers(1, &kv.second.fbo);
      }
    }
    for (auto& kv : textures_) {
      glDeleteTextures(1, &kv.second.name);
    }
    for (auto& kv : programs_) {
      glDeleteProgram(kv.second);
    }
    glDeleteBuffers(1, &passUbo_);
    glDeleteBuffers(1, &drawUbo_);
    glDeleteSamplers(1, &linear_);
    glDeleteSamplers(1, &nearest_);
    glDeleteVertexArrays(1, &vao_);
    glFinish();
  }
  eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  for (auto& kv : targets_) {
    if (kv.second.window != EGL_NO_SURFACE) {
      eglDestroySurface(display_, kv.second.window);
    }
  }
  if (pbuffer_ != EGL_NO_SURFACE) {
    eglDestroySurface(display_, pbuffer_);
  }
  if (context_ != EGL_NO_CONTEXT) {
    eglDestroyContext(display_, context_);
  }
  // The display is shared with the rest of the process and never terminated.
}

bool GlesGpuDevice::MakeCurrent() {
  if (eglGetCurrentContext() == context_) {
    const EGLSurface draw = eglGetCurrentSurface(EGL_DRAW);
    if (draw == pbuffer_) {
      return true;
    }
    // One of this device's window targets (G4) is fine for offscreen work:
    // framebuffer objects do not depend on the bound surface.
    for (const auto& kv : targets_) {
      if (kv.second.window != EGL_NO_SURFACE && kv.second.window == draw) {
        return true;
      }
    }
  }
  return eglMakeCurrent(display_, pbuffer_, pbuffer_, context_) == EGL_TRUE;
}

bool GlesGpuDevice::MakeWindowCurrent(EGLSurface surface) {
  if (eglGetCurrentContext() == context_ && eglGetCurrentSurface(EGL_DRAW) == surface) {
    return true;
  }
  return eglMakeCurrent(display_, surface, surface, context_) == EGL_TRUE;
}

EGLConfig GlesGpuDevice::ChooseConfig(TextureFormat format, EGLint surfaceType,
                                      bool recordable) const {
  const bool ten = format == TextureFormat::Rgb10A2;
  const int bits = ten ? 10 : 8;
  const int alpha = ten ? 2 : 8;
  for (int pass = recordable ? 0 : 1; pass < 2; ++pass) {
    std::vector<EGLint> a = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_SURFACE_TYPE,
                             surfaceType,         EGL_RED_SIZE,           bits,
                             EGL_GREEN_SIZE,      bits,                   EGL_BLUE_SIZE,
                             bits,                EGL_ALPHA_SIZE,         alpha};
    if (pass == 0) {
      a.push_back(0x3142);  // EGL_RECORDABLE_ANDROID
      a.push_back(EGL_TRUE);
    }
    a.push_back(EGL_NONE);
    EGLConfig cfgs[64];
    EGLint n = 0;
    if (!eglChooseConfig(display_, a.data(), cfgs, 64, &n) || n < 1) {
      continue;
    }
    // eglChooseConfig matches "at least"; take the exact channel sizes.
    for (EGLint i = 0; i < n; ++i) {
      EGLint r = 0, g = 0, b = 0, al = 0;
      eglGetConfigAttrib(display_, cfgs[i], EGL_RED_SIZE, &r);
      eglGetConfigAttrib(display_, cfgs[i], EGL_GREEN_SIZE, &g);
      eglGetConfigAttrib(display_, cfgs[i], EGL_BLUE_SIZE, &b);
      eglGetConfigAttrib(display_, cfgs[i], EGL_ALPHA_SIZE, &al);
      if (r == bits && g == bits && b == bits && al == alpha) {
        return cfgs[i];
      }
    }
  }
  return nullptr;
}

Result<uint32_t> GlesGpuDevice::CreateWindowTarget(ANativeWindow* window, TextureFormat format) {
  Result<uint32_t> r;
  if (window == nullptr ||
      (format != TextureFormat::Rgba8 && format != TextureFormat::Rgb10A2)) {
    r.status = Status::Fail(kErrInvalidArgument, "window target needs a window, RGBA8 or RGB10A2");
    return r;
  }
  EGLConfig config = nullptr;
  if (noConfigContext_) {
    config = ChooseConfig(format, EGL_WINDOW_BIT, format == TextureFormat::Rgba8);
  } else if (contextWindowFormat_ == format) {
    config = contextConfig_;
  } else {
    r.status = Unavailable(std::string("this EGL context takes no ") +
                           (format == TextureFormat::Rgb10A2 ? "RGBA1010102" : "RGBA8888") +
                           " window (create the device with that windowFormat; the driver has "
                           "no EGL_KHR_no_config_context)");
    return r;
  }
  if (config == nullptr) {
    r.status = Unavailable(std::string("EGL has no ") +
                           (format == TextureFormat::Rgb10A2 ? "RGBA1010102" : "RGBA8888") +
                           " window config");
    return r;
  }
  // No EGL_GL_COLORSPACE attribute: the codec reads the values as they are.
  EGLSurface surface = eglCreateWindowSurface(display_, config, window, nullptr);
  if (surface == EGL_NO_SURFACE) {
    r.status = Unavailable("eglCreateWindowSurface failed (EGL error " + Hex(eglGetError()) + ")");
    return r;
  }
  Target t;
  t.window = surface;
  EGLint w = 0, h = 0;
  eglQuerySurface(display_, surface, EGL_WIDTH, &w);
  eglQuerySurface(display_, surface, EGL_HEIGHT, &h);
  t.width = w > 0 ? w : ANativeWindow_getWidth(window);
  t.height = h > 0 ? h : ANativeWindow_getHeight(window);
  r.value = ++next_;
  targets_[r.value] = t;
  return r;
}

Status GlesGpuDevice::PresentWindow(uint32_t target, int64_t ptsNs) {
  auto it = targets_.find(target);
  if (it == targets_.end() || it->second.window == EGL_NO_SURFACE) {
    return Fail("present of a target that is no window");
  }
  if (pass_ != 0) {
    return Fail("present inside a pass");
  }
  if (!MakeWindowCurrent(it->second.window)) {
    return Fail("EGL context lost");
  }
  if (presentationTime_ == nullptr ||
      presentationTime_(display_, it->second.window, ptsNs) != EGL_TRUE) {
    return Status::Fail(kErrEncodeFailed, "eglPresentationTimeANDROID failed");
  }
  if (eglSwapBuffers(display_, it->second.window) != EGL_TRUE) {
    return Status::Fail(kErrEncodeFailed,
                        "eglSwapBuffers failed (EGL error " + Hex(eglGetError()) + ")");
  }
  ++presented_;
  return Status::Ok();
}

Status GlesGpuDevice::RefreshWindowSize(uint32_t target, int* width, int* height) {
  auto it = targets_.find(target);
  if (it == targets_.end() || it->second.window == EGL_NO_SURFACE) {
    return Fail("size of a target that is no window");
  }
  EGLint w = 0, h = 0;
  if (eglQuerySurface(display_, it->second.window, EGL_WIDTH, &w) == EGL_TRUE &&
      eglQuerySurface(display_, it->second.window, EGL_HEIGHT, &h) == EGL_TRUE && w > 0 &&
      h > 0) {
    it->second.width = w;
    it->second.height = h;
  }
  if (width) *width = it->second.width;
  if (height) *height = it->second.height;
  return Status::Ok();
}

bool GlesGpuDevice::HasGlExtension(const char* name) const {
  return glExtensions_.find(std::string(" ") + name + " ") != std::string::npos;
}

GLuint GlesGpuDevice::GlName(uint32_t texture) const {
  auto it = textures_.find(texture);
  return it == textures_.end() ? 0 : it->second.name;
}

Result<uint32_t> GlesGpuDevice::CreateTexture(const TextureDesc& desc) {
  Result<uint32_t> r;
  if (!MakeCurrent()) {
    r.status = Fail("EGL context lost");
    return r;
  }
  if (desc.width <= 0 || desc.height <= 0 || desc.depth <= 0 ||
      desc.width > caps_.maxTextureSize || desc.height > caps_.maxTextureSize) {
    r.status = Fail("texture size " + std::to_string(desc.width) + "x" +
                    std::to_string(desc.height));
    return r;
  }
  if (desc.type == TextureType::External) {
    r.status = Fail("external textures come from ImportExternal");
    return r;
  }
  if ((desc.format == TextureFormat::R16 || desc.format == TextureFormat::Rg16) &&
      !caps_.textureNorm16) {
    r.status = Status::Fail(kErrCodecUnsupported,
                            "R16 / RG16 need GL_EXT_texture_norm16; use R16Uint / Rg16Uint");
    return r;
  }
  Tex t;
  t.desc = desc;
  glGenTextures(1, &t.name);
  if (desc.type == TextureType::Lut3D) {
    t.desc.format = TextureFormat::Rgba16F;
    t.target = GL_TEXTURE_3D;
    glBindTexture(GL_TEXTURE_3D, t.name);
    glTexStorage3D(GL_TEXTURE_3D, 1, GL_RGBA16F, desc.width, desc.height, desc.depth);
  } else {
    glBindTexture(GL_TEXTURE_2D, t.name);
    glTexStorage2D(GL_TEXTURE_2D, 1, FormatOf(desc.format).internal, desc.width, desc.height);
  }
  const Status st = GlCheck(FormatName(t.desc.format));
  if (!st.ok) {
    glDeleteTextures(1, &t.name);
    r.status = st;
    return r;
  }
  r.value = ++next_;
  textures_[r.value] = t;
  return r;
}

Status GlesGpuDevice::UploadTexture(uint32_t texture, const TextureUpload& u) {
  auto it = textures_.find(texture);
  if (it == textures_.end() || u.data == nullptr) {
    return Fail("upload to a missing texture");
  }
  if (pass_ != 0) {
    return Fail("upload inside a pass");
  }
  if (!MakeCurrent()) {
    return Fail("EGL context lost");
  }
  const Tex& t = it->second;
  const bool lut = t.desc.type == TextureType::Lut3D;
  const int depth = lut ? u.depth : 1;
  if (u.width <= 0 || u.height <= 0 || depth <= 0 || u.x < 0 || u.y < 0 ||
      u.x + u.width > t.desc.width || u.y + u.height > t.desc.height ||
      (lut && u.z + depth > t.desc.depth) || t.desc.type == TextureType::External) {
    return Fail("upload outside the texture");
  }
  const int bpp = BytesPerPixel(t.desc.format);
  if (u.stride < static_cast<size_t>(u.width) * bpp || u.stride % bpp != 0) {
    return Fail("upload stride");
  }
  const GlFormat f = FormatOf(t.desc.format);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, static_cast<GLint>(u.stride / bpp));
  if (lut) {
    glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, u.height);
    glBindTexture(GL_TEXTURE_3D, t.name);
    glTexSubImage3D(GL_TEXTURE_3D, 0, u.x, u.y, u.z, u.width, u.height, depth, f.format, f.type,
                    u.data);
    glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, 0);
  } else {
    glBindTexture(GL_TEXTURE_2D, t.name);
    glTexSubImage2D(GL_TEXTURE_2D, 0, u.x, u.y, u.width, u.height, f.format, f.type, u.data);
  }
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  return GlCheck("texture upload");
}

Result<uint32_t> GlesGpuDevice::ImportExternal(const ExternalImageDesc& desc) {
  Result<uint32_t> r;
  if (!MakeCurrent()) {
    r.status = Fail("EGL context lost");
    return r;
  }
  if (!caps_.externalEssl3) {
    r.status = Status::Fail(kErrGpuUnavailable,
                            "external textures need GL_OES_EGL_image_external_essl3");
    return r;
  }
  Tex t;
  t.target = GL_TEXTURE_EXTERNAL_OES;
  t.desc.type = TextureType::External;
  t.desc.format = desc.format;
  t.desc.width = desc.width;
  t.desc.height = desc.height;
  glGenTextures(1, &t.name);
  glBindTexture(GL_TEXTURE_EXTERNAL_OES, t.name);
  if (desc.platformImage != nullptr) {
    static auto imageTarget = reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(
        eglGetProcAddress("glEGLImageTargetTexture2DOES"));
    if (imageTarget == nullptr) {
      glDeleteTextures(1, &t.name);
      r.status = Status::Fail(kErrGpuUnavailable, "no glEGLImageTargetTexture2DOES");
      return r;
    }
    imageTarget(GL_TEXTURE_EXTERNAL_OES, static_cast<GLeglImageOES>(desc.platformImage));
  }
  const Status st = GlCheck("external texture");
  if (!st.ok) {
    glDeleteTextures(1, &t.name);
    r.status = st;
    return r;
  }
  r.value = ++next_;
  textures_[r.value] = t;
  return r;
}

void GlesGpuDevice::ReleaseTexture(uint32_t texture) {
  auto it = textures_.find(texture);
  if (it == textures_.end() || !MakeCurrent()) {
    return;
  }
  // GL keeps the storage while submitted commands still use it.
  glDeleteTextures(1, &it->second.name);
  textures_.erase(it);
}

Result<uint32_t> GlesGpuDevice::CreateRenderTarget(uint32_t texture) {
  Result<uint32_t> r;
  auto it = textures_.find(texture);
  if (it == textures_.end() || !it->second.desc.renderable ||
      it->second.target != GL_TEXTURE_2D || !MakeCurrent()) {
    r.status = Fail("render target on a missing or non-renderable texture");
    return r;
  }
  Target t;
  t.texture = texture;
  glGenFramebuffers(1, &t.fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, it->second.name, 0);
  const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  TakeGlError();
  if (status != GL_FRAMEBUFFER_COMPLETE) {
    glDeleteFramebuffers(1, &t.fbo);
    r.status = Fail(std::string(FormatName(it->second.desc.format)) +
                    " is not renderable on this GPU (framebuffer status " + Hex(status) + ")");
    return r;
  }
  r.value = ++next_;
  targets_[r.value] = t;
  return r;
}

void GlesGpuDevice::ReleaseRenderTarget(uint32_t target) {
  auto it = targets_.find(target);
  if (it == targets_.end()) {
    return;
  }
  if (it->second.window != EGL_NO_SURFACE) {
    // Never destroy the surface that is current: back to the pbuffer first.
    const EGLSurface surface = it->second.window;
    targets_.erase(it);
    if (eglGetCurrentSurface(EGL_DRAW) == surface) {
      eglMakeCurrent(display_, pbuffer_, pbuffer_, context_);
    }
    eglDestroySurface(display_, surface);
    return;
  }
  if (!MakeCurrent()) {
    return;
  }
  glDeleteFramebuffers(1, &it->second.fbo);
  targets_.erase(it);
}

Result<GLuint> GlesGpuDevice::Program(ShaderProgram program, const void** bindings,
                                      int* bindingCount) {
  Result<GLuint> r;
  ProgramSources src;
  const bool external =
      program == ShaderProgram::ExternalToRgb || program == ShaderProgram::ExternalYuvToRgb;
  std::string fragExternal;
  const char* vs = nullptr;
  const char* fs = nullptr;
  const ShaderBinding* vb = nullptr;
  const ShaderBinding* fb = nullptr;
  int vn = 0;
  int fn = 0;
  if (external) {
    if (!caps_.externalEssl3) {
      r.status = Status::Fail(kErrGpuUnavailable,
                              "external textures need GL_OES_EGL_image_external_essl3");
      return r;
    }
    if (program == ShaderProgram::ExternalYuvToRgb && !caps_.yuvTarget) {
      r.status = Status::Fail(kErrGpuUnavailable, "no GL_EXT_YUV_target on this GPU");
      return r;
    }
    fragExternal = ExternalSource(program == ShaderProgram::ExternalYuvToRgb);
    vs = shaders::kFullscreenVert.gles;
    vb = shaders::kFullscreenVert.bindings;
    vn = shaders::kFullscreenVert.bindingCount;
    fs = fragExternal.c_str();
    fb = shaders::kExternalToRgbFragGlesBindings;
    fn = static_cast<int>(sizeof(shaders::kExternalToRgbFragGlesBindings) /
                          sizeof(shaders::kExternalToRgbFragGlesBindings[0]));
  } else {
    if (!GeneratedSourcesFor(program, &src)) {
      r.status = Fail("unknown program");
      return r;
    }
    vs = src.vert->gles;
    fs = src.frag->gles;
    vb = src.vert->bindings;
    vn = src.vert->bindingCount;
    fb = src.frag->bindings;
    fn = src.frag->bindingCount;
  }
  *bindings = fb;
  *bindingCount = fn;
  const int key = static_cast<int>(program);
  auto it = programs_.find(key);
  if (it != programs_.end()) {
    r.value = it->second;
    return r;
  }
  std::string log;
  GLuint v = CompileShader(GL_VERTEX_SHADER, vs, &log);
  if (v == 0) {
    r.status = Fail("vertex stage: " + log);
    return r;
  }
  GLuint f = CompileShader(GL_FRAGMENT_SHADER, fs, &log);
  if (f == 0) {
    glDeleteShader(v);
    r.status = Fail("fragment stage of program " + std::to_string(key) + ": " + log);
    return r;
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
    char buf[1024] = {0};
    glGetProgramInfoLog(p, sizeof(buf) - 1, nullptr, buf);
    glDeleteProgram(p);
    r.status = Fail("link of program " + std::to_string(key) + ": " + buf);
    return r;
  }
  AssignBindings(p, vb, vn);
  AssignBindings(p, fb, fn);
  const Status st = GlCheck("program bindings");
  if (!st.ok) {
    glDeleteProgram(p);
    r.status = st;
    return r;
  }
  programs_[key] = p;
  r.value = p;
  return r;
}

Result<uint32_t> GlesGpuDevice::CreatePipeline(const PipelineDesc& desc) {
  Result<uint32_t> r;
  if (!MakeCurrent()) {
    r.status = Fail("EGL context lost");
    return r;
  }
  Pipe p;
  auto prog = Program(desc.program, &p.bindings, &p.bindingCount);
  if (!prog.ok()) {
    r.status = prog.status;
    return r;
  }
  p.program = prog.value;
  p.programKey = static_cast<int>(desc.program);
  p.desc = desc;
  r.value = ++next_;
  pipelines_[r.value] = p;
  return r;
}

void GlesGpuDevice::ReleasePipeline(uint32_t pipeline) {
  // Programs are shared by pipelines of one program and live with the device.
  pipelines_.erase(pipeline);
}

Status GlesGpuDevice::BeginPass(uint32_t target, const ClearColor* clear) {
  if (pass_ != 0) {
    return Fail("nested pass");
  }
  auto it = targets_.find(target);
  if (it == targets_.end()) {
    return Fail("pass on a missing target");
  }
  const bool window = it->second.window != EGL_NO_SURFACE;
  if (window) {
    if (!MakeWindowCurrent(it->second.window)) {
      return Fail("EGL context lost");
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    passWidth_ = it->second.width;
    passHeight_ = it->second.height;
  } else {
    auto tex = textures_.find(it->second.texture);
    if (tex == textures_.end()) {
      return Fail("pass on a released texture");
    }
    if (!MakeCurrent()) {
      return Fail("EGL context lost");
    }
    glBindFramebuffer(GL_FRAMEBUFFER, it->second.fbo);
    passWidth_ = tex->second.desc.width;
    passHeight_ = tex->second.desc.height;
  }
  glViewport(0, 0, passWidth_, passHeight_);
  if (clear) {
    glDisable(GL_BLEND);
    glClearColor(clear->r, clear->g, clear->b, clear->a);
    glClear(GL_COLOR_BUFFER_BIT);
  }
  // A window is bottom-up: unflipped, NDC y = +1 is its top row (row 0).
  const PassUniforms pu = PackPass(passWidth_, passHeight_, !window);
  glBindBuffer(GL_UNIFORM_BUFFER, passUbo_);
  glBufferData(GL_UNIFORM_BUFFER, sizeof(pu), &pu, GL_STREAM_DRAW);
  glBindBufferBase(GL_UNIFORM_BUFFER, 0, passUbo_);
  pass_ = target;
  return GlCheck("begin pass");
}

Status GlesGpuDevice::DrawQuad(const DrawQuadCmd& cmd) {
  if (pass_ == 0) {
    return Fail("draw outside a pass");
  }
  auto it = pipelines_.find(cmd.pipeline);
  if (it == pipelines_.end()) {
    return Fail("draw with a missing pipeline");
  }
  const Pipe& p = it->second;
  glUseProgram(p.program);
  glBindVertexArray(vao_);
  if (p.desc.blend == BlendMode::PremultipliedOver) {
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  } else {
    glDisable(GL_BLEND);
  }
  if (cmd.uniforms != nullptr && cmd.uniformBytes > 0) {
    glBindBuffer(GL_UNIFORM_BUFFER, drawUbo_);
    // A fresh store per draw: the driver orphans the old one instead of
    // waiting for the previous draw.
    glBufferData(GL_UNIFORM_BUFFER, static_cast<GLsizeiptr>(cmd.uniformBytes), cmd.uniforms,
                 GL_STREAM_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, drawUbo_);
  }
  const auto* b = static_cast<const ShaderBinding*>(p.bindings);
  for (int i = 0; i < p.bindingCount; ++i) {
    if (b[i].kind == BindingKind::UniformBlock) {
      continue;
    }
    const int slot = b[i].binding - 2;
    uint32_t id = slot >= 0 && slot < cmd.textureCount && slot < 4 ? cmd.textures[slot] : 0;
    if (id == 0) {
      if (b[i].kind == BindingKind::SamplerExternal) {
        return Fail("the external stage needs its texture");
      }
      id = dummies_[static_cast<int>(b[i].kind)];
    }
    auto t = textures_.find(id);
    if (t == textures_.end()) {
      return Fail("draw samples a released texture");
    }
    const GLenum target = TargetOfKind(b[i].kind);
    if (t->second.target != target) {
      return Fail(std::string("texture type does not match binding ") + b[i].name);
    }
    const bool filter = t->second.desc.linearFilter && b[i].kind != BindingKind::Sampler3D &&
                        !IsIntegerFormat(t->second.desc.format);
    glActiveTexture(GL_TEXTURE0 + b[i].binding);
    glBindTexture(target, t->second.name);
    glBindSampler(static_cast<GLuint>(b[i].binding), filter ? linear_ : nearest_);
  }
  const RectI& v = cmd.viewport;
  if (v.width > 0) {
    // Render-to-texture is flipped, so the top-left rect is GL's rect as is.
    glViewport(v.x, v.y, v.width, v.height);
  } else {
    glViewport(0, 0, passWidth_, passHeight_);
  }
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  return GlCheck("draw");
}

Status GlesGpuDevice::EndPass() {
  if (pass_ == 0) {
    return Fail("end without a pass");
  }
  pass_ = 0;
  return Status::Ok();
}

Result<FenceValue> GlesGpuDevice::Submit() {
  Result<FenceValue> r;
  if (pass_ != 0) {
    r.status = Fail("submit inside a pass");
    return r;
  }
  if (!MakeCurrent()) {
    r.status = Fail("EGL context lost");
    return r;
  }
  GLsync sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  glFlush();
  if (sync == nullptr) {
    r.status = Fail("glFenceSync failed");
    return r;
  }
  const FenceValue fence = ++submitted_;
  fences_[fence] = sync;
  for (auto& kv : readbacks_) {
    if (kv.second.fence == 0) {
      kv.second.fence = fence;
    }
  }
  r.value = fence;
  return r;
}

bool GlesGpuDevice::IsComplete(FenceValue fence) {
  if (fence <= completed_) {
    return true;
  }
  if (!MakeCurrent()) {
    return false;
  }
  while (!fences_.empty()) {
    auto it = fences_.begin();
    const GLenum s = glClientWaitSync(it->second, 0, 0);
    if (s != GL_ALREADY_SIGNALED && s != GL_CONDITION_SATISFIED) {
      break;
    }
    completed_ = it->first;
    glDeleteSync(it->second);
    fences_.erase(it);
  }
  return fence <= completed_;
}

Status GlesGpuDevice::Wait(FenceValue fence, int64_t timeoutUs) {
  if (fence > submitted_) {
    return Fail("wait for a fence never submitted");
  }
  if (fence <= completed_) {
    return Status::Ok();
  }
  if (!MakeCurrent()) {
    return Fail("EGL context lost");
  }
  auto it = fences_.find(fence);
  if (it == fences_.end()) {
    return Fail("unknown fence");
  }
  const GLenum s = glClientWaitSync(it->second, GL_SYNC_FLUSH_COMMANDS_BIT,
                                    static_cast<GLuint64>(std::max<int64_t>(timeoutUs, 0)) * 1000);
  if (s == GL_TIMEOUT_EXPIRED) {
    return Status::Fail(kErrTryAgain, "GPU work still running");
  }
  if (s == GL_WAIT_FAILED) {
    return Fail("glClientWaitSync failed");
  }
  // Fences complete in order.
  while (!fences_.empty() && fences_.begin()->first <= fence) {
    glDeleteSync(fences_.begin()->second);
    fences_.erase(fences_.begin());
  }
  completed_ = std::max(completed_, fence);
  return Status::Ok();
}

Result<uint32_t> GlesGpuDevice::RequestReadback(uint32_t target, const RectI& rect) {
  Result<uint32_t> r;
  if (pass_ != 0) {
    r.status = Fail("readback inside a pass");
    return r;
  }
  auto it = targets_.find(target);
  auto tex = it == targets_.end() ? textures_.end() : textures_.find(it->second.texture);
  if (tex == textures_.end() || !MakeCurrent()) {
    r.status = Fail("readback of a missing target");
    return r;
  }
  const TextureDesc& d = tex->second.desc;
  if (rect.width <= 0 || rect.height <= 0 || rect.x < 0 || rect.y < 0 ||
      rect.x + rect.width > d.width || rect.y + rect.height > d.height) {
    r.status = Fail("readback rect outside the target");
    return r;
  }
  glBindFramebuffer(GL_READ_FRAMEBUFFER, it->second.fbo);
  glReadBuffer(GL_COLOR_ATTACHMENT0);
  Readback rb;
  rb.rect = rect;
  rb.format = d.format;
  // The combinations ES 3.0 guarantees per surface type, or the
  // implementation's own format where it is exact.
  GLint implFormat = 0;
  GLint implType = 0;
  glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_FORMAT, &implFormat);
  glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_TYPE, &implType);
  switch (d.format) {
    case TextureFormat::Rgb10A2:
      rb.readFormat = GL_RGBA;
      rb.readType = GL_UNSIGNED_INT_2_10_10_10_REV;
      rb.readBpp = 4;
      break;
    case TextureFormat::Rgba16F:
      if (implFormat == GL_RGBA && (implType == GL_HALF_FLOAT || implType == GL_HALF_FLOAT_OES)) {
        rb.readType = static_cast<GLenum>(implType);
        rb.readBpp = 8;
      } else {
        rb.readType = GL_FLOAT;
        rb.readBpp = 16;
      }
      rb.readFormat = GL_RGBA;
      break;
    case TextureFormat::R16:
    case TextureFormat::Rg16:
      rb.readFormat = GL_RGBA;
      rb.readType = GL_UNSIGNED_SHORT;
      rb.readBpp = 8;
      break;
    case TextureFormat::R16Uint:
    case TextureFormat::Rg16Uint:
      rb.readFormat = GL_RGBA_INTEGER;
      rb.readType = GL_UNSIGNED_INT;
      rb.readBpp = 16;
      break;
    default:
      rb.readFormat = GL_RGBA;
      rb.readType = GL_UNSIGNED_BYTE;
      rb.readBpp = 4;
      // R8 / RG8 planes (the readback output) in their own layout where the
      // implementation offers it: a quarter / half of the bytes, no repack.
      if (implType == GL_UNSIGNED_BYTE &&
          ((d.format == TextureFormat::R8 && implFormat == GL_RED) ||
           (d.format == TextureFormat::Rg8 && implFormat == GL_RG))) {
        rb.readFormat = static_cast<GLenum>(implFormat);
        rb.readBpp = d.format == TextureFormat::R8 ? 1 : 2;
      }
      break;
  }
  TakeGlError();
  const GLsizeiptr bytes = static_cast<GLsizeiptr>(rect.width) * rect.height * rb.readBpp;
  auto pooled = pboPool_.find(bytes);
  if (pooled != pboPool_.end()) {
    rb.pbo = pooled->second;
    pboPool_.erase(pooled);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, rb.pbo);
  } else {
    glGenBuffers(1, &rb.pbo);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, rb.pbo);
    glBufferData(GL_PIXEL_PACK_BUFFER, bytes, nullptr, GL_STREAM_READ);
  }
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(rect.x, rect.y, rect.width, rect.height, rb.readFormat, rb.readType, nullptr);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
  const GLenum e = TakeGlError();
  if (e != GL_NO_ERROR) {
    glDeleteBuffers(1, &rb.pbo);
    r.status = Fail(std::string("readback of ") + FormatName(d.format) + " as " +
                    Hex(rb.readFormat) + "/" + Hex(rb.readType) + ": GL error " + Hex(e) +
                    " (implementation format " + Hex(implFormat) + "/" + Hex(implType) + ")");
    return r;
  }
  r.value = ++next_;
  readbacks_[r.value] = rb;
  return r;
}

Status GlesGpuDevice::ReadPixels(uint32_t readback, void* dst, size_t stride) {
  auto it = readbacks_.find(readback);
  if (it == readbacks_.end()) {
    return Fail("unknown readback");
  }
  Readback& rb = it->second;
  if (rb.fence == 0 || !IsComplete(rb.fence)) {
    return Status::Fail(kErrTryAgain, "readback still on the GPU");
  }
  const int bpp = BytesPerPixel(rb.format);
  if (stride < static_cast<size_t>(rb.rect.width) * bpp) {
    return Fail("readback stride");
  }
  if (!MakeCurrent()) {
    return Fail("EGL context lost");
  }
  const size_t size = static_cast<size_t>(rb.rect.width) * rb.rect.height * rb.readBpp;
  glBindBuffer(GL_PIXEL_PACK_BUFFER, rb.pbo);
  const auto* mapped = static_cast<const uint8_t*>(
      glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, static_cast<GLsizeiptr>(size), GL_MAP_READ_BIT));
  if (mapped == nullptr) {
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    return Fail("glMapBufferRange of a readback failed");
  }
  // One bulk copy out of the mapping, then work on cached memory: mapped pack
  // buffers are uncached on some GPUs (Mali), where reading them pixel by
  // pixel cost about a second per 1080p frame.
  const uint8_t* src = mapped;
  if (rb.readBpp != bpp || stride != static_cast<size_t>(rb.rect.width) * bpp) {
    staging_.resize(size);
    std::memcpy(staging_.data(), mapped, size);
    src = staging_.data();
  }
  const int channels = rb.format == TextureFormat::R8 || rb.format == TextureFormat::R16 ||
                               rb.format == TextureFormat::R16Uint
                           ? 1
                       : rb.format == TextureFormat::Rg8 || rb.format == TextureFormat::Rg16 ||
                               rb.format == TextureFormat::Rg16Uint
                           ? 2
                           : 4;
  for (int y = 0; y < rb.rect.height; ++y) {
    // glReadPixels row 0 is GL's y = rect.y, which is the top row here.
    const uint8_t* s = src + static_cast<size_t>(y) * rb.rect.width * rb.readBpp;
    auto* d = static_cast<uint8_t*>(dst) + y * stride;
    if (rb.readBpp == bpp) {
      std::memcpy(d, s, static_cast<size_t>(rb.rect.width) * bpp);
      continue;
    }
    for (int x = 0; x < rb.rect.width; ++x) {
      const uint8_t* ps = s + static_cast<size_t>(x) * rb.readBpp;
      uint8_t* pd = d + static_cast<size_t>(x) * bpp;
      if (rb.readBpp == bpp) {
        std::memcpy(pd, ps, bpp);
      } else if (rb.readType == GL_UNSIGNED_BYTE) {
        std::memcpy(pd, ps, channels);
      } else if (rb.readType == GL_UNSIGNED_SHORT) {
        std::memcpy(pd, ps, channels * 2);
      } else if (rb.readType == GL_UNSIGNED_INT) {
        for (int c = 0; c < channels; ++c) {
          uint32_t v;
          std::memcpy(&v, ps + 4 * c, 4);
          const uint16_t h = static_cast<uint16_t>(std::min<uint32_t>(v, 65535));
          std::memcpy(pd + 2 * c, &h, 2);
        }
      } else if (rb.readType == GL_FLOAT) {
        for (int c = 0; c < 4; ++c) {
          float v;
          std::memcpy(&v, ps + 4 * c, 4);
          const uint16_t h = FloatToHalf(v);
          std::memcpy(pd + 2 * c, &h, 2);
        }
      }
    }
  }
  glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  // Kept for the next readback of this size (a few per size: the ring's depth).
  if (pboPool_.count(static_cast<GLsizeiptr>(size)) < 4) {
    pboPool_.emplace(static_cast<GLsizeiptr>(size), rb.pbo);
  } else {
    glDeleteBuffers(1, &rb.pbo);
  }
  readbacks_.erase(it);
  return GlCheck("readback map");
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx

#endif
