import * as fs from 'fs';
import * as path from 'path';
import { DiarizationErrorCode } from '../diarization/types';

const root = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

const J = 'android/src/main/java/com/sherpaonnx/';

/** The spec `name` (a `val <name> = LiveStartSpec(...)`) of a Kotlin starter. */
const kotlinSpec = (src: string, name: string) => {
  const spec = new RegExp(
    `val ${name} =\\s+LiveStartSpec\\(([\\s\\S]*?)\\n\\s{6}\\)`
  ).exec(src)?.[1];
  if (!spec) throw new Error(`spec ${name} not found`);
  return spec;
};
const kotlinNeeds = (src: string, name: string) =>
  (kotlinSpec(src, name).match(/LiveBufNeed\.RECORDING/g) ?? []).length;

/** The buffer specs before `buf_acquire_start(so_start_codes::<table>,`. */
const iosSpecs = (src: string, table: string) => {
  const at = src.indexOf(`buf_acquire_start(so_start_codes::${table},`);
  if (at < 0) throw new Error(`${table} start not found`);
  // From the comment that opens the buffer check (a spec built ahead of the array belongs to it).
  return src.slice(src.lastIndexOf('// Buffers,', at), at);
};
const iosNeeds = (src: string, table: string) =>
  (iosSpecs(src, table).match(/sobuf::Need::Recording/g) ?? []).length;

/**
 * Every pipeline start needs a recording live input and recording live outputs (the segment
 * buffer an offline-engine overload reads is the attached engine's and has no need); a finalized
 * buffer rejects the start with the module's `<MODULE>_BUFFER_NOT_RECORDING` code on both
 * platforms. The PCM player is the exception: it plays a finished recording too.
 */
describe('live pipeline starters require recording buffers', () => {
  it('exposes the diarization code', () => {
    expect(DiarizationErrorCode.BUFFER_NOT_RECORDING).toBe(
      'DIARIZATION_BUFFER_NOT_RECORDING'
    );
  });

  // [Kotlin file, spec, iOS file, table, recording buffers]
  const starters: Array<[string, string, string, string, number]> = [
    [
      'stt/facade/SherpaOnnxOnlineSttHelper.kt',
      'STT_START',
      'stt/bridge/SherpaOnnx+OnlineSTT.mm',
      'kStt',
      2,
    ],
    [
      'kws/facade/SherpaOnnxKwsHelper.kt',
      'KWS_START',
      'kws/bridge/SherpaOnnx+KeywordSpotting.mm',
      'kKws',
      2,
    ],
    [
      'vad/facade/SherpaOnnxVadHelper.kt',
      'VAD_START',
      'vad/bridge/SherpaOnnx+VAD.mm',
      'kVad',
      2,
    ],
    [
      'diarization/facade/SherpaOnnxDiarizationHelper.kt',
      'DIARIZATION_START',
      'diarization/bridge/SherpaOnnx+DiarizationStreaming.mm',
      'kDiarization',
      2,
    ],
    [
      'enhancement/facade/SherpaOnnxEnhancementHelper.kt',
      'ENHANCEMENT_ONLINE_START',
      'enhancement/bridge/SherpaOnnx+EnhancementOnline.mm',
      'kEnhancement',
      2,
    ],
    [
      'punctuation/facade/SherpaOnnxOnlinePunctuationHelper.kt',
      'PUNCTUATION_ONLINE_START',
      'punctuation/bridge/SherpaOnnx+OnlinePunctuation.mm',
      'kPunctuation',
      2,
    ],
    [
      'stt/facade/SherpaOnnxOfflineSttLivePipelineHelper.kt',
      'STT_OFFLINE_LIVE_START',
      'stt/bridge/SherpaOnnx+STT.mm',
      'kStt',
      2,
    ],
    [
      'punctuation/facade/SherpaOnnxOfflinePunctuationLivePipelineHelper.kt',
      'PUNCTUATION_OFFLINE_LIVE_START',
      'punctuation/bridge/SherpaOnnx+OfflinePunctuation.mm',
      'kPunctuation',
      2,
    ],
    [
      'tts/core/SherpaOnnxTtsCoordinator.kt',
      'TTS_LIVE_START',
      'tts/bridge/SherpaOnnx+TTSOnline.mm',
      'kTts',
      2,
    ],
    [
      'slid/facade/SherpaOnnxLanguageIdLivePipelineHelper.kt',
      'LANGUAGE_ID_START',
      'slid/bridge/SherpaOnnx+LanguageIdLive.mm',
      'kLanguageId',
      3,
    ],
    [
      'audiotagging/facade/SherpaOnnxAudioTaggingLivePipelineHelper.kt',
      'AUDIO_TAGGING_START',
      'audio-tagging/bridge/SherpaOnnx+AudioTaggingLive.mm',
      'kAudioTagging',
      3,
    ],
    [
      'speakeridentification/facade/SherpaOnnxSpeakerIdentificationLivePipelineHelper.kt',
      'SPEAKER_IDENTIFICATION_START',
      'speaker-identification/bridge/SherpaOnnx+SpeakerIdentificationLive.mm',
      'kSpeakerIdentification',
      2,
    ],
    [
      'enhancement/facade/SherpaOnnxEnhancementHelper.kt',
      'ENHANCEMENT_OFFLINE_LIVE_START',
      'enhancement/bridge/SherpaOnnx+EnhancementOffline.mm',
      'kEnhancement',
      2,
    ],
  ];

  it.each(starters)(
    'Android %s %s and its iOS twin need the same recording buffers',
    (kt, spec, mm, table, n) => {
      expect(kotlinNeeds(read(J + kt), spec)).toBe(n);
      expect(iosNeeds(read(`ios/${mm}`), table)).toBe(n);
    }
  );

  it('separation needs a recording input and recording stems at the input rate', () => {
    const android = read(J + 'separation/facade/SherpaOnnxSeparationHelper.kt');
    const fn = android.slice(android.indexOf('fun separationStart('));
    expect(fn).toMatch(
      /LiveBufferSpec\(LiveBufKind\.LIVE_AUDIO, LiveBufRole\.IN, LiveBufNeed\.RECORDING, pin = true\)/
    );
    expect(fn).toMatch(
      /LiveBufKind\.LIVE_AUDIO, LiveBufRole\.OUT, LiveBufNeed\.RECORDING, rateOf = 0/
    );
    const ios = iosSpecs(
      read('ios/separation/bridge/SherpaOnnx+SeparationOffline.mm'),
      'kSeparation'
    );
    expect(ios).toContain(
      '{sobuf::BufKind::LiveAudio, sobuf::Role::In, sobuf::Need::Recording}'
    );
    expect(ios).toContain('stem.rateOf = 0;');
  });

  it('the PCM player needs no recording buffer', () => {
    expect(kotlinNeeds(read(J + 'pcm/PcmPlayerService.kt'), 'PCM_START')).toBe(
      0
    );
  });

  it('every start table is the module table', () => {
    const startCodes = read('android/src/main/cpp/common/LiveStartCodes.h');
    const tables = [
      ...startCodes.matchAll(/inline constexpr StartCodes (k\w+) = ([^;]+);/g),
    ];
    expect(tables.length).toBeGreaterThan(10);
    for (const [, name, value] of tables) {
      expect({ name, value }).toEqual({
        name,
        value: expect.stringMatching(/^SO_START_CODES\("[A-Z_]+"\)$/),
      });
    }
  });

  it('the model rate is checked at start where the engine needs it', () => {
    // VAD and streaming diarization: the input at the model's rate.
    expect(read(J + 'vad/facade/SherpaOnnxVadHelper.kt')).toContain(
      'intArrayOf(cfg.sampleRate, 0)'
    );
    expect(
      read(J + 'diarization/facade/SherpaOnnxDiarizationHelper.kt')
    ).toContain('intArrayOf(modelRate, 0)');
    expect(
      iosSpecs(read('ios/vad/bridge/SherpaOnnx+VAD.mm'), 'kVad')
    ).toContain('{cfg.sampleRate, 0}');
    expect(
      iosSpecs(
        read('ios/diarization/bridge/SherpaOnnx+DiarizationStreaming.mm'),
        'kDiarization'
      )
    ).toContain('modelSampleRate > 0 ? modelSampleRate : 0');
    // Enhancement live overload: the output at the input's rate.
    expect(
      kotlinSpec(
        read(J + 'enhancement/facade/SherpaOnnxEnhancementHelper.kt'),
        'ENHANCEMENT_OFFLINE_LIVE_START'
      )
    ).toContain('rateOf = 0');
    expect(
      iosSpecs(
        read('ios/enhancement/bridge/SherpaOnnx+EnhancementOffline.mm'),
        'kEnhancement'
      )
    ).toContain('audioOut.rateOf = 0;');
  });

  it('the shared check reads a segment buffer state under its lock', () => {
    const access = read('android/src/main/cpp/common/BufAccess.cpp');
    expect(access).toContain('std::lock_guard<std::mutex> lock(live->lock);');
  });

  it('a rejected VAD start leaves the previous pipeline running', () => {
    const android = read(J + 'vad/facade/SherpaOnnxVadHelper.kt');
    const androidCheck = android.indexOf('promise.withLiveStart(');
    expect(androidCheck).toBeGreaterThan(0);
    expect(
      android.indexOf(
        'ActivePipelineStop.stopForReplace(instanceId, instancePipeline)'
      )
    ).toBeGreaterThan(androidCheck);
    const ios = read('ios/vad/bridge/SherpaOnnx+VAD.mm');
    const iosCheck = ios.indexOf('buf_acquire_start(so_start_codes::kVad');
    expect(iosCheck).toBeGreaterThan(0);
    expect(ios.indexOf('so_stop_pipeline_for_replace(')).toBeGreaterThan(
      iosCheck
    );
  });

  it('documents the new codes and the contract', () => {
    expect(read('docs/vad-streaming.md')).toContain('VAD_BUFFER_NOT_RECORDING');
    expect(read('docs/diarization-streaming.md')).toContain(
      'DIARIZATION_BUFFER_NOT_RECORDING'
    );
    expect(read('docs/streaming-pipelines-overview.md')).toContain(
      'Starting on a finalized buffer'
    );
    expect(read('src/vad/types.ts')).toContain('VAD_BUFFER_NOT_RECORDING');
    expect(read('src/diarization/streamingTypes.ts')).toContain(
      'DIARIZATION_BUFFER_NOT_RECORDING'
    );
  });
});
