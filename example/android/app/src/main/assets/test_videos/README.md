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
| `h264_720p_5s_b.mp4` | H.264 with B-frames | File I/O: 1280x720, 5 s, 30 fps, 150 frames, no audio. Copy of `test/fixtures/videobuffer/h264_720p_5s_b.mp4`. |
| `h264_720p_5s_rot90.mp4` | H.264 with B-frames, display rotation 90 | File I/O: the 720p clip above remuxed with `ffmpeg -display_rotation 90 -i h264_720p_5s_b.mp4 -c copy`; 1280x720 coded, 720x1280 upright. |

Regenerate the OCR clip (Homebrew `ffmpeg` without `drawtext`; stills via Pillow):

```bash
python3 -c 'from PIL import Image, ImageDraw, ImageFont; ...'  # 640×360 RGB stills
ffmpeg -loop 1 -t 2 -i 01.png ... -filter_complex "[0:v][1:v][2:v][3:v]concat=n=4:v=1:a=0,fps=30,format=yuv420p[v]" \
  -c:v libx264 -profile:v baseline -pix_fmt yuv420p -c:a aac -ac 2 -ar 48000
```

Android: `assets/test_videos/`. iOS: `sherpa_models/test_videos/` (copied into the app bundle at build time).
