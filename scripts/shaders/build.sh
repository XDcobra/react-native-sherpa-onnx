#!/usr/bin/env bash
# Builds the compositor shaders: one GLSL 4.50 source per stage under
# android/src/main/cpp/video/compose/shaders -> SPIR-V (glslang) -> GLSL ES 3.00
# and MSL (SPIRV-Cross). The outputs are checked in under shaders/generated, so
# app builds need no shader tools. Re-run after editing a shader; the ctest
# `compose_shaders_current` (scripts/shaders/check.sh) fails while they are stale.
#
# Build-time tools (pinned; outputs differ between versions):
#   glslang      16.6.0                         (brew install glslang)
#   SPIRV-Cross  1.4.363.0, revision 2026-09-16T11:27:19 (brew install spirv-cross)
#   python3      (header and layout generation)
# Other versions: SHADERS_ALLOW_OTHER_TOOLS=1 (then re-check the diff by hand).
#
# Usage: scripts/shaders/build.sh [output-dir]   (default: shaders/generated)
set -euo pipefail

GLSLANG_VERSION="16.6.0"
SPIRV_CROSS_VERSION="1.4.363.0"
SPIRV_CROSS_REVISION="2026-09-16T11:27:19"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SRC="$ROOT/android/src/main/cpp/video/compose/shaders"
OUT="${1:-$SRC/generated}"

die() { echo "shaders: $*" >&2; exit 1; }

command -v glslang >/dev/null || die "glslang not found (brew install glslang)"
command -v spirv-cross >/dev/null || die "spirv-cross not found (brew install spirv-cross)"
command -v python3 >/dev/null || die "python3 not found"

have_glslang="$(glslang --version | sed -n 's/^Glslang Version: [0-9]*://p' | head -1)"
have_cross_rev="$(spirv-cross --revision 2>&1 | sed -n 's/.*Timestamp: *//p' | head -1)"
if [[ "${SHADERS_ALLOW_OTHER_TOOLS:-0}" != "1" ]]; then
  [[ "$have_glslang" == "$GLSLANG_VERSION" ]] ||
    die "glslang $have_glslang, expected $GLSLANG_VERSION"
  [[ "$have_cross_rev" == "$SPIRV_CROSS_REVISION" ]] ||
    die "spirv-cross revision $have_cross_rev, expected $SPIRV_CROSS_REVISION ($SPIRV_CROSS_VERSION)"
fi

# name | stage | source | defines
PROGRAMS=(
  "fullscreen|vert|fullscreen.vert|"
  "draw|vert|draw.vert|"
  "draw|frag|draw.frag|"
  "yuv_to_rgb|frag|yuv_to_rgb.frag|"
  "colour|frag|colour.frag|"
  "blur|frag|blur.frag|"
  "to_output_y|frag|to_output.frag|-DPLANE_Y"
  "to_output_uv|frag|to_output.frag|-DPLANE_UV"
  "to_output_rgba|frag|to_output.frag|-DPLANE_RGBA"
)

WORK="$(mktemp -d "${TMPDIR:-/tmp}/compose-shaders.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/out/gles" "$WORK/out/msl" "$WORK/spv" "$WORK/reflect"

for entry in "${PROGRAMS[@]}"; do
  IFS='|' read -r name stage file defines <<<"$entry"
  suffix="$( [[ $stage == vert ]] && echo vs || echo fs )"
  spv="$WORK/spv/${name}.${stage}.spv"
  # shellcheck disable=SC2086
  glslang -V --target-env vulkan1.0 -S "$stage" -I"$SRC" $defines \
    -o "$spv" "$SRC/$file" >"$WORK/glslang.log" 2>&1 || { cat "$WORK/glslang.log" >&2; die "glslang $file"; }
  # GLSL ES 3.00. SPIRV-Cross declares a mediump float default in fragment
  # stages; the colour math needs highp everywhere (ES 3.0 guarantees it).
  spirv-cross "$spv" --es --version 300 --output "$WORK/es.glsl"
  sed 's/^precision mediump float;$/precision highp float;/' "$WORK/es.glsl" \
    >"$WORK/out/gles/${name}.${stage}"
  # The ESSL output must itself compile as GLSL ES 3.00.
  glslang -S "$stage" "$WORK/out/gles/${name}.${stage}" >"$WORK/glslang.log" 2>&1 ||
    { cat "$WORK/glslang.log" >&2; die "generated ESSL ${name}.${stage} does not compile"; }
  # MSL 2.1 (iOS 12+, macOS 10.14+), bindings as buffer / texture indices.
  spirv-cross "$spv" --msl --msl-version 20100 --msl-decoration-binding \
    --rename-entry-point main "${name}_${suffix}" "$stage" \
    --output "$WORK/out/msl/${name}.${stage}.metal"
  spirv-cross "$spv" --reflect --output "$WORK/reflect/${name}.${stage}.json"
done

# The hand-written external stage, in both variants.
glslang -S frag "$SRC/external/external_to_rgb.es.frag" >"$WORK/glslang.log" 2>&1 ||
  { cat "$WORK/glslang.log" >&2; die "external_to_rgb.es.frag does not compile"; }
{ echo "#version 300 es"; echo "#define COMPOSE_YUV_TARGET 1"; tail -n +2 "$SRC/external/external_to_rgb.es.frag"; } \
  >"$WORK/external_yuv.frag"
glslang -S frag "$WORK/external_yuv.frag" >"$WORK/glslang.log" 2>&1 ||
  { cat "$WORK/glslang.log" >&2; die "external_to_rgb.es.frag (YUV_target) does not compile"; }

python3 - "$SRC" "$WORK" <<'PY'
import json, os, sys
src, work = sys.argv[1], sys.argv[2]
out = os.path.join(work, "out")

# Uniform block layouts (std140 offsets) and bindings, for the host test that
# checks compose/ShaderUniforms.h against them.
lines = set()
for fn in sorted(os.listdir(os.path.join(work, "reflect"))):
    r = json.load(open(os.path.join(work, "reflect", fn)))
    types = r.get("types", {})
    for ubo in r.get("ubos", []):
        t = types[ubo["type"]]
        lines.add("ubo %s binding %d size %d" % (t["name"], ubo["binding"], ubo["block_size"]))
        for m in t["members"]:
            lines.add("member %s %s %d" % (t["name"], m["name"], m["offset"]))
    for tex in r.get("textures", []):
        lines.add("texture %s %s binding %d" % (fn[:-5], tex["name"], tex["binding"]))
with open(os.path.join(out, "layout.txt"), "w") as f:
    f.write("# Generated by scripts/shaders/build.sh from SPIRV-Cross reflection.\n")
    f.write("\n".join(sorted(lines)) + "\n")

# One header with every source as a string literal.
def literal(text):
    assert ')shader"' not in text
    return 'R"shader(' + text + ')shader"'

progs = []
for fn in sorted(os.listdir(os.path.join(out, "gles"))):
    name, stage = fn.rsplit(".", 1)
    gles = open(os.path.join(out, "gles", fn)).read()
    msl = open(os.path.join(out, "msl", fn + ".metal")).read()
    entry = name + ("_vs" if stage == "vert" else "_fs")
    progs.append((name, stage, gles, msl, entry))
external = open(os.path.join(src, "external", "external_to_rgb.es.frag")).read()

h = []
h.append("#pragma once\n")
h.append("// Generated by scripts/shaders/build.sh from compose/shaders/*.{vert,frag,glsl}.")
h.append("// Do not edit: change the GLSL 4.50 sources and re-run the script.\n")
h.append("namespace sherpa_onnx {\nnamespace video {\nnamespace compose {\nnamespace shaders {\n")
h.append("struct ShaderSource {")
h.append("  const char* name;   // program name (compose/shaders/<name>)")
h.append("  const char* stage;  // \"vert\" or \"frag\"")
h.append("  const char* gles;   // GLSL ES 3.00")
h.append("  const char* msl;    // Metal Shading Language 2.1")
h.append("  const char* mslEntry;")
h.append("};\n")
for name, stage, gles, msl, entry in progs:
    ident = "k" + "".join(p.capitalize() for p in name.split("_")) + ("Vert" if stage == "vert" else "Frag")
    h.append("inline constexpr ShaderSource %s = {" % ident)
    h.append('    "%s", "%s",' % (name, stage))
    h.append("    " + literal(gles) + ",")
    h.append("    " + literal(msl) + ",")
    h.append('    "%s"};\n' % entry)
h.append("inline constexpr const ShaderSource* kAll[] = {")
for name, stage, *_ in progs:
    ident = "k" + "".join(p.capitalize() for p in name.split("_")) + ("Vert" if stage == "vert" else "Frag")
    h.append("    &%s," % ident)
h.append("};\n")
h.append("/** Hand-written GLES input stage for SurfaceTexture (external/). */")
h.append("inline constexpr const char* kExternalToRgbFragGles = " + literal(external) + ";\n")
h.append("}  // namespace shaders\n}  // namespace compose\n}  // namespace video\n}  // namespace sherpa_onnx")
with open(os.path.join(out, "ShaderSources.h"), "w") as f:
    f.write("\n".join(h) + "\n")
PY

# Manifest: tool versions and hashes, so the check can tell stale or hand-edited
# outputs apart without the tools.
"$ROOT/scripts/shaders/hash.sh" inputs >"$WORK/inputs.sha"
( cd "$WORK/out" && "$ROOT/scripts/shaders/hash.sh" outputs . ) >"$WORK/outputs.sha"
{
  echo "# Generated by scripts/shaders/build.sh. Do not edit."
  echo "glslang $GLSLANG_VERSION"
  echo "spirv-cross $SPIRV_CROSS_VERSION revision $SPIRV_CROSS_REVISION"
  echo "inputs-sha256 $(cat "$WORK/inputs.sha")"
  echo "outputs-sha256 $(cat "$WORK/outputs.sha")"
} >"$WORK/out/MANIFEST"

mkdir -p "$OUT"
rm -rf "$OUT/gles" "$OUT/msl"
rm -f "$OUT/ShaderSources.h" "$OUT/layout.txt" "$OUT/MANIFEST"
cp -R "$WORK/out/." "$OUT/"
echo "shaders: wrote $OUT"
