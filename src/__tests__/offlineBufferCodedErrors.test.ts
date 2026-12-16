import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

const C = 'android/src/main/cpp/jni/';
const J = 'android/src/main/java/com/sherpaonnx/';

/**
 * An offline feature run whose input buffer fails (of another kind, missing, a mapped file
 * changed in place, a bad range, empty) rejects with one coded error on both platforms, from one
 * shared check (`so_acquire_offline_input`, common/OfflineRunCodes.h: kind, existence and range,
 * not empty, in that order; the module's own codes, else the audio code). Android crosses JNI with
 * `NativeCodedException`, which the helper rejects with as it is; nothing parses error text.
 */
describe('coded failures of offline feature buffers', () => {
  const jniThrowing = [
    'stt/sherpa-onnx-stt-jni.cpp',
    'audio_tagging/sherpa-onnx-audio-tagging-jni.cpp',
    'slid/sherpa-onnx-slid-jni.cpp',
    'enhancement/sherpa-onnx-enhancement-jni.cpp',
    'diarization/sherpa-onnx-diarization-jni.cpp',
    'vad/sherpa-onnx-vad-jni.cpp',
    'separation/sherpa-onnx-separation-jni.cpp',
    'speaker-embedding/sherpa-onnx-speaker-embedding-jni.cpp',
  ];
  it.each(jniThrowing)(
    '%s takes its input through the shared check',
    (file) => {
      const src = read(C + file);
      // The whole-buffer check, or the one that takes the caller's range (clamped in C++).
      expect(src).toMatch(/JniAcquireOfflineInput(Range)?OrThrow\(/);
      expect(src).not.toMatch(/JniAcquireOfflinePcm/);
      expect(src).not.toMatch(/pa_acquire_offline_sample_view\(/);
    }
  );

  it('TTS takes its audio through the shared check', () => {
    const src = read(C + 'tts/sherpa-onnx-tts-jni.cpp');
    expect(src).toContain('so_acquire_offline_input(');
    expect(src).not.toMatch(/pa_acquire_offline_sample_view\(/);
  });

  it('both PCM alignment bridges use the shared exact-slice check', () => {
    const shared = read(
      'android/src/main/cpp/alignment/AlignmentOfflineInput.h'
    );
    expect(shared).toContain(
      'so_acquire_offline_input(so_offline_run::kAlignment,'
    );
    for (const file of [
      C + 'alignment/sherpa-onnx-alignment-jni.cpp',
      'ios/alignment/bridge/SherpaOnnx+Alignment.mm',
    ]) {
      const src = read(file);
      expect(src).toContain('AcquireAlignmentAudio(');
      expect(src).not.toMatch(
        /pa_(get_offline_metadata|acquire_offline_sample_view)\(/
      );
    }
  });

  it('the alignment and punctuation JNI throw coded errors, not "CODE: message" text', () => {
    const alignment = read(C + 'alignment/sherpa-onnx-alignment-jni.cpp');
    expect(alignment).not.toMatch(/runtime_error\("ALIGNMENT_/);
    expect(alignment).not.toMatch(
      /ThrowRuntimeException\(\s*env,\s*"ALIGNMENT_/
    );
    const punctuation = read(C + 'punctuation/sherpa-onnx-punctuation-jni.cpp');
    expect(punctuation).toMatch(/JniThrowCoded\(env, errCode/);
  });

  const kotlin = [
    'stt/facade/SherpaOnnxSttHelper.kt',
    'audiotagging/facade/SherpaOnnxAudioTaggingHelper.kt',
    'slid/facade/SherpaOnnxLanguageIdHelper.kt',
    'enhancement/facade/SherpaOnnxEnhancementHelper.kt',
    'diarization/facade/SherpaOnnxDiarizationHelper.kt',
    'vad/facade/SherpaOnnxVadHelper.kt',
    'separation/facade/SherpaOnnxSeparationHelper.kt',
    'tts/service/TtsBatchGenerationService.kt',
    'punctuation/facade/SherpaOnnxPunctuationHelper.kt',
    'alignment/facade/SherpaOnnxAlignmentHelper.kt',
  ];
  it.each(kotlin)('%s rejects a native coded failure as it is', (file) => {
    const src = read(J + file);
    expect(src).toMatch(/catch \(e: NativeCodedException\)/);
    expect(src).not.toMatch(/contains\("not found"/);
    expect(src).not.toMatch(/contains\("released"\)/);
  });

  /** The Kotlin helpers of the offline audio runs and the run id each one passes. */
  const kotlinPreflight: Array<[string, string]> = [
    ['stt/facade/SherpaOnnxSttHelper.kt', 'STT'],
    ['audiotagging/facade/SherpaOnnxAudioTaggingHelper.kt', 'AUDIO_TAGGING'],
    ['slid/facade/SherpaOnnxLanguageIdHelper.kt', 'LANGUAGE_ID'],
    [
      'speakerembedding/facade/SherpaOnnxSpeakerEmbeddingHelper.kt',
      'SPEAKER_EMBEDDING',
    ],
    ['separation/facade/SherpaOnnxSeparationHelper.kt', 'SEPARATION'],
    ['enhancement/facade/SherpaOnnxEnhancementHelper.kt', 'ENHANCEMENT'],
    ['diarization/facade/SherpaOnnxDiarizationHelper.kt', 'DIARIZATION'],
    ['tts/service/TtsBatchGenerationService.kt', 'TTS'],
    ['vad/facade/SherpaOnnxVadHelper.kt', 'VAD'],
    ['alignment/facade/SherpaOnnxAlignmentHelper.kt', 'ALIGNMENT'],
  ];
  it.each(kotlinPreflight)(
    '%s runs the shared preflight and keeps no pre-check of its own',
    (file, run) => {
      const src = read(J + file);
      expect(src).toMatch(
        new RegExp(`OfflineRun\\.preflight\\(\\s*OfflineRun\\.${run}\\b`)
      );
      // The empty / kind / in-memory checks are native (one predicate, one order).
      expect(src).not.toMatch(/\.numSamples\s*(==|<=)\s*0/);
      expect(src).not.toMatch(/\.sampleRate\s*<=\s*0\s*\|\|\s*\w+\.numSamples/);
      expect(src).not.toMatch(/numSamples\s*<=\s*0\s*\|\|/);
      expect(src).not.toMatch(/(Buffer|Id)\.startsWith\("off_"\)/);
      expect(src).not.toMatch(
        /!==?\s*OfflineEntry\.InMemory|!is OfflineEntry\.InMemory|\bis not OfflineEntry/
      );
      expect(src).not.toMatch(/audioEntry !is OfflineEntry\.InMemory/);
    }
  );

  it('diarization and VAD report an empty input and a wrong kind with their own codes, never FAILED', () => {
    const diarization = read(
      J + 'diarization/facade/SherpaOnnxDiarizationHelper.kt'
    );
    const diarizeOffline = diarization.slice(
      diarization.indexOf('fun diarizeOffline('),
      diarization.indexOf('fun reclusterDiarization(')
    );
    expect(diarizeOffline).not.toContain('Input offline audio buffer is empty');
    expect(diarizeOffline).not.toMatch(
      /Expected offline audio buffer \(off_\*\)/
    );
    const ios = read('ios/diarization/bridge/SherpaOnnx+DiarizationOffline.mm');
    expect(ios).not.toContain('Input offline audio buffer is empty');
    expect(ios).not.toMatch(/Expected offline audio buffer \(off_\*\)/);
  });

  const ios = [
    'ios/stt/bridge/SherpaOnnx+STT.mm',
    'ios/audio-tagging/bridge/SherpaOnnx+AudioTagging.mm',
    'ios/slid/bridge/SherpaOnnx+LanguageIdOffline.mm',
    'ios/enhancement/bridge/SherpaOnnx+EnhancementOffline.mm',
    'ios/diarization/bridge/SherpaOnnx+DiarizationOffline.mm',
    'ios/vad/bridge/SherpaOnnx+VAD.mm',
    'ios/separation/bridge/SherpaOnnx+SeparationOffline.mm',
    'ios/tts/bridge/SherpaOnnx+TTSBatch.mm',
    'ios/alignment/bridge/SherpaOnnx+Alignment.mm',
    'ios/speaker-embedding/bridge/SherpaOnnx+SpeakerEmbeddingInference.mm',
  ];
  it.each(ios)('%s takes its audio input through the shared check', (file) => {
    const src = read(file);
    expect(src).toContain('so_acquire_offline_input(');
    // No metadata-then-view double empty check, no own kind prefix check on the audio input.
    expect(src).not.toMatch(/pa_get_offline_metadata\([^)]*&inSampleRate/);
    expect(src).not.toMatch(/inSampleRate <= 0 \|\| inNumSamples <= 0/);
    expect(src).not.toMatch(/audioInIdStr?\.find\("off_"\)/);
  });

  it.each(ios)(
    '%s rejects every remaining failed offline view with the shared coded error',
    (file) => {
      const src = read(file);
      const calls = [...src.matchAll(/pa_acquire_offline_sample_view\(/g)];
      for (const call of calls) {
        const after = src.slice(call.index!, call.index! + 900);
        expect(after).toContain('so_offline_audio_view_error(');
      }
    }
  );

  it('an audio output the run fills is an in-memory buffer on both platforms', () => {
    for (const file of [
      'ios/enhancement/bridge/SherpaOnnx+EnhancementOffline.mm',
      'ios/separation/bridge/SherpaOnnx+SeparationOffline.mm',
      'ios/tts/bridge/SherpaOnnx+TTSBatch.mm',
    ]) {
      expect(read(file)).toMatch(/so_check_offline_audio_out\([^;]*, true\)/);
    }
    for (const file of [
      'enhancement/facade/SherpaOnnxEnhancementHelper.kt',
      'separation/facade/SherpaOnnxSeparationHelper.kt',
      'tts/service/TtsBatchGenerationService.kt',
    ]) {
      expect(read(J + file)).toMatch(/audioOutBufferId\s*=\s*\w+/);
    }
  });
});

/**
 * The code rows of `OfflineRunCodes.h` are data: one row per offline run, the codes of the
 * TypeScript catalog (src/**), the ids mirrored by the Kotlin `OfflineRun` object. The offline
 * analogue of `liveStartModules.test.ts`.
 */
describe('offline run code rows', () => {
  const header = read('android/src/main/cpp/common/OfflineRunCodes.h');
  const kotlinIds = read(J + 'audio/pipeline/OfflineRun.kt');

  const walk = (dir: string, out: string[] = []) => {
    for (const entry of fs.readdirSync(path.join(root, dir), {
      withFileTypes: true,
    })) {
      const rel = path.join(dir, entry.name);
      if (entry.isDirectory()) {
        if (entry.name !== '__tests__') walk(rel, out);
      } else if (/\.tsx?$/.test(entry.name)) {
        out.push(rel);
      }
    }
    return out;
  };
  const catalogText = walk('src').map(read).join('\n');
  const inCatalog = (code: string) => catalogText.includes(`'${code}'`);

  /** Rows in table order: macro rows (`SO_OFFLINE_RUN_CODES("P", OUT)`) and explicit ones. */
  const rows = (() => {
    const found: Array<{ id: string; codes: string[] }> = [];
    const re =
      /inline constexpr OfflineRunCodes k(\w+)\s*=\s*(?:SO_OFFLINE_RUN_CODES\("([A-Z_]+)",\s*(nullptr|"[A-Z_]+")\)|\{([^}]*)\})/g;
    for (const m of header.matchAll(re)) {
      const codes: string[] = [];
      if (m[2]) {
        codes.push(
          `${m[2]}_BUFFER_NOT_FOUND`,
          `${m[2]}_BUFFER_KIND_MISMATCH`,
          `${m[2]}_BUFFER_EMPTY`
        );
        if (m[3] !== 'nullptr') codes.push(m[3]!.replace(/"/g, ''));
      } else {
        codes.push(...[...m[4]!.matchAll(/"([A-Z_]+)"/g)].map((x) => x[1]!));
      }
      found.push({ id: m[1]!, codes });
    }
    return found;
  })();

  it('lists the ten offline audio runs', () => {
    expect(rows.map((r) => r.id)).toEqual([
      'Stt',
      'AudioTagging',
      'LanguageId',
      'SpeakerEmbedding',
      'Separation',
      'Enhancement',
      'Diarization',
      'Tts',
      'Vad',
      'Alignment',
    ]);
  });

  it('keeps the run id enum, the table order and the Kotlin ids in step', () => {
    const enumBody = /enum class OfflineRunId : int \{([^}]*)\}/.exec(
      header
    )![1]!;
    const enumIds = [...enumBody.matchAll(/(\w+),/g)]
      .map((m) => m[1]!)
      .filter((id) => id !== 'Count');
    expect(enumIds).toEqual(rows.map((r) => r.id));
    const table = /kTables\[\] = \{([^}]*)\}/.exec(header)![1]!;
    expect([...table.matchAll(/&k(\w+)/g)].map((m) => m[1]!)).toEqual(
      rows.map((r) => r.id)
    );
    const kotlin = [...kotlinIds.matchAll(/const val (\w+) = (\d+)/g)].map(
      (m) => [m[1]!, Number(m[2])] as const
    );
    expect(kotlin.map(([, n]) => n)).toEqual(rows.map((_, i) => i));
    const snake = (id: string) =>
      id.replace(/([a-z])([A-Z])/g, '$1_$2').toUpperCase();
    expect(kotlin.map(([name]) => name)).toEqual(rows.map((r) => snake(r.id)));
  });

  it('every row code is a code of the TypeScript catalog', () => {
    const missing = rows.flatMap((r) =>
      r.codes
        .filter((code) => !inCatalog(code))
        .map((code) => `${r.id}: ${code}`)
    );
    expect(missing).toEqual([]);
  });

  it('every module of a row has the empty code the shared check reports', () => {
    for (const row of rows) {
      expect(row.codes.some((c) => /_BUFFER_EMPTY$/.test(c))).toBe(true);
    }
  });

  it('every offline run helper passes the id of its own row', () => {
    const helper = read(J + 'audio/pipeline/AudioBufferNative.kt');
    expect(helper).toContain('nativePreflightOfflineRun(');
    const jni = read(C + 'audiobuffer/sherpa-onnx-audiobuffer-jni.cpp');
    expect(jni).toContain('so_preflight_offline_audio(');
  });
});

/**
 * The failures of the shared preflight reach JS the same way on both platforms: the Android
 * helpers reject a coded failure with `rejectCoded` (code, message and, for a failed buffer
 * check, `userInfo` bufferId / bufferRole / bufferKind), the wrappers add no check of their own
 * in front of the native one, and the device release checks drive every module through its
 * public wrapper.
 */
describe('one rejection and no JS pre-check for the offline run preflight', () => {
  const helpers = [
    'stt/facade/SherpaOnnxSttHelper.kt',
    'audiotagging/facade/SherpaOnnxAudioTaggingHelper.kt',
    'slid/facade/SherpaOnnxLanguageIdHelper.kt',
    'speakerembedding/facade/SherpaOnnxSpeakerEmbeddingHelper.kt',
    'separation/facade/SherpaOnnxSeparationHelper.kt',
    'enhancement/facade/SherpaOnnxEnhancementHelper.kt',
    'diarization/facade/SherpaOnnxDiarizationHelper.kt',
    'tts/service/TtsBatchGenerationService.kt',
    'vad/facade/SherpaOnnxVadHelper.kt',
    'alignment/facade/SherpaOnnxAlignmentHelper.kt',
  ];

  it.each(helpers)(
    '%s rejects a NativeCodedException with the shared rejectCoded',
    (file) => {
      const src = read(J + file);
      expect(src).toContain('rejectCoded(promise, e)');
      // No catch of a coded exception rejects with code and message only (that drops the buffer).
      const lines = src.split('\n');
      const bare = lines
        .map((line, i) => ({ line, i }))
        .filter(({ line, i }) => {
          if (
            !/promise\.reject\(e\.code, e\.message, e\)|ProviderErrors\.reject\(promise, e\.code, e\.message \?: e\.code, e\)/.test(
              line
            )
          )
            return false;
          return lines
            .slice(Math.max(0, i - 3), i)
            .some((l) => l.includes('catch (e: NativeCodedException)'));
        })
        .map(({ i }) => `${file}:${i + 1}`);
      expect(bare).toEqual([]);
    }
  );

  it('rejectCoded puts the buffer into userInfo like a start does', () => {
    const live = read(J + 'livePipeline/LiveStart.kt');
    const at = live.indexOf('fun rejectCoded(');
    expect(at).toBeGreaterThan(0);
    const body = live.slice(at, at + 500);
    expect(body).toContain('LiveStart.userInfoOf(e)');
    expect(body).toContain('promise.reject(e.code, e.message, e, userInfo)');
    // The start path takes the same function.
    expect(live).toContain('rejectCoded(this, e)');
  });

  it('no offline run wrapper pre-checks the buffer prefix in front of the native check', () => {
    const dirs = [
      'language-identification',
      'audio-tagging',
      'stt',
      'speaker-identification',
      'diarization',
      'separation',
      'enhancement',
      'vad',
      'alignment',
      'tts',
    ];
    const found: string[] = [];
    for (const dir of dirs) {
      const files = fs
        .readdirSync(path.join(root, 'src', dir))
        .filter(
          (f) =>
            /\.ts$/.test(f) &&
            !/(^|\.)(live|streaming)/i.test(f) &&
            f !== 'types.ts'
        );
      for (const f of files) {
        const text = read(`src/${dir}/${f}`);
        // A rejection of an `off_` / `live_` prefix (`!x.startsWith('off_')` as a guard, or a
        // thrown "expected an offline audio buffer") hides the native *_BUFFER_KIND_MISMATCH.
        if (/!\s*[\w.]+\.startsWith\('off_'\)/.test(text)) {
          found.push(`${dir}/${f}: !startsWith('off_')`);
        }
        if (/expected an offline audio buffer/i.test(text)) {
          found.push(`${dir}/${f}: expected an offline audio buffer`);
        }
      }
    }
    expect(found).toEqual([]);
  });

  it('the release checks drive every offline run module through its public wrapper', () => {
    const checks = read('example/src/releaseChecks.ts');
    const start = checks.indexOf('function offlineRunRows()');
    const end = checks.indexOf('async function offlineRunPreflightChecks');
    expect(start).toBeGreaterThan(0);
    const rows = checks.slice(start, end);
    const modules = [...rows.matchAll(/module: '([A-Z_]+)'/g)].map((m) => m[1]);
    expect(modules).toEqual([
      'STT',
      'LANGUAGE_ID',
      'AUDIO_TAGGING',
      'SPEAKER_EMBEDDING',
      'ENHANCEMENT',
      'SEPARATION',
      'DIARIZATION',
      'VAD',
      'TTS',
      'ALIGNMENT',
    ]);
    // The run of a row calls the engine object (`e.transcribe`, ...), the TurboModule is the extra.
    for (const call of [
      'e.transcribe(',
      'e.identify(',
      'e.tag(',
      'e.enhance(',
      'e.separate(',
      'e.diarize(',
      'e.process(',
      'e.synthesize(',
      'e.alignTextToAudio(',
    ]) {
      expect(rows).toContain(call);
    }
  });

  /**
   * The TypeScript wrappers of an offline run judge neither the kind nor the existence of the
   * audio buffer: only the argument shape (a non-empty id string or a ref) is checked, and the id
   * goes to the native preflight, which answers `<MODULE>_BUFFER_KIND_MISMATCH` / `_BUFFER_NOT_FOUND`.
   */
  describe('the offline run wrappers leave kind and existence to the native preflight', () => {
    const wrappers: Array<[string, string]> = [
      ['src/stt/index.ts', 'function normalizeOfflineBufferInput('],
      ['src/language-identification/createLanguageId.ts', 'const identifyImpl'],
      ['src/audio-tagging/createAudioTagging.ts', 'let audioBufferId: string;'],
      ['src/speaker-identification/index.ts', 'async identify('],
      ['src/enhancement/index.ts', 'const startedAtMs = Date.now();'],
      ['src/separation/index.ts', '      const numStems = await'],
      ['src/diarization/index.ts', 'async diarize('],
      ['src/vad/engine.ts', 'async process('],
      ['src/alignment/alignTextToAudio.ts', 'const textInBufferId ='],
      ['src/tts/index.ts', 'const audioOutId = '],
    ];

    it.each(wrappers)(
      '%s resolves the offline audio id by shape only',
      (file, anchor) => {
        const src = read(file);
        const from = src.indexOf(anchor);
        expect(from).toBeGreaterThanOrEqual(0);
        const body = src.slice(from, from + 1800);
        expect(body).toContain('resolveOfflineRunAudioBufferId(');
        expect(body).not.toContain('resolvePipelineAudioBufferId(');
      }
    );

    it('the direct separation run resolves its ids by shape only', () => {
      const src = read('src/separation/orchestrate.ts');
      const from = src.indexOf(
        'export async function runOfflineSeparationDirect('
      );
      const body = src.slice(
        from,
        src.indexOf('export type SeparationPipelineOrchestrationResult')
      );
      expect(body).toContain('resolveOfflineRunAudioBufferId(');
      expect(body).not.toContain('resolvePipelineAudioBufferId');
    });

    it('the shape resolver has no id pattern and no lookup', () => {
      const body = read('src/audiobuffer/offlineRunId.ts');
      expect(body).toContain('function resolveOfflineRunAudioBufferId(');
      expect(body).not.toMatch(
        /_PATTERN|startsWith|getPipelineAudioBufferInfo|NativeSherpaOnnx/
      );
    });

    it('diarization and VAD make no audio kind or existence lookup of their own before the run', () => {
      const diarize = read('src/diarization/index.ts');
      const diarizeBody = diarize.slice(
        diarize.indexOf('async diarize('),
        diarize.indexOf('async diarize(') + 1500
      );
      expect(diarizeBody).not.toContain('getPipelineAudioBufferInfo(');
      expect(diarizeBody).not.toContain('offlinePcmBuffer');
      // VAD reads the channel count of a buffer it can read; a failing lookup falls through.
      const vad = read('src/vad/engine.ts');
      expect(vad).toMatch(
        /getPipelineAudioBufferInfo\(\s*audioInBufferId\s*\)\.catch\(/
      );
    });
  });
});
