/**
 * Reusable drift guards of an engine init migrated to the shared native init core
 * (android/src/main/cpp/common/init/). Every migrated feature calls both from its own jest test:
 *
 * - expectInitDefaultsMatch: the defaults of the C++ defaults header equal the "Default: …"
 *   comments of the TS option types and the option table of the docs page;
 * - expectInitBridgeKeysMatch: the codegen spec type of the init bridge options, the iOS
 *   put-list (the codegen struct is converted key by key, so a missing key would be dropped
 *   silently on iOS only) and the native option keys (the envelope keys plus the row keys of the
 *   feature's option table) are the same set.
 *
 * (An iOS init that converts the whole dictionary has no put-list: `ios.dictionary`.)
 * Both throw one Error that lists every mismatch, so they need no jest globals.
 */
import { readFileSync } from 'fs';
import { join } from 'path';

const ROOT = join(__dirname, '..', '..');
const read = (p: string) => readFileSync(join(ROOT, p), 'utf8');

/** One default of a model kind ("512 for silero_vad"). */
export type KindDefault = { constant: string; kind: string };

/**
 * The Kotlin instance gates the shared native lease registry replaced; no bridge of a migrated
 * feature names them again. `extra` adds the feature's own banned names.
 */
export function bannedInstanceState(extra?: RegExp): RegExp {
  return new RegExp(
    `NativeInstanceGate|gateKey|releaseWhenIdle${
      extra ? `|${extra.source}` : ''
    }`
  );
}

export type InitDefaultsSpec = {
  /** Repo path of the C++ defaults header (`static constexpr <type> kName = value;`). */
  header: string;
  /** Repo path of the TS option types (a doc comment with `Default: …` above each option). */
  types: string;
  /** The docs page and the heading of the section whose option table lists the defaults. */
  docSection: { path: string; heading: string };
  /** Public option name -> header constant, or the per-model-kind constants of the option. */
  keyMap: Record<string, string | KindDefault[]>;
};

function fail(what: string, problems: string[]): void {
  if (problems.length > 0) {
    throw new Error(`${what}:\n  - ${problems.join('\n  - ')}`);
  }
}

function headerConstant(header: string, name: string): string | undefined {
  const m = header.match(new RegExp(`\\b${name}\\s*=\\s*([^;]+);`));
  return m?.[1]?.trim().replace(/f$/, '').replace(/"/g, '');
}

/** The doc comment right above `name?:` (or `name:`) in a TS source. */
function docCommentOf(source: string, name: string): string | undefined {
  const at = source.search(new RegExp(`^\\s+${name}\\??:`, 'm'));
  if (at < 0) return undefined;
  const start = source.lastIndexOf('/**', at);
  return start < 0 ? undefined : source.slice(start, at);
}

/** The table row of `name` in the doc section (a line starting with `| \`name\``). */
function docRowOf(section: string, name: string): string | undefined {
  return section.split('\n').find((line) => line.startsWith(`| \`${name}\``));
}

export function expectInitDefaultsMatch(spec: InitDefaultsSpec): void {
  const header = read(spec.header);
  const types = read(spec.types);
  const doc = read(spec.docSection.path);
  const at = doc.indexOf(spec.docSection.heading);
  const problems: string[] = [];
  if (at < 0)
    problems.push(
      `${spec.docSection.path}: no heading ${spec.docSection.heading}`
    );
  const rest = doc.slice(at + spec.docSection.heading.length);
  const next = rest.search(/^#{1,3} /m);
  const section = next < 0 ? rest : rest.slice(0, next);

  for (const [option, target] of Object.entries(spec.keyMap)) {
    const tsDoc = docCommentOf(types, option);
    const row = docRowOf(section, option);
    if (tsDoc === undefined)
      problems.push(`${spec.types}: no doc comment for ${option}`);
    if (row === undefined)
      problems.push(`${spec.docSection.path}: no table row for \`${option}\``);
    const kinds = typeof target === 'string' ? undefined : target;
    for (const one of kinds ?? [{ constant: target as string, kind: '' }]) {
      const value = headerConstant(header, one.constant);
      if (value === undefined) {
        problems.push(`${spec.header}: no constant ${one.constant}`);
        continue;
      }
      const isText =
        /^[A-Za-z_]/.test(value) && value !== 'true' && value !== 'false';
      if (one.kind) {
        if (!tsDoc?.includes(`${value} for ${one.kind}`)) {
          problems.push(
            `${spec.types} ${option}: expected "${value} for ${one.kind}"`
          );
        }
        if (!row?.includes(`${value} for \`${one.kind}\``)) {
          problems.push(
            `${spec.docSection.path} ${option}: expected "${value} for \`${one.kind}\`"`
          );
        }
      } else if (isText) {
        if (!tsDoc?.includes(`'${value}'`))
          problems.push(`${spec.types} ${option}: expected '${value}'`);
        if (!row?.includes(`default \`'${value}'\``)) {
          problems.push(
            `${spec.docSection.path} ${option}: expected default \`'${value}'\``
          );
        }
      } else {
        const tsDefault = tsDoc?.match(/Default:\s*(-?[\w.]+)/)?.[1];
        if (tsDefault !== value)
          problems.push(
            `${spec.types} ${option}: Default ${tsDefault} != ${value}`
          );
        const docDefault = row?.match(/default (-?[\w.]+)/)?.[1];
        if (docDefault !== value)
          problems.push(
            `${spec.docSection.path} ${option}: default ${docDefault} != ${value}`
          );
      }
    }
  }
  fail('init defaults drifted', problems);
}

export type InitBridgeKeysSpec = {
  /** Repo path of the codegen spec (src/NativeSherpaOnnx.ts) and the options type name. */
  codegenSpec: { path: string; typeName: string };
  /** Repo path of the C++ header with the option rows and the name of the row table. */
  rows: { path: string; tableName: string };
  /**
   * Repo path of the iOS bridge and the selector of the init method that builds the put-list.
   * `helper`: the start of a file-local converter function (`bool EnhancementOptionMaps(`) that
   * builds the put-list for several init methods; its keys count as the method's.
   */
  ios: {
    path: string;
    method: string;
    helper?: string;
    /**
     * True: the init method converts the whole options dictionary key by key
     * (`SoOptionMapFromDictionary(options, ...)`), so there is no put-list that could drift
     * (OCR, alignment); the guard then checks the call instead of a put-list.
     */
    dictionary?: boolean;
  };
  /**
   * Keys of the options type that are neither envelope nor row keys: a nested option block the
   * feature parses itself (STT `modelOptions`). They must be in the codegen type and the iOS
   * put-list like every other key.
   */
  extraNativeKeys?: readonly string[];
  /**
   * False: the init has no envelope (initMode, modelDir, ...): the caller sends resolved model
   * paths as plain option keys and the feature's rows name them (offline diarization). Default true.
   */
  envelope?: boolean;
};

/** The shared row factories that fix their key (SoInitOptionTable.h `SoInitRows`). */
const SHARED_ROW_KEYS: Record<string, string> = {
  NumThreads: 'numThreads',
  Provider: 'provider',
  Debug: 'debug',
};

function sorted(keys: Iterable<string>): string[] {
  return [...new Set(keys)].sort();
}

export function expectInitBridgeKeysMatch(spec: InitBridgeKeysSpec): void {
  const problems: string[] = [];

  const ts = read(spec.codegenSpec.path);
  const typeAt = ts.indexOf(`export type ${spec.codegenSpec.typeName} = {`);
  const typeBody =
    typeAt < 0 ? '' : ts.slice(typeAt, ts.indexOf('\n};', typeAt));
  const specKeys = sorted(
    [...typeBody.matchAll(/^\s+(\w+)\??:/gm)].map((m) => m[1]!)
  );

  const envelopeSource = read(
    'android/src/main/cpp/common/init/SoInitRequest.h'
  );
  const envelopeBlock =
    envelopeSource.match(/kSoInitEnvelopeKeys\[\]\s*=\s*\{([^}]*)\}/)?.[1] ??
    '';
  const envelope =
    spec.envelope === false
      ? []
      : [...envelopeBlock.matchAll(/"(\w+)"/g)].map((m) => m[1]!);

  const rowsSource = read(spec.rows.path);
  const tableAt = rowsSource.indexOf(`${spec.rows.tableName}[] = {`);
  const table =
    tableAt < 0
      ? ''
      : rowsSource.slice(tableAt, rowsSource.indexOf('};', tableAt));
  const rowKeys: string[] = [];
  for (const m of table.matchAll(/::(\w+)\(\s*(?:"(\w+)")?/g)) {
    const shared = SHARED_ROW_KEYS[m[1]!];
    if (shared) rowKeys.push(shared);
    else if (m[2]) rowKeys.push(m[2]);
  }
  const nativeKeys = sorted([
    ...envelope,
    ...rowKeys,
    ...(spec.extraNativeKeys ?? []),
  ]);

  const ios = read(spec.ios.path);
  const methodAt = ios.indexOf(`- (void)${spec.ios.method}:`);
  const methodEnd = ios.indexOf('\n- (void)', methodAt + 1);
  const method =
    methodAt < 0
      ? ''
      : ios.slice(methodAt, methodEnd < 0 ? undefined : methodEnd);
  const helperAt = spec.ios.helper ? ios.indexOf(spec.ios.helper) : -1;
  const helperEnd = helperAt < 0 ? -1 : ios.indexOf('\n}\n', helperAt);
  const helper =
    helperAt < 0
      ? ''
      : ios.slice(helperAt, helperEnd < 0 ? undefined : helperEnd);
  if (spec.ios.helper && helperAt < 0)
    problems.push(`${spec.ios.path}: no converter ${spec.ios.helper}`);
  const helperName = spec.ios.helper?.match(/(\w+)\s*\($/)?.[1];
  if (helperName && !new RegExp(`\\b${helperName}\\s*\\(`).test(method))
    problems.push(
      `${spec.ios.path}: ${spec.ios.method} does not call its converter ${helperName}`
    );
  const converter = `${method}\n${helper}`;
  const iosKeys = sorted([
    ...[...converter.matchAll(/put\w*\("(\w+)"/g)].map((m) => m[1]!),
    ...[...converter.matchAll(/[Oo]ptionMap\)?\["(\w+)"\]/g)].map((m) => m[1]!),
    ...[...converter.matchAll(/options\.(\w+)\(\)/g)].map((m) => m[1]!),
  ]);

  if (envelope.length === 0 && spec.envelope !== false)
    problems.push('no kSoInitEnvelopeKeys in SoInitRequest.h');
  if (rowKeys.length === 0) problems.push(`no rows in ${spec.rows.tableName}`);
  if (JSON.stringify(specKeys) !== JSON.stringify(nativeKeys)) {
    problems.push(
      `codegen ${spec.codegenSpec.typeName} [${specKeys}] != native keys [${nativeKeys}]`
    );
  }
  if (spec.ios.dictionary) {
    if (!/SoOptionMapFromDictionary\(\s*options\b/.test(method)) {
      problems.push(
        `${spec.ios.path}: ${spec.ios.method} does not convert the options dictionary through SoOptionMapFromDictionary`
      );
    }
    if (iosKeys.length > 0) {
      problems.push(
        `${spec.ios.path}: ${spec.ios.method} has a put-list [${iosKeys}] although it converts the dictionary whole`
      );
    }
  } else if (JSON.stringify(iosKeys) !== JSON.stringify(nativeKeys)) {
    problems.push(
      `iOS put-list of ${spec.ios.method} [${iosKeys}] != native keys [${nativeKeys}]`
    );
  }
  fail('init bridge keys drifted', problems);
}
