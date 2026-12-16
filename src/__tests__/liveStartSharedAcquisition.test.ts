import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

/**
 * The cursor starters check their buffers through the shared C++ (`buf_acquire_start`, on
 * Android through the one `LiveStart` JNI crossing) and hand the opened cursor to the worker.
 * None of them looks a buffer up, reads its state or opens a cursor on its own any more.
 */

/** Body of a Kotlin `fun <name>(` up to the next member at the same indent. */
function kotlinFunction(src: string, name: string): string {
  // A start that reserves its instance (liveStartReservationOrder.test.ts) is a public wrapper
  // plus a private function whose first parameter is the reservation: the body is the latter.
  const impl = src.indexOf(`  private fun ${name}(\n    reservation:`);
  const start = impl >= 0 ? impl : src.indexOf(`  fun ${name}(`);
  if (start < 0) throw new Error(`fun ${name} not found`);
  const rest = src.slice(start + 1);
  const next =
    /\n {2}(?:(?:private|internal|override|public) )*fun |\n {2}companion object/.exec(
      rest
    );
  return src.slice(start, next ? start + 1 + next.index : undefined);
}

/** Body of an Objective-C method `- (void)<name>:` up to the next method or `@end`. */
function objcMethod(src: string, name: string): string {
  const start = src.indexOf(`- (void)${name}:`);
  if (start < 0) throw new Error(`method ${name} not found`);
  const rest = src.slice(start + 1);
  const next = /\n- \(|\n@end/.exec(rest);
  return src.slice(start, next ? start + 1 + next.index : undefined);
}

const J = 'android/src/main/java/com/sherpaonnx/';

const androidStarters: Array<[string, string]> = [
  ['stt/facade/SherpaOnnxOnlineSttHelper.kt', 'startSttPipeline'],
  ['kws/facade/SherpaOnnxKwsHelper.kt', 'startKwsPipeline'],
  ['vad/facade/SherpaOnnxVadHelper.kt', 'startVadPipeline'],
  [
    'diarization/facade/SherpaOnnxDiarizationHelper.kt',
    'startStreamingDiarizationPipeline',
  ],
  [
    'enhancement/facade/SherpaOnnxEnhancementHelper.kt',
    'startEnhancementPipeline',
  ],
  [
    'punctuation/facade/SherpaOnnxOnlinePunctuationHelper.kt',
    'startStreamingPunctuationPipeline',
  ],
];

const iosStarters: Array<[string, string]> = [
  ['ios/stt/bridge/SherpaOnnx+OnlineSTT.mm', 'startSttPipeline'],
  ['ios/kws/bridge/SherpaOnnx+KeywordSpotting.mm', 'startKwsPipeline'],
  ['ios/vad/bridge/SherpaOnnx+VAD.mm', 'startVadPipeline'],
  [
    'ios/diarization/bridge/SherpaOnnx+DiarizationStreaming.mm',
    'startStreamingDiarizationPipeline',
  ],
  [
    'ios/enhancement/bridge/SherpaOnnx+EnhancementOnline.mm',
    'startEnhancementPipeline',
  ],
  [
    'ios/punctuation/bridge/SherpaOnnx+OnlinePunctuation.mm',
    'startStreamingPunctuationPipeline',
  ],
];

/** Own lookups, state reads and code literals a migrated starter must not contain. */
const ANDROID_FORBIDDEN = [
  'PipelineAudioRegistry.getLive(',
  'TextPipelineRegistry.getLive(',
  'SegmentPipelineRegistry.getLive(',
  'rejectMissingBuffer(',
  '.state != ',
  '.kind != ',
  'createCursorHandle(',
  'createSegmentCursor(',
  'nativeIsInvalidatedLive(',
];
const IOS_FORBIDDEN = [
  'pa_get_live_entry(',
  'pa_is_live_invalidated(',
  'g_pa_live.find(',
  'g_pa_invalidated_live_ids',
  'g_pa_mutex',
  'txt_get_live_entry(',
  'txt_live_is_recording(',
  'seg_get_live_entry(',
  'g_seg_live.find(',
  '->state',
  'createCursorHandle(',
  'createSegmentCursor(',
  'PaBufferInvalidatedError',
];
/** A buffer code literal: the shared tables carry them now. */
const BUFFER_CODE_LITERAL =
  /"[A-Z_]*(?:_BUFFER_NOT_FOUND|_BUFFER_NOT_RECORDING|_BUFFER_KIND_MISMATCH|_SAMPLE_RATE_MISMATCH|AUDIO_BUFFER_INVALIDATED)"/;

describe('cursor starters acquire their buffers through the shared C++', () => {
  it.each(androidStarters)(
    'Android %s %s checks its buffers in one LiveStart crossing',
    (file, fn) => {
      const body = kotlinFunction(read(J + file), fn);
      expect(body).toContain('promise.withLiveStart(');
      for (const needle of ANDROID_FORBIDDEN) {
        expect({ fn, needle, found: body.includes(needle) }).toEqual({
          fn,
          needle,
          found: false,
        });
      }
      // The id prefixes (VAD) are argument checks ahead of the shared check.
      const shared = body.slice(body.indexOf('promise.withLiveStart('));
      expect(shared).not.toMatch(BUFFER_CODE_LITERAL);
      // The worker gets the cursor of the lease (a live audio input with its pin), which hands
      // them over once the worker started.
      expect(body).toMatch(
        /inputCursorId = lease\.cursor\(0\)|lease\.liveAudioInput\(0, \w+\),/
      );
      const claim = Math.max(
        body.indexOf('lease.claimCursor(0)'),
        body.indexOf('lease.claimInput(0)')
      );
      const start = body.indexOf('registerAndStart(');
      expect(start).toBeGreaterThan(0);
      expect(claim).toBeGreaterThan(start);
    }
  );

  it.each(iosStarters)(
    'iOS %s %s checks its buffers with buf_acquire_start and rejects under no lock',
    (file, method) => {
      const body = objcMethod(read(file), method);
      expect(body).toMatch(/SoRejectIfFailed\(\s*buf_acquire_start\(/);
      for (const needle of IOS_FORBIDDEN) {
        expect({ method, needle, found: body.includes(needle) }).toEqual({
          method,
          needle,
          found: false,
        });
      }
      // Empty ids and the id prefixes are argument checks ahead of the shared check (they keep
      // their codes); from the shared check on no buffer code is written out.
      const shared = body.slice(body.indexOf('buf_acquire_start('));
      expect(shared).not.toMatch(BUFFER_CODE_LITERAL);
      expect(body).toContain('lease.cursor(0)');
      expect(body).toContain('lease.claimCursor(0)');
    }
  );

  it('the busy check runs after the buffers on both platforms', () => {
    const pairs: Array<[string, string, string]> = [
      [
        read(J + androidStarters[0]![0]),
        'withLiveStart(',
        'STT_PIPELINE_ALREADY_RUNNING',
      ],
      [
        read(J + androidStarters[1]![0]),
        'withLiveStart(',
        'KWS_PIPELINE_ALREADY_RUNNING',
      ],
      [
        read(iosStarters[0]![0]),
        'buf_acquire_start(',
        'STT_PIPELINE_ALREADY_RUNNING',
      ],
      [
        read(iosStarters[1]![0]),
        'buf_acquire_start(',
        'KWS_PIPELINE_ALREADY_RUNNING',
      ],
    ];
    for (const [src, acquire, busy] of pairs) {
      expect(src.indexOf(acquire)).toBeGreaterThan(0);
      expect(src.indexOf(busy)).toBeGreaterThan(src.indexOf(acquire));
    }
  });

  it('iOS the keyword spotting start holds no mutex at all (the engine registry and the pipeline tracker own the state)', () => {
    const body = objcMethod(read(iosStarters[1]![0]), iosStarters[1]![1]);
    expect(body).not.toMatch(/std::lock_guard|std::unique_lock/);
    expect(body).toContain('KwsPipelines().reserve(');
  });

  it.each([[iosStarters[0]![0], iosStarters[0]![1]]])(
    'iOS %s %s rejects under no pipeline lock',
    (file, method) => {
      const body = objcMethod(read(file), method);
      const lockRe = /std::lock_guard<std::mutex>\s+\w+\(\s*\w+_mutex\s*\)/g;
      let found = 0;
      for (const m of body.matchAll(lockRe)) {
        found++;
        // The scope the guard lives in: from the guard to its closing brace.
        let depth = 0;
        let end = body.length;
        for (let i = m.index! + m[0].length; i < body.length; i++) {
          const c = body[i];
          if (c === '{') depth++;
          else if (c === '}') {
            if (depth === 0) {
              end = i;
              break;
            }
            depth--;
          }
        }
        const scope = body.slice(m.index!, end);
        expect({ lock: m[0], rejects: /\breject\s*\(/.test(scope) }).toEqual({
          lock: m[0],
          rejects: false,
        });
      }
      expect(found).toBeGreaterThan(0);
    }
  );

  const androidWorkers = [
    'stt/pipeline/SttPipelineWorker.kt',
    'kws/pipeline/KwsStreamingPipelineWorker.kt',
    'vad/pipeline/VadPipelineWorker.kt',
    'diarization/pipeline/DiarizationStreamingPipelineWorker.kt',
    'enhancement/pipeline/EnhancementPipelineWorker.kt',
    'punctuation/pipeline/PunctuationPipelineWorker.kt',
  ];
  it.each(androidWorkers)(
    'Android %s gets its cursor from the start',
    (file) => {
      const src = read(J + file);
      // A live audio input comes with the pin of the start (LiveAudioInput), text with its cursor.
      expect(src).toMatch(
        /inputCursorId: Int,|private val input: LiveAudioInput,/
      );
      expect(src).not.toContain('createCursorHandle(');
      expect(src).not.toContain('createSegmentCursor(');
    }
  );

  const iosWorkers = [
    'ios/stt/pipeline/SttPipelineWorker.mm',
    'ios/kws/pipeline/KwsStreamingPipelineWorker.mm',
    'ios/vad/pipeline/VadPipelineWorker.mm',
    'ios/diarization/pipeline/DiarizationStreamingPipelineWorker.mm',
    'ios/enhancement/EnhancementPipelineWorker.mm',
  ];
  it.each(iosWorkers)(
    'iOS %s gets its cursor from the start and releases it when it never ran',
    (file) => {
      const src = read(file);
      expect(src).toContain('int inputCursorId,');
      expect(src).toContain('cursorId_ = inputCursorId;');
      expect(src).not.toContain('createCursorHandle(');
      const header = read(file.replace(/\.mm$/, '.h'));
      expect(header).toContain('public SoAudioStreamingWorker');
      expect(header + src).not.toContain('drainRemainingCommands');
      expect(src).toContain('SoAudioStreamingWorker(');
    }
  );

  it('the shared iOS audio worker returns the cursor even if never started', () => {
    const src = read('ios/livePipeline/SoStreamingWorker.cpp');
    expect(src).toMatch(
      /SoAudioStreamingWorker::~SoAudioStreamingWorker\(\) \{[^}]*releaseInput\(\)/
    );
    expect(src).toMatch(
      /void SoAudioStreamingWorker::releaseInput\(\) \{[^}]*releaseCursor\(cursorId_\)/
    );
    expect(src).not.toContain('createCursorHandle(');
  });

  it('the iOS punctuation worker gets its segment cursor from the start', () => {
    const src = read('ios/punctuation/bridge/SherpaOnnx+OnlinePunctuation.mm');
    expect(src).toContain('cursorId_ = inputCursorId;');
    expect(src).toContain('public SoStreamingWorker');
    expect(src).toContain('releaseSegmentCursor(cursorId_)');
    expect(src).not.toContain('createSegmentCursor(');
  });
});

/**
 * The segment-driven starters (offline-engine live overloads), the TTS live writer and the PCM
 * player check their buffers through the same shared C++, without a cursor (the PCM player opens
 * its pinned cursor in the check). They look nothing up, read no state and write no buffer code
 * from the shared check on.
 */
const androidSegmentStarters: Array<[string, string]> = [
  [
    'stt/facade/SherpaOnnxOfflineSttLivePipelineHelper.kt',
    'startSttOfflineLivePipeline',
  ],
  [
    'slid/facade/SherpaOnnxLanguageIdLivePipelineHelper.kt',
    'startLanguageIdOfflineLivePipeline',
  ],
  [
    'audiotagging/facade/SherpaOnnxAudioTaggingLivePipelineHelper.kt',
    'startAudioTaggingOfflineLivePipeline',
  ],
  [
    'speakeridentification/facade/SherpaOnnxSpeakerIdentificationLivePipelineHelper.kt',
    'startSpeakerIdentificationOfflineLivePipeline',
  ],
  [
    'enhancement/facade/SherpaOnnxEnhancementHelper.kt',
    'startEnhancementOfflineLivePipeline',
  ],
  [
    'separation/facade/SherpaOnnxSeparationHelper.kt',
    'startSeparationOfflineLivePipeline',
  ],
  ['tts/core/SherpaOnnxTtsCoordinator.kt', 'startTtsOfflineLivePipeline'],
  [
    'punctuation/facade/SherpaOnnxOfflinePunctuationLivePipelineHelper.kt',
    'startPunctuationOfflineLivePipeline',
  ],
  ['pcm/PcmPlayerService.kt', 'create'],
];

const iosSegmentStarters: Array<[string, string]> = [
  ['ios/stt/bridge/SherpaOnnx+STT.mm', 'startSttOfflineLivePipeline'],
  [
    'ios/slid/bridge/SherpaOnnx+LanguageIdLive.mm',
    'startLanguageIdOfflineLivePipeline',
  ],
  [
    'ios/audio-tagging/bridge/SherpaOnnx+AudioTaggingLive.mm',
    'startAudioTaggingOfflineLivePipeline',
  ],
  [
    'ios/speaker-identification/bridge/SherpaOnnx+SpeakerIdentificationLive.mm',
    'startSpeakerIdentificationOfflineLivePipeline',
  ],
  [
    'ios/enhancement/bridge/SherpaOnnx+EnhancementOffline.mm',
    'startEnhancementOfflineLivePipeline',
  ],
  [
    'ios/separation/bridge/SherpaOnnx+SeparationOffline.mm',
    'startSeparationOfflineLivePipeline',
  ],
  ['ios/tts/bridge/SherpaOnnx+TTSOnline.mm', 'startTtsOfflineLivePipeline'],
  [
    'ios/punctuation/bridge/SherpaOnnx+OfflinePunctuation.mm',
    'startPunctuationOfflineLivePipeline',
  ],
  ['ios/pcm/SherpaOnnx+PcmPlayer.mm', 'so_createPcmPlayer'],
];

describe('segment-driven starters, the TTS writer and the PCM player use the shared check', () => {
  it.each(androidSegmentStarters)(
    'Android %s %s checks its buffers in one LiveStart crossing',
    (file, fn) => {
      const body = kotlinFunction(read(J + file), fn);
      expect(body).toContain('promise.withLiveStart(');
      for (const needle of ANDROID_FORBIDDEN) {
        expect({ fn, needle, found: body.includes(needle) }).toEqual({
          fn,
          needle,
          found: false,
        });
      }
      const shared = body.slice(body.indexOf('promise.withLiveStart('));
      expect(shared).not.toMatch(BUFFER_CODE_LITERAL);
      // No error text is parsed for a code.
      expect(body).not.toContain(
        'startsWith("PIPELINE_OFFLINE_SEGMENTATION_REQUIRED'
      );
    }
  );

  it.each(iosSegmentStarters)(
    'iOS %s %s checks its buffers with buf_acquire_start and rejects under no lock',
    (file, method) => {
      const body = objcMethod(read(file), method);
      expect(body).toMatch(/SoRejectIfFailed\(\s*buf_acquire_start\(/);
      for (const needle of IOS_FORBIDDEN) {
        expect({ method, needle, found: body.includes(needle) }).toEqual({
          method,
          needle,
          found: false,
        });
      }
      const shared = body.slice(body.indexOf('buf_acquire_start('));
      expect(shared).not.toMatch(BUFFER_CODE_LITERAL);
    }
  );

  it.each(iosSegmentStarters.filter(([, m]) => m !== 'so_createPcmPlayer'))(
    'iOS %s %s leaves no registered pipeline behind when start() throws',
    (file, method) => {
      const body = objcMethod(read(file), method);
      expect(body).toContain('so_register_and_start_streaming_pipeline(');
      expect(body).not.toContain('worker->start();');
    }
  );

  it('the PCM player hands the pinned, placed cursor of the check to its drain', () => {
    const android = kotlinFunction(
      read(J + 'pcm/PcmPlayerService.kt'),
      'create'
    );
    expect(android).toContain('startUs = doubleArrayOf(startAtUs)');
    expect(android).toContain(
      'AcquiredLiveCursor(lease.claimPin(0), lease.claimCursor(0))'
    );
    const ios = objcMethod(
      read('ios/pcm/SherpaOnnx+PcmPlayer.mm'),
      'so_createPcmPlayer'
    );
    expect(ios).toContain('spec.startUs = startAtUs;');
    expect(ios).toContain('lease.claimCursor(0)');
  });
});

describe('a worker that started is not cleaned up by its starter', () => {
  it.each([
    ['stt/facade/SherpaOnnxOnlineSttHelper.kt', 'startSttPipeline'],
    ['kws/facade/SherpaOnnxKwsHelper.kt', 'startKwsPipeline'],
  ])(
    'Android %s %s releases the stream only when the worker never started',
    (file, fn) => {
      const body = kotlinFunction(read(J + file), fn);
      expect(body).toMatch(
        /onStarted = \{\s*workerStarted = true\s*lease\.claimInput\(0\)/
      );
      expect(body).toMatch(
        /if \(!workerStarted\) \{[\s\S]*?nativeReleaseStream\(/
      );
    }
  );

  it('the Android registry stops a started worker it cannot watch', () => {
    const src = read(J + 'audio/pipeline/StreamingPipelineRegistry.kt');
    const fn = src.slice(
      src.indexOf('fun registerAndStart('),
      src.indexOf('private fun watchCompletion(')
    );
    expect(fn).toMatch(
      /watchCompletion\(worker, moduleInvalidated\)\s*\} catch \(e: Throwable\) \{[\s\S]*?worker\.stop\(\)/
    );
  });

  it.each([
    'android/src/main/java/com/sherpaonnx/livePipeline/OfflineLivePipelineWorker.kt',
    'ios/livePipeline/OfflineLivePipelineWorker.mm',
  ])('%s undoes its setup and clears running when start() fails', (file) => {
    const src = read(file);
    // running is cleared first; each undo step is guarded so the original failure is rethrown.
    expect(src).toMatch(
      /running\.(set\(false\)|store\(false\));?[\s\S]*?detachCommitListeners?\(\)[\s\S]*?releaseCursors\(\)/
    );
  });
  it.each(['ios/stt/bridge/SherpaOnnx+OnlineSTT.mm'])(
    '%s stops a started worker instead of releasing its stream',
    (file) => {
      const src = read(file);
      expect(src).toMatch(/startedWorker = worker;/);
      expect(src).toMatch(
        /if \(startedWorker\) stopStartedWorker\(\); else (?:wrapper->releaseStream\(streamId\)|releaseUnstartedStream\(\));/
      );
    }
  );

  it('the iOS keyword spotting worker owns its stream and engine lease: it releases both itself, a starter never does', () => {
    const start = read('ios/kws/bridge/SherpaOnnx+KeywordSpotting.mm');
    const body = start.slice(start.indexOf('- (void)startKwsPipeline:'));
    expect(body).not.toMatch(/releaseStream\(/);
    const worker = read('ios/kws/pipeline/KwsStreamingPipelineWorker.mm');
    expect(worker).toMatch(
      /wrapper_->releaseStream\(streamId_\);[\s\S]*?wrapper_\.reset\(\);/
    );
  });

  it('the ios register helper stops a worker whose watcher cannot be created', () => {
    const src = read(
      'ios/pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.mm'
    );
    const fn = src.slice(
      src.indexOf('void so_register_and_start_streaming_pipeline(')
    );
    expect(fn).toMatch(
      /so_start_streaming_pipeline_completion_watcher\(module, pipelineId, worker\);\s*\} catch \(\.\.\.\) \{[\s\S]*?worker->stop\(\)[\s\S]*?worker->release\(\)[\s\S]*?so_drop_streaming_pipeline/
    );
  });
});
