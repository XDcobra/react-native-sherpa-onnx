import * as fs from 'fs';
import * as path from 'path';
import { DiarizationErrorCode } from '../diarization/types';

const root = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

/**
 * A streaming pipeline starts on a recording live input and a recording live output; a
 * finalized buffer rejects the start with the module's `*_BUFFER_NOT_RECORDING` code on both
 * platforms. The offline-engine live overloads (STT, punctuation) reject with the module's
 * `*_INVALID_ARGUMENT` on both platforms.
 */
describe('live pipeline starters require recording buffers', () => {
  it('exposes the diarization code', () => {
    expect(DiarizationErrorCode.BUFFER_NOT_RECORDING).toBe(
      'DIARIZATION_BUFFER_NOT_RECORDING'
    );
  });

  // The streaming starters check their buffers through the shared C++ (LiveStartCodes.h):
  // both buffers need RECORDING, and the start's table carries the module code.
  const startCodes = read('android/src/main/cpp/common/LiveStartCodes.h');
  const tableOf = (name: string) => {
    const m = new RegExp(
      `inline constexpr StartCodes ${name}(?: = SO_START_CODES\\("(\\w+)"\\)|\\{([^}]*)\\})`
    ).exec(startCodes);
    if (!m) throw new Error(`table ${name} not found`);
    if (m[1]) return `${m[1]}_BUFFER_NOT_RECORDING`;
    // Field order: notFound, kindMismatch, notRecording, sampleRate, channels.
    return [...m[2]!.matchAll(/"(\w+)"/g)].map((x) => x[1])[2];
  };
  /** Number of RECORDING needs in the spec `name` of a Kotlin starter. */
  const kotlinNeeds = (src: string, name: string) => {
    const spec = new RegExp(
      `val ${name} =\\s+LiveStartSpec\\(([\\s\\S]*?)\\n\\s{6}\\)`
    ).exec(src)?.[1];
    if (!spec) throw new Error(`spec ${name} not found`);
    return (spec.match(/LiveBufNeed\.RECORDING/g) ?? []).length;
  };
  /** Number of RECORDING needs in the BufSpec array before `buf_acquire_start(<table>`. */
  const iosNeeds = (src: string, table: string) => {
    const at = src.indexOf(`buf_acquire_start(so_start_codes::${table},`);
    if (at < 0) throw new Error(`${table} start not found`);
    const specs = src.slice(src.lastIndexOf('const BufSpec specs[]', at), at);
    return (specs.match(/sobuf::Need::Recording/g) ?? []).length;
  };

  it('the start tables carry the module codes', () => {
    expect(tableOf('kVad')).toBe('VAD_BUFFER_NOT_RECORDING');
    expect(tableOf('kDiarization')).toBe('DIARIZATION_BUFFER_NOT_RECORDING');
    expect(tableOf('kEnhancementOnline')).toBe(
      'ENHANCEMENT_PIPELINE_BUFFER_NOT_RECORDING'
    );
  });

  it('Android VAD, streaming diarization and enhancement need a recording input and output', () => {
    const J = 'android/src/main/java/com/sherpaonnx/';
    expect(
      kotlinNeeds(read(`${J}vad/facade/SherpaOnnxVadHelper.kt`), 'VAD_START')
    ).toBe(2);
    expect(
      kotlinNeeds(
        read(`${J}diarization/facade/SherpaOnnxDiarizationHelper.kt`),
        'DIARIZATION_START'
      )
    ).toBe(2);
    expect(
      kotlinNeeds(
        read(`${J}enhancement/facade/SherpaOnnxEnhancementHelper.kt`),
        'ENHANCEMENT_ONLINE_START'
      )
    ).toBe(2);
  });

  it('iOS VAD, streaming diarization and enhancement need a recording input and output', () => {
    expect(iosNeeds(read('ios/vad/bridge/SherpaOnnx+VAD.mm'), 'kVad')).toBe(2);
    expect(
      iosNeeds(
        read('ios/diarization/bridge/SherpaOnnx+DiarizationStreaming.mm'),
        'kDiarization'
      )
    ).toBe(2);
    expect(
      iosNeeds(
        read('ios/enhancement/bridge/SherpaOnnx+EnhancementOnline.mm'),
        'kEnhancementOnline'
      )
    ).toBe(2);
    // The shared check reads a segment buffer's state under the entry lock.
    const access = read('android/src/main/cpp/common/BufAccess.cpp');
    expect(access).toContain('std::lock_guard<std::mutex> lock(live->lock);');
  });

  it('streaming enhancement documents its not-recording code', () => {
    expect(read('src/enhancement/streamingTypes.ts')).toContain(
      'ENHANCEMENT_PIPELINE_BUFFER_NOT_RECORDING'
    );
    expect(read('docs/enhancement-streaming.md')).toContain(
      'ENHANCEMENT_PIPELINE_BUFFER_NOT_RECORDING'
    );
  });

  it('a rejected VAD start leaves the previous pipeline running', () => {
    const android = read(
      'android/src/main/java/com/sherpaonnx/vad/facade/SherpaOnnxVadHelper.kt'
    );
    const androidCheck = android.indexOf('promise.withLiveStart(VAD_START');
    expect(androidCheck).toBeGreaterThan(0);
    expect(
      android.indexOf('stopAndRemovePipelineInternal(oldPid)')
    ).toBeGreaterThan(androidCheck);
    const ios = read('ios/vad/bridge/SherpaOnnx+VAD.mm');
    const iosCheck = ios.indexOf('buf_acquire_start(so_start_codes::kVad');
    expect(iosCheck).toBeGreaterThan(0);
    expect(ios.indexOf('staleWorker->stop()')).toBeGreaterThan(iosCheck);
  });

  it('offline STT and punctuation live overloads and TTS live need recording text and audio on both platforms', () => {
    const J = 'android/src/main/java/com/sherpaonnx/';
    // Same tables on both platforms: offline STT and punctuation keep their *_INVALID_ARGUMENT.
    expect(tableOf('kSttOfflineLive')).toBe('STT_INVALID_ARGUMENT');
    expect(tableOf('kSttOfflineLiveTextOut')).toBe('STT_INVALID_ARGUMENT');
    expect(tableOf('kPunctuationOfflineLive')).toBe(
      'PUNCTUATION_INVALID_ARGUMENT'
    );
    expect(tableOf('kTtsLive')).toBe('TTS_PIPELINE_BUFFER_NOT_RECORDING');
    expect(tableOf('kTtsLiveAudioOut')).toBe(
      'TTS_PIPELINE_BUFFER_NOT_RECORDING'
    );
    expect(
      kotlinNeeds(
        read(`${J}stt/facade/SherpaOnnxOfflineSttLivePipelineHelper.kt`),
        'STT_OFFLINE_LIVE_START'
      )
    ).toBe(2);
    expect(
      kotlinNeeds(
        read(
          `${J}punctuation/facade/SherpaOnnxOfflinePunctuationLivePipelineHelper.kt`
        ),
        'PUNCTUATION_OFFLINE_LIVE_START'
      )
    ).toBe(2);
    expect(
      kotlinNeeds(
        read(`${J}tts/core/SherpaOnnxTtsCoordinator.kt`),
        'TTS_LIVE_START'
      )
    ).toBe(2);
    expect(
      iosNeeds(read('ios/stt/bridge/SherpaOnnx+STT.mm'), 'kSttOfflineLive')
    ).toBe(2);
    expect(
      iosNeeds(
        read('ios/punctuation/bridge/SherpaOnnx+OfflinePunctuation.mm'),
        'kPunctuationOfflineLive'
      )
    ).toBe(2);
    expect(
      iosNeeds(read('ios/tts/bridge/SherpaOnnx+TTSOnline.mm'), 'kTtsLive')
    ).toBe(2);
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
