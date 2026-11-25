import * as fs from 'fs';
import * as path from 'path';
import { ImageErrorCode } from '../imagebuffer/types';
import { PdfErrorCode } from '../pdf/types';
import { DocumentErrorCode } from '../document/types';
import { ReaderErrorCode, callNative } from '../reader/api';
import { DecodeErrorCode } from '../audiobuffer/types';
import { VideoPreviewErrorCode } from '../videopreview/types';

/** Error codes are `<MODULE>_<WHAT>`; internal failures `<MODULE>_INTERNAL_ERROR`. */
describe('error code families', () => {
  const families: Array<[string, Record<string, string>, string]> = [
    ['ImageErrorCode', ImageErrorCode, 'IMAGE_'],
    ['PdfErrorCode', PdfErrorCode, 'PDF_'],
    ['DocumentErrorCode', DocumentErrorCode, 'DOCUMENT_'],
    ['ReaderErrorCode', ReaderErrorCode, 'READER_'],
    ['DecodeErrorCode', DecodeErrorCode, 'DECODE_'],
  ];

  it.each(families)(
    '%s values carry the module prefix and match their keys',
    (_name, codes, prefix) => {
      for (const [key, value] of Object.entries(codes)) {
        expect(value).toBe(`${prefix}${key}`);
      }
    }
  );

  it('names internal failures INTERNAL_ERROR', () => {
    expect(ImageErrorCode.INTERNAL_ERROR).toBe('IMAGE_INTERNAL_ERROR');
    expect(PdfErrorCode.INTERNAL_ERROR).toBe('PDF_INTERNAL_ERROR');
    expect(VideoPreviewErrorCode.VIDEO_COMPOSE_INTERNAL_ERROR).toBe(
      'VIDEO_COMPOSE_INTERNAL_ERROR'
    );
    expect(DecodeErrorCode.FAILED).toBe('DECODE_FAILED');
  });

  it('maps a native reader rejection onto error.code', async () => {
    await expect(
      callNative(() =>
        Promise.reject(new Error('READER_NO_STRUCTURE: no reading structure'))
      )
    ).rejects.toMatchObject({ code: 'READER_NO_STRUCTURE' });
  });
});

describe('no code outside the rule in the sources', () => {
  const root = path.resolve(__dirname, '../..');
  const dirs = ['src', 'android/src/main', 'ios'];
  const exts = /\.(ts|tsx|kt|java|mm|m|h|cpp|cc)$/;
  const files: string[] = [];
  const walk = (dir: string) => {
    if (!fs.existsSync(dir)) return;
    for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
      const p = path.join(dir, e.name);
      if (e.isDirectory()) {
        if (e.name === '__tests__' || e.name === 'include') continue;
        walk(p);
      } else if (exts.test(e.name)) {
        files.push(p);
      }
    }
  };
  for (const d of dirs) walk(path.join(root, d));

  const banned = [
    /\bERR_(IMAGE|PDF|DOC|READER)_/,
    /["'`@]VIDEO_(COMPOSE_)?INTERNAL["'`]/,
    /["'`]SEGMENT_INTERNAL["'`]/,
    /DECODE_DECODE_ERROR/,
    /["'](POLICY_INVALID|POLICY_INVALID_FOR_OFFLINE|POLICY_MODEL_UNAVAILABLE|POLICY_PUNCTUATION_INSTANCE_NOT_FOUND|BUFFER_STATE_INVALID|ENGINE_ALREADY_ATTACHED|ENGINE_DETACHED)["']/,
    /"(INVALID_ARGUMENT|MODEL_LOAD_FAILED|NOT_INITIALIZED)"/,
  ];

  it('finds the source files', () => {
    expect(files.length).toBeGreaterThan(100);
  });

  it('has no old code literal', () => {
    const hits: string[] = [];
    for (const f of files) {
      const lines = fs.readFileSync(f, 'utf8').split('\n');
      lines.forEach((line, i) => {
        for (const re of banned) {
          if (re.test(line)) {
            hits.push(`${path.relative(root, f)}:${i + 1}: ${line.trim()}`);
          }
        }
      });
    }
    expect(hits).toEqual([]);
  });
});
