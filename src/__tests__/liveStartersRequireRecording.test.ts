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

  it('Android VAD rejects a finalized input and output', () => {
    const codes = read(
      'android/src/main/java/com/sherpaonnx/vad/core/VadErrorCodes.kt'
    );
    expect(codes).toContain(
      'BUFFER_NOT_RECORDING = "VAD_BUFFER_NOT_RECORDING"'
    );
    const src = read(
      'android/src/main/java/com/sherpaonnx/vad/facade/SherpaOnnxVadHelper.kt'
    );
    expect(src).toContain('inEntry.state != ');
    expect(src).toContain('outEntry.state != ');
    expect(src.match(/VadErrorCodes\.BUFFER_NOT_RECORDING/g)).toHaveLength(2);
  });

  it('Android streaming diarization rejects a finalized input and output', () => {
    const codes = read(
      'android/src/main/java/com/sherpaonnx/diarization/core/DiarizationErrorCodes.kt'
    );
    expect(codes).toContain(
      'DIARIZATION_BUFFER_NOT_RECORDING = "DIARIZATION_BUFFER_NOT_RECORDING"'
    );
    const src = read(
      'android/src/main/java/com/sherpaonnx/diarization/facade/SherpaOnnxDiarizationHelper.kt'
    );
    expect(src.match(/DIARIZATION_BUFFER_NOT_RECORDING/g)).toHaveLength(2);
  });

  it('iOS VAD and streaming diarization reject a finalized input and output', () => {
    const vad = read('ios/vad/bridge/SherpaOnnx+VAD.mm');
    expect(vad.match(/@"VAD_BUFFER_NOT_RECORDING"/g)).toHaveLength(2);
    expect(vad).toContain('liveAudio->state != PaLiveEntry::RECORDING');
    expect(vad).toContain('segEntry->state == SegLiveEntry::RECORDING');
    const diar = read(
      'ios/diarization/bridge/SherpaOnnx+DiarizationStreaming.mm'
    );
    expect(diar.match(/@"DIARIZATION_BUFFER_NOT_RECORDING"/g)).toHaveLength(2);
    expect(diar).toContain('inEntry->state != PaLiveEntry::RECORDING');
    expect(diar).toContain('segEntry->state == SegLiveEntry::RECORDING');
    // The segment state is read under the entry lock, outside g_seg_mutex.
    for (const src of [vad, diar]) {
      expect(src).toContain(
        'std::lock_guard<std::mutex> entryLock(segEntry->lock)'
      );
      expect(src).not.toContain('segIt->second->state');
    }
  });

  it('streaming enhancement rejects a finalized input and output with the same code on both platforms', () => {
    const android = read(
      'android/src/main/java/com/sherpaonnx/enhancement/facade/SherpaOnnxEnhancementHelper.kt'
    );
    expect(android).toContain('inputEntry.state != LiveEntry.State.RECORDING');
    expect(android).toContain('outputEntry.state != LiveEntry.State.RECORDING');
    expect(
      android.match(
        /ENHANCEMENT_PIPELINE_BUFFER_NOT_RECORDING,\s+"(Input|Output) buffer is not in recording state"/g
      )
    ).toHaveLength(2);
    const ios = read('ios/enhancement/bridge/SherpaOnnx+EnhancementOnline.mm');
    expect(ios).toContain('inputEntry->state != PaLiveEntry::RECORDING');
    expect(ios).toContain('outputEntry->state != PaLiveEntry::RECORDING');
    expect(
      ios.match(
        /@"ENHANCEMENT_PIPELINE_BUFFER_NOT_RECORDING", @"(Input|Output) buffer is not in recording state"/g
      )
    ).toHaveLength(2);
    expect(ios).not.toContain('Input buffer is already finalized');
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
    expect(
      android.indexOf('stopAndRemovePipelineInternal(oldPid)')
    ).toBeGreaterThan(android.indexOf('VadErrorCodes.BUFFER_NOT_RECORDING'));
    const ios = read('ios/vad/bridge/SherpaOnnx+VAD.mm');
    expect(ios.indexOf('staleWorker->stop()')).toBeGreaterThan(
      ios.indexOf('@"VAD_BUFFER_NOT_RECORDING"')
    );
  });

  it('Android offline STT and punctuation live overloads reject like iOS', () => {
    const stt = read(
      'android/src/main/java/com/sherpaonnx/stt/facade/SherpaOnnxOfflineSttLivePipelineHelper.kt'
    );
    expect(stt).toContain('audioEntry.state != ');
    expect(stt).toContain('textEntry.state != ');
    expect(
      stt.match(
        /"STT_INVALID_ARGUMENT", "(Input|Output) live .* is not in recording state/g
      )
    ).toHaveLength(2);
    const punct = read(
      'android/src/main/java/com/sherpaonnx/punctuation/facade/SherpaOnnxOfflinePunctuationLivePipelineHelper.kt'
    );
    expect(punct).toContain('textInEntry.state != ');
    expect(punct).toContain('textOutEntry.state != ');
    expect(punct.match(/is not in recording state/g)).toHaveLength(2);

    const iosStt = read('ios/stt/bridge/SherpaOnnx+STT.mm');
    expect(iosStt.match(/is not in recording state/g)).toHaveLength(2);
    const iosPunct = read(
      'ios/punctuation/bridge/SherpaOnnx+OfflinePunctuation.mm'
    );
    expect(iosPunct.match(/is not in recording state/g)).toHaveLength(2);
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
