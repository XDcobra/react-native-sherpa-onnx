#ifdef __ANDROID__

#include "platform/android/EglWindowGl.h"

#include "VideoLog.h"

#ifndef EGL_OPENGL_ES3_BIT_KHR
#define EGL_OPENGL_ES3_BIT_KHR 0x0040
#endif

namespace sherpa_onnx {
namespace video {
namespace preview {

namespace {

const char* kVertex =
    "attribute vec2 aPos;\n"
    "uniform float uMirror;\n"
    "varying vec2 vUv;\n"
    "void main() {\n"
    "  gl_Position = vec4(aPos, 0.0, 1.0);\n"
    "  float u = aPos.x * 0.5 + 0.5;\n"
    "  vUv = vec2(mix(u, 1.0 - u, uMirror), 0.5 - aPos.y * 0.5);\n"
    "}\n";

const char* kFragment =
    "precision mediump float;\n"
    "varying vec2 vUv;\n"
    "uniform sampler2D uTex;\n"
    "void main() { gl_FragColor = texture2D(uTex, vUv); }\n";

GLuint Compile(GLenum type, const char* src) {
  GLuint s = glCreateShader(type);
  glShaderSource(s, 1, &src, nullptr);
  glCompileShader(s);
  GLint ok = 0;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    glDeleteShader(s);
    return 0;
  }
  return s;
}

Status Fail(const char* what) {
  return Status::Fail(kErrPreviewRenderFailed, what);
}

}  // namespace

Status EglWindowGl::Open(void* window) {
  Close();
  display_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (display_ == EGL_NO_DISPLAY || !eglInitialize(display_, nullptr, nullptr)) {
    display_ = EGL_NO_DISPLAY;
    return Fail("egl display");
  }
  // ES 3 first; the shaders below are ESSL 1.00, which both versions run.
  EGLConfig config = nullptr;
  for (const int version : {3, 2}) {
    const EGLint cfgAttrs[] = {EGL_RENDERABLE_TYPE,
                               version == 3 ? EGL_OPENGL_ES3_BIT_KHR : EGL_OPENGL_ES2_BIT,
                               EGL_SURFACE_TYPE,    EGL_WINDOW_BIT,
                               EGL_RED_SIZE,        8,
                               EGL_GREEN_SIZE,      8,
                               EGL_BLUE_SIZE,       8,
                               EGL_ALPHA_SIZE,      8,
                               EGL_NONE};
    EGLint n = 0;
    if (!eglChooseConfig(display_, cfgAttrs, &config, 1, &n) || n < 1) {
      continue;
    }
    const EGLint ctxAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, version, EGL_NONE};
    context_ = eglCreateContext(display_, config, EGL_NO_CONTEXT, ctxAttrs);
    if (context_ != EGL_NO_CONTEXT) {
      clientVersion_ = version;
      break;
    }
  }
  if (context_ == EGL_NO_CONTEXT) return Fail("egl context (no ES 3 or ES 2 config)");
  surface_ = eglCreateWindowSurface(
      display_, config, static_cast<ANativeWindow*>(window), nullptr);
  if (surface_ == EGL_NO_SURFACE) {
    Close();
    return Fail("egl window surface");
  }
  if (!eglMakeCurrent(display_, surface_, surface_, context_)) {
    Close();
    return Fail("egl make current");
  }
  eglSwapInterval(display_, 0);
  Status st = BuildPipeline();
  eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  if (!st.ok) Close();
  return st;
}

Status EglWindowGl::BuildPipeline() {
  GLuint vs = Compile(GL_VERTEX_SHADER, kVertex);
  GLuint fs = Compile(GL_FRAGMENT_SHADER, kFragment);
  if (vs == 0 || fs == 0) {
    if (vs) glDeleteShader(vs);
    if (fs) glDeleteShader(fs);
    return Fail("gl shader");
  }
  program_ = glCreateProgram();
  glAttachShader(program_, vs);
  glAttachShader(program_, fs);
  glBindAttribLocation(program_, 0, "aPos");
  glLinkProgram(program_);
  glDeleteShader(vs);
  glDeleteShader(fs);
  GLint ok = 0;
  glGetProgramiv(program_, GL_LINK_STATUS, &ok);
  if (!ok) return Fail("gl program");
  mirrorLoc_ = glGetUniformLocation(program_, "uMirror");
  glGenTextures(1, &texture_);
  glBindTexture(GL_TEXTURE_2D, texture_);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  texW_ = texH_ = 0;
  return Status::Ok();
}

Status EglWindowGl::Draw(const uint8_t* rgba, int w, int h, bool mirror) {
  if (surface_ == EGL_NO_SURFACE || w <= 0 || h <= 0) return Fail("no surface");
  if (!eglMakeCurrent(display_, surface_, surface_, context_)) {
    return Fail("egl make current");
  }
  EGLint sw = 0;
  EGLint sh = 0;
  eglQuerySurface(display_, surface_, EGL_WIDTH, &sw);
  eglQuerySurface(display_, surface_, EGL_HEIGHT, &sh);
  glViewport(0, 0, sw, sh);
  glUseProgram(program_);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, texture_);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  if (w != texW_ || h != texH_) {
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 rgba);
    texW_ = w;
    texH_ = h;
  } else {
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE,
                    rgba);
  }
  glUniform1f(mirrorLoc_, mirror ? 1.0f : 0.0f);
  static const GLfloat quad[] = {-1.f, -1.f, 1.f, -1.f, -1.f, 1.f, 1.f, 1.f};
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  const bool swapped = eglSwapBuffers(display_, surface_) == EGL_TRUE;
  eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  return swapped ? Status::Ok() : Fail("egl swap");
}

void EglWindowGl::Close() {
  if (display_ == EGL_NO_DISPLAY) return;
  if (surface_ != EGL_NO_SURFACE && context_ != EGL_NO_CONTEXT &&
      (program_ != 0 || texture_ != 0) &&
      eglMakeCurrent(display_, surface_, surface_, context_)) {
    if (texture_ != 0) glDeleteTextures(1, &texture_);
    if (program_ != 0) glDeleteProgram(program_);
  }
  program_ = 0;
  texture_ = 0;
  texW_ = texH_ = 0;
  eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  if (surface_ != EGL_NO_SURFACE) {
    eglDestroySurface(display_, surface_);
    surface_ = EGL_NO_SURFACE;
  }
  if (context_ != EGL_NO_CONTEXT) {
    eglDestroyContext(display_, context_);
    context_ = EGL_NO_CONTEXT;
  }
  display_ = EGL_NO_DISPLAY;
  clientVersion_ = 0;
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx

#endif
