/**
 * Configuration for test videos used by the Video Preview example screen.
 * Videos should be placed in:
 * - Android: example/android/app/src/main/assets/test_videos/
 * - iOS: example/ios/sherpa_models/test_videos/ (copied into the app bundle at build time)
 */

export const TEST_VIDEO_FILES = {
  PREVIEW_H264_AAC: 'test_videos/preview_h264_aac.mp4',
  OCR_SUBTITLES_H264_AAC: 'test_videos/ocr_subtitles_h264_aac.mp4',
  /** Preview checks: 6 s with sound, no frames between 2 s and 3 s (a realtime ingest stalls 1 s). */
  PREVIEW_STALL_H264_AAC: 'test_videos/preview_stall_h264_aac.mp4',
  /** Preview checks: the stall clip's first 3 s (no frames between 2 s and 3 s; the 3 s frame is the last). */
  PREVIEW_GAPEND_H264_AAC: 'test_videos/preview_gapend_h264_aac.mp4',
  /** Preview checks: 4 s of picture, 1.5 s of sound. */
  PREVIEW_SHORTAUDIO_H264_AAC: 'test_videos/preview_shortaudio_h264_aac.mp4',
  /** Release checks: 10 fps, 2 s of picture, 3 s of sound. */
  TAIL_10FPS_H264_AAC: 'test_videos/tail_10fps_h264_aac.mp4',
} as const;

/** 1 s / 144p File I/O samples. Containers are H.264 unless the key says otherwise. */
export const TEST_VIDEO_CODEC_FILES = {
  mp4: 'test_videos/sample.mp4',
  mov: 'test_videos/sample.mov',
  mkv: 'test_videos/sample.mkv',
  webm: 'test_videos/sample.webm',
  webm_vp9: 'test_videos/sample_vp9.webm',
  /** 16x16, 0.5 s, display matrix rotation 90. */
  h264_rot90: 'test_videos/h264_rot90.mp4',
  /** 32x16 coded with rotation 90, so 16x32 upright. */
  h264_rot90_wide: 'test_videos/h264_rot90_wide.mp4',
  /** 32x16 coded, no rotation (E23: the rotated clips below are the same picture). */
  h264_rot0_wide: 'test_videos/h264_rot0_wide.mp4',
  /** 32x16 coded with rotation 180, 32x16 upright. */
  h264_rot180_wide: 'test_videos/h264_rot180_wide.mp4',
  /** 32x16 coded with rotation 270, so 16x32 upright. */
  h264_rot270_wide: 'test_videos/h264_rot270_wide.mp4',
  /** 1280x720, 5 s, 30 fps, GOP 30 with B-frames, video only. */
  h264_720p_5s_b: 'test_videos/h264_720p_5s_b.mp4',
  /** The 5 s clip above, stream-copied with display rotation 90: 720x1280 upright. */
  h264_720p_5s_rot90: 'test_videos/h264_720p_5s_rot90.mp4',
  /** 320x240, 6 s, 30 fps, B-frames, a click every 100 ms: A/V at seams. */
  av_clicks_counter: 'test_videos/av_clicks_counter.mp4',
  /** E25: 640x360 HEVC Main10 PQ (mastering display 1000 cd/m2), the HDR test pattern. */
  hdr_pq10: 'test_videos/hdr_pq10.mp4',
  /** E25: the same pattern as HLG. */
  hdr_hlg10: 'test_videos/hdr_hlg10.mp4',
  /** E25: the pattern's greys as Apple Log (10 frames). */
  hdr_applelog: 'test_videos/hdr_applelog.mov',
} as const;

/** E25: bundled `.cube` LUTs (synthetic; the SDK bundles no looks). */
export const TEST_LUT_FILES = {
  /** A warm S-curve look, Rec.709 in and out. */
  warm: 'test_videos/look_warm17.cube',
  /** A stand-in for a camera maker's log -> Rec.709 LUT (contrast around 0.45). */
  logTo709: 'test_videos/log_to_709_17.cube',
} as const;

export type VideoCodecSampleFormat = keyof typeof TEST_VIDEO_CODEC_FILES;

export const VIDEO_CODEC_ASSET_ENTRIES: {
  format: VideoCodecSampleFormat;
  label: string;
}[] = [
  { format: 'mp4', label: 'MP4' },
  { format: 'mov', label: 'MOV' },
  { format: 'mkv', label: 'MKV' },
  { format: 'webm', label: 'WebM' },
  { format: 'webm_vp9', label: 'WebM VP9' },
  { format: 'h264_rot90', label: 'Rot90' },
  { format: 'h264_rot0_wide', label: 'Rot0 wide' },
  { format: 'h264_rot90_wide', label: 'Rot90 wide' },
  { format: 'h264_rot180_wide', label: 'Rot180 wide' },
  { format: 'h264_rot270_wide', label: 'Rot270 wide' },
  { format: 'h264_720p_5s_b', label: '720p 5 s B' },
  { format: 'h264_720p_5s_rot90', label: '720p 5 s rot90' },
  { format: 'av_clicks_counter', label: 'Clicks A/V 6 s' },
  { format: 'hdr_pq10', label: 'HDR PQ 10-bit' },
  { format: 'hdr_hlg10', label: 'HDR HLG 10-bit' },
  { format: 'hdr_applelog', label: 'Apple Log' },
];

export type VideoFileId =
  (typeof TEST_VIDEO_FILES)[keyof typeof TEST_VIDEO_FILES];

export type VideoFileInfo = {
  id: VideoFileId;
  name: string;
  description: string;
};

export const VIDEO_FILES: VideoFileInfo[] = [
  {
    id: TEST_VIDEO_FILES.PREVIEW_H264_AAC,
    name: 'Preview — H.264 + AAC',
    description:
      '8 s 640×360 testsrc2 pattern with a 440 Hz tone. Hardware-decodable Baseline H.264 + AAC.',
  },
  {
    id: TEST_VIDEO_FILES.OCR_SUBTITLES_H264_AAC,
    name: 'OCR subtitles — H.264 + AAC',
    description:
      '8 s 640×360 burned-in captions (HELLO WORLD / OPEN SOURCE / SPEECH TO TEXT / VIDEO TO OCR). Hardware-decodable Baseline H.264 + AAC.',
  },
];
