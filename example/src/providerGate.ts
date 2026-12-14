/**
 * Provider gate: single-purpose steps for the execution provider device gate (placement,
 * probe rejections, own sessions, policy VAD, report hygiene, OOM injection, `modelBase64`).
 * `providerChecks.ts` measures every feature per provider; this file checks single
 * behaviours and records what JS received.
 *
 * A request file `provider-gate/request.json` in the app's external files directory
 * (`{ "steps": ["probe_basic", ...], "args": { ... } }`) runs the named steps at start and
 * writes `provider-gate/result.json` after every step (`{ done, steps: { <id>: ... } }`),
 * renames the request to `request.done.json` and logs `[PROVIDER-GATE] finished`.
 * Inputs in `provider-gate/in/`: `speech.wav`, `transcript.txt`, `probe_models_b64.json`
 * (name -> base64 ONNX), `silero_vad_v5.onnx`. Models the app does not bundle are read from
 * `provider-models/<id>` (next to `provider-checks/`). Nothing here plays audio.
 */
import { Platform, TurboModuleRegistry } from 'react-native';
import {
  ExternalDirectoryPath,
  DocumentDirectoryPath,
  exists,
  moveFile,
  read,
  readFile,
  stat,
  writeFile,
} from '@dr.pogodin/react-native-fs';
import type { FileSource } from 'react-native-sherpa-onnx/fileio';
import {
  getAvailableProviders,
  getCoreMlSupport,
  getNnapiSupport,
  getQnnDeviceInfo,
  getQnnSupport,
  getXnnpackSupport,
  prepareQnnRuntime,
  probeQnnRuntime,
  type ProviderAttempt,
  type ProviderRequest,
} from 'react-native-sherpa-onnx/provider';
import { setDebugOomInjection } from 'react-native-sherpa-onnx/diagnostics';
import {
  appendOfflineToLiveAudioBuffer,
  createEmptyLiveAudioBuffer,
  finalizeLiveAudioBuffer,
  createOfflineAudioBufferFromFile,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyOfflineSegmentBuffer,
  getOfflineSegmentBufferSegments,
  releasePipelineSegmentBuffer,
} from 'react-native-sherpa-onnx/segmentbuffer';
import {
  createOfflineTextBufferFromText,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';
import {
  attachSegmentationEngine,
  detachSegmentationEngine,
  segmentOfflineBuffer,
} from 'react-native-sherpa-onnx/segment';
import { createStreamingVad } from 'react-native-sherpa-onnx/vad';
import { createKws } from 'react-native-sherpa-onnx/kws';
import { createOcr } from 'react-native-sherpa-onnx/ocr';
import { createStt } from 'react-native-sherpa-onnx/stt';
import { createEnhancement } from 'react-native-sherpa-onnx/enhancement';
import { createSpeakerIdentification } from 'react-native-sherpa-onnx/speaker-identification';
import { createDiarization } from 'react-native-sherpa-onnx/diarization';
import { createAlignment } from 'react-native-sherpa-onnx/alignment';
import { getBundledModelFileSource } from './modelConfig';

const TAG = '[PROVIDER-GATE]';
type Rec = Record<string, unknown>;
type Args = Record<string, unknown>;

const baseDir = () =>
  `${
    Platform.OS === 'android' ? ExternalDirectoryPath : DocumentDirectoryPath
  }/provider-gate`;
const modelsDir = () => `${baseDir()}/../provider-models`;
const fsSource = (path: string): FileSource => ({ kind: 'fs', path });
const sleep = (ms: number) => new Promise<void>((r) => setTimeout(r, ms));
const now = () => Date.now();

export async function providerGateRequested(): Promise<boolean> {
  try {
    return await exists(`${baseDir()}/request.json`);
  } catch {
    return false;
  }
}

/** What a rejected call carries for the gate record. */
function failureOf(e: unknown): Rec {
  const err = e as {
    code?: string;
    message?: string;
    userInfo?: {
      provider?: string;
      phase?: string;
      attempts?: readonly ProviderAttempt[];
    };
  };
  return {
    ok: false,
    code: err?.code,
    message: String(err?.message ?? e).slice(0, 400),
    provider: err?.userInfo?.provider,
    phase: err?.userInfo?.phase,
    userInfoKeys: err?.userInfo ? Object.keys(err.userInfo) : null,
    attemptsIsArray: Array.isArray(err?.userInfo?.attempts),
    attempts: err?.userInfo?.attempts?.map(attemptText),
  };
}

const attemptText = (a: ProviderAttempt) =>
  `${a.provider}${a.model ? `[${a.model}]` : ''} ${a.outcome}${
    a.reason ? `/${a.reason}` : ''
  } ${Math.round(a.durationMs)}ms${
    a.message ? ` "${a.message.slice(0, 120)}"` : ''
  }`;

type Engine = {
  executionProvider?: string;
  providerAttempts?: readonly ProviderAttempt[];
  destroy: () => Promise<void>;
};

/** Creates an engine, records the creating provider and the attempts (or the failure) and destroys it. */
async function created(create: () => Promise<unknown>): Promise<Rec> {
  const t0 = now();
  try {
    const engine = (await create()) as Engine;
    const rec: Rec = {
      ok: true,
      executionProvider: engine.executionProvider,
      attempts: engine.providerAttempts?.map(attemptText),
      ms: now() - t0,
    };
    await engine.destroy().catch(() => undefined);
    return rec;
  } catch (e) {
    return { ...failureOf(e), ms: now() - t0 };
  }
}

const src = getBundledModelFileSource;

type Factory = (provider?: ProviderRequest) => Promise<unknown>;
const F: Record<string, Factory> = {
  vad: (provider) =>
    createStreamingVad({ modelSource: src('silero_vad_v5'), provider }),
  kws: (provider) =>
    createKws({
      modelSource: src('sherpa-onnx-kws-zipformer-zh-en-3M-2025-12-20'),
      provider,
    }),
  ocr: (provider) =>
    createOcr({
      modelSource: src('ppocrv6-tiny'),
      modelType: 'ppocr',
      provider,
    }),
  stt: (provider) =>
    createStt({
      modelSource: src('sherpa-onnx-whisper-tiny'),
      quantization: 'int8',
      provider,
    }),
  enhancement: (provider) =>
    createEnhancement({ modelSource: src('gtcrn_simple'), provider }),
  speaker: (provider) =>
    createSpeakerIdentification({
      modelSource: src('nemo_en_titanet_small'),
      provider,
    }),
  diarization: (provider) =>
    createDiarization({
      segmentation: {
        modelSource: src('sherpa-onnx-pyannote-segmentation-3-0'),
      },
      embedding: { modelSource: src('nemo_en_titanet_small') },
      provider,
    }),
};

const offPlatform = () => (Platform.OS === 'android' ? 'coreml' : 'nnapi');

async function readBase64Models(): Promise<Record<string, string>> {
  return JSON.parse(
    await readFile(`${baseDir()}/in/probe_models_b64.json`, 'utf8')
  ) as Record<string, string>;
}

async function probe(
  fn: (m?: string, p?: string) => Promise<unknown>,
  model?: string,
  provider?: string
): Promise<Rec> {
  const t0 = now();
  try {
    return { ...((await fn(model, provider)) as Rec), ms: now() - t0 };
  } catch (e) {
    return { ...failureOf(e), ms: now() - t0 };
  }
}

async function writeCfg(name: string, text: string): Promise<string> {
  const p = `${baseDir()}/${name}`;
  await writeFile(p, text, 'utf8');
  return p;
}

type Step = (args: Args) => Promise<Rec>;

const speechPath = () => `${baseDir()}/in/speech.wav`;
const transcript = async () =>
  (await readFile(`${baseDir()}/in/transcript.txt`, 'utf8')).trim();

/** One alignment call (accurate, word) with the wav2vec2 int8 model; returns the record. */
async function alignOnce(
  provider: ProviderRequest | undefined,
  text: string,
  modelPath?: string
): Promise<Rec> {
  const path = modelPath ?? `${modelsDir()}/wav2vec2-base-960h-int8`;
  const audio = await createOfflineAudioBufferFromFile(fsSource(speechPath()), {
    targetSampleRateHz: 16000,
  });
  const textBuf = await createOfflineTextBufferFromText(text);
  const out = await createEmptyOfflineSegmentBuffer({
    sourceAudioBufferId: audio,
  });
  const t0 = now();
  let engine: Awaited<ReturnType<typeof createAlignment>> | undefined;
  try {
    // The engine loads its model here: a provider that cannot create it rejects the create.
    engine = await createAlignment({
      model: { modelSource: fsSource(path), provider },
    });
    const r = await engine.alignTextToAudio(textBuf, audio, out, {
      mode: 'accurate',
      granularity: 'word',
    });
    const segs = await getOfflineSegmentBufferSegments(out, 0, 400);
    return {
      ok: true,
      executionProvider: engine.executionProvider,
      attempts: engine.providerAttempts.map(attemptText),
      segmentsWritten: r.segmentsWritten,
      segs: segs.length,
      ms: now() - t0,
    };
  } catch (e) {
    return { ...failureOf(e), ms: now() - t0 };
  } finally {
    await engine?.destroy().catch(() => undefined);
    await releasePipelineAudioBuffer(audio).catch(() => undefined);
    await releasePipelineTextBuffer(textBuf).catch(() => undefined);
    await releasePipelineSegmentBuffer(out).catch(() => undefined);
  }
}

/** A file as base64, read in 3 MB pieces (a multiple of 3 bytes keeps the pieces concatenable). */
async function readBase64Chunked(path: string): Promise<string> {
  const size = Number((await stat(path)).size);
  const chunk = 3 * 1024 * 1024;
  const parts: string[] = [];
  for (let pos = 0; pos < size; pos += chunk) {
    parts.push(await read(path, Math.min(chunk, size - pos), pos, 'base64'));
  }
  return parts.join('');
}

const STEPS: Record<string, Step> = {
  // ---- plumbing (emulator / simulator) ----
  /** 16: provider list, lower case. */
  i16_providers: async () => ({
    available: await getAvailableProviders().catch(failureOf),
  }),

  /** 5: NNAPI below API 27: sherpa engine and own session, plus the probe. */
  i05_nnapi_os: async () => ({
    api: Platform.Version,
    vad: await created(() => F.vad!('nnapi')),
    ocr: await created(() => F.ocr!('nnapi')),
    probe: await probe(getNnapiSupport),
  }),

  /** 7: `cpu:/missing.cfg` and `cpu:` are rejected without a process exit. */
  i07_cpu_options: async () => ({
    vad_missing: await created(() => F.vad!('cpu:/missing.cfg')),
    vad_empty: await created(() => F.vad!('cpu:')),
    ocr_missing: await created(() => F.ocr!('cpu:/missing.cfg')),
    ocr_empty: await created(() => F.ocr!('cpu:')),
  }),

  /** 8: qnn for a non-STT sherpa engine and an STT engine (Android) is unavailable, not a silent cpu. */
  i08_qnn: async () => ({
    vad: await created(() => F.vad!('qnn')),
    kws: await created(() => F.kws!('qnn')),
    ocr: await created(() => F.ocr!('qnn')),
    vad_list: await created(() => F.vad!(['qnn', 'cpu'])),
  }),

  /** 8 (Android): STT with qnn on an ONNX model: the pre-check refuses it (unavailable/model_mismatch, STT_PROVIDER_FAILED), and the qnn,cpu list ends with cpu created. QNN packs: release checks only: 'qnn_engine'. */
  i08_qnn_stt: async () => ({
    stt: await created(() => F.stt!('qnn')),
    stt_list: await created(() => F.stt!(['qnn', 'cpu'])),
  }),

  /** 9: file:// forms. */
  i09_file_uri: async () => {
    const dir = baseDir();
    const plain = await writeCfg('uri plain.cfg', 'LogSeverityLevel=3\n');
    return {
      localhost: await created(() =>
        F.vad!(`cpu:file://localhost${plain.replace(/ /g, '%20')}`)
      ),
      pct20: await created(() =>
        F.vad!(`cpu:file://${dir.replace(/ /g, '%20')}/uri%20plain.cfg`)
      ),
      pct0A: await created(() => F.vad!(`cpu:file://${dir}/x%0Ay.cfg`)),
      pct00: await created(() => F.vad!(`cpu:file://${dir}/x%00y.cfg`)),
      pct0A_probe: await probe(
        getXnnpackSupport,
        undefined,
        `xnnpack:file://${dir}/x%0Ay.cfg`
      ),
      content: await created(() =>
        F.vad!('xnnpack:content://com.android.providers.media/x')
      ),
      content_ocr: await created(() =>
        F.ocr!('xnnpack:content://com.android.providers.media/x')
      ),
    };
  },

  /** 10: segmentation policy VAD with an off-platform provider. */
  i10_segmentation: async () => {
    const policy = (provider: ProviderRequest) => ({
      evaluator: 'speech_vad_model' as const,
      modelPath: src('silero_vad_v5'),
      provider,
    });
    const attach = async (provider: ProviderRequest): Promise<Rec> => {
      const live = await createEmptyLiveAudioBuffer({
        sampleRate: 16000,
        ringMs: 20000,
      });
      try {
        const ref = await attachSegmentationEngine(live, {
          policy: policy(provider),
        } as never);
        await detachSegmentationEngine(ref).catch(() => undefined);
        return { ok: true };
      } catch (e) {
        return failureOf(e);
      } finally {
        await releasePipelineAudioBuffer(live).catch(() => undefined);
      }
    };
    const offline = async (provider: ProviderRequest): Promise<Rec> => {
      const audio = await createOfflineAudioBufferFromFile(
        fsSource(speechPath()),
        { targetSampleRateHz: 16000 }
      );
      try {
        const ref = (await segmentOfflineBuffer(
          audio,
          policy(provider) as never
        )) as { segmentBufferId?: string };
        if (ref.segmentBufferId) {
          await releasePipelineSegmentBuffer(ref.segmentBufferId).catch(
            () => undefined
          );
        }
        return { ok: true };
      } catch (e) {
        return failureOf(e);
      } finally {
        await releasePipelineAudioBuffer(audio).catch(() => undefined);
      }
    };
    const off = offPlatform();
    return {
      live_off: await attach(off),
      live_list: await attach([off, 'cpu']),
      offline_off: await offline(off),
      offline_list: await offline([off, 'cpu']),
      offline_cpu_missing_cfg: await offline('cpu:/missing.cfg'),
    };
  },

  /** 11 / 29: accurate alignment out argument. Needs wav2vec2 in provider-models. */
  i11_alignment_out: async () => {
    const text = await transcript();
    const off = offPlatform();
    const rec: Rec = {};
    rec.list_off_cpu = await alignOnce([off, 'cpu'], text);
    rec.list_off_cpu_again = await alignOnce([off, 'cpu'], text);
    rec.off_alone = await alignOnce(off, text);
    rec.cpu = await alignOnce('cpu', text);
    rec.failing_no_tokens = await alignOnce([off, 'cpu'], '12345 67890');
    rec.after_failing = await alignOnce([off, 'cpu'], text);
    return rec;
  },

  /** 12: non-ASCII / 4-byte characters in config paths. */
  i12_encoding: async () => {
    const text = await transcript();
    const entry = (p: string) => `${p}:/tmp/äöü漢😀missing.cfg`;
    return {
      align_nnapi: await alignOnce([entry('nnapi'), 'cpu'], text),
      align_xnnpack: await alignOnce([entry('xnnpack'), 'cpu'], text),
      ocr: await created(() => F.ocr!([entry('xnnpack'), 'cpu'])),
      ocr_alone: await created(() => F.ocr!(entry('xnnpack'))),
      vad: await created(() => F.vad!(entry('xnnpack'))),
      probe_nnapi: await probe(getNnapiSupport, undefined, entry('nnapi')),
      probe_xnnpack: await probe(
        getXnnpackSupport,
        undefined,
        entry('xnnpack')
      ),
    };
  },

  /** 13: stale report regression. */
  i13_stale_report: async () => {
    const off = offPlatform();
    const live = await createEmptyLiveAudioBuffer({
      sampleRate: 16000,
      ringMs: 20000,
    });
    let segFail: Rec;
    try {
      await attachSegmentationEngine(live, {
        policy: {
          evaluator: 'speech_vad_model',
          modelPath: src('silero_vad_v5'),
          provider: off,
        },
      } as never);
      segFail = { ok: true };
    } catch (e) {
      segFail = failureOf(e);
    }
    await releasePipelineAudioBuffer(live).catch(() => undefined);
    const kws = await created(() =>
      createKws({
        modelSource: fsSource('/nonexistent/kws'),
        provider: 'cpu',
      })
    );
    const kwsCpu = await created(() => F.kws!('cpu:/missing.cfg'));
    const kwsList = await created(() =>
      F.kws!(['xnnpack:/missing.cfg', 'cpu'])
    );
    // two live engines of one model: the second create reads the cached report of the first
    const rec: Rec = {};
    try {
      const a = (await F.speaker!(['xnnpack', 'cpu'])) as Engine;
      const b = (await F.speaker!(['xnnpack', 'cpu'])) as Engine;
      rec.speaker_a = a.providerAttempts?.map(attemptText);
      rec.speaker_b = b.providerAttempts?.map(attemptText);
      rec.speaker_same_attempts =
        JSON.stringify(a.providerAttempts) ===
        JSON.stringify(b.providerAttempts);
      await a.destroy().catch(() => undefined);
      await b.destroy().catch(() => undefined);
    } catch (e) {
      rec.speaker_pair = failureOf(e);
    }
    return {
      seg_fail: segFail,
      kws_broken_after_seg_fail: kws,
      kws_cpu_options_failure: kwsCpu,
      kws_list_options_failure: kwsList,
      ...rec,
      diarization: await created(() => F.diarization!([off, 'cpu'])),
    };
  },

  /** 14: OCR codes (debug build for the injection). */
  i14_ocr_codes: async (args) => {
    const rec: Rec = {};
    rec.init_failed = await created(() =>
      createOcr({
        modelSource: fsSource('/nonexistent/ocr'),
        modelType: 'ppocr',
        provider: 'cpu',
      })
    );
    rec.init_failed_xnnpack = await created(() =>
      createOcr({
        modelSource: fsSource('/nonexistent/ocr'),
        modelType: 'ppocr',
        provider: 'xnnpack',
      })
    );
    rec.provider_failed = await created(() => F.ocr!(offPlatform()));
    rec.provider_failed_options = await created(() =>
      F.ocr!('xnnpack:/missing.cfg')
    );
    if (args.oom === true) {
      rec.oom_enabled = await setDebugOomInjection({
        module: 'ocr' as never,
        phase: 'init',
      }).catch(failureOf);
      rec.oom_create = await created(() => F.ocr!('cpu'));
      rec.oom_create_list = await created(() => F.ocr!(['xnnpack', 'cpu']));
      await setDebugOomInjection(null).catch(() => undefined);
      rec.after_oom = await created(() => F.ocr!('cpu'));
    }
    return rec;
  },

  /** 15: probe rejections and off-platform answers, through the wrapper and the TurboModule. */
  i15_probe_rejections: async () => {
    const native = TurboModuleRegistry.get<Record<string, unknown>>(
      'SherpaOnnx'
    ) as unknown as Record<string, (...a: unknown[]) => Promise<unknown>>;
    const direct = async (fn: string, ...a: unknown[]): Promise<Rec> => {
      try {
        return { ok: true, value: await native[fn]!(...a) };
      } catch (e) {
        return failureOf(e);
      }
    };
    return {
      other_provider: await probe(getNnapiSupport, undefined, 'xnnpack'),
      blank: await probe(getNnapiSupport, undefined, '  '),
      newline: await probe(getNnapiSupport, undefined, 'nnapi\ncpu'),
      bad_base64: await probe(getNnapiSupport, '!!!not base64!!!'),
      bad_base64_xnnpack: await probe(getXnnpackSupport, '!!!not base64!!!'),
      missing_cfg: await probe(
        getXnnpackSupport,
        undefined,
        'xnnpack:/missing.cfg'
      ),
      missing_cfg_nnapi: await probe(
        getNnapiSupport,
        undefined,
        'nnapi:/missing.cfg'
      ),
      coreml_off_platform: await probe(getCoreMlSupport),
      nnapi_native_off: await direct('getCoreMlSupport', undefined, undefined),
      native_other_provider: await direct(
        'getNnapiSupport',
        undefined,
        'xnnpack'
      ),
      native_blank: await direct('getNnapiSupport', undefined, ' '),
      native_bad_base64: await direct('getNnapiSupport', '!!!', undefined),
      native_missing_cfg: await direct(
        'getXnnpackSupport',
        undefined,
        'xnnpack:/missing.cfg'
      ),
    };
  },

  // ---- A03 ----
  /** 17: placement gate. */
  i17_placement: async () => {
    const models = await readBase64Models();
    const rec: Rec = {
      xnnpack_default: await probe(getXnnpackSupport),
      nnapi_default: await probe(getNnapiSupport),
    };
    for (const [name, b64] of Object.entries(models)) {
      rec[`xnnpack_${name}`] = await probe(getXnnpackSupport, b64);
    }
    for (const [name, b64] of Object.entries(models)) {
      rec[`nnapi_${name}`] = await probe(getNnapiSupport, b64);
    }
    return rec;
  },

  /** 17 cross-check: verbose placement of an own session (OCR / diarization) under xnnpack. */
  i17_verbose: async () => {
    const cfg = await writeCfg('verbose.cfg', 'LogSeverityLevel=0\n');
    const models = await readBase64Models();
    const rec: Rec = {
      ocr: await created(() => F.ocr!(`xnnpack:${cfg}`)),
      diarization: await created(() => F.diarization!(`xnnpack:${cfg}`)),
    };
    // the probe's own session logs ONNX Runtime's node placements at this level
    for (const [name, b64] of Object.entries(models)) {
      console.log(`${TAG} i17_verbose model ${name} begin`);
      rec[`probe_${name}`] = await probe(
        getXnnpackSupport,
        b64,
        `xnnpack:${cfg}`
      );
      console.log(`${TAG} i17_verbose model ${name} end`);
    }
    return rec;
  },

  /** 18: NNAPI probe and CPU_DISABLED. */
  i18_nnapi: async () => {
    const cfg = await writeCfg(
      'nnapi_cpu_disabled.cfg',
      'NNAPI_FLAG_CPU_DISABLED=1\n'
    );
    const models = await readBase64Models();
    const vcfg = await writeCfg('nnapi_verbose.cfg', 'LogSeverityLevel=0\n');
    const vcfg2 = await writeCfg(
      'nnapi_verbose_cpu_disabled.cfg',
      'LogSeverityLevel=0\nNNAPI_FLAG_CPU_DISABLED=1\n'
    );
    const vcfg3 = await writeCfg(
      'nnapi_verbose_cpu_only.cfg',
      'LogSeverityLevel=0\nNNAPI_FLAG_CPU_ONLY=1\n'
    );
    return {
      probe: await probe(getNnapiSupport),
      cpu_disabled: await probe(getNnapiSupport, undefined, `nnapi:${cfg}`),
      cpu_disabled_conv: await probe(
        getNnapiSupport,
        models.conv,
        `nnapi:${cfg}`
      ),
      conv: await probe(getNnapiSupport, models.conv),
      verbose: await probe(getNnapiSupport, models.conv, `nnapi:${vcfg}`),
      verbose_cpu_disabled: await probe(
        getNnapiSupport,
        models.conv,
        `nnapi:${vcfg2}`
      ),
      verbose_cpu_only: await probe(
        getNnapiSupport,
        models.conv,
        `nnapi:${vcfg3}`
      ),
      available: await getAvailableProviders().catch(failureOf),
    };
  },

  /** 19: thread-exit regression: idle, parallel, during an XNNPACK engine init. */
  i19_thread_exit: async (args) => {
    const idle = typeof args.idleMs === 'number' ? args.idleMs : 100_000;
    const rec: Rec = { first: await probe(getNnapiSupport) };
    await sleep(idle);
    rec.after_idle = await probe(getNnapiSupport);
    const all = await Promise.all([
      probe(getNnapiSupport),
      probe(getXnnpackSupport),
      probe(getQnnSupport),
      probe(getCoreMlSupport),
    ]);
    rec.parallel = all;
    const during = await Promise.all([
      created(() => F.stt!('xnnpack')),
      probe(getNnapiSupport),
      probe(getNnapiSupport),
    ]);
    rec.during_xnnpack_init = during;
    await sleep(idle);
    rec.after_second_idle = await probe(getNnapiSupport);
    return rec;
  },

  /** 20 (QNN device and runtime): the device read, the runtime prepare and probe; no crash without a Qualcomm device or libraries. */
  i20_qnn_runtime: async () => ({
    device: await getQnnDeviceInfo(),
    prepare: await prepareQnnRuntime(),
    runtime: await probeQnnRuntime(),
    support: await probe(getQnnSupport),
  }),

  /** 20: QNN without libraries. */
  i20_qnn: async () => ({
    default: await probe(getQnnSupport),
    named: await probe(getQnnSupport, undefined, 'qnn'),
    vad: await created(() => F.vad!('qnn')),
    ocr: await created(() => F.ocr!('qnn')),
    ocr_list: await created(() => F.ocr!(['qnn', 'cpu'])),
  }),

  /** 21: own sessions with NNAPI (alignment, OCR, pyannote; Sortformer is its own step). */
  i21_own_nnapi: async () => {
    const text = await transcript();
    const cfg = await writeCfg('verbose.cfg', 'LogSeverityLevel=0\n');
    return {
      align: await alignOnce(['nnapi', 'cpu'], text),
      align_verbose: await alignOnce([`nnapi:${cfg}`, 'cpu'], text),
      ocr: await created(() => F.ocr!(['nnapi', 'cpu'])),
      ocr_verbose: await created(() => F.ocr!([`nnapi:${cfg}`, 'cpu'])),
      diarization: await created(() => F.diarization!(['nnapi', 'cpu'])),
      diarization_verbose: await created(() =>
        F.diarization!([`nnapi:${cfg}`, 'cpu'])
      ),
    };
  },

  /** 22 / 31: sherpa engines with NNAPI (stock: not_compiled; local AAR: created). */
  i22_sherpa_nnapi: async () => {
    const cfg = await writeCfg('nnapi_keys.cfg', 'NNAPI_FLAG_USE_FP16=1\n');
    return {
      vad: await created(() => F.vad!('nnapi')),
      vad_list: await created(() => F.vad!(['nnapi', 'cpu'])),
      kws: await created(() => F.kws!(['nnapi', 'cpu'])),
      stt: await created(() => F.stt!(['nnapi', 'cpu'])),
      stt_options: await created(() => F.stt!([`nnapi:${cfg}`, 'cpu'])),
      enhancement: await created(() => F.enhancement!(['nnapi', 'cpu'])),
      speaker: await created(() => F.speaker!(['nnapi', 'cpu'])),
    };
  },

  /** 32: Sortformer with NNAPI (own session). May abort the process. */
  i32_sortformer_nnapi: async () => {
    const { createStreamingDiarization } = await import(
      'react-native-sherpa-onnx/diarization'
    );
    const path = `${modelsDir()}/diar_streaming_sortformer_4spk-v2.1`;
    return {
      nnapi: await created(() =>
        createStreamingDiarization({
          modelSource: fsSource(path),
          modelType: 'sortformer',
          provider: ['nnapi', 'cpu'],
        } as never)
      ),
    };
  },

  /** 25: live-offline pipeline: a run failure under a provider other than cpu ends the pipeline. */
  i25_live_pipeline: async (args) => {
    const provider =
      (args.provider as ProviderRequest | undefined) ?? 'xnnpack';
    const model = `${modelsDir()}/sherpa-onnx-voxlock-int8`;
    const rec: Rec = {};
    const t0 = now();
    let engine: Awaited<ReturnType<typeof createEnhancement>>;
    try {
      engine = await createEnhancement({
        modelSource: fsSource(model),
        provider,
      });
    } catch (e) {
      return { create: failureOf(e) };
    }
    rec.create = {
      ok: true,
      modelType: engine.modelType,
      executionProvider: engine.executionProvider,
      attempts: engine.providerAttempts?.map(attemptText),
    };
    const sampleRate = await engine.getSampleRate();
    const audio = await createOfflineAudioBufferFromFile(
      fsSource(speechPath()),
      {
        targetSampleRateHz: sampleRate,
      }
    );
    const opts = {
      segmentation: {
        mode: 'auto',
        policy: { evaluator: 'continuous_frames', checkpointIntervalMs: 500 },
      },
    } as never;
    type Handle = { completed: Promise<unknown> };
    const start = async (live: unknown, out: unknown) =>
      (await engine.enhance(
        live as never,
        out as never,
        opts
      )) as unknown as Handle;
    const settle = async (label: string, handle: Handle, since: number) => {
      try {
        const done = (await Promise.race([
          handle.completed,
          sleep(90000).then(() => {
            throw new Error('gate timeout: pipeline did not complete in 90 s');
          }),
        ])) as Rec;
        rec[label] = { ok: true, completion: done, ms: now() - since };
      } catch (e) {
        rec[label] = { ...failureOf(e), ms: now() - since };
      }
    };
    const mk = () => createEmptyLiveAudioBuffer({ sampleRate, ringMs: 120000 });
    try {
      const live = await mk();
      const out = await mk();
      const t1 = now();
      const h1 = await start(live, out);
      const watch = (h: Handle) => {
        const box: { state: string; error?: unknown } = { state: 'running' };
        h.completed.then(
          () => {
            box.state = 'completed';
          },
          (e) => {
            box.state = 'rejected';
            box.error = e;
          }
        );
        return box;
      };
      const w1 = watch(h1);
      await appendOfflineToLiveAudioBuffer(live, audio);
      await sleep(Number(args.waitMs ?? 10000));
      rec.first_after_wait = w1.state;
      // the buffer keeps taking audio after the pipeline stopped
      try {
        await appendOfflineToLiveAudioBuffer(live, audio);
        rec.append_after = { ok: true };
      } catch (e) {
        rec.append_after = failureOf(e);
      }
      // a new pipeline on the same (still recording) input replays from segment 0; only
      // possible when the first one has stopped (a running one holds the segmentation engine)
      const out2 = await mk();
      let h2: Handle | undefined;
      let w2: ReturnType<typeof watch> | undefined;
      const t2 = now();
      if (w1.state !== 'running') {
        try {
          h2 = await start(live, out2);
          w2 = watch(h2);
          await sleep(Number(args.waitMs ?? 10000));
          rec.second_after_wait = w2.state;
        } catch (e) {
          rec.second_start = failureOf(e);
        }
      } else {
        rec.second_start = 'skipped: the first pipeline is still running';
      }
      await finalizeLiveAudioBuffer(live);
      await settle('first_pipeline', h1, t1);
      if (h2) await settle('second_pipeline_same_input', h2, t2);
      await releasePipelineAudioBuffer(out2).catch(() => undefined);
      await releasePipelineAudioBuffer(out).catch(() => undefined);
      await releasePipelineAudioBuffer(live).catch(() => undefined);
    } finally {
      await releasePipelineAudioBuffer(audio).catch(() => undefined);
      await engine.destroy().catch(() => undefined);
    }
    rec.totalMs = now() - t0;
    return rec;
  },

  /** 26: real OOM at init is left to the injection; this is the injection per module. */
  i26_oom_injection: async () => {
    const rec: Rec = {};
    const run = async (
      module: string,
      create: () => Promise<unknown>
    ): Promise<void> => {
      const on = await setDebugOomInjection({
        module: module as never,
        phase: 'init',
      }).catch(failureOf);
      rec[`${module}_enabled`] = on;
      rec[`${module}_xnnpack_cpu`] = await created(create);
      await setDebugOomInjection(null).catch(() => undefined);
      rec[`${module}_after`] = await created(create);
    };
    await run('vad', () => F.vad!(['xnnpack', 'cpu']));
    await run('kws', () => F.kws!(['xnnpack', 'cpu']));
    await run('stt', () => F.stt!(['xnnpack', 'cpu']));
    await run('enhancement', () => F.enhancement!(['xnnpack', 'cpu']));
    await run('speaker_embedding', () => F.speaker!(['xnnpack', 'cpu']));
    await run('ocr' as never, () => F.ocr!(['xnnpack', 'cpu']));
    await setDebugOomInjection({
      module: 'alignment' as never,
      phase: 'init',
    }).catch(() => undefined);
    rec.alignment_oom = await alignOnce(['xnnpack', 'cpu'], await transcript());
    await setDebugOomInjection(null).catch(() => undefined);
    rec.alignment_after = await alignOnce(
      ['xnnpack', 'cpu'],
      await transcript()
    );
    return rec;
  },

  /** 27: modelBase64 with real models. */
  i27_modelbase64: async (args) => {
    const rec: Rec = {};
    const files: Record<string, string> = {
      silero: `${baseDir()}/in/silero_vad_v5.onnx`,
      ct_transformer: `${modelsDir()}/sherpa-onnx-punct-ct-transformer-zh-en-vocab272727-2024-04-12-int8/model.int8.onnx`,
      punct_online: `${modelsDir()}/sherpa-onnx-online-punct-en-2024-08-06/model.onnx`,
      uvr: `${modelsDir()}/UVR-MDX-NET-Inst_HQ_5/UVR-MDX-NET-Inst_HQ_5.onnx`,
      wav2vec2_int8: `${modelsDir()}/wav2vec2-base-960h-int8/model.onnx`,
    };
    const only = Array.isArray(args.only) ? (args.only as string[]) : undefined;
    for (const [name, path] of Object.entries(files)) {
      if (only && !only.includes(name)) continue;
      if (!(await exists(path).catch(() => false))) {
        rec[name] = { ok: false, message: 'model file missing' };
        continue;
      }
      console.log(`${TAG} i27 ${name} start`);
      const b64 = await readBase64Chunked(path);
      rec[`${name}_b64Len`] = b64.length;
      console.log(`${TAG} i27 ${name} read done`);
      rec[`${name}_xnnpack`] = await probe(getXnnpackSupport, b64);
      await sleep(Number(args.pauseMs ?? 0));
      rec[`${name}_nnapi`] = await probe(getNnapiSupport, b64);
    }
    return rec;
  },
};

export async function runProviderGate(): Promise<void> {
  const dir = baseDir();
  let req: { steps?: string[]; args?: Args } = {};
  try {
    req = JSON.parse(await readFile(`${dir}/request.json`, 'utf8'));
  } catch (e) {
    console.log(`${TAG} request unreadable: ${String(e)}`);
  }
  const steps: Rec = {};
  const write = async (done: boolean, extra?: Rec) => {
    await writeFile(
      `${dir}/result.json`,
      JSON.stringify(
        {
          platform: Platform.OS,
          osVersion: Platform.Version,
          done,
          steps,
          ...extra,
        },
        null,
        1
      ),
      'utf8'
    ).catch((e) => console.log(`${TAG} result write failed: ${String(e)}`));
  };
  for (const id of req.steps ?? []) {
    const step = STEPS[id];
    console.log(`${TAG} ${id} start`);
    if (!step) {
      steps[id] = { ok: false, message: 'unknown step' };
    } else {
      // the app may be killed inside the step: mark it first
      steps[id] = { started: true };
      await write(false);
      const t0 = now();
      try {
        steps[id] = { ...(await step(req.args ?? {})), stepMs: now() - t0 };
      } catch (e) {
        steps[id] = { ...failureOf(e), stepMs: now() - t0, threw: true };
      }
    }
    // logcat entries are cut near 4 KB: the result goes out in chunks (the shell cannot read the
    // app's files on the newest Android images)
    const text = JSON.stringify(steps[id]).replace(
      /[\u0080-\uffff]/g,
      (c) => `\\u${c.charCodeAt(0).toString(16).padStart(4, '0')}`
    );
    const total = Math.max(1, Math.ceil(text.length / 2800));
    for (let n = 0; n < total; n += 1) {
      console.log(
        `${TAG} RES ${id} ${n + 1}/${total} ${text.slice(
          n * 2800,
          (n + 1) * 2800
        )}`
      );
    }
    await write(false);
  }
  await write(true);
  await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
    () => undefined
  );
  console.log(`${TAG} finished ${Object.keys(steps).length} steps`);
}
