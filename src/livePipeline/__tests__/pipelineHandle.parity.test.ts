import * as fs from 'fs';
import * as path from 'path';

const src = path.resolve(__dirname, '..', '..');

/** Every pipeline handle of a live or streaming pipeline, with the number of handles it creates. */
const HANDLE_SITES: Record<string, number> = {
  'stt/index.ts': 1,
  'tts/index.ts': 1,
  'punctuation/offline.ts': 1,
  'enhancement/index.ts': 1,
  'enhancement/streaming.ts': 1,
  'punctuation/streaming.ts': 1,
  'separation/index.ts': 1,
  'language-identification/live.ts': 1,
  'speaker-identification/live.ts': 1,
  'audio-tagging/live.ts': 1,
  'stt/streaming.ts': 1,
  'kws/createKws.ts': 1,
  'diarization/streaming.ts': 1,
  'vad/engine.ts': 1,
};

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

describe('live pipeline handle parity', () => {
  it('creates every pipeline handle with createLivePipelineHandle', () => {
    for (const [file, count] of Object.entries(HANDLE_SITES)) {
      const calls = read(file).match(
        /\bcreateLivePipelineHandle\s*(?:<[^>]*>)?\(/g
      );
      expect({ file, calls: calls?.length ?? 0 }).toEqual({
        file,
        calls: count,
      });
    }
  });

  it('has no local pipeline handle factory and no hand-rolled handle controls', () => {
    const offenders: string[] = [];
    for (const rel of sources()) {
      if (rel === 'livePipeline/pipelineHandle.ts') continue;
      const text = read(rel);
      if (/function\s+create\w*PipelineHandle\s*\(/.test(text)) {
        offenders.push(`${rel}: local create*PipelineHandle`);
      }
      // The flush / reset / stop wrappers belong to the shared handle.
      if (
        rel !== 'audiobuffer/streamingPipelineControl.ts' &&
        /\brunStreamingPipeline(?:Flush|Control|Stop)\s*\(/.test(text)
      ) {
        offenders.push(
          `${rel}: runStreamingPipeline* outside the shared handle`
        );
      }
    }
    expect(offenders).toEqual([]);
  });

  it('lists every file that creates a handle', () => {
    const creators = sources().filter(
      (rel) =>
        rel !== 'livePipeline/pipelineHandle.ts' &&
        /\bcreateLivePipelineHandle\s*(?:<[^>]*>)?\(/.test(read(rel))
    );
    expect(creators.sort()).toEqual(Object.keys(HANDLE_SITES).sort());
  });

  it('has no arrow-function handle factory', () => {
    const offenders = sources().filter(
      (rel) =>
        rel !== 'livePipeline/pipelineHandle.ts' &&
        /\b(?:const|let|var)\s+create\w*PipelineHandle\s*(?::[^=]+)?=|\bcreate\w*PipelineHandle\s*:\s*(?:async\s*)?\(/.test(
          read(rel)
        )
    );
    expect(offenders).toEqual([]);
  });

  it('calls the pipeline control natives only from the shared handle (and the VAD natives it is given)', () => {
    // file -> why it may call a control native itself
    const allowed: Record<string, string> = {
      'livePipeline/pipelineHandle.ts': 'the shared handle',
      'engine/engineLifecycle.ts':
        'the default status of the busy check of a live start',
      'audiobuffer/streamingPipelineCompletion.ts':
        'the status poll that backs the completion promise',
      'NativeSherpaOnnx.ts': 'the TurboModule spec',
      'vad/engine.ts':
        'passes its VAD natives as `natives` to the shared handle, and as the busy-check status',
    };
    const control =
      /\b(?:stopStreamingPipeline|flushStreamingPipeline|resetStreamingPipeline|stopVadPipeline|flushVad|resetVad)\s*\(/;
    const offenders = sources().filter(
      (rel) => !(rel in allowed) && control.test(read(rel))
    );
    expect(offenders).toEqual([]);
    // The VAD engine reaches them only inside the `natives` option of the shared handle.
    const vad = read('vad/engine.ts');
    const natives = vad.slice(vad.indexOf('natives: {'));
    const outside = vad.replace(
      natives.slice(0, natives.indexOf('},') + 2),
      ''
    );
    expect(control.test(outside)).toBe(false);
    for (const file of Object.keys(allowed)) {
      expect({ file, exists: fs.existsSync(path.join(src, file)) }).toEqual({
        file,
        exists: true,
      });
    }
  });
});
