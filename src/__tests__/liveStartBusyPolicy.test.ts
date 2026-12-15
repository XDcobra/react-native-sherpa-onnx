import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

const J = 'android/src/main/java/com/sherpaonnx/';

/**
 * The busy policy of a start, decided after the buffer check on both platforms: STT, KWS and
 * TTS run one stream per instance and refuse a second start (`<MODULE>_PIPELINE_ALREADY_RUNNING`);
 * every other starter stops the running pipeline of the instance first (stop, record, drop).
 */
describe('busy policy of the pipeline starters', () => {
  // [file, the shared check, the busy step]
  const reject: Array<[string, string, string]> = [
    [
      J + 'stt/facade/SherpaOnnxOnlineSttHelper.kt',
      'promise.withLiveStart(',
      'STT_PIPELINE_ALREADY_RUNNING',
    ],
    [
      J + 'stt/facade/SherpaOnnxOfflineSttLivePipelineHelper.kt',
      'promise.withLiveStart(',
      'STT_PIPELINE_ALREADY_RUNNING',
    ],
    [
      J + 'kws/facade/SherpaOnnxKwsHelper.kt',
      'promise.withLiveStart(',
      'KWS_PIPELINE_ALREADY_RUNNING',
    ],
    [
      J + 'tts/core/SherpaOnnxTtsCoordinator.kt',
      'promise.withLiveStart(',
      'TTS_PIPELINE_ALREADY_RUNNING',
    ],
    [
      'ios/stt/bridge/SherpaOnnx+OnlineSTT.mm',
      'buf_acquire_start(',
      'STT_PIPELINE_ALREADY_RUNNING',
    ],
    [
      'ios/stt/bridge/SherpaOnnx+STT.mm',
      'buf_acquire_start(so_start_codes::kStt',
      'STT_PIPELINE_ALREADY_RUNNING',
    ],
    [
      'ios/kws/bridge/SherpaOnnx+KeywordSpotting.mm',
      'buf_acquire_start(',
      'KWS_PIPELINE_ALREADY_RUNNING',
    ],
    [
      'ios/tts/bridge/SherpaOnnx+TTSOnline.mm',
      'buf_acquire_start(',
      'TTS_PIPELINE_ALREADY_RUNNING',
    ],
  ];
  it.each(reject)(
    '%s refuses a second start after the buffer check',
    (file, check, busy) => {
      const src = read(file);
      expect(src.indexOf(check)).toBeGreaterThan(0);
      expect(src.indexOf(busy, src.indexOf(check))).toBeGreaterThan(
        src.indexOf(check)
      );
    }
  );

  const stop: Array<[string, string, string]> = [
    [
      J + 'vad/facade/SherpaOnnxVadHelper.kt',
      'promise.withLiveStart(',
      'livePipelines.replaceActive(instanceId)',
    ],
    [
      J + 'diarization/facade/SherpaOnnxDiarizationHelper.kt',
      'promise.withLiveStart(',
      'livePipelines.replaceActive(instanceId)',
    ],
    [
      J + 'enhancement/facade/SherpaOnnxEnhancementHelper.kt',
      'ENHANCEMENT_ONLINE_START,',
      'onlinePipelines.replaceActive(instanceId)',
    ],
    [
      J + 'enhancement/facade/SherpaOnnxEnhancementHelper.kt',
      'ENHANCEMENT_OFFLINE_LIVE_START,',
      'livePipelines.replaceActive(instanceId)',
    ],
    [
      J + 'separation/facade/SherpaOnnxSeparationHelper.kt',
      'promise.withLiveStart(',
      'livePipelines.replaceActive(instanceId)',
    ],
    [
      J + 'slid/facade/SherpaOnnxLanguageIdLivePipelineHelper.kt',
      'promise.withLiveStart(',
      'livePipelines.replaceActive(instanceId)',
    ],
    [
      J + 'audiotagging/facade/SherpaOnnxAudioTaggingLivePipelineHelper.kt',
      'promise.withLiveStart(',
      'livePipelines.replaceActive(instanceId)',
    ],
    [
      J +
        'speakeridentification/facade/SherpaOnnxSpeakerIdentificationLivePipelineHelper.kt',
      'promise.withLiveStart(',
      'livePipelines.replaceActive(instanceId)',
    ],
    [
      J + 'punctuation/facade/SherpaOnnxOnlinePunctuationHelper.kt',
      'promise.withLiveStart(',
      'livePipelines.replaceActive(instanceId)',
    ],
    [
      J +
        'punctuation/facade/SherpaOnnxOfflinePunctuationLivePipelineHelper.kt',
      'promise.withLiveStart(',
      'livePipelines.replaceActive(instanceId)',
    ],
    [
      'ios/vad/bridge/SherpaOnnx+VAD.mm',
      'buf_acquire_start(',
      'VadPipelines().replaceActive(',
    ],
    [
      'ios/diarization/bridge/SherpaOnnx+DiarizationStreaming.mm',
      'buf_acquire_start(',
      'DiarizationLivePipelines().replaceActive(',
    ],
    [
      'ios/enhancement/bridge/SherpaOnnx+EnhancementOnline.mm',
      'buf_acquire_start(',
      'EnhancementOnlinePipelines().replaceActive(',
    ],
    [
      'ios/enhancement/bridge/SherpaOnnx+EnhancementOffline.mm',
      'buf_acquire_start(so_start_codes::kEnhancement',
      'EnhancementOfflinePipelines().replaceActive(',
    ],
    [
      'ios/separation/bridge/SherpaOnnx+SeparationOffline.mm',
      'buf_acquire_start(',
      'SeparationLivePipelines().replaceActive(',
    ],
    [
      'ios/slid/bridge/SherpaOnnx+LanguageIdLive.mm',
      'buf_acquire_start(',
      'SlidLivePipelines().replaceActive(',
    ],
    [
      'ios/audio-tagging/bridge/SherpaOnnx+AudioTaggingLive.mm',
      'buf_acquire_start(',
      'AudioTaggingLivePipelines().replaceActive(',
    ],
    [
      'ios/speaker-identification/bridge/SherpaOnnx+SpeakerIdentificationLive.mm',
      'buf_acquire_start(',
      'SpeakerIdentificationPipelines().replaceActive(',
    ],
    [
      'ios/punctuation/bridge/SherpaOnnx+OnlinePunctuation.mm',
      'buf_acquire_start(',
      'StreamingPunctuationPipelines().replaceActive(',
    ],
    [
      'ios/punctuation/bridge/SherpaOnnx+OfflinePunctuation.mm',
      'buf_acquire_start(so_start_codes::kPunctuation, specs, ids, 3',
      'PunctuationLivePipelines().replaceActive(',
    ],
  ];
  it.each(stop)(
    '%s stops the old pipeline only after the buffer check',
    (file, check, busy) => {
      const src = read(file);
      const at = src.indexOf(check);
      expect(at).toBeGreaterThan(0);
      expect(src.indexOf(busy, at)).toBeGreaterThan(at);
    }
  );

  // The same replace path everywhere: an old pipeline that did not stop within the wait keeps the
  // engine and the new start is refused with the module's `<MODULE>_PIPELINE_ALREADY_RUNNING`.
  it.each(stop)(
    '%s refuses the start when the old pipeline did not stop in time',
    (file, check, busy) => {
      const src = read(file);
      const at = src.indexOf(busy, src.indexOf(check));
      const after = src.slice(at, at + 700);
      // A code constant of the module (Kotlin `PIPELINE_ALREADY_RUNNING`, C++ `kErrPipelineAlreadyRunning`).
      expect(after).toMatch(/PIPELINE_ALREADY_RUNNING|PipelineAlreadyRunning/);
    }
  );

  // The replaced pipeline reports its end like every streaming pipeline
  // (`streamingPipelineCompleted`, reason `stopped`): every replace starter registers a
  // completion that sends the event.
  it.each(stop)(
    '%s sends the completion event of the pipeline it starts',
    (file, check) => {
      const src = read(file);
      if (file.startsWith('ios/')) {
        expect(src).toMatch(
          /so_register_and_start_streaming_pipeline\(|so_start_streaming_pipeline_completion_watcher\(/
        );
      } else {
        const at = src.indexOf('registerAndStart(', src.indexOf(check));
        expect(at).toBeGreaterThan(0);
        expect(src.slice(at, at + 600)).toMatch(
          /completion ->[\s\S]*(emitPipelineCompletedEvent|StreamingPipelineEvents\.emitCompleted)\(/
        );
      }
    }
  );

  it('the shared helpers stop, record and drop the old pipeline', () => {
    const ios = read('ios/livePipeline/SoInstancePipelines.h');
    expect(ios).toMatch(
      /so_mark_streaming_pipeline_stop_requested[\s\S]*worker->stop\(\)[\s\S]*so_record_stopped_streaming_pipeline[\s\S]*so_drop_streaming_pipeline/
    );
    const android = read(J + 'livePipeline/InstancePipelines.kt');
    expect(android).toContain('ActivePipelineStop.stopForReplace(');
  });

  // One payload: only the shared Kotlin helper builds and sends `streamingPipelineCompleted`.
  it('only StreamingPipelineEvents.kt sends streamingPipelineCompleted on Android', () => {
    const walk = (dir: string): string[] =>
      fs.readdirSync(dir, { withFileTypes: true }).flatMap((d) => {
        const p = path.join(dir, d.name);
        if (d.isDirectory()) return walk(p);
        return p.endsWith('.kt') ? [p] : [];
      });
    const offenders = walk(path.join(root, J))
      .filter((p) => !p.endsWith('livePipeline/StreamingPipelineEvents.kt'))
      .filter((p) =>
        /"streamingPipelineCompleted"/.test(fs.readFileSync(p, 'utf8'))
      )
      .map((p) => path.relative(root, p));
    expect(offenders).toEqual([]);
    expect(read(J + 'livePipeline/StreamingPipelineEvents.kt')).toContain(
      '.emit("streamingPipelineCompleted", payload)'
    );
  });
});
