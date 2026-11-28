# Sourced by build.sh and check.sh: the pinned shader tools and how their
# versions are read. Outputs differ between tool versions, so the build
# refuses others (SHADERS_ALLOW_OTHER_TOOLS=1 overrides).
GLSLANG_VERSION="16.6.0"       # brew install glslang
SPIRV_CROSS_VERSION="1.4.363.0" # brew install spirv-cross

glslang_version() {
  command -v glslang >/dev/null || return 0
  glslang --version | sed -n 's/^Glslang Version: [0-9]*://p' | head -1
}

# SPIRV-Cross prints no release version (`--revision` shows the git commit or,
# for a tarball build, only its build time), so the package manager is asked.
spirv_cross_version() {
  command -v spirv-cross >/dev/null || return 0
  if command -v brew >/dev/null; then
    brew list --versions spirv-cross 2>/dev/null | awk '{print $2}'
  elif command -v pkg-config >/dev/null && pkg-config --exists spirv-cross-c-shared; then
    echo "pkg-config-$(pkg-config --modversion spirv-cross-c-shared)"
  fi
}
