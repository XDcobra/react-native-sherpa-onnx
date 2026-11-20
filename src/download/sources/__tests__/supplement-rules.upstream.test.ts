/**
 * Runs the supplement rules against every recorded upstream TTS pack:
 * test/fixtures/tts-models-structure.txt (files per pack, refreshed by the
 * collect-model-structures workflow) and tts-models-catalog-hints.csv (type and
 * languages from name-only detection, written by the C++ model_detect_test). When new
 * upstream packs arrive, the snapshot diff shows which of them get which file.
 */
import { readFileSync } from 'fs';
import { join } from 'path';

import { ModelCategory } from '../../types';
import {
  getSupplementCandidates,
  isEnglishLexiconNeeded,
} from '../supplement-rules';

const FIXTURES = join(__dirname, '../../../../test/fixtures');

function readHints(): Map<string, { modelType: string; languages: string[] }> {
  const hints = new Map<string, { modelType: string; languages: string[] }>();
  const lines = readFileSync(
    join(FIXTURES, 'tts-models-catalog-hints.csv'),
    'utf8'
  )
    .split('\n')
    .slice(1);
  for (const line of lines) {
    const [asset, modelType, languages] = line.split(',');
    if (!asset || !modelType) continue;
    hints.set(asset, {
      modelType,
      languages: languages ? languages.split('|') : [],
    });
  }
  return hints;
}

/** Top-level entry names inside each pack's model directory. */
function readPackEntries(): Map<string, string[]> {
  const packs = new Map<string, Set<string>>();
  let current: Set<string> | null = null;
  const text = readFileSync(join(FIXTURES, 'tts-models-structure.txt'), 'utf8');
  for (const line of text.split('\n')) {
    const asset = /^# Asset: (.+)$/.exec(line)?.[1]?.trim();
    if (asset) {
      current = new Set();
      packs.set(asset, current);
      continue;
    }
    if (!current || line.startsWith('#') || !line.trim()) continue;
    const parts = line.trim().replace(/^\.\//, '').split('/').filter(Boolean);
    if (parts.length >= 2) current.add(parts[1]!);
  }
  return new Map([...packs].map(([k, v]) => [k, [...v]]));
}

describe('supplement rules on every recorded upstream TTS pack', () => {
  const hints = readHints();
  const packs = readPackEntries();

  it('has catalog hints for every pack in the structure fixture', () => {
    // A missing row means tts-models-catalog-hints.csv was not regenerated.
    const missing = [...packs.keys()].filter(
      (asset) => !hints.has(asset) && !asset.startsWith('espeak-ng-data')
    );
    expect(missing).toEqual([]);
  });

  it('lists the packs that get the English lexicon', () => {
    const fetched: string[] = [];
    for (const [asset, entryNames] of packs) {
      const hint = hints.get(asset);
      if (!hint) continue;
      const listed = getSupplementCandidates(
        ModelCategory.Tts,
        hint.modelType,
        hint.languages
      );
      if (listed.length === 0) continue;
      if (
        isEnglishLexiconNeeded({
          modelType: hint.modelType,
          languages: hint.languages,
          entryNames,
        })
      ) {
        fetched.push(asset);
      }
    }
    expect(fetched.sort()).toMatchSnapshot();
  });

  it('never adds a lexicon to a pack that ships one of its own (one-lexicon types)', () => {
    for (const [asset, entryNames] of packs) {
      const hint = hints.get(asset);
      if (!hint || hint.modelType === 'zipvoice') continue;
      const hasLexicon = entryNames.some((n) =>
        /^lexicon(-.+)?\.txt$/i.test(n)
      );
      if (!hasLexicon) continue;
      expect({
        asset,
        needed: isEnglishLexiconNeeded({
          modelType: hint.modelType,
          languages: hint.languages,
          entryNames,
        }),
      }).toEqual({ asset, needed: false });
    }
  });
});
