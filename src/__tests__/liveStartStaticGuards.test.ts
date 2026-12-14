import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

function walk(dir: string, out: string[] = []): string[] {
  for (const e of fs.readdirSync(path.join(root, dir), {
    withFileTypes: true,
  })) {
    const p = `${dir}/${e.name}`;
    if (e.isDirectory()) walk(p, out);
    else if (e.isFile()) out.push(p);
  }
  return out;
}

const J = 'android/src/main/java/com/sherpaonnx';

/**
 * The bridge layers a pipeline start lives in: Kotlin facades, the TTS coordinator, the PCM
 * player, the iOS bridges and the iOS PCM player.
 */
const BRIDGE_FILES = [
  ...walk(J).filter(
    (f) =>
      f.endsWith('.kt') &&
      (/\/facade\//.test(f) ||
        f.startsWith(`${J}/tts/core/`) ||
        f.startsWith(`${J}/pcm/`))
  ),
  ...walk('ios').filter(
    (f) =>
      /\.(mm|h)$/.test(f) && (/\/bridge\//.test(f) || f.startsWith('ios/pcm/'))
  ),
].sort();

/** An own live lookup, state read or buffer code literal: the shared C++ check owns these. */
const FORBIDDEN = [
  'PipelineAudioRegistry.getLive(',
  'TextPipelineRegistry.getLive(',
  'SegmentPipelineRegistry.getLive(',
  '.state != ',
  'pa_get_live_entry(',
  'g_pa_live.find(',
  'txt_get_live_entry(',
  'seg_get_live_entry(',
  'rejectMissingBuffer(',
  '_BUFFER_NOT_FOUND"',
];

/**
 * The uses that stay, per file and token: APIs that are not pipeline starts (offline features,
 * the generic audio / text / segment buffer API, alignment, the PCM drain's liveness check) and
 * the argument checks of a start (an empty or wrongly prefixed id, ahead of the shared check).
 * The numbers may only go down: a new use fails here.
 */
const ALLOWED: Record<string, Record<string, number>> = {
  [`${J}/alignment/facade/SherpaOnnxAlignmentHelper.kt`]: {
    'PipelineAudioRegistry.getLive(': 1,
    'TextPipelineRegistry.getLive(': 1,
  },
  [`${J}/pcm/PcmPlayerService.kt`]: { '_BUFFER_NOT_FOUND"': 1 },
  [`${J}/speakerembedding/facade/SherpaOnnxSpeakerEmbeddingHelper.kt`]: {
    '_BUFFER_NOT_FOUND"': 1,
  },
  [`${J}/stt/facade/SherpaOnnxSttHelper.kt`]: {
    'PipelineAudioRegistry.getLive(': 1,
  },
  [`${J}/vad/facade/SherpaOnnxVadHelper.kt`]: {
    'SegmentPipelineRegistry.getLive(': 1,
  },
  'ios/alignment/bridge/SherpaOnnx+Alignment.mm': {
    'g_pa_live.find(': 1,
    '_BUFFER_NOT_FOUND"': 6,
  },
  'ios/audio/bridge/SherpaOnnx+PipelineAudio.mm': {
    'pa_get_live_entry(': 1,
    'g_pa_live.find(': 6,
    '_BUFFER_NOT_FOUND"': 6,
  },
  'ios/audio/bridge/SherpaOnnx+PipelineAudioMic.mm': {
    'g_pa_live.find(': 1,
    '_BUFFER_NOT_FOUND"': 1,
  },
  'ios/audio-tagging/bridge/SherpaOnnx+AudioTagging.mm': {
    '_BUFFER_NOT_FOUND"': 3,
  },
  'ios/diarization/bridge/SherpaOnnx+DiarizationOffline.mm': {
    '_BUFFER_NOT_FOUND"': 5,
  },
  'ios/diarization/bridge/SherpaOnnx+DiarizationStreaming.mm': {
    '_BUFFER_NOT_FOUND"': 4,
  },
  'ios/enhancement/bridge/SherpaOnnx+EnhancementOffline.mm': {
    '_BUFFER_NOT_FOUND"': 8,
  },
  'ios/enhancement/bridge/SherpaOnnx+EnhancementOnline.mm': {
    '_BUFFER_NOT_FOUND"': 1,
  },
  'ios/kws/bridge/SherpaOnnx+KeywordSpotting.mm': { '_BUFFER_NOT_FOUND"': 2 },
  'ios/pcm/SherpaOnnx+PcmPlayer.mm': {
    '_BUFFER_NOT_FOUND"': 1,
  },
  'ios/punctuation/bridge/SherpaOnnx+OfflinePunctuation.mm': {
    '_BUFFER_NOT_FOUND"': 2,
  },
  // The buffer API itself: the entry a shared create made, and the info / count getters.
  'ios/segmentbuffer/bridge/SherpaOnnx+SegmentBuffer.mm': {
    'seg_get_live_entry(': 5,
    '_BUFFER_NOT_FOUND"': 4,
  },
  'ios/separation/bridge/SherpaOnnx+SeparationOffline.mm': {
    '_BUFFER_NOT_FOUND"': 7,
  },
  'ios/slid/bridge/SherpaOnnx+LanguageIdOffline.mm': {
    '_BUFFER_NOT_FOUND"': 11,
  },
  // The not-found code of the shared offline view error (so_offline_audio_view_error) per view.
  'ios/speaker-embedding/bridge/SherpaOnnx+SpeakerEmbeddingInference.mm': {
    '_BUFFER_NOT_FOUND"': 13,
  },
  'ios/stt/bridge/SherpaOnnx+OnlineSTT.mm': { '_BUFFER_NOT_FOUND"': 2 },
  'ios/stt/bridge/SherpaOnnx+STT.mm': {
    'pa_get_live_entry(': 1,
    '_BUFFER_NOT_FOUND"': 2,
  },
  // The buffer API itself: the entry a shared create made, and the info / segment getters.
  'ios/textbuffer/bridge/SherpaOnnx+TextBuffer.mm': {
    'txt_get_live_entry(': 5,
    '_BUFFER_NOT_FOUND"': 1,
  },
  'ios/tts/bridge/SherpaOnnx+TTSBatch.mm': { '_BUFFER_NOT_FOUND"': 7 },
  'ios/tts/bridge/SherpaOnnx+TTSOnline.mm': { '_BUFFER_NOT_FOUND"': 2 },
  'ios/vad/bridge/SherpaOnnx+VAD.mm': { '_BUFFER_NOT_FOUND"': 2 },
};

/**
 * Error-text parsing: a code read out of a message ("CODE: message"), or a code / phrase looked
 * for in a message. Kotlin and ObjC never do it: codes cross apart (NativeCodedException,
 * SoCodedError / SoRejectCoded); text from a third party is split once in shared C++
 * (`so_coded_error_of`, CodedSplit), a provider failure text by `sherpaonnx::ProviderFailureCode`.
 */
const PARSERS: RegExp[] = [
  /Regex\("\^\(?\[?A-Z/, // Regex("^([A-Z]...  / Regex("^[A-Z_]+:
  /NSRegularExpression/,
  /substringBefore\(\s*["']:/,
  /substringAfter\(\s*["']:/,
  /split\(\s*":/,
  /indexOf\(\s*["']:/,
  /\bfind\(\s*(':'|": ?")\)/,
  /\b(startsWith|removePrefix)\(\s*"[A-Z][A-Z0-9]*_/,
  /\.startsWith\(\s*(outOfMemoryCode|CANCELLED|[A-Z][A-Za-z]*ErrorCodes\.)/,
  /hasPrefix:\s*(@"[A-Z][A-Z0-9]*_|k[A-Z])/,
  /\brfind\(\s*("[A-Z][A-Z0-9]*_|outOfMemoryCode)/,
  /\bfind\(\s*"[A-Z][A-Z0-9]*_[A-Z0-9_]*"\s*\)\s*==\s*0/,
  /contains\(\s*"[A-Z][A-Z0-9]*_[A-Z0-9_]*"\s*\)/,
  /containsString:\s*@"[A-Z][A-Z0-9_]*"/,
  /\bso_coded_split\(/,
];
/**
 * The only matches that stay, per file: not an error code (a provider list entry
 * `"<provider>:<detail>"`, a SoC model name).
 */
const PARSERS_ALLOWED: Record<string, number> = {
  [`${J}/provider/ProviderProbe.kt`]: 1,
};

const count = (src: string, needle: string) => src.split(needle).length - 1;

describe('pipeline starts leave buffer checks to the shared C++', () => {
  it('no bridge looks a live buffer up or writes a buffer code beyond the listed uses', () => {
    const found: Record<string, Record<string, number>> = {};
    for (const file of BRIDGE_FILES) {
      const src = read(file);
      const hits: Record<string, number> = {};
      for (const needle of FORBIDDEN) {
        const n = count(src, needle);
        if (n > 0) hits[needle] = n;
      }
      if (Object.keys(hits).length > 0) found[file] = hits;
    }
    expect(found).toEqual(ALLOWED);
  });

  it('no Kotlin or iOS code parses error text for a code beyond the listed uses', () => {
    const found: Record<string, number> = {};
    const files = [...walk(J), ...walk('ios')].filter((f) =>
      /\.(kt|java|mm|m|swift|h|hpp|cpp)$/.test(f)
    );
    for (const file of files) {
      const src = read(file);
      const n = PARSERS.reduce(
        (sum, re) =>
          sum + src.split('\n').filter((line) => re.test(line)).length,
        0
      );
      if (n > 0) found[file] = n;
    }
    expect(found).toEqual(PARSERS_ALLOWED);
  });

  it('no TypeScript parses error text for a code or a provider beyond the listed uses', () => {
    // A regex over a message that names a code or an execution provider. The pipeline completion
    // reads the native `errorCode` / `errorProvider` fields only.
    const TEXT_PARSERS = [
      /\/[^/\n]*execution provider[^/\n]*\//,
      /\/\^?\(?\[A-Z\][^/\n]*_[A-Z_]*FAILED[^/\n]*\//,
    ];
    const allowed: Record<string, number> = {};
    const found: Record<string, number> = {};
    for (const file of walk('src').filter(
      (f) =>
        /\.tsx?$/.test(f) && !f.includes('__tests__') && !f.endsWith('.d.ts')
    )) {
      const n = read(file)
        .split('\n')
        .filter(
          (line) =>
            !/^\s*(\*|\/\/|\/\*)/.test(line) &&
            TEXT_PARSERS.some((re) => re.test(line))
        ).length;
      if (n > 0) found[file] = n;
    }
    expect(found).toEqual(allowed);
  });

  it('no Kotlin or iOS code names the provider text format, and C++ only in the reader and its writers', () => {
    // The one reader is the shared C++ ProviderFailureProvider (ort/NativeRunGuard.h); Kotlin
    // reaches it over JNI and iOS calls it. The writers of `(execution provider <p>)` are the
    // listed C++ files. Any other occurrence outside comments (a Regex, a raw string, an ObjC
    // literal) is a second reader.
    const isCode = (line: string) => !/^\s*(\*|\/\/|\/\*)/.test(line);
    const count = (file: string, re: RegExp) =>
      read(file)
        .split('\n')
        .filter((line) => isCode(line) && re.test(line)).length;
    const foundApp: Record<string, number> = {};
    for (const file of [...walk(J), ...walk('ios')].filter((f) =>
      /\.(kt|java|mm|m|swift|h|hpp|cpp)$/.test(f)
    )) {
      const n = count(file, /execution provider/);
      if (n > 0) foundApp[file] = n;
    }
    expect(foundApp).toEqual({});

    const cpp = 'android/src/main/cpp';
    const foundCpp: Record<string, number> = {};
    for (const file of walk(cpp).filter(
      (f) =>
        /\.(h|hpp|cpp|inc)$/.test(f) &&
        !f.startsWith(`${cpp}/include/`) &&
        !f.startsWith(`${cpp}/vendor/`)
    )) {
      const n = count(file, /\(execution provider/);
      if (n > 0) foundCpp[file] = n;
    }
    expect(foundCpp).toEqual({
      [`${cpp}/ort/NativeRunGuard.h`]: 1,
      [`${cpp}/ort/ProviderError.h`]: 1,
      [`${cpp}/tts/sherpa-onnx-tts-generate-error.h`]: 1,
      [`${cpp}/alignment/sherpa_onnx_ctc_alignment.cpp`]: 1,
    });
  });

  it('the old per-starter helpers are gone', () => {
    expect(
      fs.existsSync(path.join(root, `${J}/audio/pipeline/LiveLookupFailure.kt`))
    ).toBe(false);
    expect(read(`${J}/audio/pipeline/PipelineAudioRegistry.kt`)).not.toContain(
      'fun rejectMissingBuffer('
    );
    expect(
      read('android/src/main/cpp/audiobuffer/PaLiveEntry.h')
    ).not.toContain('PaBufferInvalidatedError');
  });

  it('the segmentation engine checks its buffer through the shared start check', () => {
    const seg = read('android/src/main/cpp/segmentbuffer/SegEngine.cpp');
    expect(seg).toContain('buf_acquire_start(');
    expect(seg).toContain('StartCodesId::Segmentation');
    expect(seg).not.toContain('pa_is_live_invalidated(');
  });

  it('a moved live buffer has one message tail on every path', () => {
    const tail = ' was moved into an offline buffer and is no longer valid';
    expect(read('android/src/main/cpp/common/SoError.h')).toContain(tail);
    for (const file of [
      `${J}/SherpaOnnxModule.kt`,
      `${J}/audio/pipeline/PipelineAudioRegistry.kt`,
    ]) {
      const src = read(file);
      expect(src).not.toContain('was transferred and is invalidated');
      expect(src).toContain(tail);
    }
  });

  it.each([
    'stt/streamingTypes.ts',
    'stt/types.ts',
    'kws/types.ts',
    'language-identification/types.ts',
    'audio-tagging/types.ts',
    'speaker-identification/types.ts',
    'enhancement/types.ts',
    'enhancement/streamingTypes.ts',
    'separation/types.ts',
    'vad/types.ts',
    'diarization/streamingTypes.ts',
    'tts/types.ts',
    'pcm/pcmPlayer.ts',
    'segment/index.ts',
  ])('documents the moved code in %s', (file) => {
    expect(read(`src/${file}`)).toContain('`AUDIO_BUFFER_INVALIDATED`');
  });
});
