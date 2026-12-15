import * as fs from 'fs';
import * as path from 'path';

const src = path.resolve(__dirname, '..');

const read = (rel: string) =>
  fs.readFileSync(path.join(src, rel), 'utf8').replace(/\/\*[\s\S]*?\*\//g, '');

function sources(dir = src, out: string[] = []): string[] {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      if (entry.name !== '__tests__') sources(full, out);
    } else if (/\.tsx?$/.test(entry.name)) {
      out.push(path.relative(src, full));
    }
  }
  return out;
}

function offenders(
  pattern: RegExp,
  allowed: (rel: string) => boolean
): string[] {
  return sources()
    .filter((rel) => !allowed(rel))
    .filter((rel) => pattern.test(read(rel)));
}

describe('shared TS helpers (no local copies)', () => {
  it('defines the live source guards only in livePipeline/sources.ts', () => {
    expect(
      offenders(
        /\b(?:function|const)\s+isLive(?:Audio|Text|Segment)Source\b/,
        (rel) => rel === 'livePipeline/sources.ts'
      )
    ).toEqual([]);
  });

  it('defines isFileSource helpers only in fileio/', () => {
    expect(
      offenders(
        /\b(?:function|const)\s+is(?:Concrete|Valid)?FileSource\b/,
        (rel) => rel.startsWith('fileio/')
      )
    ).toEqual([]);
  });

  it('converts samples to µs only through pipeline/time.ts (floor, as native)', () => {
    expect(
      offenders(
        /Math\.round\(\s*\(?[^()]*\*\s*1_000_000\)?\s*\//,
        (rel) => rel === 'pipeline/time.ts'
      )
    ).toEqual([]);
    expect(
      offenders(
        /\b(?:function|const)\s+(?:samplesToUs|sampleToUs|framesToUs|spanDurationUs)\b/,
        (rel) => rel === 'pipeline/time.ts'
      )
    ).toEqual([]);
  });

  it('declares default segmentation policy literals only in segment/defaultPolicies.ts', () => {
    expect(
      offenders(
        /evaluator:\s*'(?:speech_energy_silence|text_synthetic_auto)',\s*(?:silenceThresholdMs|sentenceBoundary)/,
        (rel) => rel === 'segment/defaultPolicies.ts'
      )
    ).toEqual([]);
  });

  it('validates callback options through assertCallbackOption', () => {
    expect(
      offenders(
        /options\.\w+ must be a function/,
        (rel) => rel === 'utils/assertCallbackOption.ts'
      )
    ).toEqual([]);
  });

  it('creates native operation ids only through nextOperationId', () => {
    expect(
      offenders(
        /\boperationId\s*=\s*[`'"]|\bprogressOperationId\s*=\s*[`'"]/,
        (rel) => rel === 'pipeline/operationProgress.ts'
      )
    ).toEqual([]);
    expect(
      offenders(
        /\$\{\w*[pP]refix\w*\}_\$\{Date\.now\(\)\}/,
        (rel) => rel === 'pipeline/operationProgress.ts'
      )
    ).toEqual([]);
    expect(
      offenders(
        /\b\w*(?:OpCounter|opIdCounter|OperationCounter)\b/,
        (rel) => rel === 'pipeline/operationProgress.ts'
      )
    ).toEqual([]);
  });

  it('issues native cancels only through withNativeOperation / cancelNativeOperation', () => {
    const cancelCall =
      /\.(?:cancelDecode|cancelFileIO|cancelAudioSave|cancelOcrRecognize|cancelOfflineImageBufferCreate|cancelTtsSynthesis|cancelDiarization|cancelAudioPeaks|cancelSpeakerEmbedding|cancelExtraction)\(/;
    const bad: string[] = [];
    for (const rel of sources()) {
      if (rel === 'NativeSherpaOnnx.ts') continue;
      const lines = read(rel).split('\n');
      lines.forEach((line, i) => {
        if (!cancelCall.test(line)) return;
        const context = `${lines[i - 1] ?? ''}\n${line}`;
        // An awaited cancel inside a try (pause of an extraction) cannot leak a rejection either.
        if (
          !/\bcancel:|cancelNativeOperation\(|await \S*\.cancelExtraction\(/.test(
            context
          )
        ) {
          bad.push(`${rel}:${i + 1}`);
        }
      });
    }
    expect(bad).toEqual([]);
  });

  it('calls a user onProgress only through reportProgress', () => {
    expect(
      offenders(
        /\bonProgress(?:\?\.)?\(|\.onProgress(?:\?\.)?\(/,
        (rel) => rel === 'pipeline/operationProgress.ts'
      )
    ).toEqual([]);
  });

  it('calls a data-consumer callback only through callDataConsumer', () => {
    // onSegment of the STT / VAD / TTS-orchestration runs is a deliberate ignored feed (their
    // result is the output buffer); every other consumer fails the run when it throws.
    expect(
      offenders(
        /\b(?:onLabeled|onVerified|onDocument)(?:\?\.)?\(/,
        (rel) =>
          rel === 'pipeline/consumerCallback.ts' ||
          // live-event subscribers: a throw ends in the subscription's own catch
          rel === 'speaker-identification/live.ts'
      )
    ).toEqual([]);
    for (const rel of [
      'language-identification/orchestrate.ts',
      'audio-tagging/orchestrate.ts',
    ]) {
      expect(read(rel)).not.toMatch(/\bonSegment(?:\?\.)?\(/);
      expect(read(rel)).toMatch(/callDataConsumer\('onSegment'/);
    }
  });

  it('calls onLanguageChanged (a notification) only through dispatchSafely', () => {
    expect(read('language-identification/orchestrate.ts')).not.toMatch(
      /\bonLanguageChanged(?:\?\.)?\(/
    );
  });

  it('builds an AbortError only through sdkAbortError and tests it only through isAbortError', () => {
    expect(
      offenders(
        /assign:\s*\{\s*name:\s*'AbortError'/,
        (rel) => rel === 'pipeline/operationProgress.ts'
      )
    ).toEqual([]);
    expect(
      offenders(
        /\bfunction\s+isAbortError\b/,
        (rel) => rel === 'pipeline/operationProgress.ts'
      )
    ).toEqual([]);
  });

  it('never decides a cancel from the message text', () => {
    expect(offenders(/\/cancel\/i\.test\(/, () => false)).toEqual([]);
  });

  it('reads a native error code only through nativeErrorCode and shapes cancels only in operationProgress', () => {
    expect(
      offenders(
        /\(\w+ as \{ code\??: (?:unknown|string) \}(?: \| null(?: \| undefined)?)?\)\??\.code/,
        (rel) => rel === 'nativeBridge/nativeErrors.ts'
      )
    ).toEqual([]);
    expect(offenders(/withTtsCancelShape/, () => false)).toEqual([]);
  });

  it('creates engine instance ids only through createInstanceIdFactory', () => {
    expect(
      offenders(
        /\b\w*[iI]nstanceCounter\b/,
        (rel) => rel === 'engine/engineLifecycle.ts'
      )
    ).toEqual([]);
  });

  it('builds the shared init scalars only in nativeBridge/initBridge.ts', () => {
    expect(
      offenders(
        /\bfunction\s+appendSharedInitBridgeFields\b|provider:\s*encodeProviderRequest\(options\.provider\)/,
        (rel) =>
          rel === 'nativeBridge/initBridge.ts' ||
          // the features with their own option set (STT, TTS, VAD, diarization, KWS, OCR, ...)
          /NativeBridge\.ts$/.test(rel)
      )
    ).toEqual([]);
  });
});
