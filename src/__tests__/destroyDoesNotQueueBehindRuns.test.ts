/**
 * A destroy resolves at once (v2.1: the native remove is deferred-free), so on Android it must not
 * queue behind a run of the same instance on the module's keyed runner. Every engine destroy of
 * a module that migrated to the shared init core goes through runOffModuleDestroy
 * (InstanceSerialRunner.runDestroy: after the inits and destroys before it, not after the runs);
 * an init goes through runOffModuleInit (after everything before it).
 */
import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const J = 'android/src/main/java/com/sherpaonnx';
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

const MIGRATED = [
  'destroyStt',
  'destroyStreamingStt',
  'destroyTts',
  'destroyKws',
  'destroyAudioTagging',
  'destroyLanguageId',
  'destroyDiarization',
  'destroyStreamingDiarization',
  'destroySpeakerEmbeddingExtractor',
  'destroySeparation',
  'destroyEnhancement',
  'destroyStreamingEnhancement',
  'destroyPunctuation',
  'destroyStreamingPunctuation',
  'destroyVad',
];

function bodyOf(src: string, fn: string): string {
  const at = src.indexOf(`override fun ${fn}(`);
  expect(at).toBeGreaterThanOrEqual(0);
  const next = src.indexOf('\n  override fun ', at + 1);
  return src.slice(at, next < 0 ? undefined : next);
}

describe('an engine destroy does not queue behind a run', () => {
  const module = read(`${J}/SherpaOnnxModule.kt`);

  it.each(MIGRATED)('%s uses runOffModuleDestroy', (fn) => {
    const body = bodyOf(module, fn);
    expect(body).toContain('runOffModuleDestroy(');
    expect(body).not.toContain('runOffModuleThread(');
  });

  it('the runner keeps destroys off the run chain and orders every block after a destroy', () => {
    const runner = read(`${J}/lifecycle/InstanceSerialRunner.kt`);
    expect(runner).toMatch(/Kind\.DESTROY\) current\.life else current\.all/);
    expect(runner).toMatch(
      /Kind\.DESTROY -> Tails\(current\.all\.thenCombine\(next\)/
    );
    expect(module).toMatch(/modelLifecycleRunner\.runDestroy\(key, it\)/);
    expect(module).toMatch(/modelLifecycleRunner\.runInit\(key, it\)/);
  });
});
