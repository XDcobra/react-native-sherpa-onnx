/**
 * Guards CATALOG_DERIVATION_REVISION: the stored catalog caches are only derived
 * again when the revision changes, so a change to the detect rules or to the
 * derivation without a bump would leave stale fields in every existing cache.
 *
 * When this fails: bump CATALOG_DERIVATION_REVISION in catalogDerivation.ts and
 * paste the new digest below.
 */
import { createHash } from 'crypto';
import { readdirSync, readFileSync, statSync } from 'fs';
import { join, relative } from 'path';
import { CATALOG_DERIVATION_REVISION } from '../catalogDerivation';

const ROOT = join(__dirname, '..', '..', '..');
const SOURCES = [
  'android/src/main/cpp/jni/model_detect',
  'android/src/main/cpp/common/DetectResultValue.h',
  'android/src/main/cpp/common/DetectedModelsJsValue.h',
  'ios/detect',
  'src/download/catalogHints.ts',
  'src/download/catalogDetectCategories.ts',
  'src/download/qnnRelease.ts',
];

function files(path: string): string[] {
  if (statSync(path).isFile()) {
    return [path];
  }
  // Hidden files (.DS_Store and the like) are not sources and differ per machine.
  return readdirSync(path)
    .filter((name) => !name.startsWith('.'))
    .sort()
    .flatMap((name) => files(join(path, name)));
}

function digest(): string {
  const hash = createHash('sha256');
  for (const source of SOURCES) {
    for (const file of files(join(ROOT, source))) {
      hash.update(relative(ROOT, file));
      hash.update(readFileSync(file, 'utf8').replace(/\r\n/g, '\n'));
    }
  }
  return hash.digest('hex');
}

const EXPECTED = {
  revision: 19,
  digest: 'f50c56b57bbe9bb9605e889e93107eeb107474f1caead61804a11dce2652ab86',
};

describe('catalog derivation revision', () => {
  it('is bumped together with the detect and derivation sources', () => {
    expect({ revision: CATALOG_DERIVATION_REVISION, digest: digest() }).toEqual(
      EXPECTED
    );
  });
});
