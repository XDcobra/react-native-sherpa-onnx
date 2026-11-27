#!/usr/bin/env bash
# Generate committed VideoBuffer fixtures (< 2 MB). Requires ffmpeg + libx264 + libx265.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
OUT="$ROOT"
EXP="$ROOT/expected"
mkdir -p "$OUT" "$EXP"

python3 - <<'PY'
import os, struct
root = os.environ.get("VB_FIXTURE_ROOT") or os.path.dirname(__file__) if False else os.getcwd()
PY

# Identity Y4M: luma 16 + (i*7)%220, 16x16, 15 frames, 30 fps.
python3 - "$OUT/identity.y4m" <<'PY'
import sys
w, h, n = 16, 16, 15
path = sys.argv[1]
with open(path, "wb") as f:
    f.write(f"YUV4MPEG2 W{w} H{h} F30:1 Ip A1:1 C420jpeg\n".encode())
    for i in range(n):
        y = 16 + (i * 7) % 220
        f.write(b"FRAME\n")
        f.write(bytes([y]) * (w * h))
        f.write(bytes([128]) * (w * h // 2))
print("wrote", path)
PY

FFMPEG=(ffmpeg -y -hide_banner -loglevel error)

# H.264 MP4 GOP 15 with B-frames
"${FFMPEG[@]}" -f yuv4mpegpipe -i "$OUT/identity.y4m" \
  -c:v libx264 -g 15 -bf 2 -pix_fmt yuv420p -movflags +faststart \
  "$OUT/h264_gop15_b.mp4"

# Same with display rotation 90. The display matrix is written by a stream
# copy remux: encoding with -display_rotation makes ffmpeg auto-rotate the
# pixels and leaves no matrix in the file.
"${FFMPEG[@]}" -f yuv4mpegpipe -i "$OUT/identity.y4m" \
  -c:v libx264 -g 15 -bf 2 -pix_fmt yuv420p "$OUT/rot90_plain.mp4"
"${FFMPEG[@]}" -display_rotation 90 -i "$OUT/rot90_plain.mp4" -c copy \
  "$OUT/h264_rot90.mp4"

# Non-square (32x16 coded) with display rotation 90: upright size is 16x32
ffmpeg -y -hide_banner -loglevel error -f lavfi \
  -i "testsrc=size=32x16:rate=30:duration=0.5" -pix_fmt yuv420p "$OUT/wide.y4m"
"${FFMPEG[@]}" -f yuv4mpegpipe -i "$OUT/wide.y4m" \
  -c:v libx264 -g 15 -pix_fmt yuv420p "$OUT/wide_plain.mp4"
"${FFMPEG[@]}" -display_rotation 90 -i "$OUT/wide_plain.mp4" -c copy \
  "$OUT/h264_rot90_wide.mp4"
# The other rotations of the same clip (E23 geometry on every rotation).
cp "$OUT/wide_plain.mp4" "$OUT/h264_rot0_wide.mp4"
for r in 180 270; do
  "${FFMPEG[@]}" -display_rotation $r -i "$OUT/wide_plain.mp4" -c copy \
    "$OUT/h264_rot${r}_wide.mp4"
done
rm -f "$OUT/wide.y4m" "$OUT/wide_plain.mp4" "$OUT/rot90_plain.mp4"

# 1280x720, 5 s, GOP 30 with 3 B-frames (pyramid): long enough that an
# export has to evict decoded frames. Frame N has flat luma 16 + (N*7)%220,
# so every exported frame can be checked for identity and order.
"${FFMPEG[@]}" -f lavfi \
  -i "color=c=black:s=1280x720:r=30:d=5,format=yuv420p,geq=lum='16+mod(N*7\,220)':cb=128:cr=128" \
  -c:v libx264 -g 30 -bf 3 -x264-params b-adapt=0:scenecut=0 -crf 30 \
  -pix_fmt yuv420p -movflags +faststart "$OUT/h264_720p_5s_b.mp4"

# Matroska / WebM with B-frames (or VP9 alt-ref frames): 320x180, 30 fps, frame N
# has flat luma 16 + (N*7)%220 so every exported frame can be checked for
# identity and order. Matroska stores no dts, so the demuxer gets packets in
# decode order with pts only.
MKV_LUMA="color=c=black:s=320x180:r=30:d=%s,format=yuv420p,geq=lum='16+mod(N*7\\,220)':cb=128:cr=128"
"${FFMPEG[@]}" -f lavfi -i "$(printf "$MKV_LUMA" 3)" \
  -c:v libx264 -g 30 -bf 3 -x264-params b-adapt=0:scenecut=0 -crf 30 \
  -pix_fmt yuv420p "$OUT/mkv_h264_bf_3s.mkv"
"${FFMPEG[@]}" -f lavfi -i "$(printf "$MKV_LUMA" 10)" \
  -c:v libx264 -g 30 -bf 3 -x264-params b-adapt=0:scenecut=0 -crf 30 \
  -pix_fmt yuv420p "$OUT/mkv_h264_bf_10s.mkv"
"${FFMPEG[@]}" -f lavfi -i "$(printf "$MKV_LUMA" 3)" \
  -c:v libx265 -g 30 -pix_fmt yuv420p -crf 30 \
  -x265-params log-level=error:bframes=3:b-adapt=0:scenecut=0:keyint=30:min-keyint=30 \
  "$OUT/mkv_hevc_bf_3s.mkv"
"${FFMPEG[@]}" -f lavfi -i "$(printf "$MKV_LUMA" 3)" \
  -c:v libvpx-vp9 -g 30 -b:v 200k -pix_fmt yuv420p "$OUT/webm_vp9_3s.webm"

# Matroska with one frame, and with five key frames only (every frame is a
# cue): the index comes from the cues, not from a scan of the packets.
"${FFMPEG[@]}" -f lavfi -i "$(printf "$MKV_LUMA" 0.034 | sed 's/320x180/64x64/')" -frames:v 1 \
  -c:v libx264 -pix_fmt yuv420p "$OUT/mkv_h264_1frame.mkv"
"${FFMPEG[@]}" -f lavfi -i "$(printf "$MKV_LUMA" 0.17 | sed 's/320x180/64x64/')" -frames:v 5 \
  -c:v libx264 -g 1 -pix_fmt yuv420p "$OUT/mkv_h264_allkey.mkv"

# VFR (variable fps via vsync)
"${FFMPEG[@]}" -f yuv4mpegpipe -i "$OUT/identity.y4m" \
  -c:v libx264 -g 15 -pix_fmt yuv420p -fps_mode vfr \
  "$OUT/h264_vfr.mp4"

# Edit list: seteditlist via -avoid_negative_ts make_zero plus start offset
"${FFMPEG[@]}" -ss 0.1 -f yuv4mpegpipe -i "$OUT/identity.y4m" \
  -c:v libx264 -g 15 -pix_fmt yuv420p \
  "$OUT/h264_editlist.mp4"

# Fragmented MP4
"${FFMPEG[@]}" -f yuv4mpegpipe -i "$OUT/identity.y4m" \
  -c:v libx264 -g 15 -pix_fmt yuv420p -movflags frag_keyframe+empty_moov+default_base_moof \
  "$OUT/h264_frag.mp4"

# HEVC MOV hvc1
"${FFMPEG[@]}" -f yuv4mpegpipe -i "$OUT/identity.y4m" \
  -c:v libx265 -tag:v hvc1 -g 15 -pix_fmt yuv420p -x265-params log-level=error \
  "$OUT/hevc_hvc1.mov"

# HEVC MP4 hvc1, 64x48, 15 frames, no B-frames, low bitrate. Decode-order
# packets equal presentation order, so tests can replay them through an encoder.
"${FFMPEG[@]}" -f lavfi -i "testsrc=size=64x48:rate=30:duration=0.5" \
  -c:v libx265 -tag:v hvc1 -g 15 -pix_fmt yuv420p -b:v 40k \
  -x265-params log-level=error:bframes=0:keyint=15:min-keyint=15 \
  "$OUT/hevc_basic.mp4"

# HEVC Main10 (10-bit 4:2:0), 64x48, 15 frames, no B-frames. Frame N has flat
# luma 16 + (N*7)%220 (8-bit scale; the encoder carries it as 10-bit), the
# same ramp as identity.y4m, so a decode to 8-bit can be checked per frame.
python3 - "$OUT/identity64.y4m" <<'PY'
import sys
w, h, n = 64, 48, 15
with open(sys.argv[1], "wb") as f:
    f.write(f"YUV4MPEG2 W{w} H{h} F30:1 Ip A1:1 C420jpeg\n".encode())
    for i in range(n):
        y = 16 + (i * 7) % 220
        f.write(b"FRAME\n")
        f.write(bytes([y]) * (w * h))
        f.write(bytes([128]) * (w * h // 2))
PY
"${FFMPEG[@]}" -f yuv4mpegpipe -i "$OUT/identity64.y4m" \
  -c:v libx265 -tag:v hvc1 -g 15 -pix_fmt yuv420p10le \
  -x265-params log-level=error:bframes=0:keyint=15:min-keyint=15:crf=12 \
  "$OUT/hevc_main10.mp4"
rm -f "$OUT/identity64.y4m"

# Tiny H.264 (16x32): below the minimum size of most hardware decoders.
# Same identity luma ramp as identity.y4m, 15 frames.
python3 - "$OUT/identity16x32.y4m" <<'PY'
import sys
w, h, n = 16, 32, 15
with open(sys.argv[1], "wb") as f:
    f.write(f"YUV4MPEG2 W{w} H{h} F30:1 Ip A1:1 C420jpeg\n".encode())
    for i in range(n):
        y = 16 + (i * 7) % 220
        f.write(b"FRAME\n")
        f.write(bytes([y]) * (w * h))
        f.write(bytes([128]) * (w * h // 2))
PY
"${FFMPEG[@]}" -f yuv4mpegpipe -i "$OUT/identity16x32.y4m" \
  -c:v libx264 -g 15 -bf 0 -pix_fmt yuv420p -movflags +faststart \
  "$OUT/h264_16x32.mp4"
rm -f "$OUT/identity16x32.y4m"

# H.264 MKV
"${FFMPEG[@]}" -f yuv4mpegpipe -i "$OUT/identity.y4m" \
  -c:v libx264 -g 15 -pix_fmt yuv420p \
  "$OUT/h264.mkv"

# VP9 WebM
"${FFMPEG[@]}" -f yuv4mpegpipe -i "$OUT/identity.y4m" \
  -c:v libvpx-vp9 -b:v 50k -pix_fmt yuv420p \
  "$OUT/vp9.webm"

# Audio-only M4A
"${FFMPEG[@]}" -f lavfi -i "sine=frequency=440:duration=0.2" -c:a aac \
  "$OUT/audio_only.m4a"

# H.264 + AAC (48 kHz stereo), 5 s, GOP 30, clapper: white + 1 kHz beep each second
"${FFMPEG[@]}" -f lavfi -i "color=c=black:s=640x360:r=30:d=5" \
  -f lavfi -i "sine=frequency=1000:sample_rate=48000:duration=5" \
  -c:v libx264 -g 30 -pix_fmt yuv420p -c:a aac -ac 2 -ar 48000 -b:a 64k \
  -shortest "$OUT/av_h264_aac.mp4"

# H.264 + Opus in MKV
"${FFMPEG[@]}" -f lavfi -i "color=c=black:s=320x240:r=30:d=2" \
  -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=2" \
  -c:v libx264 -g 30 -pix_fmt yuv420p -c:a libopus -ac 2 -ar 48000 -b:a 32k \
  -shortest "$OUT/av_h264_opus.mkv" || true

# AAC with start offset (late audio)
"${FFMPEG[@]}" -f lavfi -i "color=c=black:s=320x240:r=30:d=2" \
  -itsoffset 0.5 -f lavfi -i "sine=frequency=880:sample_rate=48000:duration=1.5" \
  -c:v libx264 -g 30 -pix_fmt yuv420p -c:a aac -ac 1 -ar 48000 \
  -shortest "$OUT/av_audio_late.mp4" || true

# Ramp AAC for sample-accurate trim tests
"${FFMPEG[@]}" -f lavfi -i "color=c=black:s=160x120:r=30:d=1" \
  -f lavfi -i "aevalsrc=t:s=48000:d=1" \
  -c:v libx264 -g 30 -pix_fmt yuv420p -c:a aac -ac 1 -ar 48000 \
  -shortest "$OUT/av_ramp_aac.mp4" || true

# Clicks for A/V seam tests: 3 s, 30 fps, frame luma 16 + (N*7)%220, a 2 ms
# 4 kHz click at every multiple of 100 ms of source time (48 kHz mono AAC)
"${FFMPEG[@]}" -f lavfi \
  -i "color=c=black:s=160x120:r=30:d=3,format=yuv420p,geq=lum='16+mod(N*7\,220)':cb=128:cr=128" \
  -f lavfi -i "aevalsrc='if(lt(mod(t\,0.1)\,0.002)\,0.8*sin(2*PI*4000*t)\,0)':s=48000:d=3" \
  -c:v libx264 -g 30 -bf 2 -crf 30 -pix_fmt yuv420p -c:a aac -ac 1 -ar 48000 -b:a 64k \
  -shortest -movflags +faststart "$OUT/av_clicks_aac.mp4"

# The same clicks without encoder priming metadata (first packet at pts 0, no
# edit list, initial_padding 0, no B-frames so the picture starts at 0 too), as
# a phone recorder writes AAC. The encoder's own delay stays in the stream, so a
# player hears the clicks about 21 ms late; an export must keep that. And with
# Opus (pre-skip 312) and MP3 (priming 1105, not a multiple of the frame size).
CLICK_V="color=c=black:s=160x120:r=30:d=3,format=yuv420p,geq=lum='16+mod(N*7\,220)':cb=128:cr=128"
CLICK_A="aevalsrc='if(lt(mod(t\,0.1)\,0.002)\,0.8*sin(2*PI*4000*t)\,0)':s=48000:d=3"
"${FFMPEG[@]}" -f lavfi -i "$CLICK_V" -f lavfi -i "$CLICK_A" \
  -c:v libx264 -g 30 -bf 0 -crf 30 -pix_fmt yuv420p -c:a aac -ac 1 -ar 48000 -b:a 64k \
  -shortest -use_editlist 0 "$OUT/av_clicks_aac_noedit.mp4"
"${FFMPEG[@]}" -f lavfi -i "$CLICK_V" -f lavfi -i "$CLICK_A" \
  -c:v libx264 -g 30 -bf 2 -crf 30 -pix_fmt yuv420p -c:a libopus -ac 1 -ar 48000 -b:a 48k \
  -shortest "$OUT/av_clicks_opus.mkv"
"${FFMPEG[@]}" -f lavfi -i "$CLICK_V" -f lavfi -i "$CLICK_A" \
  -c:v libx264 -g 30 -bf 2 -crf 30 -pix_fmt yuv420p -c:a libmp3lame -ac 1 -ar 48000 -b:a 96k \
  -shortest "$OUT/av_clicks_mp3.mkv"

# Audio a live file ingest must not cut: the clicks at 10 fps (a frame each 100 ms,
# more than the 50 ms the ingest reads audio ahead of a frame), and the clicks
# 1 s past the last frame (2 s of picture at 30 fps, 3 s of sound).
"${FFMPEG[@]}" -f lavfi \
  -i "color=c=black:s=160x120:r=10:d=3,format=yuv420p,geq=lum='16+mod(N*7\,220)':cb=128:cr=128" \
  -f lavfi -i "$CLICK_A" \
  -c:v libx264 -g 10 -bf 2 -crf 30 -pix_fmt yuv420p -c:a aac -ac 1 -ar 48000 -b:a 64k \
  -shortest -movflags +faststart "$OUT/av_clicks_aac_10fps.mp4"
"${FFMPEG[@]}" -f lavfi \
  -i "color=c=black:s=160x120:r=30:d=2,format=yuv420p,geq=lum='16+mod(N*7\,220)':cb=128:cr=128" \
  -f lavfi -i "$CLICK_A" \
  -c:v libx264 -g 30 -bf 2 -crf 30 -pix_fmt yuv420p -c:a aac -ac 1 -ar 48000 -b:a 64k \
  -movflags +faststart "$OUT/av_longaudio_aac.mp4"
# AAC from the Apple encoder (what an iPhone writes): priming 2112 samples,
# two packets and a bit. macOS builds of ffmpeg only.
if ffmpeg -hide_banner -encoders 2>/dev/null | grep -q " aac_at "; then
  "${FFMPEG[@]}" -f lavfi -i "$CLICK_V" -f lavfi -i "$CLICK_A" \
    -c:v libx264 -g 30 -bf 2 -crf 30 -pix_fmt yuv420p -c:a aac_at -ac 1 -ar 48000 -b:a 64k \
    -shortest -movflags +faststart "$OUT/av_clicks_aac_at.mp4"
fi
"${FFMPEG[@]}" -f lavfi -i "$CLICK_V" -f lavfi -i "$CLICK_A" \
  -c:v libx264 -g 30 -bf 2 -crf 30 -pix_fmt yuv420p -c:a libmp3lame -ac 1 -ar 48000 -b:a 96k \
  -shortest "$OUT/av_clicks_mp3.mp4"

# The no-edit-list clicks with the priming declared only by an iTunSMPB tag
# (priming 1024, remainder 384, 144000 samples), as iTunes-style encoders write
# it: a moov-level udta/meta/ilst/---- box appended to the moov at the file's end.
python3 - "$OUT/av_clicks_aac_noedit.mp4" "$OUT/av_clicks_aac_smpb.mp4" <<'PY'
import struct, sys
src, dst = sys.argv[1], sys.argv[2]
data = bytearray(open(src, "rb").read())
def box(t, payload): return struct.pack(">I4s", 8 + len(payload), t) + payload
def full(t, payload): return box(t, b"\0\0\0\0" + payload)
smpb = b" 00000000 00000400 00000180 0000000000023280 00000000 00000000 00000000"
item = box(b"----", full(b"mean", b"com.apple.iTunes") + full(b"name", b"iTunSMPB") +
           box(b"data", struct.pack(">II", 1, 0) + smpb))
hdlr = full(b"hdlr", b"\0\0\0\0" + b"mdir" + b"appl" + b"\0" * 8 + b"\0")
udta = box(b"udta", full(b"meta", hdlr + box(b"ilst", item)))
off = 0
while off < len(data):
    size, typ = struct.unpack(">I4s", data[off:off + 8])
    if typ == b"moov":
        assert off + size == len(data), "moov must be last (chunk offsets stay)"
        struct.pack_into(">I", data, off, size + len(udta))
        data += udta
        break
    off += size
open(dst, "wb").write(bytes(data))
PY

# The clicks as a fragmented MP4 (moov written after the first fragment, so it
# keeps the edit list from 1024): FFmpeg indexes it without its edit-list code.
"${FFMPEG[@]}" -i "$OUT/av_clicks_aac.mp4" -c copy -movflags +frag_keyframe+delay_moov \
  "$OUT/av_clicks_aac_frag.mp4"

# Late audio with the priming marked by the edit list (as an Apple encoder
# writes it): an empty edit of 0.5 s, then media from 1024 on. The audio
# edit list of av_audio_late.mp4 is rewritten in place (same entry count).
python3 - "$OUT/av_audio_late.mp4" "$OUT/av_audio_late_elst.mp4" <<'PY'
import struct, sys
src, dst = sys.argv[1], sys.argv[2]
data = bytearray(open(src, "rb").read())
old = struct.pack(">Iii", 22976, -1, 0x10000) + struct.pack(">Iii", 73024, 0, 0x10000)
new = struct.pack(">Iii", 24000, -1, 0x10000) + struct.pack(">Iii", 72000, 1024, 0x10000)
at = data.find(old)
assert at > 0 and data.find(old, at + 1) < 0, "audio edit list not found once"
data[at:at + len(old)] = new
open(dst, "wb").write(bytes(data))
PY

# AC-3 audio (unsupported in shipped FFmpeg) — skip if encoder missing
"${FFMPEG[@]}" -f lavfi -i "color=c=black:s=160x120:r=30:d=1" \
  -f lavfi -i "sine=frequency=440:duration=1" \
  -c:v libx264 -g 30 -pix_fmt yuv420p -c:a ac3 -ac 2 -ar 48000 \
  -shortest "$OUT/av_h264_ac3.mp4" || true

# Truncated MP4: copy then truncate
cp "$OUT/h264_gop15_b.mp4" "$OUT/truncated.mp4"
python3 - "$OUT/truncated.mp4" <<'PY'
import os, sys
p = sys.argv[1]
sz = os.path.getsize(p)
with open(p, "r+b") as f:
    f.truncate(max(64, sz // 3))
PY

# Garbage
python3 - "$OUT/garbage.bin" <<'PY'
import sys
open(sys.argv[1], "wb").write(b"not a video file\x00\x01\x02")
PY

probe() {
  local f="$1"
  local name="$2"
  ffprobe -v error -select_streams v:0 -show_entries \
    stream=codec_name,width,height,nb_frames:stream_tags=rotate \
    -of json "$f" > "$EXP/${name}.json" || true
}

probe "$OUT/h264_gop15_b.mp4" h264_gop15_b
probe "$OUT/h264_rot90.mp4" h264_rot90
probe "$OUT/h264_rot90_wide.mp4" h264_rot90_wide
probe "$OUT/h264_720p_5s_b.mp4" h264_720p_5s_b
probe "$OUT/hevc_hvc1.mov" hevc_hvc1
probe "$OUT/h264.mkv" h264_mkv
probe "$OUT/vp9.webm" vp9
probe "$OUT/audio_only.m4a" audio_only
ffprobe -v error -select_streams a:0 -show_entries stream=codec_name,sample_rate,channels \
  -of json "$OUT/av_h264_aac.mp4" > "$EXP/av_h264_aac.json" || true

# Colour description fixtures: what a source says about its YUV (VUI + container).
# Tagged files carry primaries / transfer / matrix / range; the untagged one
# says nothing. The picture is irrelevant, so keep them tiny.
colour_clip() { # out pixfmt codec-args... -- setparams
  local out="$1" pix="$2" sp="$3"; shift 3
  "${FFMPEG[@]}" -f lavfi -i "color=c=gray:s=160x120:r=30:d=1,format=$pix${sp:+,setparams=$sp}" \
    -pix_fmt "$pix" -g 15 "$@" "$out"
}
colour_clip "$OUT/colour_bt709.mp4" yuv420p \
  "colorspace=bt709:color_primaries=bt709:color_trc=bt709:range=tv" -c:v libx264
colour_clip "$OUT/colour_bt601.mp4" yuv420p \
  "colorspace=smpte170m:color_primaries=smpte170m:color_trc=smpte170m:range=tv" -c:v libx264
colour_clip "$OUT/colour_untagged.mp4" yuv420p "" -c:v libx264
colour_clip "$OUT/colour_hevc10_hlg.mp4" yuv420p10le \
  "colorspace=bt2020nc:color_primaries=bt2020:color_trc=arib-std-b67:range=tv" \
  -c:v libx265 -tag:v hvc1

# VUI-only colour: the SPS VUI says BT.709 / limited but the mp4 has no `colr`
# box (the codec's own colour options leave the container untagged). The
# demuxer must read the colour from the parameter sets. The last file is the
# H.264 one re-muxed with `colr` = BT.601: the container's tags win over the VUI.
colour_vui_clip() { # out codec-args...
  local out="$1"; shift
  "${FFMPEG[@]}" -f lavfi -i "color=c=gray:s=160x120:r=30:d=1,format=yuv420p" \
    -pix_fmt yuv420p -g 15 "$@" "$out"
}
colour_vui_clip "$OUT/colour_vui_h264.mp4" -c:v libx264 \
  -x264-params colorprim=bt709:transfer=bt709:colormatrix=bt709:range=tv
colour_vui_clip "$OUT/colour_vui_hevc.mp4" -c:v libx265 -tag:v hvc1 \
  -x265-params colorprim=bt709:transfer=bt709:colormatrix=bt709:range=limited:log-level=error
"${FFMPEG[@]}" -i "$OUT/colour_vui_h264.mp4" -c copy \
  -color_primaries smpte170m -color_trc smpte170m -colorspace smpte170m -color_range tv \
  "$OUT/colour_vui709_colr601_h264.mp4"

# Range fixtures: flat 32x32 luma patches with neutral chroma, so the RGB a
# frame converts to is exact. range_full.mp4 (yuvj420p, tagged full range) has
# Y = 0 / 32 / 224 / 255 and must convert to RGB 0 / 32 / 224 / 255;
# range_limited.mp4 (tagged limited range) has Y = 16 / 32 / 224 / 235 and must
# convert to RGB 0 / 19 / 242 / 255. The inner patches tell the two ranges apart.
range_clip() { # out pixfmt range luma-list
  local out="$1" pix="$2" range="$3" luma="$4"
  python3 - "$OUT/range.y4m" "$luma" <<'PY'
import sys
ys = [int(v) for v in sys.argv[2].split(",")]
w, h = 32 * len(ys), 32
with open(sys.argv[1], "wb") as f:
    f.write(f"YUV4MPEG2 W{w} H{h} F30:1 Ip A1:1 C420jpeg\n".encode())
    for _ in range(30):
        f.write(b"FRAME\n")
        f.write((b"".join(bytes([y]) * 32 for y in ys)) * h)
        f.write(bytes([128]) * (w * h // 2))
PY
  "${FFMPEG[@]}" -i "$OUT/range.y4m" \
    -vf "setparams=colorspace=smpte170m:color_primaries=smpte170m:color_trc=smpte170m:range=$range" \
    -pix_fmt "$pix" -c:v libx264 -crf 8 -g 15 -color_range "$range" "$out"
  rm -f "$OUT/range.y4m"
}
range_clip "$OUT/range_full.mp4" yuvj420p pc 0,32,224,255
range_clip "$OUT/range_limited.mp4" yuv420p tv 16,32,224,235

# GPU input fixtures (G3): colourful moving content (testsrc2) tagged per
# matrix and range, so a wrong matrix or range shows; 160x120 has a crop (120
# rows of a 128-row coded picture). gpu_1080p.mp4 is the 1088-row case of
# hardware decoders. setparams tags the frames without converting them; the
# encoder writes the VUI from those tags.
gpu_clip() { # out size frames pixfmt setparams codec-args...
  local out="$1" size="$2" frames="$3" pix="$4" sp="$5"; shift 5
  "${FFMPEG[@]}" -f lavfi -i "testsrc2=s=${size}:r=30,format=${pix},setparams=${sp}" \
    -frames:v "$frames" -pix_fmt "$pix" -g 30 "$@" "$out"
}
gpu_clip "$OUT/gpu_colour_bt601.mp4" 160x120 10 yuv420p \
  "colorspace=smpte170m:color_primaries=smpte170m:color_trc=smpte170m:range=tv" \
  -c:v libx264 -crf 16 -bf 2
gpu_clip "$OUT/gpu_colour_bt709.mp4" 160x120 10 yuv420p \
  "colorspace=bt709:color_primaries=bt709:color_trc=bt709:range=tv" -c:v libx264 -crf 16 -bf 2
gpu_clip "$OUT/gpu_colour_bt2020.mp4" 160x120 10 yuv420p \
  "colorspace=bt2020nc:color_primaries=bt2020:color_trc=bt2020-10:range=tv" \
  -c:v libx264 -crf 16 -bf 2
gpu_clip "$OUT/gpu_colour_bt709_full.mp4" 160x120 10 yuvj420p \
  "colorspace=bt709:color_primaries=bt709:color_trc=bt709:range=pc" \
  -c:v libx264 -crf 16 -bf 2 -color_range pc
gpu_clip "$OUT/gpu_hevc_bt709.mp4" 160x120 10 yuv420p \
  "colorspace=bt709:color_primaries=bt709:color_trc=bt709:range=tv" \
  -c:v libx265 -tag:v hvc1 -x265-params log-level=error:bframes=2
gpu_clip "$OUT/gpu_hevc10_bt2020.mp4" 160x120 10 yuv420p10le \
  "colorspace=bt2020nc:color_primaries=bt2020:color_trc=bt2020-10:range=tv" \
  -c:v libx265 -tag:v hvc1 -profile:v main10 -x265-params log-level=error:bframes=2
gpu_clip "$OUT/gpu_vp9_bt709.webm" 160x120 10 yuv420p \
  "colorspace=bt709:color_primaries=bt709:color_trc=bt709:range=tv" -c:v libvpx-vp9 -crf 20 -b:v 0
gpu_clip "$OUT/gpu_1080p.mp4" 1920x1080 3 yuv420p \
  "colorspace=bt709:color_primaries=bt709:color_trc=bt709:range=tv" -c:v libx264 -crf 30 -bf 0

# E25 HDR / Log detection fixtures (test pattern of known display light):
# HLG, PQ with the HDR metadata in the SEI only / in mdcv + clli boxes only /
# tagged in the VUI only, a Dolby Vision 8.4-style HLG base with a dvvC box.
HDR_TMP="$(mktemp -d)"
python3 -I "$(dirname "$0")/../../../scripts/compose/make_hdr_clips.py" "$HDR_TMP" >/dev/null
cp "$HDR_TMP/hlg10.mp4" "$OUT/hdr_hlg10.mp4"
cp "$HDR_TMP/pq10.mp4" "$OUT/hdr_pq10_sei.mp4"
cp "$HDR_TMP/pq10_box.mp4" "$OUT/hdr_pq10_box.mp4"
cp "$HDR_TMP/pq10_vui.mp4" "$OUT/hdr_pq10_vui.mp4"
cp "$HDR_TMP/dv84.mp4" "$OUT/hdr_dv84.mp4"
# hdr_applelog.mov: the same pattern as Apple Log signal, written on macOS 27
# with VideoToolbox's LogTransferFunction (scripts/compose/applelog_writer.mm):
#   clang++ -std=c++17 -fobjc-arc scripts/compose/applelog_writer.mm -framework AVFoundation \
#     -framework CoreMedia -framework CoreVideo -framework VideoToolbox -o applelog_writer
#   ./applelog_writer "$HDR_TMP/applelog_signal.yuv" 640 360 "$OUT/hdr_applelog.mov" 2020
rm -rf "$HDR_TMP"

rm -f "$OUT/identity.y4m"
echo "fixtures written under $OUT"
du -h "$OUT"/* | head
