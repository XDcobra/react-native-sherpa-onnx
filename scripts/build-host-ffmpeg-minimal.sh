#!/usr/bin/env bash
# Host FFmpeg with the same --disable-everything component lists as the app
# prebuilts (third_party/ffmpeg_prebuilt/build_ffmpeg.sh), so host tests see
# what a device sees, e.g. which muxers exist. Encoders are the ones a host can
# build (no libshine / libvpx needed): pcm_s16le, flac, aac, alac and libopus
# when pkg-config finds opus.
#
# Env overrides:
#   SRC      FFmpeg source tree (default: third_party/ffmpeg); must be clean for
#            an out-of-tree build (no config.h from an in-tree build).
#   OUT      install prefix (default: third_party/ffmpeg_host_minimal).
#   MUXERS   muxer list (default: the prebuilt list).
#
# Use with the host tests:
#   PKG_CONFIG_PATH="$OUT/lib/pkgconfig" cmake -S test/cpp -B <build dir> ...
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC="${SRC:-$ROOT/third_party/ffmpeg}"
OUT="${OUT:-$ROOT/third_party/ffmpeg_host_minimal}"
# Muxers come from the prebuilt build script itself; the other lists mirror it.
PREBUILT_SCRIPT="$ROOT/third_party/ffmpeg_prebuilt/build_ffmpeg.sh"
prebuilt_muxers() {
  local m
  m=$(sed -n 's/^MUXERS="\([^"]*\)".*/\1/p' "$PREBUILT_SCRIPT" | head -1)
  if [ -z "$m" ]; then
    m=$(grep -o -- '--enable-muxer=[a-z0-9_,]*' "$PREBUILT_SCRIPT" | head -1 | cut -d= -f2)
  fi
  echo "$m"
}
MUXERS="${MUXERS:-$(prebuilt_muxers)}"
if [ -z "$MUXERS" ]; then
  echo "could not read the muxer list from $PREBUILT_SCRIPT" >&2
  exit 1
fi
DEMUXERS="mov,mp3,ogg,flac,wav,matroska,aac"
DECODERS="aac,mp3,vorbis,flac,pcm_s16le,pcm_f32le,pcm_s32le,pcm_u8,opus,vp9"
PARSERS="aac,mpegaudio,vorbis,flac,opus,vp9"
ENCODERS="pcm_s16le,flac,aac,alac"
EXTRA=()
if pkg-config --exists opus 2>/dev/null; then
  ENCODERS="${ENCODERS},libopus"
  EXTRA+=(--enable-libopus)
fi
if [ ! -f "$SRC/configure" ]; then
  echo "FFmpeg source missing at $SRC" >&2
  exit 1
fi
if [ -f "$SRC/config.h" ]; then
  echo "FFmpeg source at $SRC has an in-tree build (config.h); use a clean tree via SRC=" >&2
  exit 1
fi
mkdir -p "$OUT/build"
cd "$OUT/build"
"$SRC/configure" \
  --prefix="$OUT" \
  --disable-programs \
  --disable-doc \
  --disable-debug \
  --disable-avdevice \
  --disable-swscale \
  --disable-everything \
  --enable-demuxer="$DEMUXERS" \
  --enable-muxer="$MUXERS" \
  --enable-decoder="$DECODERS" \
  --enable-encoder="$ENCODERS" \
  --enable-parser="$PARSERS" \
  --enable-protocol=file \
  --enable-avcodec \
  --enable-avformat \
  --enable-avutil \
  --enable-swresample \
  --enable-shared \
  --disable-static \
  "${EXTRA[@]}"
make -j"$(sysctl -n hw.ncpu 2>/dev/null || nproc)"
make install
echo "minimal host FFmpeg installed at $OUT (muxers: $MUXERS; encoders: $ENCODERS)"
