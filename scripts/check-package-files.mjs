#!/usr/bin/env node
/**
 * Checks that the npm package contains the prebuilt and script inputs needed for
 * app builds, plus the packaged QNN probe model:
 * - the prebuilt release tags that `scripts/setup-ios-framework.sh` and
 *   `android/prebuilt-versions.gradle` resolve downloads from (a missing tag
 *   silently drops that prebuilt, e.g. iOS then builds without FFmpeg);
 * - the ONNX Runtime headers the iOS pod compiles against
 *   (`third_party/onnxruntime/include`; Android takes them from the AAR);
 * - the iOS setup and PDFium hook scripts, and the Android QNN probe asset.
 *
 * Usage:
 *   node scripts/check-package-files.mjs          # runs `npm pack --dry-run`
 *   node scripts/check-package-files.mjs --sources # only checks the files exist
 *
 * Needs the `third_party/onnxruntime` submodule (headers) to be checked out.
 */

import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.join(__dirname, '..');

const REQUIRED = [
  'scripts/ios-embed-pdfium.sh',
  'scripts/setup-ios-framework.sh',
  'android/src/main/assets/testModels/qnn_multi_ctx_embed.onnx',
  'third_party/sherpa-onnx-prebuilt/IOS_RELEASE_TAG',
  'third_party/sherpa-onnx-prebuilt/ANDROID_RELEASE_TAG',
  'third_party/ffmpeg_prebuilt/IOS_RELEASE_TAG',
  'third_party/ffmpeg_prebuilt/IOS_VSW_RELEASE_TAG',
  'third_party/ffmpeg_prebuilt/ANDROID_RELEASE_TAG',
  'third_party/ffmpeg_prebuilt/ANDROID_VSW_RELEASE_TAG',
  'third_party/libarchive_prebuilt/IOS_RELEASE_TAG',
  'third_party/libarchive_prebuilt/ANDROID_RELEASE_TAG',
  'third_party/lexbor_prebuilt/IOS_RELEASE_TAG',
  'third_party/lexbor_prebuilt/ANDROID_RELEASE_TAG',
  'third_party/libwebp_prebuilt/IOS_RELEASE_TAG',
  'third_party/libwebp_prebuilt/ANDROID_RELEASE_TAG',
  'third_party/libyuv_prebuilt/IOS_RELEASE_TAG',
  'third_party/libyuv_prebuilt/ANDROID_RELEASE_TAG',
  'third_party/pdfium_prebuilt/IOS_RELEASE_TAG',
  'third_party/pdfium_prebuilt/ANDROID_RELEASE_TAG',
  'third_party/onnxruntime_prebuilt/ANDROID_RELEASE_TAG',
  'third_party/onnxruntime/include/onnxruntime/core/session/onnxruntime_c_api.h',
  'third_party/onnxruntime/include/onnxruntime/core/session/onnxruntime_cxx_api.h',
  'third_party/onnxruntime/include/onnxruntime/core/session/onnxruntime_cxx_inline.h',
];

const sourcesOnly = process.argv.includes('--sources');

const missingSources = REQUIRED.filter(
  (f) => !fs.existsSync(path.join(ROOT, f))
);
if (missingSources.length > 0) {
  console.error('Missing in the source tree (init submodules?):');
  for (const f of missingSources) console.error(`  ${f}`);
  process.exit(1);
}
if (sourcesOnly) {
  console.log('check-package-files: all required sources present.');
  process.exit(0);
}

const out = execFileSync('npm', ['pack', '--dry-run', '--json', '--ignore-scripts'], {
  cwd: ROOT,
  encoding: 'utf8',
  maxBuffer: 256 * 1024 * 1024,
});
const packed = new Set(JSON.parse(out)[0].files.map((f) => f.path));
const missingPacked = REQUIRED.filter((f) => !packed.has(f));
if (missingPacked.length > 0) {
  console.error('Not in the npm package (package.json "files"):');
  for (const f of missingPacked) console.error(`  ${f}`);
  process.exit(1);
}
console.log(
  `check-package-files: ${REQUIRED.length} required files are in the package (${packed.size} files total).`
);
