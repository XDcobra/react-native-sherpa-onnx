#!/usr/bin/env node
/**
 * Every Kotlin `external fun` needs a C++ definition whose JNI symbol matches the way Kotlin
 * declares it. In a `companion object`, an `external fun` without `@JvmStatic` is an instance
 * method of `Outer.Companion` (symbol `Java_<pkg>_<Outer>_00024Companion_<name>`), with
 * `@JvmStatic` it is a static method of `Outer` (symbol `Java_<pkg>_<Outer>_<name>`). A
 * missing `@JvmStatic` next to a C++ definition of the static name loads fine and fails at the
 * first call with an UnsatisfiedLinkError, so it only shows on a device.
 *
 * The check also runs the other way: every `Java_com_sherpaonnx_*` function a C++ file defines
 * must have a Kotlin `external fun` that expects it. A JNI export without a Kotlin declaration is
 * dead code that still ships in the library (and an orphan after a rename); delete it.
 *
 * Usage: node scripts/check-android-jni-symbols.mjs
 */

import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.join(__dirname, '..');
const KT_ROOT = path.join(ROOT, 'android', 'src', 'main', 'java');
const CPP_ROOT = path.join(ROOT, 'android', 'src', 'main', 'cpp');

function walk(dir, re, out = []) {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const p = path.join(dir, entry.name);
    if (entry.isDirectory()) walk(p, re, out);
    else if (re.test(entry.name)) out.push(p);
  }
  return out;
}

const mangle = (s) => s.replace(/_/g, '_1').replace(/\$/g, '_00024');

// Blank out comments and string literals, keeping offsets and newlines.
function blank(src) {
  return src.replace(
    /\/\*[\s\S]*?\*\/|\/\/[^\n]*|"""[\s\S]*?"""|"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])'/g,
    (m) => m.replace(/[^\n]/g, ' ')
  );
}

const defined = new Set();
// The JNI functions a C++ file really defines (the name after JNICALL or at the start of a line,
// followed by its parameter list), by file, for the reverse check. Comments and strings are blanked first.
const definitions = new Map();
for (const f of walk(CPP_ROOT, /\.(cpp|cc|h)$/)) {
  const text = fs.readFileSync(f, 'utf8');
  for (const m of text.matchAll(/\bJava_[A-Za-z0-9_]+/g)) {
    defined.add(m[0]);
  }
  for (const m of blank(text).matchAll(
    /(?:\bJNICALL\s+|^[ \t]*)(Java_com_sherpaonnx_[A-Za-z0-9_]+)\s*\(/gm
  )) {
    definitions.set(m[1], f);
  }
}
const expectedSymbols = new Set();

const errors = [];
let count = 0;

for (const file of walk(KT_ROOT, /\.kt$/)) {
  const src = blank(fs.readFileSync(file, 'utf8'));
  const pkg = /^\s*package\s+([\w.]+)/m.exec(src)?.[1];
  if (!pkg) continue;
  const tokens =
    /\b(companion\s+object|object\s+(\w+)|(?:class|interface)\s+(\w+))|(\{)|(\})|(@JvmStatic\b[^]*?\bexternal\s+fun\s+(\w+)|\bexternal\s+fun\s+(\w+))/g;
  const stack = []; // { kind: 'companion'|'object'|'class', name, depth }
  let depth = 0;
  let pending = null;
  for (const m of src.matchAll(tokens)) {
    if (m[1]) {
      if (/^companion/.test(m[1]))
        pending = { kind: 'companion', name: 'Companion' };
      else if (m[2]) pending = { kind: 'object', name: m[2] };
      else pending = { kind: 'class', name: m[3] };
    } else if (m[4]) {
      depth++;
      if (pending) {
        stack.push({ ...pending, depth });
        pending = null;
      }
    } else if (m[5]) {
      if (stack.length && stack[stack.length - 1].depth === depth) stack.pop();
      depth--;
    } else if (m[6] || m[7]) {
      count++;
      const jvmStatic = m[6].startsWith('@JvmStatic');
      const name = m[7] || m[8];
      const line = src.slice(0, m.index).split('\n').length;
      const chain = stack.map((s) => s);
      if (!chain.length) {
        errors.push(
          `${rel(file)}:${line}: external fun ${name} outside a class`
        );
        continue;
      }
      const inner = chain[chain.length - 1];
      const outerNames = chain
        .filter((s) => s.kind !== 'companion')
        .map((s) => s.name);
      const base = `Java_${mangle(pkg.replace(/\./g, '/')).replace(
        /\//g,
        '_'
      )}_${outerNames.map(mangle).join('_00024')}`;
      const staticSymbol = `${base}_${mangle(name)}`;
      const companionSymbol = `${base}_00024Companion_${mangle(name)}`;
      const expected =
        inner.kind === 'companion' && !jvmStatic
          ? companionSymbol
          : staticSymbol;
      expectedSymbols.add(expected);
      if (!defined.has(expected)) {
        let hint = '';
        if (expected === companionSymbol && defined.has(staticSymbol)) {
          hint = ` The C++ defines ${staticSymbol}: add @JvmStatic.`;
        } else if (expected === staticSymbol && defined.has(companionSymbol)) {
          hint = ` The C++ defines ${companionSymbol}: remove @JvmStatic or rename the C++ function.`;
        }
        errors.push(
          `${rel(
            file
          )}:${line}: external fun ${name} expects the JNI symbol ${expected}, which no C++ file defines.${hint}`
        );
      }
    }
  }
}

// The reverse direction: a JNI export that no Kotlin `external fun` expects.
for (const [symbol, file] of definitions) {
  if (!expectedSymbols.has(symbol)) {
    errors.push(
      `${rel(
        file
      )}: JNI export ${symbol} has no Kotlin external fun that expects it (delete it, or declare the external fun)`
    );
  }
}

function rel(p) {
  return path.relative(ROOT, p);
}

if (errors.length) {
  console.error(`check-android-jni-symbols: ${errors.length} problem(s)\n`);
  for (const e of errors) console.error(' - ' + e);
  process.exit(1);
}
console.log(
  `check-android-jni-symbols: ${count} external funs match a C++ JNI symbol, ${definitions.size} C++ JNI exports match an external fun`
);
