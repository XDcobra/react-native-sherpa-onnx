import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

const J = 'android/src/main/java/com/sherpaonnx/';
const C = 'android/src/main/cpp/';

/**
 * A running pipeline whose input goes away (released, or a live audio buffer moved) ends instead
 * of waiting for more input forever. One shared look decides it on both platforms
 * (`cpp/common/LiveInputState.h`); these guards keep every worker on it.
 */
describe('a pipeline input that goes away while the pipeline runs', () => {
  it('Kotlin mirrors the shared codes and messages', () => {
    const cpp = read(C + 'common/LiveInputState.h');
    const kt = read(J + 'livePipeline/LiveInput.kt');
    for (const code of ['TEXT_BUFFER_NOT_FOUND', 'SEGMENT_BUFFER_NOT_FOUND']) {
      expect(cpp).toContain(`"${code}"`);
    }
    expect(cpp).toContain('kSoBufferInvalidatedCode');
    expect(kt).toContain('PipelineAudioErrorCodes.BUFFER_INVALIDATED');
    expect(kt).toContain('TextErrorCodes.BUFFER_NOT_FOUND');
    expect(kt).toContain('SegmentErrorCodes.BUFFER_NOT_FOUND');
    for (const tail of [
      ' was released or moved while the pipeline ran',
      ' was released while the pipeline ran',
    ]) {
      expect(cpp).toContain(tail);
      expect(kt).toContain(tail);
    }
    for (const kind of ['audio', 'text', 'segment']) {
      expect(kt).toContain(`"Input live ${kind} buffer $bufferId`);
    }
    expect(cpp).toContain('"Input live "');
  });

  // [file, the look after an empty drain]
  const cursorWorkers: Array<[string, string]> = [
    [J + 'stt/pipeline/SttPipelineWorker.kt', 'input.cursorDone()'],
    [J + 'kws/pipeline/KwsStreamingPipelineWorker.kt', 'input.cursorDone()'],
    [J + 'vad/pipeline/VadPipelineWorker.kt', 'input.cursorDone()'],
    [
      J + 'diarization/pipeline/DiarizationStreamingPipelineWorker.kt',
      'input.cursorDone()',
    ],
    [
      J + 'enhancement/pipeline/EnhancementPipelineWorker.kt',
      'input.cursorDone()',
    ],
    [
      'ios/stt/pipeline/SttPipelineWorker.mm',
      'so_live_audio_cursor_done(inputEntry_, cursorId_)',
    ],
    [
      'ios/kws/pipeline/KwsStreamingPipelineWorker.mm',
      'so_live_audio_cursor_done(inputEntry_, cursorId_)',
    ],
    [
      'ios/vad/pipeline/VadPipelineWorker.mm',
      'so_live_audio_cursor_done(inputEntry_, cursorId_)',
    ],
    [
      'ios/diarization/pipeline/DiarizationStreamingPipelineWorker.mm',
      'so_live_audio_cursor_done(inputEntry_, cursorId_)',
    ],
    [
      'ios/enhancement/EnhancementPipelineWorker.mm',
      'so_live_audio_cursor_done(inputEntry_, cursorId_)',
    ],
    [
      J + 'punctuation/pipeline/PunctuationPipelineWorker.kt',
      'inputEntry.inputDone()',
    ],
    [
      'ios/punctuation/bridge/SherpaOnnx+OnlinePunctuation.mm',
      'so_live_text_input_done(input_)',
    ],
  ];
  it.each(cursorWorkers)(
    '%s ends, waits or fails through the shared look',
    (file, look) => {
      const src = read(file);
      expect(src).toContain(look);
      // The old look read a gone input as recording (Android) or never saw it go (iOS).
      expect(src).not.toContain('inputEntry_->state == PaLiveEntry::FINISHED');
      expect(src).not.toContain('inputEntry.state == LiveEntry.State.FINISHED');
      // Android reads through the pin of its start, never by id per chunk.
      expect(src).not.toContain('inputEntry.drainCursorInto(');
      expect(src).not.toContain('inputEntry.releaseCursor(');
    }
  );

  it('the segment-driven base looks at every input when it finds nothing to read', () => {
    const kt = read(J + 'livePipeline/OfflineLivePipelineWorker.kt');
    expect(kt).toMatch(/if \(drained == null\) throwIfInputGone\(\)/);
    expect(kt).toContain('audioInput.audio.inputState()');
    expect(kt).toContain('LiveInputGone.segment(');
    expect(kt).toContain('LiveInputGone.text(');
    const mm = read('ios/livePipeline/OfflineLivePipelineWorker.mm');
    expect(mm).toMatch(/if \(!hasSegment\) throwIfInputGone\(\);/);
    expect(mm).toContain('pa_live_entry_input_state(audioInput_');
    expect(mm).toContain('txt_live_entry_input_state(textInput_');
    expect(mm).toContain('seg_live_input_state(audioSegmentInputBufferId_)');
  });

  it('Android segment-driven workers read samples through the pin of their start', () => {
    for (const file of [
      'stt/pipeline/SttOfflineLivePipelineWorker.kt',
      'slid/pipeline/SlidOfflineLivePipelineWorker.kt',
      'audiotagging/pipeline/AudioTaggingOfflineLivePipelineWorker.kt',
      'speakeridentification/pipeline/SpeakerIdentificationOfflineLivePipelineWorker.kt',
      'enhancement/pipeline/EnhancementOfflineLivePipelineWorker.kt',
      'separation/pipeline/SeparationOfflineLivePipelineWorker.kt',
    ]) {
      const src = read(J + file);
      expect(src).toContain('audioInputRef.audio.samplesSlice(');
      expect(src).not.toContain('getSamplesSlice(');
    }
  });

  it('every Android start of a live audio input pins it for the worker', () => {
    const facades = [
      'stt/facade/SherpaOnnxOnlineSttHelper.kt',
      'stt/facade/SherpaOnnxOfflineSttLivePipelineHelper.kt',
      'kws/facade/SherpaOnnxKwsHelper.kt',
      'vad/facade/SherpaOnnxVadHelper.kt',
      'diarization/facade/SherpaOnnxDiarizationHelper.kt',
      'enhancement/facade/SherpaOnnxEnhancementHelper.kt',
      'separation/facade/SherpaOnnxSeparationHelper.kt',
      'slid/facade/SherpaOnnxLanguageIdLivePipelineHelper.kt',
      'audiotagging/facade/SherpaOnnxAudioTaggingLivePipelineHelper.kt',
      'speakeridentification/facade/SherpaOnnxSpeakerIdentificationLivePipelineHelper.kt',
    ];
    for (const file of facades) {
      const src = read(J + file);
      const specs = src.match(
        /LiveBufferSpec\(\s*LiveBufKind\.LIVE_AUDIO,\s*LiveBufRole\.IN[^)]*\)/g
      );
      expect(specs).not.toBeNull();
      for (const spec of specs!) expect(spec).toContain('pin = true');
      expect(src).toContain('lease.liveAudioInput(0, ');
      expect(src).toContain('lease.claimInput(0)');
    }
  });

  it('the Kotlin entry handles read a gone id as GONE, never as recording', () => {
    for (const file of [
      'audio/pipeline/LiveEntry.kt',
      'text/pipeline/LiveTextEntry.kt',
      'segment/pipeline/LiveSegmentEntry.kt',
    ]) {
      const src = read(J + file);
      expect(src).toContain('enum class State { RECORDING, FINISHED, GONE }');
      expect(src).toMatch(
        /1 -> State\.FINISHED\s*0 -> State\.RECORDING\s*else -> State\.GONE/
      );
    }
  });
});
