import {
  DEFAULT_LIVE_SPEECH_SEGMENTATION_POLICY,
  DEFAULT_SHORT_SPEECH_SEGMENTATION_POLICY,
  DEFAULT_SHORT_TEXT_SEGMENTATION_POLICY,
  DEFAULT_SPEECH_SEGMENTATION_POLICY,
  DEFAULT_TEXT_SEGMENTATION_POLICY,
} from '../defaultPolicies';
import { DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY } from '../../audio-tagging/types';
import { DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY } from '../../language-identification/types';

describe('default segmentation policies', () => {
  it('keeps the intentional min/max differences', () => {
    const speech = (min: number, max: number) => ({
      evaluator: 'speech_energy_silence',
      silenceThresholdMs: 500,
      energyThresholdDb: -40,
      minSegmentMs: min,
      maxSegmentMs: max,
      hangoverMs: 300,
    });
    expect(DEFAULT_SPEECH_SEGMENTATION_POLICY).toEqual(speech(1000, 120000));
    expect(DEFAULT_LIVE_SPEECH_SEGMENTATION_POLICY).toEqual(
      speech(1000, 30000)
    );
    expect(DEFAULT_SHORT_SPEECH_SEGMENTATION_POLICY).toEqual(
      speech(1500, 25000)
    );
    expect(DEFAULT_TEXT_SEGMENTATION_POLICY).toEqual({
      evaluator: 'text_synthetic_auto',
      sentenceBoundary: true,
      maxLengthChars: 2000,
    });
    expect(DEFAULT_SHORT_TEXT_SEGMENTATION_POLICY).toEqual({
      evaluator: 'text_synthetic_auto',
      sentenceBoundary: true,
      maxLengthChars: 500,
    });
  });

  it('exposes the audio tagging and language id defaults as the short speech policy', () => {
    expect(DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY).toBe(
      DEFAULT_SHORT_SPEECH_SEGMENTATION_POLICY
    );
    expect(DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY).toBe(
      DEFAULT_SHORT_SPEECH_SEGMENTATION_POLICY
    );
  });

  it('is frozen so no consumer can change a shared default', () => {
    expect(Object.isFrozen(DEFAULT_SPEECH_SEGMENTATION_POLICY)).toBe(true);
    expect(Object.isFrozen(DEFAULT_SHORT_TEXT_SEGMENTATION_POLICY)).toBe(true);
  });
});
