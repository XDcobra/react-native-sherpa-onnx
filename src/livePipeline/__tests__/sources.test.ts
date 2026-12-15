import {
  isLiveAudioSource,
  isLiveSegmentSource,
  isLiveTextSource,
} from '../sources';

describe('live source guards', () => {
  it('accepts live ids by prefix', () => {
    expect(isLiveAudioSource('live_1')).toBe(true);
    expect(isLiveTextSource('txt_live_1')).toBe(true);
    expect(isLiveSegmentSource('seg_live_1')).toBe(true);
  });

  it('rejects offline ids and other prefixes', () => {
    expect(isLiveAudioSource('offline_1')).toBe(false);
    expect(isLiveAudioSource('txt_live_1')).toBe(false);
    expect(isLiveTextSource('live_1')).toBe(false);
    expect(isLiveSegmentSource('live_1')).toBe(false);
  });

  it('accepts refs by info.kind', () => {
    expect(isLiveAudioSource({ info: { kind: 'livePcmBuffer' } })).toBe(true);
    expect(isLiveTextSource({ info: { kind: 'liveTextBuffer' } })).toBe(true);
    expect(isLiveSegmentSource({ info: { kind: 'liveSegmentBuffer' } })).toBe(
      true
    );
  });

  it('rejects refs of another kind and non-objects', () => {
    expect(isLiveAudioSource({ info: { kind: 'offlinePcmBuffer' } })).toBe(
      false
    );
    expect(isLiveAudioSource({ info: null })).toBe(false);
    expect(isLiveAudioSource({})).toBe(false);
    expect(isLiveAudioSource(null)).toBe(false);
    expect(isLiveTextSource(undefined)).toBe(false);
    expect(isLiveSegmentSource(42)).toBe(false);
  });
});
