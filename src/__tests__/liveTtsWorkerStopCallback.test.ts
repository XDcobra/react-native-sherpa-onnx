/**
 * The live TTS pipeline workers generate with a callback that ends the model as soon as the
 * pipeline is stopped. A plain generate call has no cancel point, so a stop would wait for
 * the whole segment. Text heuristic over the worker sources.
 */
import * as fs from 'fs';
import * as path from 'path';

const ROOT = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(ROOT, p), 'utf8');

describe('live TTS pipeline workers stop inside a segment', () => {
  it('android worker uses the progress natives with a stop-aware callback', () => {
    const src = read(
      'android/src/main/java/com/sherpaonnx/tts/pipeline/TtsOfflineLivePipelineWorker.kt'
    );
    // One generate native; a progress callback switches it to the streaming run.
    expect(src).toMatch(/TtsNative\.nativeGenerate\(/);
    expect(src).toMatch(/progressCallback = continueUnlessStopped/);
    expect(src).not.toMatch(/progressCallback = null/);
    expect(src).toMatch(/if \(isStopRequested\) 0 else 1/);
  });

  it('ios worker streams with a callback that returns 0 on stop', () => {
    const src = read('ios/tts/pipeline/TtsOfflineLivePipelineWorker.mm');
    expect(src).not.toMatch(/engine_->generate\(/);
    expect(src).toMatch(/engine_->generateStream\(/);
    expect(src).toMatch(/isStopRequested\(\) \? 0 : 1/);
  });
});
