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
      expect(['yes', 'no', 'unknown']).toContain(terms.commercial_use);
      for (const o of terms.obligations) {
        expect(LICENSE_OBLIGATIONS).toContain(o);
      }
      if (terms.commercial_use !== 'yes') {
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
      commercial_use: commercialUse,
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
        r.commercial_use !== getLicenseTerms(r.license_type!).commercial_use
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
    expect(
      byName.get('vits-piper-hi_IN-rohan-medium.tar.bz2')!.commercial_use
    ).toBe('unknown');
  });
});

describe('parseModelLicenseCsv', () => {
  it('derives obligations, credit and renames license_url', () => {
    const [row] = parseModelLicenseCsv(
      `${HEADER}\nwespeaker_en_voxceleb_resnet34.onnx,cc-by-4.0,yes,,,,https://example.org/l,,high,manual\n`
    );
    expect(row).toEqual({
      asset_name: 'wespeaker_en_voxceleb_resnet34.onnx',
      license_type: 'cc-by-4.0',
      commercial_use: 'yes',
      obligations: ['attribution'],
      creator: 'WeSpeaker',
      source_url: 'https://github.com/wenet-e2e/wespeaker',
      license_url: 'https://example.org/l',
      converted_by: 'k2-fsa/sherpa-onnx',
      confidence: 'high',
      detection_source: 'manual',
    });
  });

  it('lets non-empty CSV cells override derived values', () => {
    const [row] = parseModelLicenseCsv(
      `${HEADER}\nfoo.onnx,mit,no,attribution|share_alike,Me,https://me.example,,Them,low,manual\n`
    );
    expect(row).toMatchObject({
      commercial_use: 'no',
      obligations: ['attribution', 'share_alike'],
      creator: 'Me',
      source_url: 'https://me.example',
      converted_by: 'Them',
      license_url: null,
    });
  });

  it('supports "none" and ignores unknown obligation names', () => {
    const rows = parseModelLicenseCsv(
      `${HEADER}\na,apache-2.0,yes,none,,,,,high,manual\nb,apache-2.0,yes,bogus|attribution,,,,,high,manual\n`
    );
    expect(rows[0]!.obligations).toEqual([]);
    expect(rows[1]!.obligations).toEqual(['attribution']);
  });

  it('falls back to the table for a missing or invalid commercial_use', () => {
    const rows = parseModelLicenseCsv(
      'asset_name,license_type,commercial_use\na,cc-by-4.0,conditional\nb,cc-by-nc-4.0\n'
    );
    expect(rows.map((r) => r.commercial_use)).toEqual(['yes', 'no']);
  });

  it('parses every bundled row', () => {
    let count = 0;
    for (const f of csvFiles) {
      count += parseModelLicenseCsv(
        fs.readFileSync(path.join(IOS_DIR, f), 'utf8')
      ).length;
    }
    expect(count).toBe(allRows.length);
    expect(count).toBe(2239);
  });
});

describe('deriveModelCredit', () => {
  const nul = { creator: null, source_url: null, converted_by: null };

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
      'Ultimate Vocal Remover (Anjok07)',
      'https://github.com/anjok07/ultimatevocalremovergui',
      null,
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
      source_url: sourceUrl,
      converted_by: convertedBy,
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
