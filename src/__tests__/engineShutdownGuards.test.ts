import { readFileSync, readdirSync } from 'fs';
import { join } from 'path';

const root = join(__dirname, '..', '..');
const read = (path: string) =>
  readFileSync(join(root, path), 'utf8').replace(
    /\/\/[^\n]*|\/\*[\s\S]*?\*\//g,
    ''
  );

it('guards every JNI shutdown and keeps both registries of paired modules', () => {
  const dir = 'android/src/main/cpp/jni';
  const sources = readdirSync(join(root, dir), { recursive: true })
    .map(String)
    .filter((f) => f.endsWith('.cpp'))
    .map((f) => read(join(dir, f)))
    .join('\n');
  const shutdowns = [
    ...sources.matchAll(/_nativeShutdownAll\([^)]*\)\s*\{([\s\S]*?)\n\}/g),
  ];
  expect(shutdowns.length).toBeGreaterThanOrEqual(15);
  for (const [, body] of shutdowns) expect(body).toContain('JniShutdownAll(');
  const registries = [
    ...sources.matchAll(/JniUnloadEngine\(env,\s*([^,]+),/g),
  ].map((m) => m[1]!);
  const guarded = shutdowns.flatMap(([, body]) =>
    [...body!.matchAll(/JniShutdownAll\(([^;]+)\);/g)].flatMap((m) =>
      m[1]!
        .split(',')
        .slice(1)
        .map((r) => r.trim())
    )
  );
  expect(new Set(registries).size).toBeGreaterThanOrEqual(18);
  expect(guarded.sort()).toEqual(registries.sort());
  for (const name of registries) {
    for (const method of ['reinit', 'remove', 'removeAll']) {
      expect(sources).not.toContain(`${name}.${method}(`);
    }
  }
  const shared = read(join(dir, 'jni_engine_registry.h'));
  expect(shared).toContain('SoRemoveGuarded(');
  expect(shared).toContain('SoRemoveAllGuarded(');
});

it('invalidates every registry leased by the iOS engine bridges', () => {
  const module = read('ios/SherpaOnnx.mm');
  const invalidate = module.slice(
    module.indexOf('- (void)invalidate'),
    module.indexOf('- (void)setBridge:')
  );
  const bridges = readdirSync(join(root, 'ios'), { recursive: true })
    .map(String)
    .filter((f) => f.endsWith('.mm'))
    .map((f) => read(join('ios', f)))
    .join('\n');
  const calls = [
    ...invalidate.matchAll(/(sherpaonnx_\w+_invalidate\w*)\(\);/g),
  ];
  let cleanup = invalidate;
  for (const [, name] of calls) {
    const start = bridges.indexOf(`void ${name}(void) {`);
    expect(start).toBeGreaterThanOrEqual(0);
    cleanup += bridges.slice(start, bridges.indexOf('\n}', start));
  }
  const registries = [
    ...bridges.matchAll(/SoRemoveOrReject\(reject,\s*[^,]+,\s*([^,]+),/g),
  ].map((m) => m[1]!);
  expect(new Set(registries).size).toBeGreaterThanOrEqual(18);
  const guarded = [
    ...cleanup.matchAll(/SoShutdownEngines\(([^;]+)\);/g),
  ].flatMap((m) =>
    m[1]!
      .split(',')
      .slice(1)
      .map((r) => r.trim())
  );
  expect(guarded.sort()).toEqual(registries.sort());
  expect(read('ios/common/SoShutdown.h')).toContain('SoRemoveAllGuarded(');
});

it('covers starts that register after the old module shuts down', () => {
  const module = read('ios/SherpaOnnx.mm');
  expect(module).toContain(
    '_pipelineInvalidated = sherpaonnx::SoNewPipelineInvalidation()'
  );
  expect(module).toContain('_pipelineInvalidated->store(true)');
  const watcher = read(
    'ios/pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.mm'
  );
  expect(watcher).toMatch(
    /invalidated = module\.pipelineInvalidated;[\s\S]*?invalidated->load\(\)[\s\S]*?worker->stop\(\)/
  );

  const android = read(
    'android/src/main/java/com/sherpaonnx/SherpaOnnxModule.kt'
  );
  const invalidate = android.slice(
    android.indexOf('override fun invalidate()'),
    android.indexOf('override fun testSherpaInit(')
  );
  expect(android).toContain(
    'private val pipelinesInvalidated = AtomicBoolean(false)'
  );
  expect(invalidate).toContain(
    'StreamingPipelineRegistry.invalidate(pipelinesInvalidated)'
  );
  expect(invalidate).toContain('separationHelper.shutdown()');
});
