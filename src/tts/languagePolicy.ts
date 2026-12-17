import { isTtsModelType, type TtsModelType } from './types';
import type { TtsLexiconLanguage } from '../types/modelDetect';

/**
 * TTS language mechanisms (compact reference for app/UI code).
 *
 * - **`lexiconLanguageId` (init):** selects which of the pack's own `lexicon.txt` / `lexicon-*.txt`
 *   is loaded (vits, matcha, kokoro, kitten, zipvoice). Re-init to change.
 * - **`lexicon` (init):** explicit lexicon file(s) from anywhere; replaces the pack's own.
 * - **`synthesize({ lang })` (runtime):** `extra["lang"]`. Effective: kokoro and supertonic only.
 * - **Detect `languages`:** catalog/name hints for UI — not an engine switch.
 *
 * Raw text needs a lexicon file (in the model folder, the init option `lexicon`, or
 * `customConfig.lexicon`).
 * `espeak-ng-data` is ignored. vits/matcha/kitten do not honor runtime `lang`.
 */

export type TtsLanguageMechanism = 'lexiconReinit' | 'synthesisLang';

const LEXICON_MODEL_TYPES: ReadonlySet<TtsModelType> = new Set([
  'vits',
  'matcha',
  'kokoro',
  'kitten',
  'zipvoice',
]);

const SYNTHESIS_LANG_MODEL_TYPES: ReadonlySet<TtsModelType> = new Set([
  'kokoro',
  'supertonic',
]);

/** Init can select a lexicon file by id (vits, matcha, kokoro, kitten, zipvoice). */
export function supportsLexiconLanguageId(
  modelType: TtsModelType | undefined
): boolean {
  return (
    modelType != null &&
    modelType !== 'auto' &&
    LEXICON_MODEL_TYPES.has(modelType)
  );
}

/**
 * `synthesize({ lang })` is honored by sherpa-onnx (not merely forwarded) for kokoro and supertonic.
 * Other types may still accept the option in the SDK, but upstream ignores it.
 */
export function supportsSynthesisLang(
  modelType: TtsModelType | undefined
): boolean {
  return (
    modelType != null &&
    modelType !== 'auto' &&
    SYNTHESIS_LANG_MODEL_TYPES.has(modelType)
  );
}

/** True when `synthesize({ lang })` is passed through but upstream documents no effect. */
export function synthesisLangIgnoredByUpstream(
  modelType: TtsModelType | undefined
): boolean {
  return (
    modelType === 'vits' || modelType === 'matcha' || modelType === 'kitten'
  );
}

/**
 * Kokoro: runtime `lang` does not load a different `lexicon-*.txt` (Chinese segments use the
 * lexicon table from init). Prefer `lexiconLanguageId` + re-init for full lexicon-file language changes.
 */
export const runtimeLangDoesNotReplaceLexiconFile = true as const;

export function resolveTtsLanguageMechanisms(
  modelType: TtsModelType | undefined,
  opts?: { hasLexiconLanguages?: boolean }
): TtsLanguageMechanism[] {
  const mechanisms: TtsLanguageMechanism[] = [];
  if (
    supportsLexiconLanguageId(modelType) &&
    opts?.hasLexiconLanguages !== false
  ) {
    mechanisms.push('lexiconReinit');
  }
  if (supportsSynthesisLang(modelType)) {
    mechanisms.push('synthesisLang');
  }
  return mechanisms;
}

export function resolveLexiconPath(
  lexiconLanguages: ReadonlyArray<TtsLexiconLanguage> | undefined,
  lexiconLanguageId?: string
): string | undefined {
  if (!lexiconLanguages?.length) return undefined;
  if (lexiconLanguageId != null && lexiconLanguageId.length > 0) {
    return lexiconLanguages.find((l) => l.id === lexiconLanguageId)?.path;
  }
  return lexiconLanguages[0]?.path;
}

const SUPERTONIC_SYNTHESIS_LANG_CODES = ['en', 'ko', 'es', 'pt', 'fr'] as const;

export type TtsLanguageSupport = {
  mechanisms: TtsLanguageMechanism[];
  lexiconLanguages: ReadonlyArray<TtsLexiconLanguage>;
};

export type TtsLanguagePolicy = TtsLanguageSupport & {
  synthesisLangCodes?: ReadonlyArray<
    (typeof SUPERTONIC_SYNTHESIS_LANG_CODES)[number]
  >;
  runtimeLangDoesNotReplaceLexiconFile: boolean;
  synthesisLangIgnored: boolean;
};

/** Decide which language controls to offer for a detected TTS model. */
export function getTtsLanguageSupport(
  modelType: string | undefined,
  detection?: { lexiconLanguages?: ReadonlyArray<TtsLexiconLanguage> }
): TtsLanguageSupport {
  const lexiconLanguages = detection?.lexiconLanguages ?? [];
  return {
    mechanisms:
      modelType && isTtsModelType(modelType)
        ? resolveTtsLanguageMechanisms(modelType, {
            hasLexiconLanguages: lexiconLanguages.length > 0,
          })
        : [],
    lexiconLanguages,
  };
}

export function resolveTtsLanguagePolicy(
  modelType: TtsModelType | undefined,
  detection?: { lexiconLanguages?: ReadonlyArray<TtsLexiconLanguage> }
): TtsLanguagePolicy {
  return {
    ...getTtsLanguageSupport(modelType, detection),
    synthesisLangCodes:
      modelType === 'supertonic' ? SUPERTONIC_SYNTHESIS_LANG_CODES : undefined,
    runtimeLangDoesNotReplaceLexiconFile: modelType === 'kokoro',
    synthesisLangIgnored: synthesisLangIgnoredByUpstream(modelType),
  };
}
