#!/usr/bin/env node
/**
 * Native code finds Kotlin classes and callback methods by name. In an app
 * release build R8 renames or removes them unless the SDK's consumer rules
 * (android/proguard-rules.pro) keep them, and the JNI call then fails at
 * runtime (no progress, no decoded chunks, no events).
 *
 * This check fails when:
 * - a `"com/sherpaonnx/…"` class path (`FindClass` or a helper that calls it) names a class
 *   without a `-keep class` rule;
 * - `GetMethodID(…, "onX", …)` looks up a callback name that no
 *   `-keepclassmembers class com.sherpaonnx.**` rule keeps.
 *
 * Usage: node scripts/check-android-jni-keep-rules.mjs
 */

import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.join(__dirname, '..');
const CPP_ROOT = path.join(ROOT, 'android', 'src', 'main', 'cpp');
const RULES = path.join(ROOT, 'android', 'proguard-rules.pro');

function walk(dir, out) {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const p = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      walk(p, out);
    } else if (/\.(cpp|cc|h)$/.test(entry.name)) {
      out.push(p);
    }
  }
  return out;
}

const rules = fs
  .readFileSync(RULES, 'utf8')
  .split('\n')
  .map((l) => l.replace(/#.*$/, ''))
  .join('\n');

const keptClasses = [...rules.matchAll(/-keep\s+class\s+([\w.$*]+)/g)].map(
  (m) => m[1]
);
const memberBlocks = [
  ...rules.matchAll(/-keepclassmembers\s+class\s+com\.sherpaonnx\.\*\*\s*\{([^}]*)\}/g),
].map((m) => m[1]);
const keptMembers = new Set(
  memberBlocks.flatMap((b) => [...b.matchAll(/(\w+)\s*\(/g)].map((m) => m[1]))
);

function classIsKept(fqcn) {
  return keptClasses.some((pattern) => {
    if (pattern === fqcn) return true;
    if (pattern.endsWith('.**')) return fqcn.startsWith(pattern.slice(0, -2));
    if (pattern.endsWith('.*')) {
      const pkg = pattern.slice(0, -1);
      return fqcn.startsWith(pkg) && !fqcn.slice(pkg.length).includes('.');
    }
    return false;
  });
}

const problems = [];
for (const file of walk(CPP_ROOT, [])) {
  const text = fs.readFileSync(file, 'utf8');
  const rel = path.relative(ROOT, file);
  // Any "com/sherpaonnx/…" class path: FindClass("…") or a name handed to a helper that calls
  // FindClass (e.g. JniThrowCodedAs in jni/jni_coded.h).
  for (const m of text.matchAll(/"(com\/sherpaonnx\/[\w/$]+)"/g)) {
    const fqcn = m[1].replace(/\//g, '.');
    if (!classIsKept(fqcn)) {
      problems.push(`${rel}: class "${m[1]}" has no -keep class rule`);
    }
  }
  for (const m of text.matchAll(/GetMethodID\([^,]+,\s*"(on[A-Z]\w*)"/g)) {
    if (!keptMembers.has(m[1])) {
      problems.push(
        `${rel}: callback "${m[1]}" is not kept by -keepclassmembers class com.sherpaonnx.**`
      );
    }
  }
}

if (problems.length > 0) {
  console.error('JNI names without an R8 keep rule (android/proguard-rules.pro):');
  for (const p of problems) console.error(`  ${p}`);
  process.exit(1);
}
console.log('check-android-jni-keep-rules: every JNI class / callback lookup is kept.');
