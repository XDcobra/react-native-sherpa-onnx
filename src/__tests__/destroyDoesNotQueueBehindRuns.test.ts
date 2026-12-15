/**
 * A destroy resolves at once (v2.1: the native remove is deferred-free), so on Android it must not
 * queue behind a run of the same instance (template v2.4): init, re-init and destroy go through the
 * lifecycle chain (runOffModuleInit / runOffModuleThread), offline runs, live starts and chunk calls
 * of a migrated module go through the run chain (runOffModuleRun).
 */
import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const J = 'android/src/main/java/com/sherpaonnx';
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

const NEW_MODULE_RUNS: Array<[string, string]> = [
  ['startKwsPipeline', 'kws'],
  ['tagAudioOffline', 'audioTagging'],
  ['startAudioTaggingOfflineLivePipeline', 'audioTagging'],
  ['identifyLanguageOffline', 'languageId'],
  ['labelLanguageIdOfflineSegments', 'languageId'],
  ['startLanguageIdOfflineLivePipeline', 'languageId'],
  ['reclusterDiarization', 'diarization'],
  ['getDiarizationClusterEmbeddings', 'diarization'],
  ['startStreamingDiarizationPipeline', 'streamingDiarization'],
  ['feedStreamingDiarization', 'streamingDiarization'],
  ['flushStreamingDiarization', 'streamingDiarization'],
  ['resetStreamingDiarization', 'streamingDiarization'],
];

const DESTROYS = [
  'destroyKws',
  'destroyAudioTagging',
  'destroyLanguageId',
  'destroyDiarization',
  'destroyStreamingDiarization',
  'destroyOcr',
];

function bodyOf(src: string, fn: string): string {
  const at = src.indexOf(`override fun ${fn}(`);
  expect(at).toBeGreaterThanOrEqual(0);
  const next = src.indexOf('\n  override fun ', at + 1);
  return src.slice(at, next < 0 ? undefined : next);
}

describe('lifecycle and runs are separate queues (v2.4)', () => {
  const module = read(`${J}/SherpaOnnxModule.kt`);

  it('has one instance queue mechanism', () => {
    expect(module).not.toContain('runOffModuleDestroy');
    expect(module).not.toMatch(/modelLifecycleRunner\.run(Init|Destroy)/);
  });

  it.each(DESTROYS)('%s runs on the lifecycle chain', (fn) => {
    expect(bodyOf(module, fn)).toContain('runOffModuleThread(');
  });

  it.each([
    ['ocrRecognize', 'ocr'],
    ['diarizeOffline', 'diarization'],
  ])('%s runs on the run chain with cleanup on shutdown', (fn, key) => {
    const body = bodyOf(module, fn);
    expect(body.replace(/\s/g, '')).toContain(
      `runOffModuleRunAccepted("${key}:$instanceId"`
    );
    expect(body).toContain('onDropped');
    expect(body).not.toContain('runOffModuleThread(');
  });

  it.each(NEW_MODULE_RUNS)('%s runs on the run chain', (fn, key) => {
    const body = bodyOf(module, fn);
    expect(body).toContain(`runOffModuleRun("${key}:$instanceId"`);
    expect(body).not.toContain('runOffModuleThread(');
  });
});
