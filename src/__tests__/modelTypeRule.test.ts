/**
 * One model-type rule in every module: `XModelType` is the concrete types plus
 * `'auto'`, `XConcreteModelType` the concrete types, and `X_MODEL_TYPES` lists
 * every `XModelType` value with `'auto'` last.
 */
import { AUDIO_TAGGING_MODEL_TYPES } from '../audio-tagging/types';
import { DIARIZATION_MODEL_TYPES } from '../diarization/types';
import { ENHANCEMENT_MODEL_TYPES } from '../enhancement/types';
import { LANGUAGE_ID_MODEL_TYPES } from '../language-identification/types';
import { OCR_MODEL_TYPES } from '../ocr/types';
import { SEPARATION_MODEL_TYPES } from '../separation/types';
import { SPEAKER_EMBEDDING_MODEL_TYPES } from '../speaker-embedding/types';
import { STREAMING_STT_MODEL_TYPES } from '../stt/streamingTypes';
import { STT_MODEL_TYPES } from '../stt/types';
import { TTS_MODEL_TYPES } from '../tts/types';
import { VAD_MODEL_TYPES } from '../vad/types';
import type {
  AudioTaggingConcreteModelType,
  AudioTaggingModelType,
} from '../audio-tagging/types';
import type {
  DiarizationConcreteModelType,
  DiarizationModelType,
} from '../diarization/types';
import type {
  LanguageIdConcreteModelType,
  LanguageIdModelType,
} from '../language-identification/types';
import type {
  SeparationConcreteModelType,
  SeparationModelType,
} from '../separation/types';
import type {
  SpeakerEmbeddingConcreteModelType,
  SpeakerEmbeddingModelType,
} from '../speaker-embedding/types';
import type {
  StreamingSttConcreteModelType,
  StreamingSttModelType,
} from '../stt/streamingTypes';
import type { VADConcreteModelType, VADModelType } from '../vad/types';
import type { KwsConcreteModelType, KwsModelType } from '../kws/types';
import type {
  AlignmentConcreteModelType,
  AlignmentModelType,
} from '../alignment/types';
import type {
  StreamingPunctuationConcreteModelType,
  StreamingPunctuationModelType,
} from '../punctuation/streamingTypes';

// `XModelType` must be exactly `XConcreteModelType | 'auto'`.
type Equal<A, B> = [A] extends [B] ? ([B] extends [A] ? true : false) : false;
const typeRule: Array<true> = [
  true as Equal<AudioTaggingModelType, AudioTaggingConcreteModelType | 'auto'>,
  true as Equal<DiarizationModelType, DiarizationConcreteModelType | 'auto'>,
  true as Equal<LanguageIdModelType, LanguageIdConcreteModelType | 'auto'>,
  true as Equal<SeparationModelType, SeparationConcreteModelType | 'auto'>,
  true as Equal<
    SpeakerEmbeddingModelType,
    SpeakerEmbeddingConcreteModelType | 'auto'
  >,
  true as Equal<StreamingSttModelType, StreamingSttConcreteModelType | 'auto'>,
  true as Equal<VADModelType, VADConcreteModelType | 'auto'>,
  true as Equal<KwsModelType, KwsConcreteModelType | 'auto'>,
  true as Equal<AlignmentModelType, AlignmentConcreteModelType | 'auto'>,
  true as Equal<
    StreamingPunctuationModelType,
    StreamingPunctuationConcreteModelType | 'auto'
  >,
];

describe('model type rule', () => {
  const lists: Record<string, readonly string[]> = {
    AUDIO_TAGGING_MODEL_TYPES,
    DIARIZATION_MODEL_TYPES,
    ENHANCEMENT_MODEL_TYPES,
    LANGUAGE_ID_MODEL_TYPES,
    OCR_MODEL_TYPES,
    SEPARATION_MODEL_TYPES,
    SPEAKER_EMBEDDING_MODEL_TYPES,
    STREAMING_STT_MODEL_TYPES,
    STT_MODEL_TYPES,
    TTS_MODEL_TYPES,
    VAD_MODEL_TYPES,
  };

  it.each(Object.keys(lists))(
    '%s lists the concrete types once, then auto',
    (name) => {
      const list = lists[name]!;
      expect(list[list.length - 1]).toBe('auto');
      expect(list.filter((t) => t === 'auto')).toHaveLength(1);
      expect(new Set(list).size).toBe(list.length);
      expect(list.length).toBeGreaterThan(1);
    }
  );

  it('types follow XModelType = XConcreteModelType | auto', () => {
    expect(typeRule.every((v) => v)).toBe(true);
  });
});
