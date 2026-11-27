# Video preview test assets

Bundled clips for Video Preview and Video → OCR.

Runtime access: `createOfflineVideoBufferFromFile({ kind: 'app', base: 'apkAsset', path: 'test_videos/<file>' })`.

| File | Format | Notes |
|------|--------|-------|
| `preview_h264_aac.mp4` | H.264 Baseline + AAC | 640×360, 30 fps, 8 s, stereo 48 kHz. `testsrc2` pattern + 440 Hz tone. |
| `ocr_subtitles_h264_aac.mp4` | H.264 Baseline + AAC | 640×360, 30 fps, 8 s. Burned-in captions (2 s each): HELLO WORLD, OPEN SOURCE, SPEECH TO TEXT, VIDEO TO OCR. 440 Hz tone. |
| `preview_stall_h264_aac.mp4` | H.264 Baseline + AAC | Preview checks: 640×360, 6 s, `testsrc2` + 440 Hz tone. No frames between 2 s and 3 s (the frame at 2 s lasts 1 s, variable frame rate): a realtime ingest stalls there for 1 s with continuing timestamps. |
| `preview_gapend_h264_aac.mp4` | H.264 Baseline + AAC | Preview checks: the first 3 s of `preview_stall_h264_aac.mp4` (stream copy): frames to 2 s, then the one at 3 s is the last; sound to 3.03 s. A realtime ingest leaves the buffer recording with its newest frame after a 1 s gap. |
| `preview_shortaudio_h264_aac.mp4` | H.264 Baseline + AAC | Preview checks: 640×360, 30 fps, 4 s of picture, 1.5 s of 440 Hz tone. In a buffer that still records, the sound runs dry while the picture goes on. |
| `tail_10fps_h264_aac.mp4` | H.264 Baseline + AAC | Release checks: 320×180, 10 fps, 2 s of picture (`testsrc2`), 3 s of 440 Hz tone, stereo 48 kHz. A live file ingest keeps all of its sound: the sound after the last frame and the second past the picture. |
| `sample.mp4` | H.264 Baseline + AAC | File I/O: 1 s, 256×144, 15 fps. |
| `sample.mov` | H.264 Baseline + AAC | File I/O: 1 s, 256×144, 15 fps. |
| `sample.mkv` | H.264 Baseline + Opus | File I/O: 1 s, 256×144, 15 fps. |
| `sample.webm` | H.264 Baseline + Opus | File I/O: 1 s, 256×144. H.264 in a WebM/Matroska shell (same as default `exportVideo(..., 'webm')`). |
| `sample_vp9.webm` | VP9 + Opus | File I/O: 1 s, 256×144, 15 fps. Real VP9 WebM for probe / open / decode. |
| `h264_rot90.mp4` | H.264, display rotation 90 | File I/O: 16x16, 0.5 s, 15 frames. Copy of `test/fixtures/videobuffer/h264_rot90.mp4`. |
| `h264_rot90_wide.mp4` | H.264, display rotation 90 | File I/O: 32x16 coded, 16x32 upright. Copy of `test/fixtures/videobuffer/h264_rot90_wide.mp4`. |
| `h264_rot0_wide.mp4`, `h264_rot180_wide.mp4`, `h264_rot270_wide.mp4` | H.264, display rotation 0 / 180 / 270 | E23: 32x16 coded, 0.5 s, the same picture as `h264_rot90_wide.mp4` at the other rotations (upright 32x16, 32x16, 16x32). Copies of `test/fixtures/videobuffer/`. |
| `h264_720p_5s_b.mp4` | H.264 with B-frames | File I/O: 1280x720, 5 s, 30 fps, 150 frames, no audio. Copy of `test/fixtures/videobuffer/h264_720p_5s_b.mp4`. |
| `h264_720p_5s_rot90.mp4` | H.264 with B-frames, display rotation 90 | File I/O: the 720p clip above remuxed with `ffmpeg -display_rotation 90 -i h264_720p_5s_b.mp4 -c copy`; 1280x720 coded, 720x1280 upright. |
| `av_clicks_counter.mp4` | H.264 High (B-frames) + AAC | File I/O export checks: 320×240, 6 s, 30 fps, 180 frames, mono 48 kHz. Frame i has luma 16 + (i·7) % 220; white blocks count the elapsed seconds and the frame within the second. A 2 ms 4 kHz click every 100 ms of source time, a 10 ms one at every whole second, for A/V offsets at segment seams. |
| `hdr_pq10.mp4`, `hdr_hlg10.mp4`, `hdr_applelog.mov` | HEVC Main10, BT.2020 | E25 colour: 640×360, 1 s (Apple Log 10 frames), the test pattern of `scripts/compose/make_hdr_clips.py` (greys 0–4000 cd/m2, BT.709 bars at 203 cd/m2, BT.2020 colours). PQ with mastering display and MaxCLL 1000 in the SEI, HLG, Apple Log (the `logs` atom, written by `scripts/compose/applelog_writer.mm`). Copies of `test/fixtures/videobuffer/hdr_*`. |
| `look_warm17.cube`, `log_to_709_17.cube` | `.cube` 3D LUTs, 17^3 | E25: a warm S-curve look (Rec.709 in and out) and a stand-in for a camera's log to Rec.709 LUT (`scripts/compose/colour_matrix.py`). No real looks are bundled. |
| `clap_sync_10s.mp4` | H.264 High (B-frames) + AAC | A/V sync (S1) and the composition preview: 640×360, 10 s, 30 fps, mono 48 kHz. A white flash on the first two frames and a 2 ms 4 kHz click at 0, 2, 4, 6, 8 s (flash and click start together), black and silence in between. Copy of `test/fixtures/videobuffer/clap_sync_10s.mp4`. |

Regenerate the OCR clip (Homebrew `ffmpeg` without `drawtext`; stills via Pillow):

```bash
python3 -c 'from PIL import Image, ImageDraw, ImageFont; ...'  # 640×360 RGB stills
ffmpeg -loop 1 -t 2 -i 01.png ... -filter_complex "[0:v][1:v][2:v][3:v]concat=n=4:v=1:a=0,fps=30,format=yuv420p[v]" \
  -c:v libx264 -profile:v baseline -pix_fmt yuv420p -c:a aac -ac 2 -ar 48000
```

Regenerate `av_clicks_counter.mp4` (Homebrew `ffmpeg`):

```bash
ffmpeg -f lavfi -i "color=c=black:s=320x240:r=30:d=6,format=yuv420p,geq=lum='if(between(Y\,196\,211)*between(X\,mod(N\,30)*10+6\,mod(N\,30)*10+13)\,235\,if(between(Y\,220\,231)*gte(X\,8)*lt(mod(X-8\,20)\,14)*lt(floor((X-8)/20)\,floor(N/30)+1)\,235\,16+mod(N*7\,220)))':cb=128:cr=128" \
  -f lavfi -i "aevalsrc='if(lt(mod(t\,0.1)\,0.002)+lt(mod(t\,1)\,0.01)\,0.8*sin(2*PI*4000*t)\,0)':s=48000:d=6" \
  -c:v libx264 -profile:v high -g 30 -bf 2 -crf 28 -pix_fmt yuv420p -c:a aac -ac 1 -ar 48000 -b:a 64k \
  -shortest -movflags +faststart av_clicks_counter.mp4
```

The File I/O overlay preset uses `test_images/overlay_badge.png` (128×64 RGBA, an orange box with alpha 200 and a transparent border):

```bash
ffmpeg -f lavfi -i "color=c=0xFF8000@0.6:s=128x64,format=rgba,geq=r='255':g='128':b='0':a='if(lt(abs(X-64)\,56)*lt(abs(Y-32)\,24)\,200\,0)'" \
  -frames:v 1 overlay_badge.png
```

Android: `assets/test_videos/`. iOS: `sherpa_models/test_videos/` (copied into the app bundle at build time).

## Audio mix sources

The Audio mix screen and the File I/O "Mix audio" export preset use these (in `test_wavs/`):

| File | Format | Licence | Notes |
|------|--------|---------|-------|
| `test_wavs/mix_music_stereo.m4a` | AAC LC stereo, 44.1 kHz, 12 s, 201 KB | CC0 (synthesised for this repository) | Music bed: an arpeggio on the left, a pad and bass on the right, so the two channels differ. |
| `test_wavs/1-two-speakers-en.wav` | PCM mono 16 kHz, 16 s | upstream sherpa-onnx test data (already bundled) | Two-speaker speech for the ducking preset. |
| `test_wavs/0-en.wav` | PCM mono 16 kHz | upstream sherpa-onnx test data, from LibriSpeech (CC BY 4.0) | The mono voice (also a 16 kHz → 48 kHz mixed-rate source). |
| `test_videos/preview_h264_aac.mp4` | see above | — | Its stereo track is the `{ video }` source and the clip for "Play with video preview". |

Regenerate the music bed (Homebrew `ffmpeg`):

```bash
ffmpeg -f lavfi -i "aevalsrc='0.22*sin(2*PI*(261.63*pow(2,(floor(mod(t*4,4))*4)/12))*t)*exp(-3*mod(t,0.25))+0.08*sin(2*PI*130.81*t)|0.18*sin(2*PI*(329.63*pow(2,(floor(mod(t*2,4))*3)/12))*t)*exp(-1.5*mod(t,0.5))+0.12*sin(2*PI*65.41*pow(2,floor(mod(t/2,4))*5/12)*t)':s=44100:d=12" \
  -c:a aac -b:a 128k -ac 2 mix_music_stereo.m4a
```

Regenerate `clap_sync_10s.mp4` (Homebrew `ffmpeg`):

```bash
ffmpeg -f lavfi -i "color=c=black:s=640x360:r=30:d=10" \
  -f lavfi -i "aevalsrc='if(lt(mod(t,2),0.002),sin(2*PI*4000*t)*0.9,0)':s=48000:d=10:c=mono" \
  -vf "drawbox=x=0:y=0:w=640:h=360:color=white:t=fill:enable='lt(mod(t,2),0.0334)',format=yuv420p" \
  -c:v libx264 -profile:v high -bf 2 -g 30 -c:a aac -b:a 128k -movflags +faststart clap_sync_10s.mp4
```
