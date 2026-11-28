import * as fs from 'fs';
import * as path from 'path';
import { parseCsvRecords } from '../csv';
import { deriveModelCredit } from '../credits';
import { LICENSE_OBLIGATIONS, LICENSE_TERMS, getLicenseTerms } from '../terms';
import { parseModelLicenseCsv } from '../../licenses';

const ROOT = path.resolve(__dirname, '../../..');
const IOS_DIR = path.join(ROOT, 'ios/Resources/model_licenses');
const ANDROID_DIR = path.join(ROOT, 'android/src/main/assets/model_licenses');
const HEADER =
  'asset_name,license_type,commercial_use,obligations,creator,source_url,license_url,converted_by,confidence,detection_source';

const csvFiles = fs
  .readdirSync(IOS_DIR)
  .filter((f) => f.endsWith('.csv'))
  .sort();

const allRows: Record<string, string>[] = csvFiles.flatMap((f) =>
  parseCsvRecords(fs.readFileSync(path.join(IOS_DIR, f), 'utf8'))
);

describe('parseCsvRecords', () => {
  it('matches columns by header name', () => {
    expect(parseCsvRecords('b,a\n2,1\n')).toEqual([{ b: '2', a: '1' }]);
  });

  it('tolerates missing trailing columns and blank lines', () => {
    expect(parseCsvRecords('a,b,c\r\n1,2\r\n\r\n3,4,5\r\n')).toEqual([
      { a: '1', b: '2', c: '' },
      { a: '3', b: '4', c: '5' },
    ]);
  });

  it('keeps surplus fields in the last column', () => {
    expect(parseCsvRecords('a,b\n1,x,y\n')).toEqual([{ a: '1', b: 'x,y' }]);
  });

  it('reads quoted fields and strips a BOM', () => {
    expect(parseCsvRecords('﻿a,b\n"x,1","he said ""hi"""\n')).toEqual([
      { a: 'x,1', b: 'he said "hi"' },
    ]);
  });

  it('returns nothing for empty input', () => {
    expect(parseCsvRecords('')).toEqual([]);
  });
});

describe('license terms table', () => {
  it('has an entry for every license_type in the CSVs', () => {
    const missing = new Set<string>();
    for (const r of allRows) {
      if (!(r.license_type!.toLowerCase() in LICENSE_TERMS)) {
        missing.add(r.license_type!);
      }
    }
    expect([...missing]).toEqual([]);
  });

  it('only uses yes/no/unknown and valid obligations', () => {
    for (const [type, terms] of Object.entries(LICENSE_TERMS)) {
      expect(['yes', 'no', 'unknown']).toContain(terms.commercialUse);
      for (const o of terms.obligations) {
        expect(LICENSE_OBLIGATIONS).toContain(o);
      }
      if (terms.commercialUse !== 'yes') {
        expect([type, terms.obligations]).toEqual([type, []]);
      }
    }
  });

  it.each([
    ['apache-2.0', 'yes', ['license_notice']],
    ['MIT', 'yes', ['license_notice']],
    ['cc0-1.0', 'yes', []],
    ['cc-by-4.0', 'yes', ['attribution']],
    ['cc-by-sa-3.0-es', 'yes', ['attribution', 'share_alike']],
    ['agpl-3.0', 'yes', ['license_notice', 'copyleft']],
    ['gpl-2.0', 'yes', ['license_notice', 'copyleft']],
    [
      'nvidia-open-model-license',
      'yes',
      ['attribution', 'license_notice', 'use_restrictions'],
    ],
    ['openmdw-1.1', 'yes', ['license_notice']],
    ['openrail-m', 'yes', ['license_notice', 'use_restrictions']],
    ['cc-by-nc-4.0', 'no', []],
    ['proprietary-restricted', 'no', []],
    ['exhausted', 'unknown', []],
    ['See URL', 'unknown', []],
    ['something-new', 'unknown', []],
  ])('%s', (type, commercialUse, obligations) => {
    expect(getLicenseTerms(type)).toEqual({
      commercialUse,
      obligations,
    });
  });

  it('returns a copy that cannot change the table', () => {
    getLicenseTerms('apache-2.0').obligations.push('copyleft');
    expect(getLicenseTerms('apache-2.0').obligations).toEqual([
      'license_notice',
    ]);
  });
});

describe('license detector script', () => {
  const script = fs.readFileSync(
    path.join(ROOT, 'scripts/ci/update_model_license_csv.sh'),
    'utf8'
  );
  const body = script.slice(script.indexOf('detect_license() {'));
  const detector = body.slice(0, body.indexOf('\n}\n'));
  const emitted = [
    ...detector.matchAll(/echo "([a-z0-9.-]+)\|(yes|no|unknown)\|/g),
  ].map((m) => ({ type: m[1]!, use: m[2]! }));

  it('emits a known set of types', () => {
    expect(emitted.length).toBeGreaterThan(20);
  });

  it('has a terms entry, with the same commercialUse, for every type it can emit', () => {
    for (const { type, use } of emitted) {
      expect([type, type in LICENSE_TERMS]).toEqual([type, true]);
      expect([type, getLicenseTerms(type).commercialUse]).toEqual([type, use]);
    }
  });
});

describe('bundled license CSVs', () => {
  it('has 13 files per platform with identical content', () => {
    expect(csvFiles).toHaveLength(13);
    expect(
      fs
        .readdirSync(ANDROID_DIR)
        .filter((f) => f.endsWith('.csv'))
        .sort()
    ).toEqual(csvFiles);
    for (const f of csvFiles) {
      expect(fs.readFileSync(path.join(ANDROID_DIR, f), 'utf8')).toBe(
        fs.readFileSync(path.join(IOS_DIR, f), 'utf8')
      );
    }
  });

  it('uses the current header', () => {
    for (const f of csvFiles) {
      const first = fs
        .readFileSync(path.join(IOS_DIR, f), 'utf8')
        .split('\n')[0];
      expect(first).toBe(HEADER);
    }
  });

  it('has unique asset names per file and 10 columns per row', () => {
    for (const f of csvFiles) {
      const lines = fs
        .readFileSync(path.join(IOS_DIR, f), 'utf8')
        .split('\n')
        .filter(Boolean);
      const names = lines.map((l) => l.split(',')[0]);
      expect(new Set(names).size).toBe(names.length);
      for (const l of lines) expect(l.split(',')).toHaveLength(10);
    }
  });

  it('keeps commercial_use in {yes,no,unknown}', () => {
    for (const r of allRows) {
      expect(['yes', 'no', 'unknown']).toContain(r.commercial_use);
    }
  });

  it('agrees with the terms table unless the row is manual', () => {
    const disagreeing = allRows.filter(
      (r) =>
        r.detection_source !== 'manual' &&
        r.commercial_use !== getLicenseTerms(r.license_type!).commercialUse
    );
    expect(disagreeing.map((r) => r.asset_name)).toEqual([]);
  });

  it('records licence corrections as manual rows with a source URL', () => {
    const byName = new Map(allRows.map((r) => [r.asset_name, r]));
    const voxceleb = allRows.filter((r) =>
      r.asset_name!.startsWith('wespeaker_en_voxceleb_')
    );
    expect(voxceleb).toHaveLength(7);
    for (const r of voxceleb) {
      expect(r.license_type).toBe('cc-by-4.0');
      expect(r.detection_source).toBe('manual');
      expect(r.license_url).toContain(
        'wespeaker/blob/master/docs/pretrained.md'
      );
    }
    for (const suffix of ['', '-int8', '-fp16']) {
      const rohan = byName.get(
        `vits-piper-hi_IN-rohan-medium${suffix}.tar.bz2`
      )!;
      expect([rohan.license_type, rohan.commercial_use]).toEqual([
        'unknown',
        'unknown',
      ]);
      expect(rohan.detection_source).toBe('manual');
    }
    for (const r of allRows.filter((x) =>
      x.asset_name!.startsWith('wespeaker_zh_cnceleb_')
    )) {
      expect(r.confidence).toBe('medium');
    }
    for (const r of allRows.filter((x) =>
      x.asset_name!.startsWith('sherpa-onnx-moonshine-')
    )) {
      const english = /-(tiny|base)-en-/.test(r.asset_name!);
      expect([r.license_type, r.commercial_use]).toEqual(
        english ? ['mit', 'yes'] : ['custom-non-commercial', 'no']
      );
    }
    const uvr = allRows.filter((x) => x.asset_name!.startsWith('UVR'));
    expect(uvr).toHaveLength(18);
    for (const r of uvr) {
      expect([r.license_type, r.commercial_use, r.obligations]).toEqual([
        'mit',
        'yes',
        'attribution|license_notice',
      ]);
    }
    const kroko = allRows.filter((x) => x.asset_name!.includes('-kroko-'));
    expect(kroko).toHaveLength(4);
    for (const r of kroko) {
      expect([r.license_type, r.commercial_use, r.confidence]).toEqual([
        'cc-by-sa',
        'yes',
        'medium',
      ]);
    }
  });
});

describe('parseModelLicenseCsv', () => {
  it('derives obligations, credit and maps CSV columns to camelCase fields', () => {
    const [row] = parseModelLicenseCsv(
      `${HEADER}\nwespeaker_en_voxceleb_resnet34.onnx,cc-by-4.0,yes,,,,https://example.org/l,,high,manual\n`
    );
    expect(row).toEqual({
      assetName: 'wespeaker_en_voxceleb_resnet34.onnx',
      licenseType: 'cc-by-4.0',
      commercialUse: 'yes',
      obligations: ['attribution'],
      creator: 'WeSpeaker',
      sourceUrl: 'https://github.com/wenet-e2e/wespeaker',
      licenseUrl: 'https://example.org/l',
      convertedBy: 'k2-fsa/sherpa-onnx',
      confidence: 'high',
      detectionSource: 'manual',
    });
  });

  it('emits camelCase keys only', () => {
    const rows = parseModelLicenseCsv(
      fs.readFileSync(path.join(IOS_DIR, csvFiles[0]!), 'utf8')
    );
    expect(rows.length).toBeGreaterThan(0);
    for (const r of rows) {
      expect(Object.keys(r).sort()).toEqual([
        'assetName',
        'commercialUse',
        'confidence',
        'convertedBy',
        'creator',
        'detectionSource',
        'licenseType',
        'licenseUrl',
        'obligations',
        'sourceUrl',
      ]);
    }
  });

  it('lets non-empty CSV cells override derived values', () => {
    const [row] = parseModelLicenseCsv(
      `${HEADER}\nfoo.onnx,mit,no,attribution|share_alike,Me,https://me.example,,Them,low,manual\n`
    );
    expect(row).toMatchObject({
      commercialUse: 'no',
      obligations: ['attribution', 'share_alike'],
      creator: 'Me',
      sourceUrl: 'https://me.example',
      convertedBy: 'Them',
      licenseUrl: null,
    });
  });

  it('supports "none" and ignores unknown obligation names', () => {
    const rows = parseModelLicenseCsv(
      `${HEADER}\na,apache-2.0,yes,none,,,,,high,manual\nb,apache-2.0,yes,bogus|attribution,,,,,high,manual\n`
    );
    expect(rows[0]!.obligations).toEqual([]);
    expect(rows[1]!.obligations).toEqual(['attribution']);
  });

  it('falls back to the table for a missing or invalid commercialUse', () => {
    const rows = parseModelLicenseCsv(
      'asset_name,license_type,commercial_use\na,cc-by-4.0,conditional\nb,cc-by-nc-4.0\n'
    );
    expect(rows.map((r) => r.commercialUse)).toEqual(['yes', 'no']);
  });

  it('parses every bundled row', () => {
    let count = 0;
    for (const f of csvFiles) {
      count += parseModelLicenseCsv(
        fs.readFileSync(path.join(IOS_DIR, f), 'utf8')
      ).length;
    }
    expect(count).toBe(allRows.length);
    expect(count).toBe(3469);
  });
});

describe('deriveModelCredit', () => {
  const nul = { creator: null, sourceUrl: null, convertedBy: null };

  it.each([
    [
      'wespeaker_zh_cnceleb_resnet34.onnx',
      '',
      'WeSpeaker',
      'https://github.com/wenet-e2e/wespeaker',
      'k2-fsa/sherpa-onnx',
    ],
    [
      '3dspeaker_speech_campplus_sv_en_voxceleb_16k.onnx',
      '',
      '3D-Speaker (Alibaba)',
      'https://github.com/modelscope/3D-Speaker',
      'k2-fsa/sherpa-onnx',
    ],
    [
      'nemo_en_titanet_large.onnx',
      '',
      'NVIDIA',
      'https://huggingface.co/nvidia',
      'k2-fsa/sherpa-onnx',
    ],
    [
      'sherpa-onnx-nemo-parakeet-tdt-0.6b-v2-int8.tar.bz2',
      'https://huggingface.co/nvidia/parakeet-tdt-0.6b-v2',
      'NVIDIA',
      'https://github.com/NVIDIA/NeMo',
      'k2-fsa/sherpa-onnx',
    ],
    [
      'UVR_MDXNET_Main.onnx',
      '',
      'Ultimate Vocal Remover (Anjok07, aufr33)',
      'https://github.com/Anjok07/ultimatevocalremovergui',
      'k2-fsa/sherpa-onnx',
    ],
    [
      'dpdfnet2.onnx',
      'https://huggingface.co/Ceva-IP/DPDFNet/tree/main/onnx',
      'CEVA',
      'https://huggingface.co/Ceva-IP',
      null,
    ],
  ])('%s', (name, url, creator, sourceUrl, convertedBy) => {
    expect(deriveModelCredit(name, url)).toEqual({
      creator,
      sourceUrl,
      convertedBy,
    });
  });

  const creatorOf = (name: string, url = '') =>
    deriveModelCredit(name, url).creator;

  it.each([
    [
      'sherpa-onnx-sense-voice-zh-en-ja-ko-yue-2024-07-17.tar.bz2',
      '',
      'FunAudioLLM',
    ],
    [
      'sherpa-onnx-qnn-SM8750-binary-10-seconds-sense-voice-zh-en-ja-ko-yue-int8.tar.bz2',
      '',
      'FunAudioLLM',
    ],
    [
      'sherpa-onnx-rk3588-10-seconds-paraformer-zh.tar.bz2',
      '',
      'FunASR (ModelScope)',
    ],
    [
      'sherpa-onnx-ascend-910B-8.0-paraformer-zh.tar.bz2',
      '',
      'FunASR (ModelScope)',
    ],
    [
      'sherpa-onnx-paraformer-trilingual-zh-cantonese-en.tar.bz2',
      'https://www.modelscope.cn/models/dengcunqin/x',
      'dengcunqin',
    ],
    ['sherpa-onnx-moonshine-base-en-int8.tar.bz2', '', 'Moonshine AI'],
    [
      'sherpa-onnx-omnilingual-asr-1600-languages-300M-ctc-int8-2025-11-12.tar.bz2',
      '',
      'Meta (Omnilingual ASR team)',
    ],
    [
      'sherpa-onnx-fire-red-asr-large-zh_en-2025-02-16.tar.bz2',
      '',
      'FireRedTeam',
    ],
    ['wav2vec2-base-960h-int8.tar.bz2', '', 'Meta'],
    ['wav2vec2-xlsr-53-dutch-int8.tar.bz2', '', 'jonatasgrosman'],
    ['sherpa-onnx-pyannote-segmentation-3-0.tar.bz2', '', 'pyannote'],
    ['docvlm-granite-258m-fp16.tar.bz2', '', 'IBM Research (Granite)'],
    ['doctr-default.tar.bz2', '', 'Mindee (docTR)'],
    ['ppocrv6-medium.tar.bz2', '', 'PaddlePaddle'],
    ['kokoro-multi-lang-v1_0.tar.bz2', '', 'hexgrad (Kokoro)'],
    ['kitten-nano-en-v0_8-int8.tar.bz2', '', 'KittenML'],
    [
      'icefall-asr-zipformer-wenetspeech-20230615.tar.bz2',
      '',
      'k2-fsa (icefall)',
    ],
    [
      'sherpa-onnx-zipformer-en-2023-06-26.tar.bz2',
      'https://huggingface.co/csukuangfj/sherpa-onnx-zipformer-en-2023-06-26',
      'k2-fsa (icefall)',
    ],
    [
      'sherpa-onnx-qnn-SM8650-binary-streaming-zipformer-transducer-zh-en-int8.tar.bz2',
      'https://huggingface.co/csukuangfj/sherpa-onnx-streaming-zipformer-bilingual-zh-en-2023-02-20',
      'k2-fsa (icefall)',
    ],
    [
      'sherpa-onnx-zipformer-thai-2024-06-20.tar.bz2',
      'https://huggingface.co/yfyeung/icefall-asr-gigaspeech2-th-zipformer-2024-06-20',
      'yfyeung',
    ],
    [
      'sherpa-onnx-qnn-SM8650-binary-x-asr-streaming-zipformer-transducer-zh-en-int8.tar.bz2',
      'https://huggingface.co/GilgameshWind/X-ASR-zh-en',
      'X-ASR project (GilgameshWind)',
    ],
    [
      'vits-piper-cy_GB-bu_tts-medium.tar.bz2',
      'https://huggingface.co/rhasspy/piper-voices/tree/main/cy/cy_GB/bu_tts',
      'Piper voices (rhasspy)',
    ],
    [
      'vits-piper-ne_NP-google-medium.tar.bz2',
      'https://huggingface.co/csukuangfj/vits-piper-ne_NP-google-medium',
      null,
    ],
    [
      'espeak-ng-data.tar.bz2',
      'https://github.com/rhasspy/espeak-ng/blob/master/COPYING',
      'eSpeak NG',
    ],
    [
      'sherpa-onnx-supertonic-3-tts-int8-2026-05-11.tar.bz2',
      'https://huggingface.co/Supertone/supertonic-3/blob/main/LICENSE',
      'Supertone',
    ],
  ])('creator of %s', (name, url, creator) => {
    expect(creatorOf(name, url)).toBe(creator);
  });

  it('credits Pocket TTS to Kyutai and the onnx export', () => {
    expect(
      deriveModelCredit(
        'sherpa-onnx-pocket-tts-int8-2026-01-26.tar.bz2',
        'https://huggingface.co/kyutai/pocket-tts'
      )
    ).toEqual({
      creator: 'Kyutai',
      sourceUrl: 'https://huggingface.co/kyutai/pocket-tts',
      convertedBy: 'KevinAHM/pocket-tts-onnx',
    });
  });

  it('gives null fields for unknown families', () => {
    expect(
      deriveModelCredit('mystery-model.onnx', 'https://example.org/x')
    ).toEqual(nul);
  });

  it('derives a creator for a large share of the bundled rows', () => {
    const rows = parseModelLicenseCsv(
      csvFiles
        .map((f) => fs.readFileSync(path.join(IOS_DIR, f), 'utf8'))
        .join('\n')
    );
    const withCredit = rows.filter((r) => r.creator !== null);
    expect(withCredit.length).toBeGreaterThan(500);
  });
});

describe('QNN binary packs', () => {
  const assets = fs
    .readFileSync(
      path.join(__dirname, 'fixtures/qnn-binary-assets.txt'),
      'utf8'
    )
    .split('\n')
    .filter(Boolean)
    .map((l) => {
      const [tag, name] = l.split('\t');
      return { tag: tag!, name: name! };
    });
  const qnnRows = new Map(
    parseCsvRecords(
      fs.readFileSync(
        path.join(IOS_DIR, 'qnn-asr-models-license-status.csv'),
        'utf8'
      )
    ).map((r) => [r.asset_name!, r])
  );
  const asrRows = new Map(
    parseCsvRecords(
      fs.readFileSync(
        path.join(IOS_DIR, 'asr-models-license-status.csv'),
        'utf8'
      )
    ).map((r) => [r.asset_name!, r])
  );
  const familyOf = (name: string) =>
    name
      .replace(/^sherpa-onnx-qnn-[A-Za-z0-9]+-binary-/, '')
      .replace(/\.tar\.bz2$/, '')
      .replace(/^\d+-seconds-/, '')
      .replace(/-(int8|fp16)$/, '')
      .replace(/-\d+s(-transducer)?$/, '')
      .replace(/-\d+s-/, '-');

  it('snapshots the three binary tags', () => {
    const tags = new Set(assets.map((a) => a.tag));
    expect([...tags].sort()).toEqual([
      'asr-models-qnn-binary',
      'asr-models-qnn-binary-2',
      'asr-models-qnn-binary-3',
    ]);
    expect(new Set(assets.map((a) => a.name)).size).toBe(2228);
  });

  it('has a licence row for every pack of every tag, and no stray rows', () => {
    const names = new Set(assets.map((a) => a.name));
    expect(
      assets.filter((a) => !qnnRows.has(a.name)).map((a) => a.name)
    ).toEqual([]);
    expect([...qnnRows.keys()].filter((n) => !names.has(n))).toEqual([]);
  });

  it('licenses every pack of a model family the same way', () => {
    const seen = new Map<string, string>();
    for (const [name, r] of qnnRows) {
      const fam = familyOf(name);
      const value = `${r.license_type}/${r.commercial_use}`;
      const prev = seen.get(fam);
      expect([fam, prev ?? value]).toEqual([fam, value]);
      seen.set(fam, value);
    }
  });

  it.each([
    ['sense-voice-zh-en-ja-ko-yue-2024-07-17', 'funasr-model-license-1.1/yes'],
    ['paraformer-zh-2023-03-28', 'apache-2.0/yes'],
    ['zipformer-ctc-zh-2025-07-03', 'unknown/unknown'],
    ['zipformer-ctc-zh-2025-12-22', 'unknown/unknown'],
    ['parakeet-tdt-0.6b-v3', 'cc-by-4.0/yes'],
    ['moonshine-tiny-en', 'mit/yes'],
    ['moonshine-base', 'mit/yes'],
    ['moonshine-tiny-ja', 'custom-non-commercial/no'],
    ['moonshine-base-ar', 'custom-non-commercial/no'],
    ['nemotron-speech-streaming-en-0.6b-80ms', 'nvidia-open-model-license/yes'],
    ['nemotron-3.5-asr-streaming-0.6b-80ms', 'openmdw-1.1/yes'],
  ])('family %s is %s', (family, expected) => {
    const rows = [...qnnRows].filter(([n]) => familyOf(n) === family);
    expect(rows.length).toBeGreaterThan(0);
    for (const [, r] of rows) {
      expect(`${r.license_type}/${r.commercial_use}`).toBe(expected);
    }
  });

  it('matches the licence of the base pack in the asr list', () => {
    for (const [base, prefix] of [
      [
        'sherpa-onnx-sense-voice-zh-en-ja-ko-yue-2024-07-17.tar.bz2',
        'sense-voice-zh-en-ja-ko-yue-2024-07-17',
      ],
      [
        'sherpa-onnx-paraformer-zh-2023-03-28.tar.bz2',
        'paraformer-zh-2023-03-28',
      ],
    ] as const) {
      const b = asrRows.get(base);
      expect(b).toBeDefined();
      for (const [n, r] of qnnRows) {
        if (familyOf(n) !== prefix) continue;
        expect([n, r.license_type, r.commercial_use]).toEqual([
          n,
          b!.license_type,
          b!.commercial_use,
        ]);
      }
    }
  });

  it('derives a creator for the new model families', () => {
    const missing = new Set<string>();
    for (const [name, r] of qnnRows) {
      const credit = deriveModelCredit(name, r.license_url ?? '');
      if (!credit.creator && !/zipformer-ctc-zh|chunk-size-32/.test(name)) {
        missing.add(familyOf(name));
      }
    }
    expect([...missing]).toEqual([]);
  });
});

describe('funasr and paraformer terms', () => {
  it('maps the FunASR model licence to attribution and use restrictions', () => {
    expect(getLicenseTerms('funasr-model-license-1.1')).toEqual({
      commercialUse: 'yes',
      obligations: ['attribution', 'use_restrictions'],
    });
  });

  it.each([
    [
      'sherpa-onnx-qnn-SM8750-binary-5-seconds-parakeet-tdt-0.6b-v2-5s-transducer-int8.tar.bz2',
      'NVIDIA',
    ],
    [
      'sherpa-onnx-qnn-SM8750-binary-3-seconds-whisper-tiny-int8.tar.bz2',
      'OpenAI',
    ],
    [
      'sherpa-onnx-qnn-SM8750-binary-3-seconds-whisper-distil-small.en-int8.tar.bz2',
      'Hugging Face (Distil-Whisper)',
    ],
    [
      'sherpa-onnx-qnn-SM8750-binary-3-seconds-whisper-medium-aishell-int8.tar.bz2',
      null,
    ],
    [
      'sherpa-onnx-qnn-SM8750-binary-5-seconds-paraformer-zh-2025-10-07-int8.tar.bz2',
      'ASLP-lab',
    ],
    [
      'sherpa-onnx-qnn-SM8750-binary-5-seconds-paraformer-zh-2023-03-28-int8.tar.bz2',
      'FunASR (ModelScope)',
    ],
    [
      'sherpa-onnx-qnn-SM8750-binary-5-seconds-reazonspeech-zipformer-transducer-ja-5s-2024-08-01-int8.tar.bz2',
      'Reazon Research',
    ],
  ])('creator of %s', (name, creator) => {
    expect(deriveModelCredit(name, '').creator).toBe(creator);
  });
});

describe('credit backfill', () => {
  const credits = new Map(
    parseModelLicenseCsv(
      csvFiles
        .map((f) => fs.readFileSync(path.join(IOS_DIR, f), 'utf8'))
        .join('\n')
    ).map((r) => [r.assetName, r])
  );
  const creatorOf = (name: string) => credits.get(name)?.creator;

  it.each([
    ['wav2vec2-xlsr-53-german-int8.tar.bz2', 'jonatasgrosman'],
    ['wav2vec2-xlsr-53-estonian-fp16.tar.bz2', 'anton-l'],
    ['wav2vec2-xlsr-53-chinese-zh-cn-int8.tar.bz2', 'jonatasgrosman'],
    ['wav2vec2-xlsr-turkish-int8.tar.bz2', 'm3hrdadfi'],
    ['wav2vec2-xlsr-multilingual-56-fp16.tar.bz2', 'voidful'],
    ['wav2vec2-base-arabic-q4f16.tar.bz2', 'Mohammadawad1'],
    ['sherpa-onnx-streaming-zipformer-fr-2023-04-14.tar.bz2', 'shaojieli'],
    ['sherpa-onnx-zipformer-korean-2024-06-24.tar.bz2', 'johnBamma'],
    ['sherpa-onnx-zipformer-vi-2025-04-20.tar.bz2', 'zzasdf'],
    [
      'sherpa-onnx-zipformer-en-libriheavy-20230926-small.tar.bz2',
      'k2-fsa (icefall)',
    ],
    [
      'sherpa-onnx-dolphin-base-ctc-multi-lang-2025-04-02.tar.bz2',
      'DataoceanAI and Tsinghua University (Dolphin)',
    ],
    [
      'sherpa-onnx-streaming-t-one-russian-2025-09-08.tar.bz2',
      'T-Tech (T-one)',
    ],
    [
      'sherpa-onnx-streaming-paraformer-trilingual-zh-cantonese-en.tar.bz2',
      'dengcunqin',
    ],
    ['sherpa-onnx-voxlock.tar.bz2', 'arbazsiddiqui'],
    ['vits-inflect-en-nano-v2.tar.bz2', 'owensong (Inflect)'],
    ['vits-piper-en_US-glados.tar.bz2', 'dnhkng (GlaDOS)'],
    ['vits-piper-en_GB-sweetbbak-amy.tar.bz2', 'sweetbbak (Neural-Amy-TTS)'],
    ['vits-piper-pl_PL-justyna_wg_glos-medium-fp16.tar.bz2', 'WitoldG'],
    ['vits-zh-aishell3.tar.bz2', 'jackyqs'],
    [
      'vits-piper-en_GB-alba-medium.tar.bz2',
      'Piper voices (rhasspy); dataset: Alba speech corpus (University of Edinburgh)',
    ],
    [
      'vits-piper-sl_SI-artur-medium-int8.tar.bz2',
      'ppisljar (Piper voices; rhasspy); dataset: artur_studio_tts (ppisljar)',
    ],
    [
      'vits-piper-ru_RU-irina-medium.tar.bz2',
      'Piper voices (rhasspy); dataset: RHVoice (Olga Yakovleva)',
    ],
  ])('credits %s to %s', (name, creator) => {
    expect(creatorOf(name)).toBe(creator);
  });

  it('keeps base, int8 and fp16 packs of one piper voice on one credit', () => {
    for (const voice of ['fr_FR-siwis-medium', 'en_US-arctic-medium']) {
      const [a, b, c] = ['', '-int8', '-fp16'].map((s) =>
        credits.get(`vits-piper-${voice}${s}.tar.bz2`)
      );
      expect([b?.creator, c?.creator]).toEqual([a?.creator, a?.creator]);
      expect([b?.sourceUrl, c?.sourceUrl]).toEqual([
        a?.sourceUrl,
        a?.sourceUrl,
      ]);
    }
  });

  it('points a piper voice at its model folder', () => {
    expect(
      credits.get('vits-piper-en_GB-vctk-medium-fp16.tar.bz2')?.sourceUrl
    ).toBe(
      'https://huggingface.co/rhasspy/piper-voices/tree/main/en/en_GB/vctk/medium'
    );
  });

  it('names the converter of alignment packs', () => {
    expect(
      credits.get('wav2vec2-xlsr-53-french-fp16.tar.bz2')?.convertedBy
    ).toBe('XDcobra');
    expect(
      credits.get('wav2vec2-xlsr-53-russian-int8.tar.bz2')?.convertedBy
    ).toBe('onnx-community');
  });

  it('records espeak-ng-data as GPL-3.0 data of the eSpeak NG fork', () => {
    const row = credits.get('espeak-ng-data.tar.bz2');
    expect(row).toMatchObject({
      licenseType: 'gpl-3.0',
      creator: 'eSpeak NG',
      sourceUrl: 'https://github.com/rhasspy/espeak-ng',
      licenseUrl: 'https://github.com/rhasspy/espeak-ng/blob/master/COPYING',
      confidence: 'high',
      detectionSource: 'manual',
    });
    expect(row?.obligations).toContain('copyleft');
  });

  it('links Whisper packs to the licence file, Distil-Whisper to its own', () => {
    expect(credits.get('sherpa-onnx-whisper-tiny.tar.bz2')?.licenseUrl).toBe(
      'https://github.com/openai/whisper/blob/main/LICENSE'
    );
    expect(
      credits.get('sherpa-onnx-whisper-distil-large-v3.tar.bz2')?.licenseUrl
    ).toBe('https://github.com/huggingface/distil-whisper/blob/main/LICENSE');
  });

  it('lists the English lexicon under the sherpa-onnx project licence', () => {
    // Upstream states no licence for the file (k2-fsa/sherpa-onnx#4247; header:
    // built from CMUDict and eSpeak NG's en_list). The value follows the licence
    // of the project that publishes it, by maintainer decision, hence low
    // confidence.
    expect(credits.get('lexicon-en-us.txt')).toMatchObject({
      licenseType: 'apache-2.0',
      commercialUse: 'yes',
      creator: 'k2-fsa (sherpa-onnx)',
      sourceUrl:
        'https://github.com/k2-fsa/sherpa-onnx/releases/tag/tts-models',
      licenseUrl: 'https://github.com/k2-fsa/sherpa-onnx/blob/master/LICENSE',
      confidence: 'low',
      detectionSource: 'manual',
    });
  });

  it('leaves no new row with attribution duties and no creator', () => {
    // Rows whose author could not be verified. Each needs a verified source
    // before it gets a creator; do not add rows here without checking.
    const unverified =
      /^(vits-zh-hf-|vits-vctk|vits-ljs|vits-icefall-zh-aishell3|sherpa-onnx-vits-zh-ll|vits-piper-fr_FR-tjiho-|vits-piper-en_GB-southern_english_)/;
    const missing = [...credits.values()].filter(
      (r) =>
        r.commercialUse === 'yes' &&
        (r.obligations.includes('attribution') ||
          r.obligations.includes('license_notice')) &&
        !r.creator &&
        !unverified.test(r.assetName)
    );
    expect(missing.map((r) => r.assetName)).toEqual([]);
  });
});
