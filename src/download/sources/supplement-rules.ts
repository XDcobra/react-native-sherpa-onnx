import { ModelCategory } from '../types';

/**
 * Files a model needs that its pack does not ship. The source publishes them as
 * separate assets of the same release; the download puts them into the model directory.
 *
 * Upstream removed espeak-ng: text frontends now read words only through lexicon files,
 * and a word that is in no loaded lexicon is skipped without an error. Packs built for
 * espeak-ng (they still carry `espeak-ng-data`) and English packs whose only lexicon is
 * not English therefore lose English words. Upstream's examples download
 * `lexicon-en-us.txt` from the `tts-models` release next to such packs.
 *
 * The decision has two stages and uses no model ids:
 * - catalog ({@link getSupplementCandidates}): model type and languages from the
 *   name-based catalog detection; lists the file so sizes, checksum and progress know it;
 * - after extraction ({@link isEnglishLexiconNeeded}): the files in the model directory
 *   decide whether it is fetched.
 *
 * The full (not distilled) ZipVoice zh-en pack ships no Chinese `lexicon.txt` either,
 * and no release asset can stand in for it: `lexicon-zh-g2pw.txt` spells pinyin with
 * other tokens (`zh ong 1 _`, ZipVoice uses `zh0 ong1`). The caller has to place the
 * distilled pack's `lexicon.txt` there itself.
 */

/** Upstream's English lexicon (a `tts-models` release asset). */
export const ENGLISH_LEXICON_FILE = 'lexicon-en-us.txt';

/** TTS model types whose text frontend reads words through lexicon files. */
const LEXICON_TTS_TYPES: ReadonlySet<string> = new Set([
  'vits',
  'matcha',
  'kokoro',
  'kitten',
  'zipvoice',
]);

/**
 * Types that load every lexicon in the directory. The others load one, so a second
 * lexicon could change which one they pick.
 */
const ALL_LEXICONS_TTS_TYPES: ReadonlySet<string> = new Set(['zipvoice']);

/** Directory of the removed espeak-ng phonemizer that older packs still carry. */
export const ESPEAK_DATA_DIR = 'espeak-ng-data';

/**
 * True for a path inside an `espeak-ng-data` directory. The SDK never reads that data
 * (upstream removed espeak-ng) and it is GPL-licensed, so downloads leave it out.
 */
export function isEspeakDataPath(relativePath: string): boolean {
  const segments = relativePath
    .trim()
    .replace(/\\/g, '/')
    .split('/')
    .filter(Boolean);
  return segments.slice(0, -1).includes(ESPEAK_DATA_DIR);
}

/** True for a language code that names English ("en", "en-US", "en_gb"). */
export function isEnglishLanguageCode(code: string): boolean {
  return /^en(?:[-_]|$)/i.test(code.trim());
}

/**
 * Language id of a lexicon file name: "" for `lexicon.txt`, "us-en" for
 * `lexicon-us-en.txt`, null for any other file.
 */
export function lexiconLanguageId(fileName: string): string | null {
  const lower = fileName.toLowerCase();
  if (lower === 'lexicon.txt') return '';
  const match = /^lexicon-(.+)\.txt$/.exec(lower);
  return match ? match[1]! : null;
}

/** True for a lexicon language id that names English ("en-us", "us-en", "en_gb"). */
export function isEnglishLexiconLanguageId(id: string): boolean {
  return /^en(?:[-_]|$)/.test(id) || /[-_]en$/.test(id);
}

/**
 * Supplement file names to list for a catalog entry (empty when none apply). A file is
 * only a candidate here; {@link isEnglishLexiconNeeded} decides after extraction.
 */
export function getSupplementCandidates(
  category: ModelCategory,
  modelType: string | undefined,
  languages: ReadonlyArray<string> | undefined
): string[] {
  if (category !== ModelCategory.Tts || !modelType) return [];
  if (!LEXICON_TTS_TYPES.has(modelType)) return [];
  const langs = languages ?? [];
  if (!langs.some(isEnglishLanguageCode)) return [];
  // A pack for other languages too ships its own lexicons (one-lexicon types only).
  if (
    !ALL_LEXICONS_TTS_TYPES.has(modelType) &&
    !langs.every(isEnglishLanguageCode)
  ) {
    return [];
  }
  return [ENGLISH_LEXICON_FILE];
}

/**
 * Whether an extracted model directory needs {@link ENGLISH_LEXICON_FILE}.
 *
 * - Types that load every lexicon (ZipVoice): when none of its lexicons is English. A
 *   plain `lexicon.txt` counts as English only for an English-only model.
 * - Other lexicon types: only when the pack has no lexicon at all and still carries
 *   `espeak-ng-data`. A pack with a lexicon of its own, or one that reads characters
 *   (no `espeak-ng-data`), keeps working without it.
 */
export function isEnglishLexiconNeeded(input: {
  modelType: string | undefined;
  languages: ReadonlyArray<string> | undefined;
  /** File and directory names at the top of the model directory. */
  entryNames: ReadonlyArray<string>;
}): boolean {
  const { modelType } = input;
  if (!modelType || !LEXICON_TTS_TYPES.has(modelType)) return false;
  const langs = input.languages ?? [];
  if (!langs.some(isEnglishLanguageCode)) return false;

  const lexiconIds = input.entryNames
    .map(lexiconLanguageId)
    .filter((id): id is string => id != null);

  if (ALL_LEXICONS_TTS_TYPES.has(modelType)) {
    const englishOnly = langs.every(isEnglishLanguageCode);
    return !lexiconIds.some((id) =>
      id === '' ? englishOnly : isEnglishLexiconLanguageId(id)
    );
  }

  return lexiconIds.length === 0 && input.entryNames.includes(ESPEAK_DATA_DIR);
}
