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

// Only annotations and modifiers may sit between @JvmStatic and `external fun`; a @JvmStatic on an
// ordinary function must never be matched across that function's body to a later external.
const EXTERNAL_TOKEN =
  /@JvmStatic(?:\s+@\w+(?:\([^)]*\))?)*\s+(?:(?:private|internal|public|protected)\s+)*external\s+fun\s+(\w+)|\bexternal\s+fun\s+(\w+)/;

// Checks one Kotlin source; `file` is only used for messages. Returns the number of external funs.
function checkKotlinSource(file, text, defined, expectedSymbols, errors) {
  const src = blank(text);
  const pkg = /^\s*package\s+([\w.]+)/m.exec(src)?.[1];
  if (!pkg) return 0;
  const tokens = new RegExp(
    '\\b(companion\\s+object|object\\s+(\\w+)|(?:class|interface)\\s+(\\w+))|(\\{)|(\\})|(' +
      EXTERNAL_TOKEN.source +
      ')',
    'g'
  );
  const stack = []; // { kind: 'companion'|'object'|'class', name, depth }
  let depth = 0;
  let pending = null;
  let found = 0;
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
    } else if (m[6]) {
      found++;
      const jvmStatic = m[6].startsWith('@JvmStatic');
      const name = m[7] || m[8];
      const line = src.slice(0, m.index).split('\n').length;
      const chain = stack.map((s) => s);
      if (!chain.length) {
        errors.push(`${file}:${line}: external fun ${name} outside a class`);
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
          `${file}:${line}: external fun ${name} expects the JNI symbol ${expected}, which no C++ file defines.${hint}`
        );
      }
    }
  }
  return found;
}

// Self-test on fixture strings: an annotated ordinary function followed by an external fun
// without @JvmStatic must fail (the old regex matched across the function body), the correct
// forms must pass.
function selfTest() {
  const wrap = (body) =>
    `package com.x\nclass Outer {\n  companion object {\n${body}\n  }\n}\n`;
  const staticSym = 'Java_com_x_Outer_nativeA';
  const companionSym = 'Java_com_x_Outer_00024Companion_nativeA';
  const cases = [
    {
      name: 'external without @JvmStatic after an annotated ordinary fun fails',
      body: '    @JvmStatic fun helper() { val x = 1 }\n    external fun nativeA(): Int',
      defined: [staticSym],
      ok: false,
    },
    {
      name: 'companion external without @JvmStatic matches the companion symbol',
      body: '    @JvmStatic fun helper() { val x = 1 }\n    external fun nativeA(): Int',
      defined: [companionSym],
      ok: true,
    },
    {
      name: '@JvmStatic external matches the static symbol',
      body: '    @JvmStatic external fun nativeA(): Int',
      defined: [staticSym],
      ok: true,
    },
    {
      name: '@JvmStatic with further annotations and a modifier still counts',
      body: '    @JvmStatic\n    @Keep\n    private external fun nativeA(): Int',
      defined: [staticSym],
      ok: true,
    },
  ];
  const failures = [];
  for (const c of cases) {
    const errs = [];
    const found = checkKotlinSource(
      'fixture.kt',
      wrap(c.body),
      new Set(c.defined),
      new Set(),
      errs
    );
    if (found !== 1 || (errs.length === 0) !== c.ok) {
      failures.push(`${c.name} (found ${found}, errors: ${errs.length})`);
    }
  }
  if (failures.length) {
    console.error('check-android-jni-symbols self-test failed:');
    for (const f of failures) console.error(' - ' + f);
    process.exit(1);
  }
}
selfTest();

for (const file of walk(KT_ROOT, /\.kt$/)) {
  count += checkKotlinSource(
    rel(file),
    fs.readFileSync(file, 'utf8'),
    defined,
    expectedSymbols,
    errors
  );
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
